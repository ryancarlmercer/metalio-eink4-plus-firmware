/*
 * POWERED panel test v2 for the LCD_CAM e-ink driver (Metalio E-Ink4 Plus).
 *
 * v2 changes, from the stock firmware's power-on and LCD config:
 *   - after PWR_GOOD, TPS65185 ENABLE (0x01) = 0x3F as stock and epdiy do. Bit 5 (V3P3_EN)
 *     switches on the 3.3 V supply of the panel's driver chips; v1 never set it.
 *   - latch (XLE) pulse 9 clocks, as stock (v1: 4).
 *   - if stock left panel power on, it is shut down in order (VCOM_CTRL, PWRUP, wait rails,
 *     WAKEUP) instead of all at once; every "is it off" check polls for up to 1 s.
 *
 * Draws one short, known pattern with the panel's high voltage on, then switches it off:
 *   - a DARKENED "flag" at the top-left: a 400x240 block plus a 30-row bar running right
 *     (asymmetric, so position, orientation and mirroring are all visible)
 *   - a LIGHTENED 400x240 block at the bottom-right (shows which drive code does what)
 *   - everything else gets "no change"
 * All x edges are multiples of 4, so the order of pixels inside a bus byte cannot matter.
 * The stock firmware's next full refresh cleans the screen up.
 *
 * Safety, in order:
 *   1. The boot slot goes back to stock first; a hardware (LP) watchdog resets the chip if
 *      the test stops making progress for 4 s (stock then boots and runs its own display init).
 *   2. Panel power must start OFF (TPS65185 silent, expander bits low), SCR_EN must already
 *      be on as stock leaves it, PWR_GOOD must be an input. Anything unexpected: abort, no power.
 *   3. One frame is clocked with power OFF; its time must be within 2 % of the expected
 *      11.0 ms, or the test aborts before powering anything.
 *   4. Power on = the sequence the stock firmware uses and the old test proved on this device
 *      (WAKEUP, VCOM 1200 mV, PWRUP, wait PG=0xFA, VCOM_CTRL). PG is re-checked every 5 frames.
 *   5. Power off runs on EVERY exit path; total time with high voltage on is ~0.25 s.
 */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "driver/gpio.h"
#include "hal/wdt_hal.h"
#include "soc/rtc.h"
#include "epd_lcd.h"
#include "pma_fix.h"

/* v4 = v3 timing + stock's XOE/MODE sequencing (read live from stock 2026-12-21): XOE high,
 * power on, MODE high, every frame back to back with both held high, both low, power off. */
#if defined(EPD_V8) && !defined(EPD_V7)
#define EPD_V7 1
#endif
#if defined(EPD_V7) && !defined(EPD_V6)
#define EPD_V6 1
#endif
#if defined(EPD_V6) && !defined(EPD_V5)
#define EPD_V5 1
#endif
#if defined(EPD_V5) && !defined(EPD_V4)
#define EPD_V4 1
#endif
#if defined(EPD_V4) && !defined(EPD_V3)
#define EPD_V3 1
#endif

static const char *TAG = "epd-powered";

#define PIN_SDA   0
#define PIN_SCL   1
#define TCA_ADDR  0x20
#define TPS_ADDR  0x68

#define TCA_P0_VCOM_CTRL  (1 << 0)
#define TCA_P0_PWRUP      (1 << 1)
#define TCA_P0_WAKEUP     (1 << 2)
#define TCA_P0_SCR_EN     (1 << 5)
#define TCA_P0_PWR_GOOD   (1 << 7)
#define TCA_POWER_BITS    (TCA_P0_VCOM_CTRL | TCA_P0_PWRUP | TCA_P0_WAKEUP)

#define TPS_REG_ENABLE  0x01
#define TPS_ENABLE_ALL  0x3F          /* V3P3_EN | VCOM_EN | VDDH | VPOS | VEE | VNEG, as stock */
#define TPS_REG_VCOM1   0x03
#define TPS_REG_VCOM2   0x04
#define TPS_REG_INT1    0x07
#define TPS_REG_INT2    0x08
#define TPS_REG_PG      0x0F
#define TPS_REG_REVID   0x10
#define VCOM_MV         1200          /* stock's default when the unit has no calibrated value */
static int s_vcom_mv = VCOM_MV;       /* used from the next power-on */
/* Only the three levels stock offers ("Black depth", epd_refresh.cc kBlackDepthMv); anything else = the default. */
static void __attribute__((unused)) vcom_set(int mv) { s_vcom_mv = mv == 1600 || mv == 2000 ? mv : VCOM_MV; }

#define WIDTH       1216
#define HEIGHT      684
#define ROW_BYTES   (WIDTH / 4)
#define DRIVE_NONE  0x00
#define DRIVE_DARK  0x55              /* 01 per pixel: darken (epdiy DARK_BYTE) */
#define DRIVE_LIGHT 0xAA              /* 10 per pixel: lighten */
#if defined(POWERED_WEDGE)
/* wedge variant, panel coordinates (x = along a row, 0 = top of the screen held in portrait;
 * y = row number, across the width):
 *   - orientation marker: dark square x 0..79, y 0..79, all 160 frames (row-0 corner)
 *   - darkness wedge: 5 bands x 200..899 (140 px each), y 120..563, darkened for
 *     20 / 40 / 80 / 120 / 160 frames (band nearest the top = 20)
 *   - lighten test: x 960..1159, y 120..563 darkened frames 0..79; then the y 120..341 half
 *     gets "lighten" for frames 80..159, the other half "no change" */
#define DRIVE_FRAMES   160
#elif defined(POWERED_CLEAR)
/* clear test: whole screen lighten 120 -> darken 120 -> lighten 160 (ends white), then a clean image
 * (portrait: upright text, border, 5-step grey ladder, fine-line groups) darkened for up to 120 frames */
#if defined(POWERED_CALIB)
/* calibration: short clear (15/15/20), then fine ladders: dark 1..8 frames, and light 1..8 after 10 dark */
#define CLR_L1         15
#define CLR_D          15
#define CLR_L2         20
#define DRAW_FRAMES    18
#else
#define CLR_L1         120
#define CLR_D          120
#define CLR_L2         160
#define DRAW_FRAMES    120
#endif
#define DRIVE_FRAMES   (CLR_L1 + CLR_D + CLR_L2 + DRAW_FRAMES)
#elif defined(POWERED_BOLD)
/* bold variant: one big dark block over the left 2/3 of the panel, 60 frames (~0.66 s) */
#define DRIVE_FRAMES   60
#else
#define DRIVE_FRAMES   15             /* ~165 ms of drive at 11 ms/frame */
#endif
#define NEUTRAL_FRAMES 2

