/*
 * Metalio E-Ink4 Plus - clock and bus speed check.
 *
 * Measures the real CPU clock, the cost of GPIO register access, code
 * execution from RAM vs flash, and flash read speed. It never drives a pin:
 * no I2C, no IO expander, no panel power, no GPIO output enabled.
 * The only GPIO register write it times sets zero bits.
 *
 * When done it switches the boot slot back to the stock firmware (ota_0).
 */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_cpu.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_partition.h"
#include "esp_ota_ops.h"
#include "esp_private/esp_clk.h"
#include "soc/rtc.h"
#include "soc/gpio_reg.h"
#include "soc/gpio_struct.h"
#include "hal/gpio_ll.h"
#include "hal/mmu_ll.h"
#include "soc/cache_reg.h"
#include "soc/spi_mem_c_reg.h"
#include "soc/hp_sys_clkrst_reg.h"
#include "sdkconfig.h"
#include "riscv/csr.h"
#include <stdbool.h>

static const char *TAG = "clock-check";

#define REG32(a) (*(volatile uint32_t *)(a))
#define N_OPS    20000

static volatile uint32_t s_sink;

static void report(const char *what, uint32_t cycles, uint32_t n, uint32_t cpu_mhz)
{
    uint32_t c100 = (uint32_t)((uint64_t)cycles * 100 / n);   /* cycles x100 per op */
    ESP_LOGI(TAG, "%-34s %4lu.%02lu cycles/op  %6lu ns/op", what,
             c100 / 100, c100 % 100, (unsigned long)((uint64_t)c100 * 10 / cpu_mhz));
}

/* Same tiny loop body, placed in RAM and in flash. */
static uint32_t IRAM_ATTR loop_iram(uint32_t n)
{
    uint32_t a = 1;
    for (uint32_t i = 0; i < n; i++) { a = a * 1664525u + 1013904223u; __asm__ __volatile__("" ::: "memory"); }
    return a;
}

static uint32_t __attribute__((noinline)) loop_flash(uint32_t n)
{
    uint32_t a = 1;
    for (uint32_t i = 0; i < n; i++) { a = a * 1664525u + 1013904223u; __asm__ __volatile__("" ::: "memory"); }
    return a;
}

static void IRAM_ATTR measure_bus(uint32_t mhz)
{
    uint32_t c;

    c = esp_cpu_get_cycle_count();
    for (int i = 0; i < N_OPS; i++) REG32(GPIO_OUT_W1TS_REG) = 0;     /* write, no bits set */
    report("GPIO register write (W1TS=0)", esp_cpu_get_cycle_count() - c, N_OPS, mhz);

    c = esp_cpu_get_cycle_count();
    for (int i = 0; i < N_OPS; i++) s_sink = REG32(GPIO_OUT_REG);
    report("GPIO register read (OUT)", esp_cpu_get_cycle_count() - c, N_OPS, mhz);

    c = esp_cpu_get_cycle_count();
    for (int i = 0; i < N_OPS; i++) s_sink = REG32(GPIO_IN_REG);
    report("GPIO register read (IN)", esp_cpu_get_cycle_count() - c, N_OPS, mhz);

    static DRAM_ATTR volatile uint32_t ram_word;
    c = esp_cpu_get_cycle_count();
    for (int i = 0; i < N_OPS; i++) s_sink = ram_word;
    report("internal RAM read (baseline)", esp_cpu_get_cycle_count() - c, N_OPS, mhz);
}

static void measure_rom_gpio(uint32_t mhz)
{
    /* Only call the ROM/HAL path on a pin whose output driver is OFF, and only
     * with level 0 (clears the output latch: no electrical effect). */
    const int pin = 8;
    if (REG32(GPIO_ENABLE_REG) & (1u << pin)) {
        ESP_LOGW(TAG, "GPIO%d output is enabled; skipping the HAL/ROM gpio test", pin);
        return;
    }
    uint32_t c = esp_cpu_get_cycle_count();
    for (int i = 0; i < N_OPS; i++) gpio_ll_set_level(&GPIO, pin, 0);
    report("gpio_ll_set_level (ROM impl)", esp_cpu_get_cycle_count() - c, N_OPS, mhz);
}

