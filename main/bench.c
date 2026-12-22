/*
 * Bench test for the LCD_CAM e-ink driver, with the panel's high voltage OFF.
 *
 * Safety: before any bus activity it makes sure the TPS65185 panel supply is asleep
 * (TCA9555 P0 VCOM_CTRL, P1 PWRUP, P2 WAKEUP driven low, and the TPS no longer answers
 * on I2C). It aborts if the TPS still answers. XOE and MODE stay low during frames, so the
 * source/gate drivers' outputs stay disabled too. Nothing on the screen can change.
 *
 * Diagnostic build: the boot slot goes back to stock FIRST, a hardware (LP) watchdog resets
 * the chip if the bench stops making progress for 4 s, and the driver has an interrupt-storm
 * guard. Counters live in g_epd_diag so a debugger can read them while the chip runs.
 *
 * What it checks (gate-timing build): the four pulse counters (PCNT) watch the pads and count
 *   - XLE latch pulses (one per LCD line)          - CKV gate clocks (must equal the XLE count)
 *   - CKV rises while SPV is low (must be exactly 1: the gate driver's start bit)
 *   - XLE rises while CKV is high (must be 0: CKV ends before the next latch)
 * plus the frame time, at 5 MHz and the stock 20 MHz. XCL and XSTL counts were already exact
 * on the previous bench and the data path is unchanged, so their counters are reused here.
 */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "driver/pulse_cnt.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "epd_lcd.h"
#include "pma_fix.h"
#include "esp_system.h"
#include "esp_rom_sys.h"
#include "hal/wdt_hal.h"
#include "soc/rtc.h"
#include "soc/reg_base.h"
#include "soc/lcd_cam_reg.h"

static const char *TAG = "epd-bench";

#define PIN_SDA   0
#define PIN_SCL   1
#define TCA_ADDR  0x20
#define TPS_ADDR  0x68

/* ---------------- panel power: make sure it is OFF ---------------- */
static esp_err_t panel_power_off_check(void)
{
    i2c_master_bus_handle_t bus;
    i2c_master_bus_config_t bc = {
        .i2c_port = -1, .sda_io_num = PIN_SDA, .scl_io_num = PIN_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bc, &bus), TAG, "i2c bus");
    i2c_master_dev_handle_t tca;
    i2c_device_config_t dc = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = TCA_ADDR, .scl_speed_hz = 100000 };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &dc, &tca), TAG, "tca");

    uint8_t r, out0, cfg0;
    r = 0x02; ESP_RETURN_ON_ERROR(i2c_master_transmit_receive(tca, &r, 1, &out0, 1, 50), TAG, "tca read out0");
    r = 0x06; ESP_RETURN_ON_ERROR(i2c_master_transmit_receive(tca, &r, 1, &cfg0, 1, 50), TAG, "tca read cfg0");
    ESP_LOGI(TAG, "TCA9555 port0 before: out=0x%02x cfg=0x%02x (bit0 VCOM_CTRL, bit1 PWRUP, bit2 WAKEUP; cfg 1=input)", out0, cfg0);

    /* drive P0..P2 low as outputs: output register first, then direction */
    uint8_t w[2];
    w[0] = 0x02; w[1] = out0 & ~0x07; ESP_RETURN_ON_ERROR(i2c_master_transmit(tca, w, 2, 50), TAG, "tca out0");
    w[0] = 0x06; w[1] = cfg0 & ~0x07; ESP_RETURN_ON_ERROR(i2c_master_transmit(tca, w, 2, 50), TAG, "tca cfg0");
    r = 0x02; i2c_master_transmit_receive(tca, &r, 1, &out0, 1, 50);
    r = 0x06; i2c_master_transmit_receive(tca, &r, 1, &cfg0, 1, 50);
    ESP_LOGI(TAG, "TCA9555 port0 after:  out=0x%02x cfg=0x%02x", out0, cfg0);

    vTaskDelay(pdMS_TO_TICKS(50));
    bool tps_awake = i2c_master_probe(bus, TPS_ADDR, 20) == ESP_OK;
    ESP_LOGI(TAG, "TPS65185 at 0x68: %s", tps_awake ? "ANSWERS (awake)" : "silent (asleep, no panel voltages)");

    i2c_master_bus_rm_device(tca);
    i2c_del_master_bus(bus);
    if ((out0 & 0x07) || (cfg0 & 0x07) || tps_awake) return ESP_FAIL;
    return ESP_OK;
}