/* ---------------- I2C ---------------- */
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_tca, s_tps;
static uint8_t s_out0;
static bool s_power_touched;

static esp_err_t reg_write(i2c_master_dev_handle_t d, uint8_t r, uint8_t v)
{
    uint8_t b[2] = { r, v };
    return i2c_master_transmit(d, b, 2, 50);
}
static esp_err_t reg_read(i2c_master_dev_handle_t d, uint8_t r, uint8_t *v)
{
    return i2c_master_transmit_receive(d, &r, 1, v, 1, 50);
}
static esp_err_t tca_out0(uint8_t v)
{
    s_out0 = v;
    return reg_write(s_tca, 0x02, v);
}

static esp_err_t i2c_open(void)
{
    i2c_master_bus_config_t bc = {
        .i2c_port = -1, .sda_io_num = PIN_SDA, .scl_io_num = PIN_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bc, &s_bus), TAG, "i2c bus");
    i2c_device_config_t dc = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .scl_speed_hz = 100000 };
    dc.device_address = TCA_ADDR;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_bus, &dc, &s_tca), TAG, "tca");
    dc.device_address = TPS_ADDR;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_bus, &dc, &s_tps), TAG, "tps");
    return ESP_OK;
}

/* read with a few retries: the first transfer after waking from stock's sleep failed once */
static esp_err_t tca_read_retry(uint8_t reg, uint8_t *v)
{
    esp_err_t err = ESP_FAIL;
    for (int i = 0; i < 5 && err != ESP_OK; i++) {
        err = reg_read(s_tca, reg, v);
        if (err != ESP_OK) { ESP_LOGW(TAG, "TCA read 0x%02x failed (%s), retrying", reg, esp_err_to_name(err)); vTaskDelay(pdMS_TO_TICKS(20)); }
    }
    return err;
}

/* ---------------- panel power ---------------- */
static bool tps_answers(void) { return i2c_master_probe(s_bus, TPS_ADDR, 20) == ESP_OK; }

/* Ordered shutdown from whatever state the power bits are in: VCOM_CTRL, PWRUP, wait for the
 * rails (PG) to drop, WAKEUP, then wait for the TPS65185 to go to sleep. Each wait is up to 1 s. */
