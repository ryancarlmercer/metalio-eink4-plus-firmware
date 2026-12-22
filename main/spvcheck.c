/*
 * SPV / CKV gate-start check for the LCD_CAM e-ink driver, panel high voltage OFF.
 *
 * Question: does the gate start pulse (SPV, GPIO35) go low for exactly one line per frame,
 * with exactly one gate clock (CKV, GPIO40) inside it? The wedge test looked as if every
 * gate row was on at once, which is what an inverted or stretched SPV would do.
 *
 * Per frame, expect:
 *   set A: SPV falls 1, SPV rises 1, XLE rises 689, CKV rises 689 (one per line),
 *   set B: CKV rises while SPV low 1, CKV falls while SPV low 1, XLE rises while SPV low 1,
 *   SPV level before/after the frame 1 (idle high), SPV low time about one line (16 us),
 *   and the gap from the frame's first edge to the SPV fall reported for reference.
 * Two frames per counter set (the chip has 4 counters, so the sets run one after another).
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
#include "esp_cpu.h"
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

static const char *TAG = "epd-spv";

#define PIN_SDA   0
#define PIN_SCL   1
#define TCA_ADDR  0x20
#define TPS_ADDR  0x68
#define PIN_XLE   17
#define PIN_SPV   35
#define PIN_CKV   40
#define PIN_XCL   16
#define CPU_MHZ   320
#if defined(EPD_V8)
/* v8 = stock frame start: CKV free-running 689 pulses on RMT, XLE only on the 684 data lines */
#define EPD_V3 1
#define EPD_V6 1
#define SPV_N 2
#define FRAME_LINES (2 + 684 + 1)
#define XLE_PER_FRAME 684
#define CKV_PER_FRAME 689
#define XCL_HIGH_PER_LINE 318
#define MAKE_CFG() EPD_LCD_V8_CONFIG()
#elif defined(EPD_V6)
/* v6 = v3 timing with SPV low for two lines: 2 + 684 + 2 lines */
#define EPD_V3 1
#define SPV_N 2
#define FRAME_LINES (2 + 684 + 2)
#define XCL_HIGH_PER_LINE 314
#define MAKE_CFG() EPD_LCD_V6_CONFIG()
#elif defined(EPD_V3)
/* v3 = stock timing: 338-clock lines, CKV high 15.7 us from 1.0 us after XLE, 1 + 684 + 2 lines */
#define FRAME_LINES (1 + 684 + 2)
#define XCL_HIGH_PER_LINE 314          /* 157 ticks x 2 pixel clocks */
#define MAKE_CFG() EPD_LCD_STOCK_CONFIG()
#else
#define FRAME_LINES 689
#define MAKE_CFG() EPD_LCD_DEFAULT_CONFIG()
#endif
#ifndef SPV_N
#define SPV_N 1
#endif
#if defined(EPD_V8)
#define SPV_LOW_N 1                     /* stock: SPV low ~17 us */
#else
#define SPV_LOW_N SPV_N
#endif
#ifndef XLE_PER_FRAME
#define XLE_PER_FRAME FRAME_LINES
#define CKV_PER_FRAME FRAME_LINES
#endif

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

/* ---------------- SPV edge timestamps (GPIO interrupt) ---------------- */
#define MAX_EDGES 16
static volatile uint32_t s_edge_cyc[MAX_EDGES];
static volatile uint8_t  s_edge_lvl[MAX_EDGES];
static volatile int      s_edges;
static void IRAM_ATTR spv_isr(void *arg)
{
    uint32_t t = esp_cpu_get_cycle_count();
    int n = s_edges;
    if (n < MAX_EDGES) {
        s_edge_cyc[n] = t;
        s_edge_lvl[n] = (REG_READ(GPIO_IN1_REG) >> (PIN_SPV - 32)) & 1;
        s_edges = n + 1;
    }
}

/* ---------------- counters ---------------- */
/* gate: 0 = always count, 1 = only while level_pin is low, 2 = only while it is high.
 * tol: allowed difference from want (0 = exact; -1 = report only) */
