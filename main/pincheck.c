/*
 * XOE / MODE pin check for the LCD_CAM e-ink driver, panel high voltage OFF.
 *
 * Question: do output-enable (XOE, GPIO18) and MODE (GPIO19) really go high on the pins for
 * the whole frame, and low again after it? No earlier bench looked at them.
 *
 * Per frame, with drive_oe_mode on (as in the powered tests), expect:
 *   XOE rising edges 1, MODE rising edges 1,
 *   XLE rising edges while XOE high 689 (all of them), XLE rising edges while MODE high 689,
 *   pin levels sampled mid-frame (inside the row callback, row 342): XOE 1, MODE 1,
 *   pin levels after the frame: XOE 0, MODE 0.
 * One control frame with drive_oe_mode off must show 0 edges and low levels throughout.
 *
 * Safety as in the other benches: boot slot back to stock first, 4 s hardware watchdog,
 * panel power confirmed OFF (TPS65185 silent, polled up to 1 s) before the bus runs.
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
#include "soc/gpio_reg.h"
#include "soc/rtc.h"
#include "epd_lcd.h"
#include "pma_fix.h"

static const char *TAG = "epd-pins";

#define PIN_SDA   0
#define PIN_SCL   1
#define TCA_ADDR  0x20
#define TPS_ADDR  0x68
#define PIN_XLE   17
#define PIN_XOE   18
#define PIN_MODE  19
#define ROW_BYTES 304
#define FRAME_LINES 689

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
    for (int i = 0; i < 5; i++) {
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
    bool tps_awake = true;
    for (int i = 0; i < 50 && tps_awake; i++) {      /* the TPS65185 can take a while to sleep */
        vTaskDelay(pdMS_TO_TICKS(20));
        tps_awake = i2c_master_probe(bus, TPS_ADDR, 20) == ESP_OK;
    }
    ESP_LOGI(TAG, "TPS65185: %s", tps_awake ? "ANSWERS (awake)" : "silent (asleep, no panel voltages)");
    i2c_master_bus_rm_device(tca);
    i2c_del_master_bus(bus);
    return (ok && !(out0 & 0x07) && !(cfg0 & 0x07) && !tps_awake) ? ESP_OK : ESP_FAIL;
}

/* ---------------- mid-frame level sample ---------------- */
static volatile int s_mid_xoe = -1, s_mid_mode = -1;
static bool IRAM_ATTR row_cb(void *ctx, int y, uint8_t *line)
{
    memset(line, 0, ROW_BYTES);
    if (y == 342) {
        uint32_t in = REG_READ(GPIO_IN_REG);
        s_mid_xoe = (in >> PIN_XOE) & 1;
        s_mid_mode = (in >> PIN_MODE) & 1;
    }
    return false;
}

/* ---------------- counters ---------------- */
enum { C_XOE, C_MODE, C_XLE_XOE, C_XLE_MODE, C_N };
static const char *const C_NAME[C_N] = { "XOE rises", "MODE rises", "XLE@XOE-high", "XLE@MODE-high" };
static pcnt_unit_handle_t s_unit[C_N];
static pcnt_channel_handle_t s_chan[C_N];