/* ---------------- edge counters ---------------- */
typedef struct { const char *name; int gpio; int level_gpio; int level; pcnt_unit_handle_t unit; } probe_t;
/* edge on one pad, optionally only while a second pad is at a given level */
static probe_t probes[] = {
    { "XLE  latch pulses               ", 17, -1, 0, NULL },
    { "CKV  gate clocks                ", 40, -1, 0, NULL },
    { "CKV  rises while SPV low  (start)", 40, 35, 0, NULL },
    { "XLE  rises while CKV high (overlap)", 17, 40, 1, NULL },
};
#define NPROBE (sizeof(probes) / sizeof(probes[0]))

static esp_err_t probes_init(void)
{
    for (int i = 0; i < NPROBE; i++) {
        pcnt_unit_config_t uc = { .low_limit = -100, .high_limit = 30000, .flags.accum_count = 1 };
        ESP_RETURN_ON_ERROR(pcnt_new_unit(&uc, &probes[i].unit), TAG, "pcnt unit");
        pcnt_chan_config_t cc = { .edge_gpio_num = probes[i].gpio, .level_gpio_num = probes[i].level_gpio };
        pcnt_channel_handle_t ch;
        ESP_RETURN_ON_ERROR(pcnt_new_channel(probes[i].unit, &cc, &ch), TAG, "pcnt chan");
        ESP_RETURN_ON_ERROR(pcnt_channel_set_edge_action(ch, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_HOLD), TAG, "edge");
        if (probes[i].level_gpio < 0) {
            ESP_RETURN_ON_ERROR(pcnt_channel_set_level_action(ch, PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_KEEP), TAG, "lvl");
        } else if (probes[i].level == 0) {   /* count only while the level pad is low */
            ESP_RETURN_ON_ERROR(pcnt_channel_set_level_action(ch, PCNT_CHANNEL_LEVEL_ACTION_HOLD, PCNT_CHANNEL_LEVEL_ACTION_KEEP), TAG, "lvl");
        } else {                             /* count only while the level pad is high */
            ESP_RETURN_ON_ERROR(pcnt_channel_set_level_action(ch, PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_HOLD), TAG, "lvl");
        }
        ESP_RETURN_ON_ERROR(pcnt_unit_add_watch_point(probes[i].unit, 30000), TAG, "watch");
        ESP_RETURN_ON_ERROR(pcnt_unit_enable(probes[i].unit), TAG, "enable");
        ESP_RETURN_ON_ERROR(pcnt_unit_start(probes[i].unit), TAG, "start");
    }
    return ESP_OK;
}

static void probes_clear(void) { for (int i = 0; i < NPROBE; i++) pcnt_unit_clear_count(probes[i].unit); }

/* ---------------- a test pattern (content is irrelevant with power off) ---------------- */
static bool IRAM_ATTR pattern_row(void *ctx, int y, uint8_t *line)
{
    int n = *(int *)ctx;
    memset(line, (y & 8) ? 0x55 : 0xAA, n);
    return false;
}

/* ---------------- hardware watchdog (LP/RTC WDT: resets the whole chip, needs no CPU) ---------------- */
#define HW_WDT_MS 4000
static wdt_hal_context_t s_rwdt = RWDT_HAL_CONTEXT_DEFAULT();