typedef struct { const char *name; int edge_pin; int level_pin; bool falling; int gate; int want; int tol; } probe_t;
static const probe_t SET_A[] __attribute__((unused)) = {
    { "SPV falls",   PIN_SPV, -1, true,  0, 1, 0 },
    { "SPV rises",   PIN_SPV, -1, false, 0, 1, 0 },
    { "XLE rises",   PIN_XLE, -1, false, 0, XLE_PER_FRAME, 0 },
    { "CKV rises",   PIN_CKV, -1, false, 0, CKV_PER_FRAME, 0 },
};
static const probe_t SET_B[] __attribute__((unused)) = {
#if defined(EPD_V8)
    /* stock: SPV low ~17 us from just before the first CKV rise: 1-2 rises, 1 fall, LCD not yet started */
    { "CKV rises@SPV-low", PIN_CKV, PIN_SPV, false, 1, 2, 1 },
    { "CKV falls@SPV-low", PIN_CKV, PIN_SPV, true,  1, 1, 0 },
    { "XLE rises@SPV-low", PIN_XLE, PIN_SPV, false, 1, 0, 0 },
    { "XCL rises@SPV-low", PIN_XCL, PIN_SPV, false, 1, 0, -1 },
#else
    { "CKV rises@SPV-low", PIN_CKV, PIN_SPV, false, 1, SPV_N, 0 },
    { "CKV falls@SPV-low", PIN_CKV, PIN_SPV, true,  1, SPV_N, 0 },
    { "XLE rises@SPV-low", PIN_XLE, PIN_SPV, false, 1, SPV_N, 0 },
    { "XCL rises@SPV-low", PIN_XCL, PIN_SPV, false, 1, SPV_N * 338, 2 },
#endif
};
#if defined(EPD_V3)
/* CKV duty: every latch must land while CKV is low; CKV high ~314 pixel clocks per line */
#if defined(EPD_V8)
/* free-running CKV: the latch phase is whatever stock's start sequence gives; report it */
static const probe_t SET_C[] __attribute__((unused)) = {
    { "XLE rises@CKV-high", PIN_XLE, PIN_CKV, false, 2, 0, 0 },
    { "XCL rises@CKV-high", PIN_XCL, PIN_CKV, false, 2, 0, -1 },
    { "XCL rises@CKV-low",  PIN_XCL, PIN_CKV, false, 1, 0, -1 },
    { "CKV falls",          PIN_CKV, -1,      true,  0, CKV_PER_FRAME, 0 },
};
#else
static const probe_t SET_C[] __attribute__((unused)) = {
    { "XLE rises@CKV-high", PIN_XLE, PIN_CKV, false, 2, 0, 0 },
    { "XCL rises@CKV-high", PIN_XCL, PIN_CKV, false, 2, FRAME_LINES * XCL_HIGH_PER_LINE, 2 * FRAME_LINES },
    { "XCL rises@CKV-low",  PIN_XCL, PIN_CKV, false, 1, 0, -1 },
    { "CKV falls",          PIN_CKV, -1,      true,  0, FRAME_LINES, 0 },
};
#endif
#endif
#if defined(SPV_DATA)
/* ---------------- data check: does each row carry its own data? ----------------
 * Pattern: data pin Dk (GPIO 8+k) is high in row y, byte b iff y < 60(k+1) and b < 38(k+1).
 * Per frame, Dk is then high for exactly min(60(k+1),684) x min(38(k+1),304) pixel clocks.
 * If every line carried the same data (row number stuck, buffers not refilled) these counts
 * would be 0 or a multiple of 684 rows instead. Counted on both XCL edges: the edge where
 * the data changes is ambiguous, the other one must match exactly. */
#define DROWS 684
#define DBYTES 304
static int data_want(int k)
{
    int r = 60 * (k + 1), b = 38 * (k + 1);
    return (r < DROWS ? r : DROWS) * (b < DBYTES ? b : DBYTES);
}
static volatile int s_cb_calls, s_cb_bad_order, s_cb_first, s_cb_last;
/* Precomputed rows: pins k >= y/60 are high in bytes b < 38(k+1); row type j = y/60 (j >= 8: all zero).
 * The callback is then a 304-byte copy, well inside the 4-row refill budget (~67 us). */