static esp_err_t probes_open(void)
{
    const int edge[C_N]  = { PIN_XOE, PIN_MODE, PIN_XLE, PIN_XLE };
    const int level[C_N] = { -1, -1, PIN_XOE, PIN_MODE };
    for (int k = 0; k < C_N; k++) {
        pcnt_unit_config_t uc = { .low_limit = -100, .high_limit = 30000, .flags.accum_count = 1 };
        ESP_RETURN_ON_ERROR(pcnt_new_unit(&uc, &s_unit[k]), TAG, "unit");
        pcnt_chan_config_t cc = { .edge_gpio_num = edge[k], .level_gpio_num = level[k] };
        ESP_RETURN_ON_ERROR(pcnt_new_channel(s_unit[k], &cc, &s_chan[k]), TAG, "chan");
        ESP_RETURN_ON_ERROR(pcnt_channel_set_edge_action(s_chan[k], PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_HOLD), TAG, "edge");
        /* count only while the level pin is high */
        ESP_RETURN_ON_ERROR(pcnt_channel_set_level_action(s_chan[k], PCNT_CHANNEL_LEVEL_ACTION_KEEP,
                            level[k] >= 0 ? PCNT_CHANNEL_LEVEL_ACTION_HOLD : PCNT_CHANNEL_LEVEL_ACTION_KEEP), TAG, "lvl");
        ESP_RETURN_ON_ERROR(pcnt_unit_enable(s_unit[k]), TAG, "enable");
        ESP_RETURN_ON_ERROR(pcnt_unit_start(s_unit[k]), TAG, "start");
    }
    return ESP_OK;
}
static void probes_close(void)
{
    for (int k = 0; k < C_N; k++) {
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

/* ---------------- one pass ---------------- */
static int pass(bool oe_mode, int frames)
{
    int bad = 0;
    epd_lcd_config_t cfg = EPD_LCD_DEFAULT_CONFIG();
    cfg.le_cycles = 9;                       /* as powered test v2 */
    cfg.drive_oe_mode = oe_mode;
    if (epd_lcd_init(&cfg) != ESP_OK) { ESP_LOGE(TAG, "lcd init failed"); return 99; }
    gpio_input_enable(PIN_XOE);
    gpio_input_enable(PIN_MODE);
    gpio_input_enable(PIN_XLE);
    if (probes_open() != ESP_OK) { ESP_LOGE(TAG, "counters failed"); probes_close(); epd_lcd_deinit(); return 99; }

    const int want_edge = oe_mode ? 1 : 0, want_xle = oe_mode ? FRAME_LINES : 0, want_mid = oe_mode ? 1 : 0;
    for (int f = 0; f < frames; f++) {
        hw_wdt_feed();
        for (int k = 0; k < C_N; k++) pcnt_unit_clear_count(s_unit[k]);
        s_mid_xoe = s_mid_mode = -1;
        uint32_t before = REG_READ(GPIO_IN_REG);
        epd_lcd_frame_stats_t st = { 0 };
        esp_err_t err = epd_lcd_draw_frame(row_cb, NULL, &st);
        vTaskDelay(pdMS_TO_TICKS(5));
        uint32_t after = REG_READ(GPIO_IN_REG);
        int cnt[C_N];
        for (int k = 0; k < C_N; k++) pcnt_unit_get_count(s_unit[k], &cnt[k]);
        const int want[C_N] = { want_edge, want_edge, want_xle, want_xle };
        char line[200];
        int n = snprintf(line, sizeof(line), "%s frame %d (%s, %lu us):", oe_mode ? "OE/MODE on " : "OE/MODE off", f,
                         esp_err_to_name(err), (unsigned long)st.frame_us);
        for (int k = 0; k < C_N; k++) {
            n += snprintf(line + n, sizeof(line) - n, " %s %d/%d%s", C_NAME[k], cnt[k], want[k], cnt[k] == want[k] ? "" : " BAD");
            if (cnt[k] != want[k]) bad++;
        }
        ESP_LOGI(TAG, "%s", line);
        int b_xoe = (before >> PIN_XOE) & 1, b_mode = (before >> PIN_MODE) & 1;
        int a_xoe = (after >> PIN_XOE) & 1, a_mode = (after >> PIN_MODE) & 1;
        bool lv_ok = b_xoe == 0 && b_mode == 0 && a_xoe == 0 && a_mode == 0 && s_mid_xoe == want_mid && s_mid_mode == want_mid;
        ESP_LOGI(TAG, "    levels XOE/MODE: before %d/%d, mid-frame %d/%d (want %d/%d), after %d/%d -> %s",
                 b_xoe, b_mode, s_mid_xoe, s_mid_mode, want_mid, want_mid, a_xoe, a_mode, lv_ok ? "OK" : "BAD");
        if (!lv_ok) bad++;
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
    esp_rom_printf("\n#### epd-pins: XOE/MODE pin check (panel power OFF) ####\n");
    ESP_LOGI(TAG, "reset reason %d, flash cache fix: %s", (int)esp_reset_reason(), fixed ? "OK" : "FAILED");
    return_to_stock();
    hw_wdt(true);

    if (panel_power_off_check() != ESP_OK) {
        ESP_LOGE(TAG, "panel power could not be confirmed OFF: not driving the bus");
    } else {
        hw_wdt_feed();
        int bad = pass(false, 1);
        hw_wdt_feed();
        bad += pass(true, 3);
        ESP_LOGW(TAG, "result: %s (%d mismatches)", bad ? "XOE/MODE WRONG" : "XOE AND MODE HIGH FOR EVERY FRAME, LOW BETWEEN", bad);
    }
    hw_wdt(false);
    ESP_LOGI(TAG, "finished; next reset boots stock");
    while (1) vTaskDelay(pdMS_TO_TICKS(10000));
}