static void measure_flash(uint32_t mhz)
{
    const esp_partition_t *stock =
        esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    if (!stock) { ESP_LOGE(TAG, "ota_0 not found"); return; }

    /* 1) SPI driver read into RAM */
    static uint8_t buf[16384];
    const size_t total = 256 * 1024;
    int64_t t0 = esp_timer_get_time();
    for (size_t off = 0; off < total; off += sizeof(buf)) {
        esp_partition_read(stock, off, buf, sizeof(buf));
    }
    int64_t us = esp_timer_get_time() - t0;
    ESP_LOGI(TAG, "flash read (SPI driver)  %u KB in %lld us = %lld KB/s",
             (unsigned)(total / 1024), us, us ? (int64_t)total * 1000000 / 1024 / us : 0);

    /* 2) memory-mapped read through the cache */
    const void *p; esp_partition_mmap_handle_t h;
    const size_t mtotal = 1024 * 1024;
    if (esp_partition_mmap(stock, 0, mtotal, ESP_PARTITION_MMAP_DATA, &p, &h) == ESP_OK) {
        const volatile uint32_t *w = p;
        uint32_t sum = 0;
        t0 = esp_timer_get_time();
        for (size_t i = 0; i < mtotal / 4; i++) sum += w[i];
        us = esp_timer_get_time() - t0;
        s_sink = sum;
        ESP_LOGI(TAG, "flash read (mmap/cache) %u KB in %lld us = %lld KB/s",
                 (unsigned)(mtotal / 1024), us, us ? (int64_t)mtotal * 1000000 / 1024 / us : 0);
        esp_partition_munmap(h);
    }
}


/* ---- register dump, same blocks the stock-side OpenOCD reader reads ---- */
/* All three blocks are side-effect free to read (no read-to-clear fields). */
static void dump_block(uint32_t base, uint32_t words)
{
    for (uint32_t i = 0; i < words; i += 8) {
        uint32_t a = base + i * 4;
        printf("DUMP 0x%08lx", (unsigned long)a);
        for (uint32_t j = 0; j < 8 && i + j < words; j++) printf(" %08lx", (unsigned long)REG32(a + j * 4));
        printf("\n");
    }
}

static void dump_registers(void)
{
    printf("DUMP-BEGIN app\n");
    dump_block(DR_REG_CACHE_BASE, 256);          /* L1 cache controller, 0x000-0x3fc */
    dump_block(DR_REG_FLASH_SPI0_BASE, 256);     /* MSPI flash controller (SPI_MEM_C) */
    dump_block(DR_REG_HP_SYS_CLKRST_BASE, 64);   /* clocks/resets incl. CACHE_CTRL0 @+0x38 */
    printf("DUMP-END\n");

    /* MMU entries for this app's code (IROM) and read-only data (DROM). */
    const uint32_t vaddrs[] = { 0x40000000, 0x40010000, 0x40020000, 0x40390000, 0x403a0000 };
    for (int i = 0; i < 5; i++) {
        uint32_t id = mmu_ll_get_entry_id(0, vaddrs[i]);
        uint32_t e = mmu_ll_read_entry(0, id);
        printf("MMU vaddr=0x%08lx id=%lu entry=0x%08lx valid=%d paddr=0x%08lx\n",
               (unsigned long)vaddrs[i], (unsigned long)id, (unsigned long)e,
               mmu_ll_check_entry_valid(0, id), (unsigned long)mmu_ll_entry_id_to_paddr_base(0, id));
    }
    printf("MMU page size=%d\n", (int)mmu_ll_get_page_size(0));
}

