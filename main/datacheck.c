/*
 * Data-line check for the LCD_CAM e-ink driver, panel high voltage OFF.
 *
 * Question: do the 8 data pins (D0..D7 = GPIO8..15) actually carry what the line callback
 * writes? The earlier benches only counted clocks and control pulses.
 *
 * Pattern: in every row, bit i of the bus byte pulses N_i = 3*(i+1) times (one byte high,
 * then low), at bytes 4, 8, 12, ... Rows start and end with zero bytes, so porch levels and a
 * one-byte shift cannot change the counts. Rising edges per frame on Di = N_i * 684:
 *   D0 2052, D1 4104, D2 6156, D3 8208, D4 10260, D5 12312, D6 14364, D7 16416.
 * Each pin has its own count, so a dead line (0), swapped lines (another pin's count) or a
 * stuck/garbled line (anything else) are all visible. Four counters: D0-D3, then D4-D7.
 *
 * Safety as in the other benches: boot slot back to stock first, 4 s hardware watchdog,
 * panel power confirmed OFF (TPS65185 silent) before the bus runs, XOE/MODE kept low.
 */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/pulse_cnt.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "hal/wdt_hal.h"
#include "soc/rtc.h"
#include "epd_lcd.h"
#include "pma_fix.h"

static const char *TAG = "epd-data";

#define PIN_SDA   0
#define PIN_SCL   1
#define TCA_ADDR  0x20
#define TPS_ADDR  0x68
#define PIN_D0    8
#define ROW_BYTES 304
#define HEIGHT    684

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
    esp_err_t ret = i2c_master_bus_add_device(bus, &dc, &tca);
    if (ret != ESP_OK) { i2c_del_master_bus(bus); return ret; }

    uint8_t r, out0 = 0xff, cfg0 = 0xff;
    for (int i = 0; i < 5; i++) {            /* the first transfer after stock's sleep failed once */
        r = 0x02; ret = i2c_master_transmit_receive(tca, &r, 1, &out0, 1, 50);
        if (ret == ESP_OK) { r = 0x06; ret = i2c_master_transmit_receive(tca, &r, 1, &cfg0, 1, 50); }
        if (ret == ESP_OK) break;
        ESP_LOGW(TAG, "TCA read failed (%s), retrying", esp_err_to_name(ret));
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    bool ok = ret == ESP_OK;
    if (ok) {
        ESP_LOGI(TAG, "TCA9555 port0 before: out=0x%02x cfg=0x%02x", out0, cfg0);
        uint8_t w[2];
        w[0] = 0x02; w[1] = out0 & ~0x07; ok = i2c_master_transmit(tca, w, 2, 50) == ESP_OK;
        w[0] = 0x06; w[1] = cfg0 & ~0x07; ok = ok && i2c_master_transmit(tca, w, 2, 50) == ESP_OK;
        r = 0x02; ok = ok && i2c_master_transmit_receive(tca, &r, 1, &out0, 1, 50) == ESP_OK;
        r = 0x06; ok = ok && i2c_master_transmit_receive(tca, &r, 1, &cfg0, 1, 50) == ESP_OK;
        ESP_LOGI(TAG, "TCA9555 port0 after:  out=0x%02x cfg=0x%02x", out0, cfg0);
    }
    vTaskDelay(pdMS_TO_TICKS(50));
    bool tps_awake = i2c_master_probe(bus, TPS_ADDR, 20) == ESP_OK;
    ESP_LOGI(TAG, "TPS65185: %s", tps_awake ? "ANSWERS (awake)" : "silent (asleep, no panel voltages)");
    i2c_master_bus_rm_device(tca);
    i2c_del_master_bus(bus);
    return (ok && !(out0 & 0x07) && !(cfg0 & 0x07) && !tps_awake) ? ESP_OK : ESP_FAIL;
}

/* ---------------- pattern ---------------- */
static inline int pulses_for_bit(int i) { return 3 * (i + 1); }

static uint8_t s_row[ROW_BYTES];
static void build_row(void)
{
    memset(s_row, 0, sizeof(s_row));
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < pulses_for_bit(i); j++)
            s_row[4 + 4 * j] |= 1u << i;          /* byte 4+4j high, the next byte low */
}
static bool IRAM_ATTR row_cb(void *ctx, int y, uint8_t *line)
{
    memcpy(line, s_row, ROW_BYTES);
    return false;
}

/* ---------------- counters ---------------- */
static pcnt_unit_handle_t s_unit[4];
static pcnt_channel_handle_t s_chan[4];

static esp_err_t probes_open(int first_bit)
{
    for (int k = 0; k < 4; k++) {
        pcnt_unit_config_t uc = { .low_limit = -100, .high_limit = 30000, .flags.accum_count = 1 };
        ESP_RETURN_ON_ERROR(pcnt_new_unit(&uc, &s_unit[k]), TAG, "unit");
        pcnt_chan_config_t cc = { .edge_gpio_num = PIN_D0 + first_bit + k, .level_gpio_num = -1 };
        ESP_RETURN_ON_ERROR(pcnt_new_channel(s_unit[k], &cc, &s_chan[k]), TAG, "chan");
        ESP_RETURN_ON_ERROR(pcnt_channel_set_edge_action(s_chan[k], PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_HOLD), TAG, "edge");
        ESP_RETURN_ON_ERROR(pcnt_channel_set_level_action(s_chan[k], PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_KEEP), TAG, "lvl");
        ESP_RETURN_ON_ERROR(pcnt_unit_add_watch_point(s_unit[k], 30000), TAG, "watch");
        ESP_RETURN_ON_ERROR(pcnt_unit_enable(s_unit[k]), TAG, "enable");
        ESP_RETURN_ON_ERROR(pcnt_unit_start(s_unit[k]), TAG, "start");
    }
    return ESP_OK;
}
static void probes_close(void)
{
    for (int k = 0; k < 4; k++) {
        if (!s_unit[k]) continue;
        pcnt_unit_stop(s_unit[k]);
        pcnt_unit_disable(s_unit[k]);
        if (s_chan[k]) pcnt_del_channel(s_chan[k]);
        pcnt_del_unit(s_unit[k]);
        s_unit[k] = NULL; s_chan[k] = NULL;
    }
}