static DRAM_ATTR uint8_t s_rows[9][DBYTES];
static void data_rows_init(void)
{
    for (int j = 0; j < 9; j++)
        for (int b = 0; b < DBYTES; b++) {
            uint8_t v = 0;
            for (int k = j; k < 8; k++) if (b < 38 * (k + 1)) v |= 1u << k;
            s_rows[j][b] = v;
        }
}
static bool IRAM_ATTR data_pattern(void *ctx, int y, uint8_t *line)
{
    if (s_cb_calls == 0) s_cb_first = y;
    else if (y != s_cb_last + 1) s_cb_bad_order++;
    s_cb_last = y;
    s_cb_calls++;
    int j = y / 60; if (j > 8) j = 8;
    const uint32_t *src = (const uint32_t *)s_rows[j];
    uint32_t *dst = (uint32_t *)line;
    for (int i = 0; i < DBYTES / 4; i++) dst[i] = src[i];
    return false;
}
/* copy of the powered WEDGE pattern (frame 0), to time it in the same refill path */
#define DRIVE_DARK 0x55
#define DRIVE_LIGHT 0xAA
#define IN(v, a, b) ((v) >= (a) && (v) < (b))
static bool IRAM_ATTR wedge_pattern(void *ctx, int y, uint8_t *line)
{
    if (s_cb_calls == 0) s_cb_first = y;
    else if (y != s_cb_last + 1) s_cb_bad_order++;
    s_cb_last = y;
    s_cb_calls++;
    for (int b = 0; b < DBYTES; b++) {
        int x = b * 4;
        uint8_t d = 0;
        static const int band_frames[5] = { 20, 40, 80, 120, 160 };
        const int f = (int)(intptr_t)ctx;
        if (IN(x, 0, 80) && IN(y, 0, 80)) d = DRIVE_DARK;
        else if (IN(x, 200, 900) && IN(y, 120, 564)) { if (f < band_frames[(x - 200) / 140]) d = DRIVE_DARK; }
        else if (IN(x, 960, 1160) && IN(y, 120, 564)) {
            if (f < 80) d = DRIVE_DARK;
            else if (IN(y, 120, 342)) d = DRIVE_LIGHT;
        }
        line[b] = d;
    }
    return false;
}
static int s_wedge_mode;   /* 1: pass() draws the wedge pattern instead of the data pattern */
static const probe_t SET_D_RISE_LO[] = {
    { "D0", PIN_XCL, 8,  false, 2, 0, 0 }, { "D1", PIN_XCL, 9,  false, 2, 0, 0 },
    { "D2", PIN_XCL, 10, false, 2, 0, 0 }, { "D3", PIN_XCL, 11, false, 2, 0, 0 },
};
static const probe_t SET_D_RISE_HI[] = {
    { "D4", PIN_XCL, 12, false, 2, 0, 0 }, { "D5", PIN_XCL, 13, false, 2, 0, 0 },
    { "D6", PIN_XCL, 14, false, 2, 0, 0 }, { "D7", PIN_XCL, 15, false, 2, 0, 0 },
};
static const probe_t SET_D_FALL_LO[] = {
    { "D0", PIN_XCL, 8,  true, 2, 0, 0 }, { "D1", PIN_XCL, 9,  true, 2, 0, 0 },
    { "D2", PIN_XCL, 10, true, 2, 0, 0 }, { "D3", PIN_XCL, 11, true, 2, 0, 0 },
};
static const probe_t SET_D_FALL_HI[] = {
    { "D4", PIN_XCL, 12, true, 2, 0, 0 }, { "D5", PIN_XCL, 13, true, 2, 0, 0 },
    { "D6", PIN_XCL, 14, true, 2, 0, 0 }, { "D7", PIN_XCL, 15, true, 2, 0, 0 },
};
/* match[edge][pin]: frames whose count was exact */
static int s_match[2][8];
#endif
static pcnt_unit_handle_t s_unit[4];
static pcnt_channel_handle_t s_chan[4];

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
static esp_err_t probes_open(const probe_t *p, int n)
{
    for (int k = 0; k < n; k++) {
        pcnt_unit_config_t uc = { .low_limit = -100, .high_limit = 30000, .flags.accum_count = 1 };   /* accumulates past 30000 */
        ESP_RETURN_ON_ERROR(pcnt_new_unit(&uc, &s_unit[k]), TAG, "unit");
        pcnt_chan_config_t cc = { .edge_gpio_num = p[k].edge_pin, .level_gpio_num = p[k].level_pin };
        ESP_RETURN_ON_ERROR(pcnt_new_channel(s_unit[k], &cc, &s_chan[k]), TAG, "chan");
        ESP_RETURN_ON_ERROR(pcnt_channel_set_edge_action(s_chan[k],
                            p[k].falling ? PCNT_CHANNEL_EDGE_ACTION_HOLD : PCNT_CHANNEL_EDGE_ACTION_INCREASE,
                            p[k].falling ? PCNT_CHANNEL_EDGE_ACTION_INCREASE : PCNT_CHANNEL_EDGE_ACTION_HOLD), TAG, "edge");
        /* level-gated probes count only while the level pin is low (gate 1) or high (gate 2) */
        ESP_RETURN_ON_ERROR(pcnt_channel_set_level_action(s_chan[k],
                            p[k].gate == 1 ? PCNT_CHANNEL_LEVEL_ACTION_HOLD : PCNT_CHANNEL_LEVEL_ACTION_KEEP,
                            p[k].gate == 2 ? PCNT_CHANNEL_LEVEL_ACTION_HOLD : PCNT_CHANNEL_LEVEL_ACTION_KEEP), TAG, "lvl");
        ESP_RETURN_ON_ERROR(pcnt_unit_add_watch_point(s_unit[k], 30000), TAG, "watch");
        ESP_RETURN_ON_ERROR(pcnt_unit_enable(s_unit[k]), TAG, "enable");
        ESP_RETURN_ON_ERROR(pcnt_unit_start(s_unit[k]), TAG, "start");
    }
    return ESP_OK;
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

/* ---------------- one counter set, two frames ---------------- */
static int pass(const char *set_name, const probe_t *p, int n, int frames)
{
    int bad = 0;
    epd_lcd_config_t cfg = MAKE_CFG();
#if !defined(EPD_V3)
    cfg.le_cycles = 9;                       /* as the powered tests */
#endif
    if (epd_lcd_init(&cfg) != ESP_OK) { ESP_LOGE(TAG, "lcd init failed"); return 99; }
    gpio_input_enable(PIN_SPV);
    gpio_input_enable(PIN_CKV);
    gpio_input_enable(PIN_XLE);
    gpio_input_enable(PIN_XCL);
#if defined(SPV_DATA)
    for (int k = 0; k < 8; k++) gpio_input_enable(8 + k);
#endif
    if (probes_open(p, n) != ESP_OK) { ESP_LOGE(TAG, "counters failed"); probes_close(); epd_lcd_deinit(); return 99; }
    bool isr_ok = gpio_install_isr_service(0) == ESP_OK
               && gpio_set_intr_type(PIN_SPV, GPIO_INTR_ANYEDGE) == ESP_OK
               && gpio_isr_handler_add(PIN_SPV, spv_isr, NULL) == ESP_OK
               && gpio_intr_enable(PIN_SPV) == ESP_OK;
    if (!isr_ok) ESP_LOGW(TAG, "SPV edge timer unavailable; counters only");

    const uint32_t row_x10 = epd_lcd_row_us_x10();
    for (int f = 0; f < frames; f++) {
        hw_wdt_feed();
        for (int k = 0; k < n; k++) pcnt_unit_clear_count(s_unit[k]);
        s_edges = 0;
        int before = (REG_READ(GPIO_IN1_REG) >> (PIN_SPV - 32)) & 1;
        uint32_t t0 = esp_cpu_get_cycle_count();
        epd_lcd_frame_stats_t st = { 0 };
#if defined(SPV_DATA)
        /* frame 0: all-zero rows (every count must be 0); later frames: the pattern */
        const bool patt = f > 0;
        s_cb_calls = 0; s_cb_bad_order = 0; s_cb_first = -1; s_cb_last = -1;
        esp_err_t err = epd_lcd_draw_frame(patt ? (s_wedge_mode ? wedge_pattern : data_pattern) : NULL, NULL, &st);
#else
        esp_err_t err = epd_lcd_draw_frame(NULL, NULL, &st);
#endif
        vTaskDelay(pdMS_TO_TICKS(5));
        int after = (REG_READ(GPIO_IN1_REG) >> (PIN_SPV - 32)) & 1;
        int cnt[4];
        for (int k = 0; k < n; k++) pcnt_unit_get_count(s_unit[k], &cnt[k]);

        char line[300];
        int m = snprintf(line, sizeof(line), "%s frame %d (%s, %lu us):", set_name, f, esp_err_to_name(err), (unsigned long)st.frame_us);
#if defined(SPV_DATA)
        for (int k = 0; k < n; k++) {
            int pin = p[k].level_pin - 8;
            int want = patt && !s_wedge_mode ? data_want(pin) : 0;
            bool ok = s_wedge_mode || cnt[k] == want;
            if (patt && ok && !s_wedge_mode) s_match[p[k].falling][pin]++;
            m += snprintf(line + m, sizeof(line) - m, " %s %d/%d%s", p[k].name, cnt[k], want, ok ? "" : " MISMATCH");
        }
        ESP_LOGI(TAG, "%s", line);
        if (patt)
            ESP_LOGI(TAG, "    row callback: %d calls (want %d), rows %d..%d, out of order %d, rows filled %lu, slowest 4-row fill %lu us (budget %lu)",
                     s_cb_calls, DROWS, s_cb_first, s_cb_last, s_cb_bad_order, (unsigned long)st.rows_filled,
                     (unsigned long)st.max_fill_us, (unsigned long)(4 * epd_lcd_row_us_x10() / 10));
        if (patt && (s_cb_calls != DROWS || s_cb_first != 0 || s_cb_last != DROWS - 1 || s_cb_bad_order)) bad++;
        if (err != ESP_OK) bad++;
        continue;
#endif
        for (int k = 0; k < n; k++) {
            bool ok = p[k].tol < 0 || (cnt[k] >= p[k].want - p[k].tol && cnt[k] <= p[k].want + p[k].tol);
            if (p[k].tol < 0)
                m += snprintf(line + m, sizeof(line) - m, " %s %d (%.1f/line)", p[k].name, cnt[k], (double)cnt[k] / FRAME_LINES);
            else if (p[k].want > 1000)
                m += snprintf(line + m, sizeof(line) - m, " %s %d/%d (%.1f/line)%s", p[k].name, cnt[k], p[k].want,
                              (double)cnt[k] / FRAME_LINES, ok ? "" : " BAD");
            else
                m += snprintf(line + m, sizeof(line) - m, " %s %d/%d%s", p[k].name, cnt[k], p[k].want, ok ? "" : " BAD");
            if (!ok) bad++;
        }
        ESP_LOGI(TAG, "%s", line);
        bool lv_ok = before == 1 && after == 1;
        ESP_LOGI(TAG, "    SPV idle level before %d, after %d (want 1/1) -> %s", before, after, lv_ok ? "OK" : "BAD");
        if (!lv_ok) bad++;
        if (err != ESP_OK) bad++;

        if (isr_ok) {
            int ne = s_edges;
            ESP_LOGI(TAG, "    SPV edges seen by the interrupt: %d (want 2)", ne);
            for (int i = 0; i < ne; i++)
                ESP_LOGI(TAG, "      edge %d: now %s, %.1f us after the draw call", i, s_edge_lvl[i] ? "HIGH" : "LOW",
                         (double)(s_edge_cyc[i] - t0) / CPU_MHZ);
            for (int i = 0; i + 1 < ne; i++) {
                if (s_edge_lvl[i] == 0 && s_edge_lvl[i + 1] == 1) {
                    double low_us = (double)(s_edge_cyc[i + 1] - s_edge_cyc[i]) / CPU_MHZ;
                    bool ok = low_us > row_x10 / 10.0 * (SPV_LOW_N - 0.5) && low_us < row_x10 / 10.0 * (SPV_LOW_N + 0.5);
                    ESP_LOGI(TAG, "    SPV low for %.1f us (want %d line(s) of %.1f us) -> %s", low_us, SPV_LOW_N, row_x10 / 10.0, ok ? "OK" : "BAD");
                    if (!ok) bad++;
                }
            }
        }
    }
    if (isr_ok) { gpio_intr_disable(PIN_SPV); gpio_isr_handler_remove(PIN_SPV); gpio_set_intr_type(PIN_SPV, GPIO_INTR_DISABLE); }
    gpio_uninstall_isr_service();
    probes_close();
    epd_lcd_deinit();
    return bad;
}

#if defined(EPD_V6)
/* ---------------- edge margins around the SPV window ----------------
 * Core 1 polls GPIO_IN1 (SPV = bit 3, CKV = bit 8, one register) with interrupts off while core 0
 * draws a frame, and timestamps every change from the SPV fall until SPV has been high for 5 us.
 * Resolution = one poll iteration (reported). Stock's window has >= ~1 us on every CKV edge. */
#define MP_MAX 48
#define MP_XLE (1u << 31)
static volatile uint32_t mp_cyc[MP_MAX], mp_val[MP_MAX];
static volatile int mp_n, mp_state;            /* 0 idle, 1 armed, 2 done, 3 timeout */
static volatile uint32_t mp_iters, mp_span;
static portMUX_TYPE mp_mux = portMUX_INITIALIZER_UNLOCKED;
static void margin_task(void *arg)
{
    const uint32_t spv = 1u << (PIN_SPV - 32), ckv = 1u << (PIN_CKV - 32), m = spv | ckv;
#define MP_READ() ((REG_READ(GPIO_IN1_REG) & m) | (((REG_READ(GPIO_IN_REG) >> PIN_XLE) & 1u) << 31))
    portENTER_CRITICAL(&mp_mux);
    uint32_t t0 = esp_cpu_get_cycle_count(), it = 0;
    uint32_t v = MP_READ();
    int n = 0, st = 3;
    /* wait for SPV low, at most 40 ms */
    while ((v & spv) && esp_cpu_get_cycle_count() - t0 < 40u * 1000 * CPU_MHZ) v = MP_READ();
    if (!(v & spv)) {
        uint32_t ts = esp_cpu_get_cycle_count(), t_hi = 0, t_xle = 0;
        mp_cyc[n] = ts; mp_val[n] = v; n++;
        uint32_t prev = v;
        for (;;) {
            uint32_t c = esp_cpu_get_cycle_count();
            v = MP_READ();
            it++;
            if (v != prev) {
                if (n < MP_MAX) { mp_cyc[n] = c; mp_val[n] = v; n++; }
                if ((v & spv) && !(prev & spv)) t_hi = c;
                if ((v & MP_XLE) && !(prev & MP_XLE) && !t_xle) t_xle = c;
                prev = v;
            }
#if defined(EPD_V8)
            if (t_hi && t_xle && c - t_xle > 25 * CPU_MHZ) { st = 2; break; }   /* to one line past the first latch */
            if (n >= MP_MAX) { st = 2; break; }
#else
            if (t_hi && c - t_hi > 5 * CPU_MHZ) { st = 2; break; }
#endif
            if (c - ts > 400 * CPU_MHZ) { st = 3; break; }
        }
        mp_span = esp_cpu_get_cycle_count() - ts;
    }
    portEXIT_CRITICAL(&mp_mux);
    mp_iters = it; mp_n = n; mp_state = st;
    vTaskDelete(NULL);
}
#if defined(EPD_V8)
/* Exact latch phase: PCNT counts XLE rises while CKV is high / low, one frame per lead.
 * Stock latches inside CKV low; want all 684 there. Reports the lead window that does it. */
static const probe_t SET_PH[] = {
    { "XLE@CKV-low",  PIN_XLE, PIN_CKV, false, 1, 684, 0 },
    { "XLE@CKV-high", PIN_XLE, PIN_CKV, false, 2, 0, 0 },
};
static int s_best_lead_ns;
static int lead_sweep(void)
{
    epd_lcd_config_t cfg = MAKE_CFG();
    if (epd_lcd_init(&cfg) != ESP_OK) { ESP_LOGE(TAG, "lcd init failed"); return 99; }
    gpio_input_enable(PIN_CKV);
    gpio_input_enable(PIN_XLE);
    if (probes_open(SET_PH, 2) != ESP_OK) { ESP_LOGE(TAG, "counters failed"); probes_close(); epd_lcd_deinit(); return 99; }
    const int lead0 = epd_lcd_get_ckv_lead_ns();
    enum { N = 41 };
    static int lo[N], hi[N];
    for (int i = 0; i < N; i++) {                         /* lead0 - 5 us .. lead0 + 5 us, 0.25 us steps */
        hw_wdt_feed();
        epd_lcd_set_ckv_lead_ns(lead0 - 5000 + i * 250);
        for (int k = 0; k < 2; k++) pcnt_unit_clear_count(s_unit[k]);
        epd_lcd_frame_stats_t st = { 0 };
        epd_lcd_draw_frame(NULL, NULL, &st);
        vTaskDelay(pdMS_TO_TICKS(3));
        pcnt_unit_get_count(s_unit[0], &lo[i]);
        pcnt_unit_get_count(s_unit[1], &hi[i]);
    }
    /* repeatability at the default */
    int rep_lo_min = 9999, rep_lo_max = -1;
    epd_lcd_set_ckv_lead_ns(lead0);
    for (int r = 0; r < 10; r++) {
        hw_wdt_feed();
        pcnt_unit_clear_count(s_unit[0]);
        epd_lcd_frame_stats_t st = { 0 };
        epd_lcd_draw_frame(NULL, NULL, &st);
        vTaskDelay(pdMS_TO_TICKS(3));
        int c; pcnt_unit_get_count(s_unit[0], &c);
        if (c < rep_lo_min) rep_lo_min = c;
        if (c > rep_lo_max) rep_lo_max = c;
    }
    probes_close();
    epd_lcd_deinit();
    int best_a = -1, best_b = -1, a = -1;
    for (int i = 0; i <= N; i++) {
        bool good = i < N && lo[i] == 684 && hi[i] == 0;
        if (good && a < 0) a = i;
        if (!good && a >= 0) { if (best_a < 0 || i - 1 - a > best_b - best_a) { best_a = a; best_b = i - 1; } a = -1; }
    }
    for (int i = 0; i < N; i++)
        ESP_LOGI(TAG, "    lead %6d ns: XLE in CKV low %3d, in CKV high %3d%s", lead0 - 5000 + i * 250, lo[i], hi[i],
                 lo[i] == 684 && hi[i] == 0 ? "  <- all latches in CKV low" : "");
    ESP_LOGI(TAG, "    default lead %d ns, 10 repeats: XLE in CKV low %d..%d (want 684 every time)", lead0, rep_lo_min, rep_lo_max);
    if (best_a < 0) { ESP_LOGE(TAG, "latch phase: NO lead puts every latch in CKV low"); return 1; }
    int la = lead0 - 5000 + best_a * 250, lb = lead0 - 5000 + best_b * 250;
    s_best_lead_ns = (la + lb) / 2;
    ESP_LOGW(TAG, "latch phase: all 684 latches in CKV low for lead %d..%d ns; centre %d ns (default %d)%s",
             la, lb, s_best_lead_ns, lead0, rep_lo_min == 684 && rep_lo_max == 684 ? "; default repeatable" : "; default NOT repeatable");
    return (rep_lo_min == 684 && rep_lo_max == 684) ? 0 : 1;
}
#endif

static int margin_probe(int frames)
{
    int bad = 0;
    epd_lcd_config_t cfg = MAKE_CFG();
    if (epd_lcd_init(&cfg) != ESP_OK) { ESP_LOGE(TAG, "lcd init failed"); return 99; }
#if defined(EPD_V8)
    const int lead0 = epd_lcd_get_ckv_lead_ns();
    frames += 4;                         /* then leads of -1.5, -0.5, +0.5, +1.5 us around the default */
#endif
    for (int f = 0; f < frames; f++) {
        hw_wdt_feed();
#if defined(EPD_V8)
        const bool sweep = f >= frames - 4;
        const int lead_ns = sweep ? lead0 - 1500 + (f - (frames - 4)) * 1000 : lead0;
        epd_lcd_set_ckv_lead_ns(lead_ns);
#endif
        mp_state = 1; mp_n = 0;
        if (xTaskCreatePinnedToCore(margin_task, "margin", 3072, NULL, 20, NULL, 1) != pdPASS) { bad++; break; }
        vTaskDelay(pdMS_TO_TICKS(2));                       /* let core 1 start polling */
        epd_lcd_frame_stats_t st = { 0 };
        esp_err_t err = epd_lcd_draw_frame(NULL, NULL, &st);
#if defined(EPD_V8)
        if (f == 0) epd_lcd_rmt_dump("after frame 0");
#endif
        for (int i = 0; i < 100 && mp_state == 1; i++) vTaskDelay(1);
        if (mp_state != 2) { ESP_LOGE(TAG, "margin frame %d: %s", f, mp_state == 1 ? "probe still running" : "SPV window not seen / too long"); bad++; continue; }
        double res_ns = mp_iters ? (double)mp_span / mp_iters * 1000.0 / CPU_MHZ : 0;
        ESP_LOGI(TAG, "margin frame %d (%s): %d level changes, poll resolution %.0f ns", f, esp_err_to_name(err), mp_n, res_ns);
        uint32_t t0 = mp_cyc[0];
        double spv_rise = -1, last_ckv_fall = -1, first_ckv_rise = -1, first_xle = -1, ckv_rise_before_xle = -1, last_rise = -1;
        int rises = 0, falls = 0;
        for (int i = 0; i < mp_n; i++) {
            double t = (double)(mp_cyc[i] - t0) / CPU_MHZ;
            int s1 = !!(mp_val[i] & (1u << (PIN_SPV - 32))), c1 = !!(mp_val[i] & (1u << (PIN_CKV - 32))), x1 = !!(mp_val[i] & MP_XLE);
            ESP_LOGI(TAG, "    %7.2f us: SPV %d CKV %d XLE %d", t, s1, c1, x1);
            if (i == 0) continue;
            int s0 = !!(mp_val[i - 1] & (1u << (PIN_SPV - 32))), c0 = !!(mp_val[i - 1] & (1u << (PIN_CKV - 32))), x0 = !!(mp_val[i - 1] & MP_XLE);
            if (!c0 && c1) last_rise = t;
            if (!x0 && x1 && first_xle < 0) { first_xle = t; ckv_rise_before_xle = last_rise; }
            if (!s0 && s1 && spv_rise < 0) spv_rise = t;
            if (spv_rise < 0 && !s1) {
                if (!c0 && c1) { rises++; if (first_ckv_rise < 0) first_ckv_rise = t; }
                if (c0 && !c1) { falls++; last_ckv_fall = t; }
            }
        }
        double setup = first_ckv_rise, hold = (spv_rise >= 0 && last_ckv_fall >= 0) ? spv_rise - last_ckv_fall : -1;
#if defined(EPD_V8)
        {
            double ph = first_xle - ckv_rise_before_xle;
            bool in_low = ph >= cfg.ckv_high_ticks / 10.0 && ph < epd_lcd_row_us_x10() / 10.0;
            ESP_LOGI(TAG, "    [CKV lead %d ns%s] first CKV rise -> SPV rise %.2f us; SPV rise -> first XLE %.2f us; "
                     "first CKV rise -> first XLE %.2f us (stock ~66.6-67.6); latch %.2f us after a CKV rise (CKV high %.1f us, low until %.1f) -> latch %s",
                     lead_ns, sweep ? ", sweep" : ", default", spv_rise - first_ckv_rise, first_xle - spv_rise,
                     first_xle - first_ckv_rise, ph, cfg.ckv_high_ticks / 10.0, epd_lcd_row_us_x10() / 10.0,
                     in_low ? "INSIDE CKV low (as stock)" : "while CKV high");
        }
        bool ok = rises >= 1 && rises <= 2 && falls == 1 && setup >= 0 && first_xle > spv_rise;
        if (sweep) { ESP_LOGI(TAG, "    (sweep frame, not scored)"); continue; }
#else
        bool ok = rises == SPV_N && falls == SPV_N && setup >= 0.5 && hold >= 0.5;
#endif
        ESP_LOGI(TAG, "    SPV low %.2f us; CKV inside: %d rises, %d falls; SPV fall -> first CKV rise %.2f us; last CKV fall -> SPV rise %.2f us -> %s",
                 spv_rise, rises, falls, setup, hold, ok ? "OK" : "BAD");
        if (!ok) bad++;
    }
    epd_lcd_deinit();
    return bad;
}
#endif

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
#if defined(SPV_DATA)
    esp_rom_printf("\n#### epd-spv: DATA check: does every row carry its own data? (panel power OFF) ####\n");
#elif defined(EPD_V8)
    esp_rom_printf("\n#### epd-spv: v8 check: STOCK frame start (SPV GPIO, CKV on RMT, LCD 2 lines later) (panel power OFF) ####\n");
#elif defined(EPD_V6)
    esp_rom_printf("\n#### epd-spv: v6 check: SPV low for 2 lines, CKV edge margins (panel power OFF) ####\n");
#elif defined(EPD_V3)
    esp_rom_printf("\n#### epd-spv: v3 STOCK-TIMING check: SPV, CKV duty, latch inside CKV low (panel power OFF) ####\n");
#else
    esp_rom_printf("\n#### epd-spv: SPV/CKV gate-start check (panel power OFF) ####\n");
#endif
    ESP_LOGI(TAG, "reset reason %d, flash cache fix: %s", (int)esp_reset_reason(), fixed ? "OK" : "FAILED");
    return_to_stock();
    hw_wdt(true);

    if (panel_power_off_check() != ESP_OK) {
        ESP_LOGE(TAG, "panel power could not be confirmed OFF: not driving the bus");
    } else {
#if defined(SPV_DATA)
        data_rows_init();
        hw_wdt_feed();
        int bad = pass("D0-3 @XCL rise", SET_D_RISE_LO, 4, 3);
        hw_wdt_feed();
        bad += pass("D4-7 @XCL rise", SET_D_RISE_HI, 4, 3);
        hw_wdt_feed();
        bad += pass("D0-3 @XCL fall", SET_D_FALL_LO, 4, 3);
        hw_wdt_feed();
        bad += pass("D4-7 @XCL fall", SET_D_FALL_HI, 4, 3);
        hw_wdt_feed();
        s_wedge_mode = 1;
        ESP_LOGI(TAG, "--- the powered test's WEDGE pattern, frame 0 (timing of its row fill; counts for reference) ---");
        bad += pass("wedge D0-3 @XCL rise", SET_D_RISE_LO, 4, 3);
        s_wedge_mode = 0;
        int pins_ok = 0;
        for (int k = 0; k < 8; k++) {
            bool ok = s_match[0][k] == 2 || s_match[1][k] == 2;
            ESP_LOGI(TAG, "D%d: exact on XCL rise %d/2, on XCL fall %d/2 -> %s", k, s_match[0][k], s_match[1][k], ok ? "OK" : "WRONG");
            pins_ok += ok;
        }
        ESP_LOGW(TAG, "result: %s (%d/8 data pins exact, %d frame problems)",
                 pins_ok == 8 && !bad ? "EVERY ROW CARRIES ITS OWN DATA" : "DATA WRONG", pins_ok, bad);
#else
        int bad = 0;
#if defined(EPD_V8)
        {
            /* which start sequence makes the RMT repeat? want 689 rises (variant 5: 690) */
            epd_lcd_config_t c8 = MAKE_CFG();
            if (epd_lcd_init(&c8) == ESP_OK) {
                gpio_input_enable(PIN_CKV);
                static const char *what[] = { "as v8 (update early, start alone)", "plus clear pending stop",
                    "loop forever, no count/autostop", "update+start in one write", "ll start (update then start)",
                    "two pulses per loop", "OLD setup: channel divider 1 (expect no)" };
                int good = 0, r[7];
                for (int v = 0; v < 7; v++) {           /* no logging in here: the console drops it */
                    hw_wdt_feed();
                    r[v] = epd_lcd_rmt_try(v);
                    vTaskDelay(pdMS_TO_TICKS(20));
                }
                epd_lcd_deinit();
                vTaskDelay(pdMS_TO_TICKS(300));
                for (int v = 0; v < 7; v++) {
                    uint32_t g[5];
                    epd_lcd_rmt_try_regs(v, g);
                    bool ok = v == 2 ? r[v] > 800 : (r[v] >= 689 && r[v] <= 690);
                    ESP_LOGW(TAG, "CKV start variant %d (%s): %d rises -> %s", v, what[v], r[v], ok ? "REPEATS" : "no");
                    ESP_LOGI(TAG, "    conf0 before 0x%08lx, after: conf0 0x%08lx status 0x%08lx tx_lim 0x%08lx int_raw 0x%08lx",
                             (unsigned long)g[0], (unsigned long)g[1], (unsigned long)g[2], (unsigned long)g[3], (unsigned long)g[4]);
                    if (v != 6) good += ok;
                    vTaskDelay(pdMS_TO_TICKS(10));
                }
                if (good != 6) bad++;
            } else bad++;
        }
#endif
        hw_wdt_feed();
        bad += pass("set A", SET_A, 4, 2);
        hw_wdt_feed();
        bad += pass("set B", SET_B, 4, 2);
#if defined(EPD_V3)
        hw_wdt_feed();
        bad += pass("set C", SET_C, 4, 2);
#endif
#if defined(EPD_V6)
        hw_wdt_feed();
        bad += margin_probe(3);
#endif
#if defined(EPD_V8)
        hw_wdt_feed();
        bad += lead_sweep();
#endif
        ESP_LOGW(TAG, "result: %s (%d mismatches)", bad ? "TIMING WRONG" : "SPV LOW FOR ONE LINE WITH ONE CKV, EVERY FRAME; CKV TIMING AS CONFIGURED", bad);
#endif
    }
    hw_wdt(false);
    ESP_LOGI(TAG, "finished; next reset boots stock");
    while (1) vTaskDelay(pdMS_TO_TICKS(10000));
}
