/*
 * Metalio E-Ink4 Plus - first custom firmware test.
 *
 * Draws a test pattern on the e-ink panel by bit-banging the 8-bit source bus
 * (no epdiy, no LCD_CAM), then switches the boot slot back to the stock
 * firmware (ota_0) so the next reset returns to stock automatically.
 *
 * Pin map: see backup/PINMAP.md. Everything below was taken from the stock
 * firmware v2.0.81; nothing has been verified on hardware yet.
 */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/dedic_gpio.h"
#include "driver/i2c_master.h"
#include "hal/gpio_ll.h"
#include "hal/dedic_gpio_cpu_ll.h"
#include "soc/gpio_struct.h"
#include "soc/gpio_reg.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"

static const char *TAG = "eink-test";

/* ---- panel geometry: native 1216 x 684, 2 bits/pixel, 8-bit bus ---- */
#define EPD_WIDTH       1216
#define EPD_HEIGHT      684
#define ROW_BYTES       (EPD_WIDTH / 4)          /* 304 */

/* pixel drive codes (2 bits per pixel, 4 pixels per byte) */
#define DRIVE_NONE      0x00
#define DRIVE_DARK      0x55
#define DRIVE_LIGHT     0xAA

/* ---- display pins (GPIO) ---- */
#define PIN_D0          8      /* D0..D7 = GPIO8..15 */
#define PIN_XCL         16     /* source clock */
#define PIN_XLE         17     /* latch enable */
#define PIN_XOE         18     /* output enable */
#define PIN_XSTL        4      /* source start pulse, active low */
#define PIN_SPV         35     /* gate start pulse, active low */
#define PIN_CKV         40     /* gate clock */
#define PIN_MODE        19
#define PIN_BORDER      37

/* ---- I2C ---- */
#define PIN_SDA         0
#define PIN_SCL         1
#define TCA_ADDR        0x20
#define TPS_ADDR        0x68

/* TCA9555 port 0 bits */
#define TCA_P0_VCOM_CTRL  (1 << 0)
#define TCA_P0_PWRUP      (1 << 1)
#define TCA_P0_WAKEUP     (1 << 2)
#define TCA_P0_VIBE       (1 << 3)
#define TCA_P0_SCR_EN     (1 << 5)
#define TCA_P0_PWR_GOOD   (1 << 7)

/* TPS65185 registers */
#define TPS_REG_VCOM1   0x03
#define TPS_REG_VCOM2   0x04
#define TPS_REG_INT1    0x07
#define TPS_REG_INT2    0x08
#define TPS_REG_PG      0x0F
#define TPS_REG_REVID   0x10

#define VCOM_MV         1200   /* stock firmware's value for this panel */

/* Slow the source clock down a little; tune once real timings are known. */
#define XCL_NOPS        6

static i2c_master_dev_handle_t s_tca, s_tps;
static dedic_gpio_bundle_handle_t s_bus;
static uint32_t s_bus_mask, s_bus_shift;
static uint8_t s_tca_out0;
static DRAM_ATTR uint8_t s_row[2][ROW_BYTES];

/* ------------------------------------------------------------------ */
/* I2C helpers                                                         */
/* ------------------------------------------------------------------ */
static esp_err_t reg_write(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = { reg, val };
    return i2c_master_transmit(dev, buf, 2, 50);
}

static esp_err_t reg_read(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *val)
{
    return i2c_master_transmit_receive(dev, &reg, 1, val, 1, 50);
}

static esp_err_t tca_set_out0(uint8_t v)
{
    s_tca_out0 = v;
    return reg_write(s_tca, 0x02, v);
}

static esp_err_t i2c_init(void)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = PIN_SDA,
        .scl_io_num = PIN_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &bus), TAG, "i2c bus");

    i2c_device_config_t dev = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .scl_speed_hz = 100000 };
    dev.device_address = TCA_ADDR;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &dev, &s_tca), TAG, "tca");
    dev.device_address = TPS_ADDR;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &dev, &s_tps), TAG, "tps");

    for (uint8_t a = 0x08; a < 0x78; a++) {
        if (i2c_master_probe(bus, a, 20) == ESP_OK) {
            ESP_LOGI(TAG, "i2c: device at 0x%02X", a);
        }
    }
    return ESP_OK;
}