static void hw_wdt_start(void)
{
    wdt_hal_init(&s_rwdt, WDT_RWDT, 0, false);
    wdt_hal_write_protect_disable(&s_rwdt);
    wdt_hal_config_stage(&s_rwdt, WDT_STAGE0, (uint32_t)((uint64_t)HW_WDT_MS * rtc_clk_slow_freq_get_hz() / 1000),
                         WDT_STAGE_ACTION_RESET_SYSTEM);
    wdt_hal_enable(&s_rwdt);
    wdt_hal_feed(&s_rwdt);
    wdt_hal_write_protect_enable(&s_rwdt);
}
static void hw_wdt_feed(void)
{
    wdt_hal_write_protect_disable(&s_rwdt);
    wdt_hal_feed(&s_rwdt);
    wdt_hal_write_protect_enable(&s_rwdt);
}
static void hw_wdt_stop(void)
{
    wdt_hal_write_protect_disable(&s_rwdt);
    wdt_hal_disable(&s_rwdt);
    wdt_hal_write_protect_enable(&s_rwdt);
}

static void stage(uint32_t n) { g_epd_diag.magic = 0xEBD1A600 | n; hw_wdt_feed(); }

/* LCD/DMA interrupt state, read straight from the registers (shows state left from a previous boot) */
static void dump_dma_lcd_regs(const char *when)
{
    ESP_LOGI(TAG, "[%s] LCD int ena=0x%08lx raw=0x%08lx | LCD user=0x%08lx", when,
             (unsigned long)REG_READ(LCDCAM_LC_DMA_INT_ENA_REG), (unsigned long)REG_READ(LCDCAM_LC_DMA_INT_RAW_REG),
             (unsigned long)REG_READ(LCDCAM_LCD_USER_REG));
    for (int ch = 0; ch < 3; ch++) {
        uint32_t b = DR_REG_AXI_DMA_BASE + ch * 0x68;
        ESP_LOGI(TAG, "[%s] AXI out ch%d peri=%2lu int raw=0x%03lx ena=0x%03lx state=0x%08lx", when, ch,
                 (unsigned long)(REG_READ(b + 0x17c) & 0x3f), (unsigned long)REG_READ(b + 0x138),
                 (unsigned long)REG_READ(b + 0x140), (unsigned long)REG_READ(b + 0x160));
    }
}