/* ---- CPU memory attributes: PMA (Espressif, cacheability) and PMP (standard) ---- */
/* Read-only CSR reads from M-mode; same format the stock-side OpenOCD reader prints. */
static void dump_pma_pmp(void)
{
    uint32_t cfg[16], addr[16], pcfg[4], paddr[16];
    cfg[0] = RV_READ_CSR(0xBC0); addr[0] = RV_READ_CSR(0xBD0);
    cfg[1] = RV_READ_CSR(0xBC1); addr[1] = RV_READ_CSR(0xBD1);
    cfg[2] = RV_READ_CSR(0xBC2); addr[2] = RV_READ_CSR(0xBD2);
    cfg[3] = RV_READ_CSR(0xBC3); addr[3] = RV_READ_CSR(0xBD3);
    cfg[4] = RV_READ_CSR(0xBC4); addr[4] = RV_READ_CSR(0xBD4);
    cfg[5] = RV_READ_CSR(0xBC5); addr[5] = RV_READ_CSR(0xBD5);
    cfg[6] = RV_READ_CSR(0xBC6); addr[6] = RV_READ_CSR(0xBD6);
    cfg[7] = RV_READ_CSR(0xBC7); addr[7] = RV_READ_CSR(0xBD7);
    cfg[8] = RV_READ_CSR(0xBC8); addr[8] = RV_READ_CSR(0xBD8);
    cfg[9] = RV_READ_CSR(0xBC9); addr[9] = RV_READ_CSR(0xBD9);
    cfg[10] = RV_READ_CSR(0xBCA); addr[10] = RV_READ_CSR(0xBDA);
    cfg[11] = RV_READ_CSR(0xBCB); addr[11] = RV_READ_CSR(0xBDB);
    cfg[12] = RV_READ_CSR(0xBCC); addr[12] = RV_READ_CSR(0xBDC);
    cfg[13] = RV_READ_CSR(0xBCD); addr[13] = RV_READ_CSR(0xBDD);
    cfg[14] = RV_READ_CSR(0xBCE); addr[14] = RV_READ_CSR(0xBDE);
    cfg[15] = RV_READ_CSR(0xBCF); addr[15] = RV_READ_CSR(0xBDF);
    pcfg[0] = RV_READ_CSR(0x3A0);
    pcfg[1] = RV_READ_CSR(0x3A1);
    pcfg[2] = RV_READ_CSR(0x3A2);
    pcfg[3] = RV_READ_CSR(0x3A3);
    paddr[0] = RV_READ_CSR(0x3B0);
    paddr[1] = RV_READ_CSR(0x3B1);
    paddr[2] = RV_READ_CSR(0x3B2);
    paddr[3] = RV_READ_CSR(0x3B3);
    paddr[4] = RV_READ_CSR(0x3B4);
    paddr[5] = RV_READ_CSR(0x3B5);
    paddr[6] = RV_READ_CSR(0x3B6);
    paddr[7] = RV_READ_CSR(0x3B7);
    paddr[8] = RV_READ_CSR(0x3B8);
    paddr[9] = RV_READ_CSR(0x3B9);
    paddr[10] = RV_READ_CSR(0x3BA);
    paddr[11] = RV_READ_CSR(0x3BB);
    paddr[12] = RV_READ_CSR(0x3BC);
    paddr[13] = RV_READ_CSR(0x3BD);
    paddr[14] = RV_READ_CSR(0x3BE);
    paddr[15] = RV_READ_CSR(0x3BF);
    printf("PMA-BEGIN app\n");
    for (int i = 0; i < 16; i++) printf("PMA %d cfg=0x%08lx addr=0x%08lx\n", i, (unsigned long)cfg[i], (unsigned long)addr[i]);
    for (int i = 0; i < 4; i++)  printf("PMPCFG %d 0x%08lx\n", i, (unsigned long)pcfg[i]);
    for (int i = 0; i < 16; i++) printf("PMPADDR %d 0x%08lx\n", i, (unsigned long)paddr[i]);
    printf("PMA-END\n");
}

/* ---- Cache fix: the stock bootloader locks PMA entry 7 (PSRAM), which is the entry
 * ESP-IDF v6.1.1 uses for "flash: RX, cacheable", so flash ends up with no PMA entry
 * (uncached). Entry 15 is the only one left unlocked; use it for flash.
 * NAPOT 0x40000000 + 64 MB, R+X, cacheable, NOT locked. Runs from RAM. */
#define FIX_PMA_ADDR  ((0x40000000u >> 2) | ((0x04000000u >> 3) - 1))   /* 0x107fffff */
#define FIX_PMA_CFG   (PMA_NAPOT | PMA_EN | PMA_R | PMA_X)              /* 0xc0000015 */
static bool IRAM_ATTR fix_flash_cacheable(void)
{
    if (RV_READ_CSR(0xBCF) & PMA_L) return false;       /* already locked: leave it */
    RV_WRITE_CSR(0xBDF, FIX_PMA_ADDR);
    RV_WRITE_CSR(0xBCF, FIX_PMA_CFG);
    asm volatile ("fence\n fence.i" ::: "memory");
    return RV_READ_CSR(0xBCF) == FIX_PMA_CFG && RV_READ_CSR(0xBDF) == FIX_PMA_ADDR;
}