/* Take control of TCA port 0 bits 0,1,2,3,5 as outputs; leave the rest alone. */
static esp_err_t tca_init(void)
{
    uint8_t out0, cfg0;
    ESP_RETURN_ON_ERROR(reg_read(s_tca, 0x02, &out0), TAG, "tca read out0");
    ESP_RETURN_ON_ERROR(reg_read(s_tca, 0x06, &cfg0), TAG, "tca read cfg0");
    ESP_LOGI(TAG, "tca before: out0=0x%02X cfg0=0x%02X", out0, cfg0);

    out0 = (out0 & ~(TCA_P0_VCOM_CTRL | TCA_P0_PWRUP | TCA_P0_WAKEUP | TCA_P0_VIBE)) | TCA_P0_SCR_EN;
    cfg0 = (cfg0 & ~(TCA_P0_VCOM_CTRL | TCA_P0_PWRUP | TCA_P0_WAKEUP | TCA_P0_VIBE | TCA_P0_SCR_EN))
           | TCA_P0_PWR_GOOD;
    ESP_RETURN_ON_ERROR(tca_set_out0(out0), TAG, "tca out0");
    ESP_RETURN_ON_ERROR(reg_write(s_tca, 0x06, cfg0), TAG, "tca cfg0");
    ESP_LOGI(TAG, "tca after:  out0=0x%02X cfg0=0x%02X", out0, cfg0);
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/* Panel power (TPS65185)                                              */
/* ------------------------------------------------------------------ */
static void epd_power_off(void)
{
    tca_set_out0(s_tca_out0 & ~TCA_P0_VCOM_CTRL);
    tca_set_out0(s_tca_out0 & ~TCA_P0_PWRUP);
    for (int i = 0; i < 50; i++) {              /* rails ramp down */
        uint8_t pg = 0xFF;
        if (reg_read(s_tps, TPS_REG_PG, &pg) == ESP_OK && (pg & 0xFA) == 0) break;
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    tca_set_out0(s_tca_out0 & ~TCA_P0_WAKEUP);
    ESP_LOGI(TAG, "panel power off");
}

static esp_err_t epd_power_on(void)
{
    tca_set_out0(s_tca_out0 | TCA_P0_WAKEUP);
    vTaskDelay(pdMS_TO_TICKS(10));

    uint8_t rev = 0;
    esp_err_t err = ESP_FAIL;
    for (int i = 0; i < 5 && err != ESP_OK; i++) {
        err = reg_read(s_tps, TPS_REG_REVID, &rev);
        if (err != ESP_OK) vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "TPS65185 not responding");
        epd_power_off();
        return err;
    }
    ESP_LOGI(TAG, "TPS65185 REVID=0x%02X", rev);

    uint16_t v = VCOM_MV / 10;
    reg_write(s_tps, TPS_REG_VCOM1, v & 0xFF);
    reg_write(s_tps, TPS_REG_VCOM2, (v >> 8) & 0x01);

    tca_set_out0(s_tca_out0 | TCA_P0_PWRUP);

    uint8_t pg = 0;
    int64_t t0 = esp_timer_get_time();
    while (esp_timer_get_time() - t0 < 250000) {
        if (reg_read(s_tps, TPS_REG_PG, &pg) == ESP_OK && (pg & 0xFA) == 0xFA) break;
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    if ((pg & 0xFA) != 0xFA) {
        uint8_t i1 = 0, i2 = 0;
        reg_read(s_tps, TPS_REG_INT1, &i1);
        reg_read(s_tps, TPS_REG_INT2, &i2);
        ESP_LOGE(TAG, "power good timeout: PG=0x%02X INT1=0x%02X INT2=0x%02X", pg, i1, i2);
        epd_power_off();
        return ESP_ERR_TIMEOUT;
    }
    tca_set_out0(s_tca_out0 | TCA_P0_VCOM_CTRL);
    esp_rom_delay_us(1000);

    uint8_t in0 = 0;
    reg_read(s_tca, 0x00, &in0);
    ESP_LOGI(TAG, "panel power on: PG=0x%02X PWR_GOOD pin=%d after %lld ms, VCOM=%d mV",
             pg, !!(in0 & TCA_P0_PWR_GOOD), (esp_timer_get_time() - t0) / 1000, VCOM_MV);
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/* Bus bit-banging                                                     */
/* ------------------------------------------------------------------ */
/* Direct register writes: this build routes gpio_ll_set_level through ROM calls,
 * which made every clock edge ~100 cycles. */
#define REG32(a) (*(volatile uint32_t *)(a))
static inline void IRAM_ATTR pin(uint32_t n, uint32_t level)
{
    if (n < 32) REG32(level ? GPIO_OUT_W1TS_REG : GPIO_OUT_W1TC_REG) = 1u << n;
    else        REG32(level ? GPIO_OUT1_W1TS_REG : GPIO_OUT1_W1TC_REG) = 1u << (n - 32);
}

/* Read back so the posted write has reached the pad before the next step. */
static inline void IRAM_ATTR pin_sync(void)
{
    (void)REG32(GPIO_OUT_REG);
}

static inline void IRAM_ATTR ckv_pulse(uint32_t high_us, uint32_t low_us)
{
    pin(PIN_CKV, 1);
    esp_rom_delay_us(high_us);
    pin(PIN_CKV, 0);
    esp_rom_delay_us(low_us);
}

static void IRAM_ATTR shift_row(const uint8_t *row)
{
    pin(PIN_XSTL, 0);
    for (int i = 0; i < ROW_BYTES; i++) {
        dedic_gpio_cpu_ll_write_mask(s_bus_mask, (uint32_t)row[i] << s_bus_shift);
        REG32(GPIO_OUT_W1TS_REG) = 1u << PIN_XCL;
        pin_sync();
        for (int n = 0; n < XCL_NOPS; n++) __asm__ __volatile__("nop");
        REG32(GPIO_OUT_W1TC_REG) = 1u << PIN_XCL;
        pin_sync();
    }
    pin(PIN_XSTL, 1);
}

static void IRAM_ATTR start_frame(void)
{
    pin(PIN_MODE, 1);
    ckv_pulse(1, 1);
    pin(PIN_SPV, 0);
    esp_rom_delay_us(1);
    ckv_pulse(1, 1);
    pin(PIN_SPV, 1);
    for (int i = 0; i < 4; i++) ckv_pulse(1, 1);
    pin(PIN_XOE, 1);
}

static void IRAM_ATTR end_frame(void)
{
    pin(PIN_XOE, 0);
    pin(PIN_MODE, 0);
    ckv_pulse(1, 1);
    ckv_pulse(1, 1);
}

typedef void (*row_fn_t)(int y, uint8_t *row);

/* One full panel frame. While row y is driven (CKV high), row y+1 is shifted in. */
static int64_t IRAM_ATTR draw_frame(row_fn_t fn)
{
    int64_t t0 = esp_timer_get_time();
    start_frame();
    fn(0, s_row[0]);
    shift_row(s_row[0]);
    for (int y = 0; y < EPD_HEIGHT; y++) {
        pin(PIN_XLE, 1);
        pin(PIN_XLE, 0);
        pin(PIN_CKV, 1);
        if (y + 1 < EPD_HEIGHT) {
            uint8_t *next = s_row[(y + 1) & 1];
            fn(y + 1, next);
            shift_row(next);
        } else {
            esp_rom_delay_us(20);
        }
        pin(PIN_CKV, 0);
        esp_rom_delay_us(1);
    }
    end_frame();
    return esp_timer_get_time() - t0;
}

/* ---- row generators ---- */
static void IRAM_ATTR row_none(int y, uint8_t *r)  { memset(r, DRIVE_NONE, ROW_BYTES); }
static void IRAM_ATTR row_dark(int y, uint8_t *r)  { memset(r, DRIVE_DARK, ROW_BYTES); }
static void IRAM_ATTR row_light(int y, uint8_t *r) { memset(r, DRIVE_LIGHT, ROW_BYTES); }

/* Border, horizontal stripes on the left half, checkerboard on the right half. */
static void IRAM_ATTR row_pattern(int y, uint8_t *r)
{
    for (int x = 0; x < ROW_BYTES; x++) {
        bool dark;
        if (y < 12 || y >= EPD_HEIGHT - 12 || x < 3 || x >= ROW_BYTES - 3) {
            dark = true;
        } else if (x < ROW_BYTES / 2 - 1) {
            dark = ((y / 32) & 1) == 0;
        } else if (x < ROW_BYTES / 2 + 1) {
            dark = false;
        } else {
            dark = (((x / 19) + (y / 76)) & 1) == 0;
        }
        r[x] = dark ? DRIVE_DARK : DRIVE_NONE;
    }
}

static void bus_init(void)
{
    /* Release any pin holds left by the stock firmware's sleep handling. */
    const int ctrl[] = { PIN_XCL, PIN_XLE, PIN_XOE, PIN_XSTL, PIN_SPV, PIN_CKV, PIN_MODE, PIN_BORDER };
    for (int i = 0; i < 8; i++) gpio_hold_dis(PIN_D0 + i);
    for (int i = 0; i < 8; i++) gpio_hold_dis(ctrl[i]);

    /* Idle levels: XSTL and SPV are active low, everything else low. */
    const int idle[] = { 0, 0, 0, 1, 1, 0, 0, 0 };
    uint64_t mask = 0;
    for (int i = 0; i < 8; i++) {
        gpio_set_level(ctrl[i], idle[i]);
        mask |= 1ULL << ctrl[i];
    }
    gpio_config_t io = { .pin_bit_mask = mask, .mode = GPIO_MODE_OUTPUT };
    ESP_ERROR_CHECK(gpio_config(&io));
    for (int i = 0; i < 8; i++) gpio_set_level(ctrl[i], idle[i]);

    int data[8];
    for (int i = 0; i < 8; i++) data[i] = PIN_D0 + i;
    dedic_gpio_bundle_config_t cfg = { .gpio_array = data, .array_size = 8, .flags.out_en = 1 };
    ESP_ERROR_CHECK(dedic_gpio_new_bundle(&cfg, &s_bus));
    ESP_ERROR_CHECK(dedic_gpio_get_out_mask(s_bus, &s_bus_mask));
    ESP_ERROR_CHECK(dedic_gpio_get_out_offset(s_bus, &s_bus_shift));
    dedic_gpio_cpu_ll_write_mask(s_bus_mask, 0);
    ESP_LOGI(TAG, "bus ready: data mask=0x%08lX shift=%lu", s_bus_mask, s_bus_shift);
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

static void run_test(void)
{
    bus_init();
    if (i2c_init() != ESP_OK || tca_init() != ESP_OK) {
        ESP_LOGE(TAG, "I2C / IO expander init failed; not touching the panel");
        return;
    }

    /* Measure a frame with no drive (0 V on every pixel) before powering anything. */
    int64_t us = draw_frame(row_none);
    int64_t shift_t0 = esp_timer_get_time();
    shift_row(s_row[0]);
    int64_t shift_us = esp_timer_get_time() - shift_t0;
    int frames = (int)(200000 / (us > 0 ? us : 1));
    if (frames < 4) frames = 4;
    if (frames > 15) frames = 15;
    ESP_LOGI(TAG, "frame=%lld us, row shift=%lld us (~%lld kHz XCL), using %d frames per phase",
             us, shift_us, shift_us ? (int64_t)ROW_BYTES * 1000 / shift_us : 0, frames);

    for (int s = 10; s > 0; s--) {
        ESP_LOGI(TAG, "drawing in %d s...", s);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    if (epd_power_on() != ESP_OK) {
        ESP_LOGE(TAG, "panel power failed; aborting draw");
        return;
    }

    int64_t t0 = esp_timer_get_time();
    for (int cycle = 0; cycle < 3; cycle++) {           /* balanced clear, ends on white */
        for (int i = 0; i < frames; i++) draw_frame(row_dark);
        for (int i = 0; i < frames; i++) draw_frame(row_light);
    }
    for (int i = 0; i < 2; i++) draw_frame(row_none);
    ESP_LOGI(TAG, "clear done in %lld ms", (esp_timer_get_time() - t0) / 1000);

    t0 = esp_timer_get_time();
    for (int i = 0; i < frames; i++) draw_frame(row_pattern);
    for (int i = 0; i < 2; i++) draw_frame(row_none);
    ESP_LOGI(TAG, "pattern done in %lld ms", (esp_timer_get_time() - t0) / 1000);

    epd_power_off();
}

void app_main(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    ESP_LOGI(TAG, "Metalio E-Ink4 Plus test firmware, running from %s @0x%06lx",
             running ? running->label : "?", running ? running->address : 0);

    run_test();
    return_to_stock();

    ESP_LOGI(TAG, "test finished. The image stays on screen; reset to go back to stock.");
    while (1) vTaskDelay(pdMS_TO_TICKS(10000));
}