static bool power_down_ordered(uint8_t *last_pg, int *ms)
{
    int64_t t0 = esp_timer_get_time();
    tca_out0(s_out0 & ~TCA_P0_VCOM_CTRL);
    tca_out0(s_out0 & ~TCA_P0_PWRUP);
    uint8_t pg = 0xFF;
    if (s_out0 & TCA_P0_WAKEUP) {
        for (int i = 0; i < 100; i++) {
            if (reg_read(s_tps, TPS_REG_PG, &pg) == ESP_OK && (pg & 0xFA) == 0) break;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    tca_out0(s_out0 & ~TCA_P0_WAKEUP);
    bool asleep = false;
    for (int i = 0; i < 50 && !asleep; i++) {
        vTaskDelay(pdMS_TO_TICKS(20));
        asleep = !tps_answers();
    }
    if (last_pg) *last_pg = pg;
    if (ms) *ms = (int)((esp_timer_get_time() - t0) / 1000);
    return asleep;
}

/* After a real power-off the TCA9555 is back at its defaults (every pin an input, every latch high): stock hasn't run
 * to set it up. Do it here, to the state stock leaves: SCR_EN, touch reset and P14's supply high; panel power, motor,
 * amplifier and the power-off pulse (P13) low. Levels are written before the directions, so nothing is driven
 * high on the way. Any other state is left alone. */
static esp_err_t expander_cold_init(void)
{
    uint8_t cfg0, cfg1;
    ESP_RETURN_ON_ERROR(tca_read_retry(0x06, &cfg0), TAG, "tca cfg0");
    ESP_RETURN_ON_ERROR(tca_read_retry(0x07, &cfg1), TAG, "tca cfg1");
    if (cfg0 != 0xFF || cfg1 != 0xFF) return ESP_OK;
    ESP_RETURN_ON_ERROR(reg_write(s_tca, 0x02, TCA_P0_SCR_EN), TAG, "tca out0");
    ESP_RETURN_ON_ERROR(reg_write(s_tca, 0x03, 0x14), TAG, "tca out1");      /* P12, P14 */
    ESP_RETURN_ON_ERROR(reg_write(s_tca, 0x06, 0xC0), TAG, "tca cfg0");      /* P6, P7 stay inputs */
    ESP_RETURN_ON_ERROR(reg_write(s_tca, 0x07, 0xE3), TAG, "tca cfg1");      /* P12-P14 outputs */
    vTaskDelay(pdMS_TO_TICKS(80));                                           /* supplies settle, as stock */
    ESP_LOGW(TAG, "TCA9555 was at its power-on defaults: set up as stock does");
    return ESP_OK;
}

/* Panel power must be fully OFF and the expander in the state stock leaves it. Changes nothing
 * except forcing the three power bits low as outputs (they already were on the last runs). */
static esp_err_t power_precheck(void)
{
    uint8_t out0, cfg0, in0;
    ESP_RETURN_ON_ERROR(expander_cold_init(), TAG, "expander set-up");
    ESP_RETURN_ON_ERROR(tca_read_retry(0x02, &out0), TAG, "tca out0");
    ESP_RETURN_ON_ERROR(tca_read_retry(0x06, &cfg0), TAG, "tca cfg0");
    ESP_RETURN_ON_ERROR(tca_read_retry(0x00, &in0), TAG, "tca in0");
    ESP_LOGI(TAG, "TCA9555 port0: out=0x%02x cfg=0x%02x in=0x%02x", out0, cfg0, in0);
    ESP_RETURN_ON_FALSE((cfg0 & TCA_P0_SCR_EN) == 0 && (out0 & TCA_P0_SCR_EN), ESP_ERR_INVALID_STATE, TAG,
                        "SCR_EN (P5) is not an output driven high as stock leaves it: not touching power");
    ESP_RETURN_ON_FALSE(cfg0 & TCA_P0_PWR_GOOD, ESP_ERR_INVALID_STATE, TAG, "PWR_GOOD (P7) is not an input");
    /* make the three power bits outputs at their CURRENT level first, then shut down in order */
    s_out0 = out0;
    ESP_RETURN_ON_ERROR(reg_write(s_tca, 0x02, out0), TAG, "tca out0");
    ESP_RETURN_ON_ERROR(reg_write(s_tca, 0x06, cfg0 & ~TCA_POWER_BITS), TAG, "tca power bits output");
    if ((out0 & TCA_POWER_BITS) || tps_answers()) {
        uint8_t pg; int ms;
        bool asleep = power_down_ordered(&pg, &ms);
        ESP_LOGW(TAG, "stock had left panel power on (out=0x%02x): ordered shutdown, PG=0x%02x, TPS %s after %d ms",
                 out0, pg, asleep ? "asleep" : "STILL ANSWERS", ms);
    }
    ESP_RETURN_ON_FALSE(!(s_out0 & TCA_POWER_BITS) && !tps_answers(), ESP_ERR_INVALID_STATE, TAG,
                        "TPS65185 still answers before power-on: panel power is not off");
    ESP_LOGI(TAG, "panel power confirmed OFF (TPS65185 asleep)");
    return ESP_OK;
}

static void power_off(void)
{
    epd_lcd_set_oe_mode(false, false);                    /* XOE/MODE low before the rails go down */
    if (!s_power_touched) return;
    uint8_t pg; int ms;
    bool asleep = power_down_ordered(&pg, &ms);
    ESP_LOGW(TAG, "panel power OFF: rails PG=0x%02x, TPS65185 %s after %d ms", pg, asleep ? "asleep" : "STILL ANSWERS", ms);
    s_power_touched = false;
}

static esp_err_t power_on(void)
{
    s_power_touched = true;
    ESP_RETURN_ON_ERROR(tca_out0(s_out0 | TCA_P0_WAKEUP), TAG, "wakeup");
    vTaskDelay(pdMS_TO_TICKS(10));
    uint8_t rev = 0;
    esp_err_t err = ESP_FAIL;
    for (int i = 0; i < 5 && err != ESP_OK; i++) {
        err = reg_read(s_tps, TPS_REG_REVID, &rev);
        if (err != ESP_OK) vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_RETURN_ON_ERROR(err, TAG, "TPS65185 not responding after WAKEUP");
    const int want_mv = s_vcom_mv;
    uint16_t v = want_mv / 10;
    ESP_RETURN_ON_ERROR(reg_write(s_tps, TPS_REG_VCOM1, v & 0xFF), TAG, "vcom1");
    ESP_RETURN_ON_ERROR(reg_write(s_tps, TPS_REG_VCOM2, (v >> 8) & 0x01), TAG, "vcom2");
    uint8_t vc1 = 0, vc2 = 0;
    reg_read(s_tps, TPS_REG_VCOM1, &vc1);
    reg_read(s_tps, TPS_REG_VCOM2, &vc2);
    int vcom_rb = ((vc2 & 1) << 8 | vc1) * 10;
    ESP_RETURN_ON_FALSE(vcom_rb == want_mv, ESP_ERR_INVALID_RESPONSE, TAG, "VCOM read back %d mV, wanted %d", vcom_rb, want_mv);

    ESP_RETURN_ON_ERROR(tca_out0(s_out0 | TCA_P0_PWRUP), TAG, "pwrup");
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
        ESP_LOGE(TAG, "power good timeout: PG=0x%02x INT1=0x%02x INT2=0x%02x", pg, i1, i2);
        return ESP_ERR_TIMEOUT;
    }
    /* stock and epdiy: ENABLE = 0x3F once the rails are good (V3P3 = panel driver logic supply) */
    uint8_t en_before = 0, en = 0;
    reg_read(s_tps, TPS_REG_ENABLE, &en_before);
    ESP_RETURN_ON_ERROR(reg_write(s_tps, TPS_REG_ENABLE, TPS_ENABLE_ALL), TAG, "tps enable");
    ESP_RETURN_ON_ERROR(reg_read(s_tps, TPS_REG_ENABLE, &en), TAG, "tps enable read");
    ESP_RETURN_ON_FALSE((en & TPS_ENABLE_ALL) == TPS_ENABLE_ALL, ESP_ERR_INVALID_RESPONSE, TAG,
                        "ENABLE read back 0x%02x, wanted 0x%02x", en, TPS_ENABLE_ALL);
    ESP_RETURN_ON_ERROR(tca_out0(s_out0 | TCA_P0_VCOM_CTRL), TAG, "vcom_ctrl");
    esp_rom_delay_us(1000);
    uint8_t in0 = 0, i1 = 0, i2 = 0;
    reg_read(s_tca, 0x00, &in0);
    reg_read(s_tps, TPS_REG_INT1, &i1);                  /* read = clear */
    reg_read(s_tps, TPS_REG_INT2, &i2);
    uint8_t pg2 = 0;
    reg_read(s_tps, TPS_REG_PG, &pg2);
    ESP_LOGW(TAG, "panel power ON: TPS rev 0x%02x, ENABLE 0x%02x -> 0x%02x, PG=0x%02x, PWR_GOOD pin %d, %lld ms, VCOM %d mV, INT1=0x%02x INT2=0x%02x",
             rev, en_before, en, pg2, !!(in0 & TCA_P0_PWR_GOOD), (esp_timer_get_time() - t0) / 1000, vcom_rb, i1, i2);
    if ((pg2 & 0xFA) != 0xFA) { ESP_LOGE(TAG, "power good dropped after ENABLE"); return ESP_FAIL; }
    return ESP_OK;
}

static bool power_still_good(void)
{
    uint8_t pg = 0;
    if (reg_read(s_tps, TPS_REG_PG, &pg) != ESP_OK || (pg & 0xFA) != 0xFA) {
        uint8_t i1 = 0, i2 = 0;
        reg_read(s_tps, TPS_REG_INT1, &i1);
        reg_read(s_tps, TPS_REG_INT2, &i2);
        ESP_LOGE(TAG, "power good LOST: PG=0x%02x INT1=0x%02x INT2=0x%02x", pg, i1, i2);
        return false;
    }
    return true;
}

#if defined(POWERED_RAILS)
/* ---------------- rail monitor (rails variant) ----------------
 * INT1: 7 DTX 6 TSD 5 HOT 4 TMST_HOT 3 TMST_COLD 2 UVLO 1 ACQC 0 PRGC (read = clear)
 * INT2: 7 VB_UV 6 VDDH_UV 5 VN_UV 4 VPOS_UV 3 VEE_UV 2 VCOMF 1 VNEG_UV 0 EOC (read = clear)
 * PG:   0xFA = every rail good (as stock and epdiy wait for). VDDH = +gate, VEE = -gate rail. */
static void log_int_bits(const char *what, uint8_t i1, uint8_t i2)
{
    static const char *const n1[8] = { "PRGC", "ACQC", "UVLO", "TMST_COLD", "TMST_HOT", "HOT", "TSD", "DTX" };
    static const char *const n2[8] = { "EOC", "VNEG_UV", "VCOMF", "VEE_UV(-gate)", "VPOS_UV", "VN_UV", "VDDH_UV(+gate)", "VB_UV" };
    char s[200]; int n = 0;
    for (int b = 7; b >= 0; b--) if (i1 & (1 << b)) n += snprintf(s + n, sizeof(s) - n, " %s", n1[b]);
    for (int b = 7; b >= 0; b--) if (i2 & (1 << b)) n += snprintf(s + n, sizeof(s) - n, " %s", n2[b]);
    ESP_LOGW(TAG, "  %s: INT1=0x%02x INT2=0x%02x ->%s", what, i1, i2, n ? s : " no faults");
}
static void rails_dump(const char *when)
{
    static const uint8_t regs[] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10 };
    char s[220]; int n = 0;
    for (size_t k = 0; k < sizeof(regs); k++) {
        uint8_t v = 0;
        esp_err_t e = reg_read(s_tps, regs[k], &v);
        n += snprintf(s + n, sizeof(s) - n, e == ESP_OK ? " %02x=%02x" : " %02x=??", regs[k], v);
    }
    uint8_t in0 = 0, i1 = 0, i2 = 0;
    reg_read(s_tca, 0x00, &in0);
    reg_read(s_tps, TPS_REG_INT1, &i1);
    reg_read(s_tps, TPS_REG_INT2, &i2);
    ESP_LOGW(TAG, "rails %s: PWR_GOOD pin %d, regs%s", when, !!(in0 & TCA_P0_PWR_GOOD), s);
    log_int_bits(when, i1, i2);
}
/* temperature: TMST1 bit7 starts a conversion; INT2 EOC says it is done; reg 0 = degrees C */
static void rails_temperature(void)
{
    reg_write(s_tps, 0x0D, 0x80);
    uint8_t i2 = 0, t = 0;
    for (int i = 0; i < 20 && !(i2 & 1); i++) { vTaskDelay(pdMS_TO_TICKS(2)); reg_read(s_tps, TPS_REG_INT2, &i2); }
    reg_read(s_tps, 0x00, &t);
    ESP_LOGW(TAG, "panel temperature %d C (conversion %s)", (int8_t)t, (i2 & 1) ? "done" : "TIMED OUT");
}
/* polls INT1/INT2/PG and the PWR_GOOD pin on the other core while frames are drawn */
static volatile bool s_mon_run, s_mon_done;
static volatile uint8_t s_mon_i1, s_mon_i2, s_mon_pg_and = 0xFF, s_mon_pg_or;
static volatile int s_mon_reads, s_mon_errs, s_mon_pin_low;
static void rails_monitor_task(void *arg)
{
    while (s_mon_run) {
        uint8_t i1 = 0, i2 = 0, pg = 0, in0 = 0xFF;
        bool ok = reg_read(s_tps, TPS_REG_INT1, &i1) == ESP_OK;
        ok = reg_read(s_tps, TPS_REG_INT2, &i2) == ESP_OK && ok;
        ok = reg_read(s_tps, TPS_REG_PG, &pg) == ESP_OK && ok;
        ok = reg_read(s_tca, 0x00, &in0) == ESP_OK && ok;
        if (!ok) { s_mon_errs++; }
        else {
            s_mon_i1 |= i1; s_mon_i2 |= (i2 & 0xFE);
            s_mon_pg_and &= pg; s_mon_pg_or |= pg;
            if (!(in0 & TCA_P0_PWR_GOOD)) s_mon_pin_low++;
            s_mon_reads++;
        }
        vTaskDelay(1);
    }
    s_mon_done = true;
    vTaskDelete(NULL);
}
#endif

/* ---------------- hardware watchdog ---------------- */
static wdt_hal_context_t s_rwdt = RWDT_HAL_CONTEXT_DEFAULT();
static void hw_wdt_start(uint32_t ms)
{
    wdt_hal_init(&s_rwdt, WDT_RWDT, 0, false);
    wdt_hal_write_protect_disable(&s_rwdt);
    wdt_hal_config_stage(&s_rwdt, WDT_STAGE0, (uint32_t)((uint64_t)ms * rtc_clk_slow_freq_get_hz() / 1000),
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

/* ---------------- pattern (panel coordinates: x 0..1215 along a row, y = row 0..683) ---------------- */
#define IN(v, a, b) ((v) >= (a) && (v) < (b))
#if defined(POWERED_CLEAR)
/* Portrait coordinates for the image: px 0..683 left -> right, py 0..1215 top -> bottom.
 * Mapping (wedge test, 2026-12-22): panel x = py, panel y = 683 - px. */
static const int s_ladder_frames[5] = { 15, 30, 60, 90, 120 };
static int clear_state(int f)              /* frames with equal state are identical */
{
    if (f < CLR_L1) return 0;                               /* lighten all */
    if (f < CLR_L1 + CLR_D) return 1;                       /* darken all */
    if (f < CLR_L1 + CLR_D + CLR_L2) return 2;              /* lighten all */
#if defined(POWERED_LADDER) || defined(POWERED_CALIB)
    return 3 + (f - (CLR_L1 + CLR_D + CLR_L2));             /* every image frame its own */
#endif
    int g = f - (CLR_L1 + CLR_D + CLR_L2), n = 0;
    for (int i = 0; i < 5; i++) if (g >= s_ladder_frames[i]) n++;
    return 3 + n;                                           /* 3..8: image, ladder squares dropping out */
}
static const uint8_t s_font[4][7] __attribute__((unused)) = {                       /* 5x7, bit 4 = leftmost column */
    { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 },           /* H */
    { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F },           /* E */
    { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F },           /* L */
    { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E },           /* O */
};
#if defined(POWERED_CALIB)
/* Calibration. Row A: 7 squares darkened for 1/2/3/4/5/6/8 frames (from white).
 * Row B: 7 squares darkened for 10 frames, then LIGHTENED for 1/2/3/4/5/6/8 frames.
 * Bar: 10 dark frames (the starting point of row B). All counts start at image frame 0 / 10. */
static const int s_cal[7] = { 1, 2, 3, 4, 5, 6, 8 };
static bool __attribute__((unused)) image_dark(int px, int py, int state) { (void)px; (void)py; (void)state; return false; }
static uint8_t image_drive(int px, int py, int state)
{
    const int g = state - 3;                                /* image frame 0..17 */
    if (IN(px, 12, 672) && IN(py, 12, 1204) && !(IN(px, 20, 664) && IN(py, 20, 1196))) return g < 10 ? 1 : 0;
    if (IN(py, 60, 150)) { int half = (py - 60) / 2; if (IN(px, 342 - half, 342 + half + 1)) return g < 10 ? 1 : 0; }
    const int x0 = 42, pitch = 88, w = 72;
    if (IN(px, x0, x0 + 7 * pitch - (pitch - w))) {
        int j = (px - x0) / pitch;
        bool in_sq = (px - x0) % pitch < w;
        if (in_sq && IN(py, 220, 380)) return g < s_cal[j] ? 1 : 0;                         /* row A */
        if (in_sq && IN(py, 460, 620)) return g < 10 ? 1 : (g < 10 + s_cal[j] ? 2 : 0);     /* row B */
        if (IN(py, 700, 780)) return g < 10 ? 1 : 0;                                        /* bar */
    }
    return 0;
}
#elif defined(POWERED_LADDER)
/* Ladder recheck. Row A: 6 squares darkened for 2/5/10/20/40/120 CONSECUTIVE frames (from frame 0).
 * Row B: the same counts SPREAD evenly over the 120-frame window (drive frames with no-change
 * frames between). A full-width bar under them is darkened for all 120 frames (black reference). */
static const int s_lad[6] = { 2, 5, 10, 20, 40, 120 };
static bool image_dark(int px, int py, int state)
{
    const int g = state - 3;                                /* image frame 0..119 */
    if (IN(px, 12, 672) && IN(py, 12, 1204) && !(IN(px, 20, 664) && IN(py, 20, 1196))) return true;
    /* orientation: solid triangle pointing UP near the top */
    if (IN(py, 60, 150)) { int half = (py - 60) / 2; if (IN(px, 342 - half, 342 + half + 1)) return true; }
    const int x0 = 62, pitch = 96, w = 80;
    if (IN(px, x0, x0 + 6 * pitch - (pitch - w))) {
        int j = (px - x0) / pitch;
        bool in_sq = (px - x0) % pitch < w;
        if (in_sq && IN(py, 220, 380) && g < s_lad[j]) return true;                        /* row A */
        if (in_sq && IN(py, 460, 620)) {                                                   /* row B */
            int n = s_lad[j];
            if ((g + 1) * n / DRAW_FRAMES > g * n / DRAW_FRAMES) return true;
        }
        if (IN(py, 700, 780)) return true;                                                 /* black bar */
    }
    return false;
}
#else
static bool image_dark(int px, int py, int state)
{
    /* border: 8 px wide, 12 px in from the edges */
    if (IN(px, 12, 672) && IN(py, 12, 1204) && !(IN(px, 20, 664) && IN(py, 20, 1196))) return true;
    /* "HELLO", 5x7 font at 16x: glyph 80 x 112, advance 96, centred */
    if (IN(py, 160, 272) && IN(px, 110, 110 + 5 * 96 - 16)) {
        static const int word[5] = { 0, 1, 2, 2, 3 };
        int c = (px - 110) / 96, cx = (px - 110) % 96;
        if (cx < 80) {
            int col = cx / 16, row = (py - 160) / 16;
            if (s_font[word[c]][row] & (0x10 >> col)) return true;
        }
    }
    /* grey ladder: 5 squares 96 x 96, square i darkened for 15/30/60/90/120 frames (left = lightest) */
    if (IN(py, 360, 456) && IN(px, 54, 54 + 5 * 120 - 24)) {
        int i = (px - 54) / 120;
        if ((px - 54) % 120 < 96 && state - 3 <= i) return true;
    }
    /* vertical fine lines (one panel row each): 1 px every 8 px on the left half, 2 px on the right half */
    if (IN(py, 540, 760) && IN(px, 60, 624)) {
        int k = (px - 60) % 8;
        if (px < 340 ? k == 0 : k < 2) return true;
    }
    /* horizontal fine lines (pixels inside a row): 1 px every 5 px on the left, 2 px every 5 px on the right.
     * A period of 5 against the 4-pixel byte shows up any wrong pixel order inside a byte as uneven spacing */
    if (IN(py, 820, 1040) && IN(px, 60, 624)) {
        int k = (py - 820) % 5;
        if (px < 340 ? k == 0 : k < 2) return true;
    }
    /* orientation arrow: solid triangle pointing UP, bottom centre */
    if (IN(py, 1080, 1170)) {
        int half = (py - 1080) / 2;                         /* widens downwards */
        if (IN(px, 342 - half, 342 + half + 1)) return true;
    }
    return false;
}
#endif
static void clear_row(int state, int y, uint8_t *line)
{
    if (state < 3) { memset(line, state == 1 ? DRIVE_DARK : DRIVE_LIGHT, ROW_BYTES); return; }
    const int px = 683 - y;
    for (int b = 0; b < ROW_BYTES; b++) {
        uint8_t v = 0;
        for (int k = 0; k < 4; k++) {                       /* pixel k of the byte in bits 2k+1..2k (01 dark, 10 light) */
#if defined(POWERED_CALIB)
            v |= (uint8_t)(image_drive(px, b * 4 + k, state) << (2 * k));
#else
            if (image_dark(px, b * 4 + k, state)) v |= (uint8_t)(1u << (2 * k));
#endif
        }
        line[b] = v;
    }
}
#endif
static bool IRAM_ATTR row_pattern(void *ctx, int y, uint8_t *line)
{
    for (int b = 0; b < ROW_BYTES; b++) {
        int x = b * 4;
        uint8_t d = DRIVE_NONE;
#if defined(POWERED_WEDGE)
        {
            static const int band_frames[5] = { 20, 40, 80, 120, 160 };
            const int f = (int)(intptr_t)ctx;
            if (IN(x, 0, 80) && IN(y, 0, 80)) d = DRIVE_DARK;
            else if (IN(x, 200, 900) && IN(y, 120, 564)) { if (f < band_frames[(x - 200) / 140]) d = DRIVE_DARK; }
            else if (IN(x, 960, 1160) && IN(y, 120, 564)) {
                if (f < 80) d = DRIVE_DARK;
                else if (IN(y, 120, 342)) d = DRIVE_LIGHT;
            }
        }
        line[b] = d;
        continue;
#elif defined(POWERED_BOLD)
        if (IN(y, 40, 644) && IN(x, 40, 800)) d = DRIVE_DARK;
        line[b] = d;
        continue;
#endif
        if ((IN(y, 60, 300) && IN(x, 80, 480)) ||           /* dark block, top-left */
            (IN(y, 60, 90) && IN(x, 480, 1136))) {           /* dark bar running right from its top */
            d = DRIVE_DARK;
        } else if (IN(y, 384, 624) && IN(x, 736, 1136)) {    /* light block, bottom-right */
            d = DRIVE_LIGHT;
        }
        line[b] = d;
    }
    return false;
}
#if defined(EPD_V5)
/* ---------------- v5: prerendered frames ----------------
 * The data check showed the per-byte pattern code needs ~101 us per 4-row refill against a
 * ~67 us budget: only 480 of 684 rows got their own data, the rest went out stale (= the
 * full-width bands). Before power-on every drive frame is rendered with row_pattern into a
 * pool of distinct rows (each kept once) plus one index byte per row per frame; while the
 * panel is powered the callback only copies 304 bytes. */
#define POOL_MAX 255                     /* distinct rows (304 bytes each, internal RAM); index is one byte */
#define FSLOT_MAX 128                    /* distinct frames (684 index bytes each) */
static uint8_t  *s_pool;                 /* POOL_MAX x ROW_BYTES */
static uint32_t  s_pool_hash[POOL_MAX];
static int       s_pool_n;
static uint8_t  *s_idx;                  /* FSLOT_MAX x HEIGHT row indexes */
static uint8_t   s_fmap[DRIVE_FRAMES];   /* drive frame -> distinct frame slot */
static int       s_fslots;
static uint32_t row_hash(const uint8_t *p)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < ROW_BYTES; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}
/* the row for frame f: wedge/bold patterns take the frame number, the clear test a frame state */
static int frame_key(int f)
{
#if defined(POWERED_CLEAR)
    return clear_state(f);
#elif defined(POWERED_WEDGE)
    { static const int band_frames[5] = { 20, 40, 80, 120, 160 };  /* the wedge only changes at these */
      int n = 0; for (int i = 0; i < 5; i++) if (f >= band_frames[i]) n++;
      return n * 2 + (f >= 80); }
#else
    return f;
#endif
}
static void render_row(int f, int y, uint8_t *row)
{
#if defined(POWERED_CLEAR)
    clear_row(clear_state(f), y, row);
#else
    row_pattern((void *)(intptr_t)f, y, row);
#endif
}
static esp_err_t prerender(void)
{
    int64_t t0 = esp_timer_get_time();
    s_pool = heap_caps_malloc(POOL_MAX * ROW_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    s_idx  = heap_caps_malloc(FSLOT_MAX * HEIGHT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s_pool || !s_idx) { ESP_LOGE(TAG, "prerender: out of memory"); return ESP_ERR_NO_MEM; }
    uint8_t row[ROW_BYTES];
    s_pool_n = 0; s_fslots = 0;
    int last_key = -1;
    for (int f = 0; f < DRIVE_FRAMES; f++) {
        int key = frame_key(f);
        if (f > 0 && key == last_key) { s_fmap[f] = s_fmap[f - 1]; continue; }   /* same as the previous frame */
        if (s_fslots == FSLOT_MAX) { ESP_LOGE(TAG, "prerender: more than %d distinct frames", FSLOT_MAX); return ESP_ERR_NO_MEM; }
        hw_wdt_feed();
        last_key = key;
        int slot = s_fslots++;
        s_fmap[f] = (uint8_t)slot;
        for (int y = 0; y < HEIGHT; y++) {
            render_row(f, y, row);
            uint32_t h = row_hash(row);
            int k;
            for (k = 0; k < s_pool_n; k++)
                if (s_pool_hash[k] == h && memcmp(s_pool + k * ROW_BYTES, row, ROW_BYTES) == 0) break;
            if (k == s_pool_n) {
                if (s_pool_n == POOL_MAX) { ESP_LOGE(TAG, "prerender: more than %d distinct rows", POOL_MAX); return ESP_ERR_NO_MEM; }
                memcpy(s_pool + k * ROW_BYTES, row, ROW_BYTES);
                s_pool_hash[k] = h;
                s_pool_n++;
            }
            s_idx[slot * HEIGHT + y] = (uint8_t)k;
        }
    }
    ESP_LOGW(TAG, "v5 prerender: %d frames (%d distinct), %d distinct rows, %lld ms (power still off)",
             DRIVE_FRAMES, s_fslots, s_pool_n, (esp_timer_get_time() - t0) / 1000);
    return ESP_OK;
}
static bool IRAM_ATTR row_copy(void *ctx, int y, uint8_t *line)
{
    const int f = (int)(intptr_t)ctx;
    const uint32_t *src = (const uint32_t *)(s_pool + s_idx[s_fmap[f] * HEIGHT + y] * ROW_BYTES);
    uint32_t *dst = (uint32_t *)line;
    for (int i = 0; i < ROW_BYTES / 4; i++) dst[i] = src[i];
    return false;
}
#define FRAME_CB row_copy
#define FILL_LIMIT_US 40                 /* abort above this (budget ~67 us per 4 rows) */
#else
#define FRAME_CB row_pattern
#endif
/* NULL callback = all-zero rows = "no change" */

static void return_to_stock(void)
{
    const esp_partition_t *stock = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!stock || !running || running == stock) return;
    esp_err_t err = esp_ota_set_boot_partition(stock);
    ESP_LOGW(TAG, "boot slot -> %s: %s (any reset from here on boots the stock firmware)", stock->label, esp_err_to_name(err));
}

#if defined(EPD_V7)
/* v7: BORDER (GPIO37) is on stock's panel-pin list and stock always drives it LOW (output, pull-up
 * also on). v1..v6 never touched it. First read what it floats to (panel power off), then hold it low. */
#define PIN_BORDER 37
static void border_low(void)
{
    gpio_reset_pin(PIN_BORDER);                        /* input, no output; pull-up per default reset config */
    gpio_set_direction(PIN_BORDER, GPIO_MODE_INPUT);
    gpio_set_pull_mode(PIN_BORDER, GPIO_FLOATING);
    esp_rom_delay_us(200);
    int fl = gpio_get_level(PIN_BORDER);
    gpio_set_pull_mode(PIN_BORDER, GPIO_PULLDOWN_ONLY);
    esp_rom_delay_us(200);
    int pd = gpio_get_level(PIN_BORDER);
    gpio_set_pull_mode(PIN_BORDER, GPIO_PULLUP_ONLY);
    esp_rom_delay_us(200);
    int pu = gpio_get_level(PIN_BORDER);
    const char *what = (pd == pu) ? (pd ? "held HIGH by the board" : "held LOW by the board") : "not driven by the board (follows our pull)";
    ESP_LOGW(TAG, "BORDER (GPIO37) undriven: floating %d, with pull-down %d, with pull-up %d -> %s", fl, pd, pu, what);
    gpio_set_level(PIN_BORDER, 0);
    gpio_set_direction(PIN_BORDER, GPIO_MODE_INPUT_OUTPUT);  /* stock: output low, pull-up left on (input kept for readback) */
    gpio_set_level(PIN_BORDER, 0);
    ESP_LOGW(TAG, "driver v7: BORDER driven LOW for the whole test (as stock); reads back %d", gpio_get_level(PIN_BORDER));
}
#endif
static esp_err_t run(void)
{
    ESP_RETURN_ON_ERROR(i2c_open(), TAG, "i2c");
    ESP_RETURN_ON_ERROR(power_precheck(), TAG, "power precheck");
    hw_wdt_feed();
#if defined(EPD_V7)
    border_low();                                          /* panel power confirmed off above */
#endif

#if defined(EPD_V3)
#if defined(EPD_V8)
    epd_lcd_config_t cfg = EPD_LCD_V8_CONFIG();           /* v8: stock (epdiy) frame start */
    ESP_LOGW(TAG, "driver v8: STOCK frame start (SPV GPIO, CKV on RMT free-running, LCD 2 lines later, no blank-line XLE)");
#elif defined(EPD_V6)
    epd_lcd_config_t cfg = EPD_LCD_V6_CONFIG();           /* v6: v3 timing + SPV low for two lines */
    ESP_LOGW(TAG, "driver v6: SPV low for %d lines (a whole CKV cycle inside the start pulse, as stock)", cfg.spv_lines);
#else
    epd_lcd_config_t cfg = EPD_LCD_STOCK_CONFIG();        /* v3: stock line length and CKV duty */
#endif
#if defined(EPD_V4)
    cfg.drive_oe_mode = false;                             /* v4: XOE/MODE held across the update, set below */
    ESP_LOGW(TAG, "driver v4: XOE high -> power on -> MODE high -> all frames -> XOE/MODE low -> power off");
#endif
    ESP_LOGW(TAG, "driver v3 timing: 338-clock lines, CKV high %d.%d us from %d.%d us after XLE, %d blank lines",
             cfg.ckv_high_ticks / 10, cfg.ckv_high_ticks % 10, cfg.ckv_offset_ticks / 10, cfg.ckv_offset_ticks % 10, cfg.ckv_extra);
#else
    epd_lcd_config_t cfg = EPD_LCD_DEFAULT_CONFIG();      /* 20 MHz, XOE+MODE raised during frames */
    cfg.le_cycles = 9;                                     /* stock latch width */
#endif
    ESP_RETURN_ON_ERROR(epd_lcd_init(&cfg), TAG, "lcd init");
    const uint32_t expect_us = ((cfg.stock_start ? 5 : (cfg.spv_lines > 0 ? cfg.spv_lines : 1)) + cfg.height + cfg.ckv_extra) * epd_lcd_row_us_x10() / 10;   /* v8: 5 blank lines */
    esp_err_t err = ESP_OK;

#if defined(EPD_V5)
    {
        esp_err_t pe = prerender();
        if (pe != ESP_OK) { epd_lcd_deinit(); return pe; }
        hw_wdt_feed();
    }
#endif
    /* dry frame, power off: the bus must be running at the verified timing */
    epd_lcd_frame_stats_t st = { 0 };
    err = epd_lcd_draw_frame(NULL, NULL, &st);
    ESP_LOGI(TAG, "dry frame (power off): %s, %lu us (expect ~%lu)", esp_err_to_name(err), (unsigned long)st.frame_us, (unsigned long)expect_us);
    if (err != ESP_OK || st.frame_us < expect_us * 98 / 100 || st.frame_us > expect_us * 102 / 100 + 100) {
        ESP_LOGE(TAG, "dry frame out of spec: not powering the panel");
        epd_lcd_deinit();
        return ESP_ERR_INVALID_STATE;
    }
    hw_wdt_feed();
#if defined(EPD_V5)
    /* dry run of the real row copy, power off: every row must be filled, well inside the budget */
    for (int d = 0; d < 2; d++) {
        const int df = d ? DRIVE_FRAMES - 1 : 0;
        err = epd_lcd_draw_frame(row_copy, (void *)(intptr_t)df, &st);
        ESP_LOGI(TAG, "dry frame %d with the row copy (power off): %s, %lu us, rows filled %lu/%d, slowest 4-row fill %lu us",
                 df, esp_err_to_name(err), (unsigned long)st.frame_us, (unsigned long)st.rows_filled, HEIGHT, (unsigned long)st.max_fill_us);
        if (err != ESP_OK || st.rows_filled != HEIGHT || st.max_fill_us > FILL_LIMIT_US ||
            st.frame_us > expect_us * 102 / 100 + 100) {
            ESP_LOGE(TAG, "row copy dry run out of spec: not powering the panel");
            epd_lcd_deinit();
            return ESP_ERR_INVALID_STATE;
        }
    }
    ESP_LOGW(TAG, "v5: every row filled with its own data in the dry run");
    hw_wdt_feed();
#endif

#if defined(EPD_V4)
    epd_lcd_set_oe_mode(true, false);                      /* stock: XOE first ... */
#endif
    err = power_on();
    if (err != ESP_OK) { power_off(); epd_lcd_deinit(); return err; }
    int64_t t_on = esp_timer_get_time();
#if defined(EPD_V4)
    epd_lcd_set_oe_mode(true, true);                       /* ... MODE once the rails are up */
    ESP_LOGW(TAG, "XOE and MODE high; drawing");
#endif
#if defined(POWERED_RAILS)
    rails_temperature();
    hw_wdt_feed();
    rails_dump("after power-on, before frames");
    s_mon_run = true; s_mon_done = false;
    bool mon = xTaskCreatePinnedToCore(rails_monitor_task, "rails", 3072, NULL, 5, NULL, 1) == pdPASS;
    if (!mon) ESP_LOGE(TAG, "rail monitor task did not start");
#endif

    uint32_t worst = 0, worst_fill = 0, min_rows = HEIGHT;
    int f;
    for (f = 0; f < DRIVE_FRAMES + NEUTRAL_FRAMES && err == ESP_OK; f++) {
        hw_wdt_feed();
        err = epd_lcd_draw_frame(f < DRIVE_FRAMES ? FRAME_CB : NULL, (void *)(intptr_t)f, &st);
        if (f < DRIVE_FRAMES) {
            if (st.max_fill_us > worst_fill) worst_fill = st.max_fill_us;
            if (st.rows_filled < min_rows) min_rows = st.rows_filled;
#if defined(EPD_V5)
            if (err == ESP_OK && (st.rows_filled != HEIGHT || st.max_fill_us > FILL_LIMIT_US)) {
                ESP_LOGE(TAG, "frame %d: rows filled %lu/%d, slowest fill %lu us: stopping", f,
                         (unsigned long)st.rows_filled, HEIGHT, (unsigned long)st.max_fill_us);
                err = ESP_ERR_INVALID_STATE;
            }
#endif
        }
#if defined(POWERED_RAILS)
        if (f == 0) {   /* snapshot after the first driven frame, monitor keeps running */
            s_mon_run = false;
            for (int i = 0; i < 50 && mon && !s_mon_done; i++) vTaskDelay(1);
            ESP_LOGW(TAG, "during frame 0: %d reads (%d failed), PG and=0x%02x or=0x%02x, PWR_GOOD pin low %d times",
                     s_mon_reads, s_mon_errs, s_mon_pg_and, s_mon_pg_or, s_mon_pin_low);
            log_int_bits("during frame 0", s_mon_i1, s_mon_i2);
            s_mon_i1 = s_mon_i2 = 0; s_mon_pg_and = 0xFF; s_mon_pg_or = 0; s_mon_reads = s_mon_errs = s_mon_pin_low = 0;
            s_mon_run = true; s_mon_done = false;
            mon = xTaskCreatePinnedToCore(rails_monitor_task, "rails", 3072, NULL, 5, NULL, 1) == pdPASS;
        }
#endif
        if (st.frame_us > worst) worst = st.frame_us;
        if (err != ESP_OK) ESP_LOGE(TAG, "frame %d failed: %s", f, esp_err_to_name(err));
        else if (st.frame_us > expect_us * 105 / 100) { ESP_LOGE(TAG, "frame %d too slow: %lu us", f, (unsigned long)st.frame_us); err = ESP_ERR_TIMEOUT; }
        else if (f % 5 == 4 && !power_still_good()) err = ESP_FAIL;
    }
    int64_t on_ms = (esp_timer_get_time() - t_on) / 1000;
#if defined(EPD_V4)
    epd_lcd_set_oe_mode(false, false);                     /* stock drops both together at the end */
#endif
#if defined(POWERED_RAILS)
    s_mon_run = false;
    for (int i = 0; i < 50 && mon && !s_mon_done; i++) vTaskDelay(1);
    ESP_LOGW(TAG, "during frames 1..%d: %d reads (%d failed), PG and=0x%02x or=0x%02x, PWR_GOOD pin low %d times",
             f - 1, s_mon_reads, s_mon_errs, s_mon_pg_and, s_mon_pg_or, s_mon_pin_low);
    log_int_bits("during frames 1..end", s_mon_i1, s_mon_i2);
    rails_dump("after the last frame, before power-off");
#endif
    power_off();
    ESP_LOGW(TAG, "drew %d of %d frames (%d drive + %d neutral), slowest %lu us, high voltage on for %lld ms: %s",
             f, DRIVE_FRAMES + NEUTRAL_FRAMES, DRIVE_FRAMES, NEUTRAL_FRAMES, (unsigned long)worst, on_ms, esp_err_to_name(err));
    ESP_LOGW(TAG, "row fill over the drive frames: fewest rows filled %lu/%d, slowest 4-row fill %lu us (budget %lu)",
             (unsigned long)min_rows, HEIGHT, (unsigned long)worst_fill, (unsigned long)(4 * epd_lcd_row_us_x10() / 10));
    epd_lcd_deinit();
    return err;
}

#if !defined(POWERED_APP)
void app_main(void)
{
    bool fixed = pma_fix_flash_cacheable();
#if defined(POWERED_RAILS)
    esp_rom_printf("\n#### epd-powered: RAILS check (v2 pattern, 15 frames, TPS65185 rails/faults monitored) ####\n");
#elif defined(POWERED_CALIB)
    esp_rom_printf("\n#### epd-powered: CALIBRATION (clear 15/15/20; dark 1-8 frames; light 1-8 after 10 dark) ####\n");
#elif defined(POWERED_LADDER)
    esp_rom_printf("\n#### epd-powered: LADDER recheck (clear, then 2/5/10/20/40/120 frames consecutive vs spread) ####\n");
#elif defined(POWERED_CLEAR)
    esp_rom_printf("\n#### epd-powered: CLEAR test (lighten 120, darken 120, lighten 160, then image 120) ####\n");
#elif defined(POWERED_WEDGE)
    esp_rom_printf("\n#### epd-powered: WEDGE test (marker, 20/40/80/120/160-frame wedge, lighten strip) ####\n");
#elif defined(POWERED_BOLD)
    esp_rom_printf("\n#### epd-powered: BOLD powered test (big dark block, 60 frames, ENABLE 0x3F, XLE 9) ####\n");
#else
    esp_rom_printf("\n#### epd-powered: powered panel test v2 (ENABLE 0x3F, XLE 9) ####\n");
#endif
    ESP_LOGI(TAG, "reset reason %d, flash cache fix: %s", (int)esp_reset_reason(), fixed ? "OK" : "FAILED");

    return_to_stock();                                     /* any reset from here boots stock */
    hw_wdt_start(4000);
    if (!fixed) {
        ESP_LOGE(TAG, "flash cache fix failed: not running");
    } else {
        esp_err_t err = run();
        power_off();                                       /* no-op unless something left it on */
        ESP_LOGW(TAG, "result: %s", err == ESP_OK ? "PATTERN DRAWN" : esp_err_to_name(err));
    }
    hw_wdt_stop();
    ESP_LOGI(TAG, "finished; panel power off; next reset boots stock");
    while (1) vTaskDelay(pdMS_TO_TICKS(10000));
}
#endif /* !POWERED_APP */

#if defined(POWERED_APP)
#include "app_ui.inc"
#endif