/* ---------------- hardware watchdog ---------------- */
static wdt_hal_context_t s_rwdt = RWDT_HAL_CONTEXT_DEFAULT();
static void hw_wdt(bool on)
{
    if (on) {
        wdt_hal_init(&s_rwdt, WDT_RWDT, 0, false);
        wdt_hal_write_protect_disable(&s_rwdt);
        wdt_hal_config_stage(&s_rwdt, WDT_STAGE0, (uint32_t)(4000ULL * rtc_clk_slow_freq_get_hz() / 1000), WDT_STAGE_ACTION_RESET_SYSTEM);
        wdt_hal_enable(&s_rwdt);
    } else {
        wdt_hal_write_protect_disable(&s_rwdt);
        wdt_hal_disable(&s_rwdt);
    }
    wdt_hal_feed(&s_rwdt);
    wdt_hal_write_protect_enable(&s_rwdt);
}
static void hw_wdt_feed(void)
{
    wdt_hal_write_protect_disable(&s_rwdt);
    wdt_hal_feed(&s_rwdt);
    wdt_hal_write_protect_enable(&s_rwdt);
}

/* ---------------- one pass: 4 data lines, 2 frames ---------------- */
static int pass(uint32_t pclk, int first_bit)
{
    int bad = 0;
    epd_lcd_config_t cfg = EPD_LCD_DEFAULT_CONFIG();
    cfg.pclk_hz = pclk;
    cfg.drive_oe_mode = false;                 /* XOE/MODE stay low */
    if (epd_lcd_init(&cfg) != ESP_OK) { ESP_LOGE(TAG, "lcd init failed"); return 99; }
    /* the LCD driver re-routed D0..D7 as outputs; keep their pad inputs on for the counters */
    for (int i = 0; i < 8; i++) gpio_input_enable(PIN_D0 + i);
    if (probes_open(first_bit) != ESP_OK) { ESP_LOGE(TAG, "counters failed"); probes_close(); epd_lcd_deinit(); return 99; }

    for (int f = 0; f < 2; f++) {
        hw_wdt_feed();
        for (int k = 0; k < 4; k++) pcnt_unit_clear_count(s_unit[k]);
        epd_lcd_frame_stats_t st = { 0 };
        esp_err_t err = epd_lcd_draw_frame(row_cb, NULL, &st);
        vTaskDelay(pdMS_TO_TICKS(5));
        char line[160];
        int n = snprintf(line, sizeof(line), "%2lu MHz frame %d (%s, %lu us):", (unsigned long)(pclk / 1000000), f,
                         esp_err_to_name(err), (unsigned long)st.frame_us);
        for (int k = 0; k < 4; k++) {
            int bit = first_bit + k, cnt = 0;
            pcnt_unit_get_count(s_unit[k], &cnt);
            int expect = pulses_for_bit(bit) * HEIGHT;
            const char *v = "OK";
            if (cnt != expect) {
                bad++;
                v = "DIFF";
                for (int o = 0; o < 8; o++) if (cnt == pulses_for_bit(o) * HEIGHT) { v = "SWAPPED"; break; }
                if (cnt == 0) v = "DEAD";
            }
            n += snprintf(line + n, sizeof(line) - n, "  D%d %5d/%5d %s", bit, cnt, expect, v);
        }
        ESP_LOGI(TAG, "%s", line);
        if (err != ESP_OK) bad++;
    }
    probes_close();
    epd_lcd_deinit();
    return bad;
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
    esp_rom_printf("\n#### epd-data: data-line check (panel power OFF) ####\n");
    ESP_LOGI(TAG, "reset reason %d, flash cache fix: %s", (int)esp_reset_reason(), fixed ? "OK" : "FAILED");
    return_to_stock();
    hw_wdt(true);

    build_row();
    ESP_LOGI(TAG, "pattern: per row bit i pulses 3*(i+1) times; expected rising edges per frame D0..D7 = "
             "2052 4104 6156 8208 10260 12312 14364 16416");
    if (panel_power_off_check() != ESP_OK) {
        ESP_LOGE(TAG, "panel power could not be confirmed OFF: not driving the bus");
    } else {
        int bad = 0;
        bad += pass(5000000, 0);  hw_wdt_feed();
        bad += pass(5000000, 4);  hw_wdt_feed();
        bad += pass(20000000, 0); hw_wdt_feed();
        bad += pass(20000000, 4); hw_wdt_feed();
        ESP_LOGW(TAG, "result: %s (%d mismatches)", bad ? "DATA LINES WRONG" : "ALL 8 DATA LINES CORRECT", bad);
    }
    hw_wdt(false);
    ESP_LOGI(TAG, "finished; next reset boots stock");
    while (1) vTaskDelay(pdMS_TO_TICKS(10000));
}