static void return_to_stock(void)
{
    const esp_partition_t *stock =
        esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!stock || !running || running == stock) return;
    esp_err_t err = esp_ota_set_boot_partition(stock);
    ESP_LOGW(TAG, "boot slot -> %s: %s (next reset boots the stock firmware)",
             stock->label, esp_err_to_name(err));
}

void app_main(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    ESP_LOGI(TAG, "clock check, running from %s @0x%06lx",
             running ? running->label : "?", running ? running->address : 0);

    /* What the system believes */
    rtc_cpu_freq_config_t cfg;
    rtc_clk_cpu_freq_get_config(&cfg);
    ESP_LOGI(TAG, "configured: CPU %d MHz (src=%d %lu MHz, div=%lu), APB %d MHz, XTAL %d MHz",
             esp_clk_cpu_freq() / 1000000, (int)cfg.source, cfg.source_freq_mhz,
             (unsigned long)cfg.div.integer, esp_clk_apb_freq() / 1000000, esp_clk_xtal_freq() / 1000000);
    ESP_LOGI(TAG, "sdkconfig: CPU %d MHz, flash %s %s, ROM GPIO impl %s, icache %d KB",
             CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ, CONFIG_ESPTOOLPY_FLASHMODE, CONFIG_ESPTOOLPY_FLASHFREQ,
#if CONFIG_HAL_GPIO_USE_ROM_IMPL
             "on",
#else
             "off",
#endif
             CONFIG_CACHE_L1_ICACHE_SIZE / 1024);

    dump_pma_pmp();

    /* BEFORE the fix: flash code + mmap speed as the app boots */
    {
        const uint32_t nb = 20000;
        loop_flash(1000);
        uint32_t cb = esp_cpu_get_cycle_count();
        s_sink = loop_flash(nb);
        report("BEFORE fix: loop, code in flash", esp_cpu_get_cycle_count() - cb, nb, 320);
        ESP_LOGI(TAG, "BEFORE fix: flash reads follow");
        measure_flash(320);
    }
    bool fixed = fix_flash_cacheable();
    ESP_LOGW(TAG, "PMA entry 15 -> flash 0x40000000-0x44000000 RX cacheable: %s (cfg=0x%08lx addr=0x%08lx)",
             fixed ? "OK" : "FAILED", (unsigned long)RV_READ_CSR(0xBCF), (unsigned long)RV_READ_CSR(0xBDF));
    ESP_LOGI(TAG, "AFTER fix: all measurements below");

    /* What it actually is: cycle counter vs the independent esp_timer */
    vTaskDelay(pdMS_TO_TICKS(100));
    uint32_t c0 = esp_cpu_get_cycle_count();
    int64_t t0 = esp_timer_get_time();
    while (esp_timer_get_time() - t0 < 500000) { }
    uint32_t cycles = esp_cpu_get_cycle_count() - c0;
    int64_t us = esp_timer_get_time() - t0;
    uint32_t mhz = (uint32_t)(cycles / us);
    ESP_LOGI(TAG, "measured:   CPU %lu MHz (%lu cycles in %lld us)", mhz, cycles, us);
    if (mhz == 0) mhz = 1;

    /* Code execution, RAM vs flash */
    const uint32_t n = 200000;
    uint32_t c = esp_cpu_get_cycle_count();
    s_sink = loop_iram(n);
    report("loop iteration, code in RAM", esp_cpu_get_cycle_count() - c, n, mhz);
    loop_flash(1000);                                   /* warm the cache */
    c = esp_cpu_get_cycle_count();
    s_sink = loop_flash(n);
    report("loop iteration, code in flash", esp_cpu_get_cycle_count() - c, n, mhz);

    measure_bus(mhz);
    measure_rom_gpio(mhz);
    measure_flash(mhz);

    dump_registers();
    dump_pma_pmp();
    ESP_LOGI(TAG, "e-ink needs: ~304 clock edges x2 per row in <=25 us -> <=40 ns per GPIO write");
    return_to_stock();
    ESP_LOGI(TAG, "check finished");
    while (1) vTaskDelay(pdMS_TO_TICKS(10000));
}