/* ---------------- one test configuration ---------------- */
/* returns false if the storm guard fired */
static bool run(const char *label, uint32_t pclk, bool stop_dma, int frames)
{
    epd_lcd_config_t cfg = EPD_LCD_DEFAULT_CONFIG();
    cfg.pclk_hz = pclk;
    cfg.drive_oe_mode = false;                     /* bench: keep XOE/MODE low */
    cfg.stop_dma_after_frame = stop_dma;
    esp_err_t err = epd_lcd_init(&cfg);
    if (err != ESP_OK) { ESP_LOGE(TAG, "%s: init failed: %s", label, esp_err_to_name(err)); return true; }

    const int lines = 1 + cfg.height + cfg.ckv_extra;          /* VSYNC line + rows + blank lines */
    const int expect[NPROBE] = { lines, lines, 1, 0 };
    int row_bytes = cfg.width_px / 4;
    uint32_t row_x10 = epd_lcd_row_us_x10();
    ESP_LOGI(TAG, "==== %s: %lu MHz, DMA stop after frame %s; expect ~%lu us (%d lines x %lu.%lu us)", label,
             (unsigned long)(pclk / 1000000), stop_dma ? "ON" : "OFF",
             (unsigned long)(lines * row_x10 / 10), lines,
             (unsigned long)(row_x10 / 10), (unsigned long)(row_x10 % 10));

    bool ok = true;
    for (int f = 0; f < frames && ok; f++) {
        hw_wdt_feed();
        probes_clear();
        epd_lcd_frame_stats_t st = { 0 };
        err = epd_lcd_draw_frame(pattern_row, &row_bytes, &st);
        /* is the DMA still cycling after the frame? count padding fills over 20 ms */
        uint32_t p0 = g_epd_diag.pad_fills;
        vTaskDelay(pdMS_TO_TICKS(20));
        uint32_t p1 = g_epd_diag.pad_fills;
        int cnt[NPROBE];
        for (int i = 0; i < NPROBE; i++) pcnt_unit_get_count(probes[i].unit, &cnt[i]);
        ESP_LOGI(TAG, "frame %d: %s | refresh -> frame end %lu us (expect ~%lu), rows %lu, max fill %lu us, frame end %s",
                 f, esp_err_to_name(err), (unsigned long)st.frame_us, (unsigned long)(lines * row_x10 / 10),
                 (unsigned long)st.rows_filled, (unsigned long)st.max_fill_us, st.frame_end ? "seen" : "NOT seen");
        ESP_LOGI(TAG, "   isr: frame-ends %lu, fills %lu (expect %d), frame-done %lu, padding fills %lu (last %lu us after refresh), "
                 "+%lu in the 20 ms after, DMA stops %lu",
                 (unsigned long)g_epd_diag.vsync_isr, (unsigned long)g_epd_diag.fills, cfg.height / 4,
                 (unsigned long)g_epd_diag.frame_done, (unsigned long)p0, (unsigned long)g_epd_diag.pad_us,
                 (unsigned long)(p1 - p0), (unsigned long)g_epd_diag.dma_stops);
        ESP_LOGI(TAG, "   regs: DMA int raw 0x%03lx, LCD int raw 0x%08lx",
                 (unsigned long)g_epd_diag.dma_int_raw, (unsigned long)g_epd_diag.lcd_int_raw);
        for (int i = 0; i < NPROBE; i++) {
            ESP_LOGI(TAG, "   %s: %7d   expected %7d   %s", probes[i].name, cnt[i], expect[i],
                     cnt[i] == expect[i] ? "OK" : "DIFF");
        }
        if (st.storm) {
            ok = false;
            ESP_LOGE(TAG, "   STORM GUARD FIRED %lu us after frame start: masked CPU interrupt %lu, DMA stopped. "
                     "Total fills since boot %lu", (unsigned long)g_epd_diag.trip_us,
                     (unsigned long)g_epd_diag.trip_cpu_int, (unsigned long)g_epd_diag.total_isr);
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    epd_lcd_deinit();
    dump_dma_lcd_regs("after deinit");
    return ok;
}

static void return_to_stock(void)
{
    const esp_partition_t *stock = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!stock || !running || running == stock) return;
    esp_err_t err = esp_ota_set_boot_partition(stock);
    ESP_LOGW(TAG, "boot slot -> %s: %s (any reset from here on boots the stock firmware)", stock->label, esp_err_to_name(err));
}

void app_main(void)
{
    bool fixed = pma_fix_flash_cacheable();
    esp_rom_printf("\n#### epd-bench diag build ####\n");
    ESP_LOGI(TAG, "e-ink LCD driver bench, diagnostic build (panel power OFF). reset reason %d, flash cache fix: %s",
             (int)esp_reset_reason(), fixed ? "OK" : "FAILED");
    ESP_LOGI(TAG, "g_epd_diag at %p", &g_epd_diag);

    /* safe exit first: whatever happens below (hang, watchdog, panic), the next boot is stock */
    return_to_stock();
    hw_wdt_start();
    ESP_LOGI(TAG, "hardware watchdog armed: %d ms without progress -> full chip reset (into stock)", HW_WDT_MS);
    stage(1);
    dump_dma_lcd_regs("at boot");

    if (panel_power_off_check() != ESP_OK) {
        ESP_LOGE(TAG, "panel power could not be confirmed OFF: not driving the bus");
    } else if (probes_init() != ESP_OK) {
        ESP_LOGE(TAG, "pulse counters failed");
    } else {
        stage(2);
        /* 3 back-to-back frames each, so a stale state between frames would show */
        bool a = run("A  5 MHz", 5000000, true, 3);    stage(3);
        bool b = run("B 20 MHz", 20000000, true, 3);   stage(4);
        ESP_LOGI(TAG, "summary: A %s, B %s (storm guard)", a ? "clean" : "STORM", b ? "clean" : "STORM");
    }
    stage(7);
    hw_wdt_stop();
    ESP_LOGI(TAG, "bench finished (watchdog off, idling; next reset boots stock)");
    while (1) vTaskDelay(pdMS_TO_TICKS(10000));
}
