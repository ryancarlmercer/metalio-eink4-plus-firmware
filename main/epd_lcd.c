/*
 * E-ink panel bus driver, LCD_CAM + DMA + MCPWM (see epd_lcd.h for the signal map).
 *
 * Data path: ESP-IDF's RGB LCD driver in "no frame buffer" + "refresh on demand" mode.
 *   Each LCD line: XLE (HSYNC) pulse, back porch, width/4 data bytes with XSTL (DE) low,
 *   front porch. Rows come from a user callback through two 4-row DMA bounce buffers.
 *   Frame = 1 VSYNC line + height rows + ckv_extra blank lines.
 * Gate path, locked to the data path in hardware:
 *   SPV = LCD VSYNC (active low), low during the first line only.
 *   CKV = MCPWM generator. The timer counts up/down; every XLE rising edge (GPIO sync) loads
 *   it at the peak, counting down. On the way down CKV goes high at peak-offset and low at
 *   peak-offset-high, i.e. one pulse per line at a fixed delay after the latch. Before the
 *   first XLE the timer is still counting up, so nothing comes out. The LCD frame-end
 *   interrupt (VSYNC_END, which on this chip fires at the END of the frame) stops the timer
 *   at zero, well before it could produce a stray pulse.
 *   (First bench, 2026-12-21: VSYNC_END came a full frame after the refresh call, so starting
 *   CKV from that interrupt, as before, ran the gate clock one frame late.)
 */
#include <string.h>
#include "epd_lcd.h"

#include "driver/gpio.h"
#include "driver/mcpwm_prelude.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_cpu.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_log.h"
#include "esp_rom_gpio.h"
#include "esp_timer.h"
#include "esp_private/esp_clk.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "soc/gpio_reg.h"
#include "soc/gpio_sig_map.h"
#include "soc/reg_base.h"
#include "soc/lcd_cam_reg.h"
#include "soc/lcd_cam_struct.h"
#include "soc/rmt_struct.h"
#include "hal/lcd_ll.h"
#include "hal/rmt_ll.h"
#include "hal/rmt_types.h"

static const char *TAG = "epd_lcd";

/* Metalio E-Ink4 Plus bus pins */
#define PIN_D0    8          /* D0..D7 = GPIO8..15 */
#define PIN_XCL   16
#define PIN_XLE   17
#define PIN_XOE   18
#define PIN_MODE  19
#define PIN_XSTL  4
#define PIN_SPV   35
#define SPV_LINES(c) ((c)->spv_lines > 0 ? (c)->spv_lines : 1)
#define V8_BLANK 5            /* v8: LCD blank lines before row 0 (SPV/CKV start inside them) */
#define LEAD_LINES(c) ((c)->stock_start ? V8_BLANK : SPV_LINES(c))
#define PIN_CKV   40

#define ROWS_PER_BB    4
#define CKV_TICK_HZ    10000000  /* 0.1 us ticks, = config units */
#define CKV_PEAK       60000     /* up/down peak: 6 ms each way, far longer than one line */
#define CKV_END_MARGIN 5         /* auto offset: CKV falls 0.5 us before the next XLE */

/* ---------------- diagnostics + interrupt-storm guard ---------------- */
epd_lcd_diag_t g_epd_diag = { .magic = 0xEBD1A600, .dma_ch = 0xff };

/* AXI-DMA out channels (3 on the S31), register stride 0x68; LCD_CAM's peripheral id is 0 */
#define AXI_OUT_NCH          3
#define AXI_OUT_REG(ch, off) (DR_REG_AXI_DMA_BASE + (off) + (ch) * 0x68)
#define AXI_OUT_INT_RAW      0x138
#define AXI_OUT_LINK1        0x158      /* bit0 OUTLINK_STOP (write-trigger) */
#define AXI_OUT_PERI_SEL     0x17c
#define LCD_DMA_PERI_ID      0
#define PAD_FILL_LIMIT       32         /* a healthy frame has 3 padding fills */
#define VSYNC_LIMIT          8          /* a healthy frame has 1 frame-end interrupt */

static struct {
    epd_lcd_config_t cfg;
    esp_lcd_panel_handle_t panel;
    SemaphoreHandle_t done;
    int row_bytes;
    int row_ticks;               /* line period in 0.1 us */
    int ckv_offset;              /* XLE rise -> CKV rise, 0.1 us */
    volatile bool tail;          /* frame data complete: fill the rest with zeros */
    epd_lcd_line_cb_t cb;
    void *cb_ctx;
    volatile int64_t t_refresh, t_end;
    volatile uint32_t rows_filled, max_fill_cycles;
    /* CKV */
    mcpwm_timer_handle_t timer;
    mcpwm_oper_handle_t oper;
    mcpwm_cmpr_handle_t cmp_rise, cmp_fall;
    mcpwm_gen_handle_t gen;
    mcpwm_sync_handle_t sync;
    bool timer_enabled;
    bool inited;
    bool rmt_on;                 /* v8: RMT channel set up */
    int lcd_delay_us;            /* unused since the v8 LCD-first start */
    int ckv_lead_ns;             /* v8: IDF LCD start returned -> SPV low + CKV start */
    portMUX_TYPE mux;
} s;

/* ---------------- v8: CKV on RMT channel 1, as stock (free-running, counted) ---------------- */
#define CKV_RMT_CH 1
/* RMT channel RAM (48 words per channel); address from esp32s31.peripherals.ld, as the IDF driver uses */
typedef struct { struct { rmt_symbol_word_t symbols[48]; } channels[8]; } epd_rmt_mem_t;
extern epd_rmt_mem_t RMTMEM;
static void ckv_rmt_init(void)
{
    rmt_ll_enable_bus_clock(0, true);
    rmt_ll_reset_register(0);
    rmt_ll_mem_force_power_on(&RMT);
    /* 40 MHz crystal, divided in the CHANNEL: with a channel divider of 1 the S31 RMT ignores loop
     * mode (one pass, then TX done; v8 check run 4). Stock: group 80 MHz, channel /8, 2 blocks. */
    rmt_ll_set_group_clock_src(&RMT, CKV_RMT_CH, RMT_CLK_SRC_XTAL, 1, 0, 0);
    rmt_ll_enable_group_clock(&RMT, true);
    rmt_ll_enable_mem_access_nonfifo(&RMT, true);
    rmt_ll_tx_reset_channels_clock_div(&RMT, 1u << CKV_RMT_CH);
    rmt_ll_tx_set_channel_clock_div(&RMT, CKV_RMT_CH, 4);                           /* 10 MHz = 0.1 us ticks */
    rmt_ll_tx_set_mem_blocks(&RMT, CKV_RMT_CH, 2);                                  /* as stock */
    rmt_ll_tx_enable_wrap(&RMT, CKV_RMT_CH, false);
    rmt_ll_tx_enable_carrier_modulation(&RMT, CKV_RMT_CH, false);
    rmt_ll_tx_fix_idle_level(&RMT, CKV_RMT_CH, 0, true);                         /* CKV low when idle */
    rmt_ll_enable_interrupt(&RMT, 0xffffffff, false);
    /* one symbol = one CKV period: high ckv_high, low rest of the line; then the end marker */
    volatile rmt_symbol_word_t *m = (volatile rmt_symbol_word_t *)&RMTMEM.channels[CKV_RMT_CH].symbols[0];
    rmt_symbol_word_t sym = { .level0 = 1, .duration0 = s.cfg.ckv_high_ticks,
                              .level1 = 0, .duration1 = s.row_ticks - s.cfg.ckv_high_ticks };
    m[0].val = sym.val;
    m[1].val = 0;
    rmt_ll_tx_stop(&RMT, CKV_RMT_CH);
    gpio_set_level(PIN_CKV, 0);
    esp_rom_gpio_connect_out_signal(PIN_CKV, RMT_SIG_OUT0_IDX + CKV_RMT_CH, false, false);
    s.rmt_on = true;
}
/* Loop setup is done once in ckv_rmt_arm() and latched with conf_update well before the frame:
 * the config crosses into the 10 MHz RMT clock domain, and conf_update + tx_start in back-to-back
 * writes started the channel with the old (non-loop) config = one CKV pulse (v8 check run 2). */
static void ckv_rmt_arm(uint32_t pulses)
{
    rmt_ll_tx_stop(&RMT, CKV_RMT_CH);
    esp_rom_delay_us(2);
    rmt_ll_tx_enable_loop(&RMT, CKV_RMT_CH, true);
    rmt_ll_tx_set_loop_count(&RMT, CKV_RMT_CH, pulses);
    rmt_ll_tx_enable_loop_count(&RMT, CKV_RMT_CH, true);
    rmt_ll_tx_enable_loop_autostop(&RMT, CKV_RMT_CH, true);
    rmt_ll_tx_reset_loop_count(&RMT, CKV_RMT_CH);
    rmt_ll_tx_reset_pointer(&RMT, CKV_RMT_CH);
    RMT.chnconf0[CKV_RMT_CH].conf_update_chn = 1;
    esp_rom_delay_us(2);                                   /* let the update land (>= a few 10 MHz ticks) */
}
static inline void IRAM_ATTR ckv_rmt_start(uint32_t pulses)
{
    (void)pulses;
    RMT.chnconf0[CKV_RMT_CH].tx_start_chn = 1;
}
static uint32_t s_try[10][5];
void epd_lcd_rmt_try_regs(int v, uint32_t out[5]) { for (int i = 0; i < 5; i++) out[i] = s_try[v % 10][i]; }
/* v8 check only: try ways of starting the looped CKV, panel idle (no LCD), count CKV rises for 14 ms */
int epd_lcd_rmt_try(int v)
{
    if (!s.rmt_on) return -1;
    volatile rmt_symbol_word_t *m = (volatile rmt_symbol_word_t *)&RMTMEM.channels[CKV_RMT_CH].symbols[0];
    rmt_symbol_word_t sym = { .level0 = 1, .duration0 = s.cfg.ckv_high_ticks,
                              .level1 = 0, .duration1 = s.row_ticks - s.cfg.ckv_high_ticks };
    uint32_t loops = s.cfg.height + 5;
    m[0].val = sym.val; m[1].val = 0; m[2].val = 0;
    if (v == 5) { m[1].val = sym.val; loops = (loops + 1) / 2; }       /* two pulses per loop */
    rmt_ll_tx_stop(&RMT, CKV_RMT_CH);
    esp_rom_delay_us(5);
    /* stock: 2 memory blocks, divide in the channel (group 80 MHz, channel /8). Here: group 40 MHz, channel /4 */
    if (v == 6) {                                          /* the old, broken setup: group /4, channel /1 */
        rmt_ll_tx_set_mem_blocks(&RMT, CKV_RMT_CH, 1);
        rmt_ll_set_group_clock_src(&RMT, CKV_RMT_CH, RMT_CLK_SRC_XTAL, 4, 0, 0);
        rmt_ll_tx_set_channel_clock_div(&RMT, CKV_RMT_CH, 1);
    }
    rmt_ll_tx_enable_loop(&RMT, CKV_RMT_CH, true);
    rmt_ll_tx_set_loop_count(&RMT, CKV_RMT_CH, loops);
    rmt_ll_tx_enable_loop_count(&RMT, CKV_RMT_CH, v != 2);
    rmt_ll_tx_enable_loop_autostop(&RMT, CKV_RMT_CH, v != 2);
    rmt_ll_tx_reset_loop_count(&RMT, CKV_RMT_CH);
    rmt_ll_tx_reset_pointer(&RMT, CKV_RMT_CH);
    if (v == 1) {                                         /* clear a pending stop: tx_stop is R/W/SC */
        RMT.chnconf0[CKV_RMT_CH].tx_stop_chn = 0;
    }
    if (v != 3 && v != 4) RMT.chnconf0[CKV_RMT_CH].conf_update_chn = 1;
    esp_rom_delay_us(5);
    uint32_t c0 = RMT.chnconf0[CKV_RMT_CH].val;
    const uint32_t ckv = 1u << (PIN_CKV - 32);
    int rises = 0;
    portENTER_CRITICAL(&s.mux);
    if (v == 3) RMT.chnconf0[CKV_RMT_CH].val = c0 | (1u << 24) | 1u;              /* update + start in one write */
    else if (v == 4) { rmt_ll_tx_start(&RMT, CKV_RMT_CH); }                         /* the ll start (update, start) */
    else RMT.chnconf0[CKV_RMT_CH].tx_start_chn = 1;
    uint32_t t0 = esp_cpu_get_cycle_count(), prev = REG_READ(GPIO_IN1_REG) & ckv;
    while (esp_cpu_get_cycle_count() - t0 < 14000u * (uint32_t)(esp_clk_cpu_freq() / 1000000)) {
        uint32_t x = REG_READ(GPIO_IN1_REG) & ckv;
        if (x && !prev) rises++;
        prev = x;
    }
    portEXIT_CRITICAL(&s.mux);
    if (v >= 0 && v < 10) {
        s_try[v][0] = c0; s_try[v][1] = RMT.chnconf0[CKV_RMT_CH].val; s_try[v][2] = RMT.chnstatus[CKV_RMT_CH].val;
        s_try[v][3] = RMT.chn_tx_lim[CKV_RMT_CH].val; s_try[v][4] = RMT.int_raw.val;
    }
    RMT.int_clr.val = 0xffffffff;
    rmt_ll_tx_stop(&RMT, CKV_RMT_CH);
    esp_rom_delay_us(20);
    if (v >= 6) {                                          /* back to the v8 setup */
        rmt_ll_tx_set_mem_blocks(&RMT, CKV_RMT_CH, 2);
        rmt_ll_set_group_clock_src(&RMT, CKV_RMT_CH, RMT_CLK_SRC_XTAL, 1, 0, 0);
        rmt_ll_tx_set_channel_clock_div(&RMT, CKV_RMT_CH, 4);
        RMT.chnconf0[CKV_RMT_CH].conf_update_chn = 1;
    }
    m[0].val = sym.val; m[1].val = 0;
    return rises;
}

void epd_lcd_rmt_dump(const char *when)
{
    ESP_LOGI(TAG, "RMT ch%d %s: conf0 0x%08lx status 0x%08lx tx_lim 0x%08lx mem[0] 0x%08lx mem[1] 0x%08lx",
             CKV_RMT_CH, when, (unsigned long)RMT.chnconf0[CKV_RMT_CH].val, (unsigned long)RMT.chnstatus[CKV_RMT_CH].val,
             (unsigned long)RMT.chn_tx_lim[CKV_RMT_CH].val,
             (unsigned long)RMTMEM.channels[CKV_RMT_CH].symbols[0].val, (unsigned long)RMTMEM.channels[CKV_RMT_CH].symbols[1].val);
}
static void ckv_rmt_deinit(void)
{
    if (!s.rmt_on) return;
    rmt_ll_tx_stop(&RMT, CKV_RMT_CH);
    rmt_ll_tx_enable_loop(&RMT, CKV_RMT_CH, false);
    s.rmt_on = false;
}
uint32_t epd_lcd_ckv_pulses(void) { return s.cfg.height + 5; }
void epd_lcd_set_lcd_delay_us(int us) { s.lcd_delay_us = us; }
void epd_lcd_set_ckv_lead_ns(int ns) { s.ckv_lead_ns = ns; }
int  epd_lcd_get_ckv_lead_ns(void) { return s.ckv_lead_ns; }

static int find_lcd_dma_channel(void)
{
    int found = -1;
    for (int ch = 0; ch < AXI_OUT_NCH; ch++) {
        if ((REG_READ(AXI_OUT_REG(ch, AXI_OUT_PERI_SEL)) & 0x3f) == LCD_DMA_PERI_ID) {
            if (found >= 0) return -2;      /* ambiguous: don't touch any */
            found = ch;
        }
    }
    return found;
}

static inline void IRAM_ATTR lcd_dma_stop(void)
{
    uint32_t ch = g_epd_diag.dma_ch;
    if (ch < AXI_OUT_NCH) {
        uint32_t r = AXI_OUT_REG(ch, AXI_OUT_LINK1);
        REG_WRITE(r, REG_READ(r) | 1u);
    }
}

static inline uint32_t IRAM_ATTR lcd_dma_int_raw(void)
{
    uint32_t ch = g_epd_diag.dma_ch;
    return ch < AXI_OUT_NCH ? REG_READ(AXI_OUT_REG(ch, AXI_OUT_INT_RAW)) : 0xffffffff;
}

/* Runs inside the misbehaving ISR: stop the DMA and mask the CPU interrupt line we are on,
 * so the task can run again, report, and tear the driver down. */
static void IRAM_ATTR storm_trip(void)
{
    if (g_epd_diag.tripped) return;
    g_epd_diag.tripped = 1;
    lcd_dma_stop();
    uint32_t mcause;
    __asm__ volatile ("csrr %0, mcause" : "=r"(mcause));
    uint32_t line = (mcause & 0xfff) - 16;          /* CLIC: external interrupt ids start at 16 */
    g_epd_diag.trip_cpu_int = line;
    if (line < 32) esp_cpu_intr_disable(1u << line);
    g_epd_diag.dma_int_raw = lcd_dma_int_raw();
    g_epd_diag.lcd_int_raw = REG_READ(LCDCAM_LC_DMA_INT_RAW_REG);
}

static inline void IRAM_ATTR pin_level(int pin, int level)
{
    if (pin < 32) REG_WRITE(level ? GPIO_OUT_W1TS_REG : GPIO_OUT_W1TC_REG, 1u << pin);
    else          REG_WRITE(level ? GPIO_OUT1_W1TS_REG : GPIO_OUT1_W1TC_REG, 1u << (pin - 32));
}

/* ---------------- CKV on MCPWM, synced to XLE ---------------- */
static esp_err_t ckv_init(void)
{
    esp_err_t ret = ESP_OK;
    mcpwm_timer_config_t tc = {
        .group_id = 0,
        .clk_src = MCPWM_TIMER_CLK_SRC_DEFAULT,
        .resolution_hz = CKV_TICK_HZ,
        .count_mode = MCPWM_TIMER_COUNT_MODE_UP_DOWN,
        .period_ticks = 2 * CKV_PEAK,
    };
    ESP_RETURN_ON_ERROR(mcpwm_new_timer(&tc, &s.timer), TAG, "ckv timer");
    mcpwm_operator_config_t oc = { .group_id = 0 };
    ESP_GOTO_ON_ERROR(mcpwm_new_operator(&oc, &s.oper), fail, TAG, "ckv operator");
    ESP_GOTO_ON_ERROR(mcpwm_operator_connect_timer(s.oper, s.timer), fail, TAG, "ckv connect");

    /* no shadow-update event: values load immediately (a synced timer may not see a zero for 6 ms) */
    mcpwm_comparator_config_t cc = { 0 };
    ESP_GOTO_ON_ERROR(mcpwm_new_comparator(s.oper, &cc, &s.cmp_rise), fail, TAG, "ckv cmp");
    ESP_GOTO_ON_ERROR(mcpwm_new_comparator(s.oper, &cc, &s.cmp_fall), fail, TAG, "ckv cmp");
    ESP_GOTO_ON_ERROR(mcpwm_comparator_set_compare_value(s.cmp_rise, CKV_PEAK - s.ckv_offset), fail, TAG, "cmp");
    ESP_GOTO_ON_ERROR(mcpwm_comparator_set_compare_value(s.cmp_fall, CKV_PEAK - s.ckv_offset - s.cfg.ckv_high_ticks), fail, TAG, "cmp");

    gpio_set_level(PIN_CKV, 0);
    mcpwm_generator_config_t gc = { .gen_gpio_num = PIN_CKV };
    ESP_GOTO_ON_ERROR(mcpwm_new_generator(s.oper, &gc, &s.gen), fail, TAG, "ckv generator");
    ESP_GOTO_ON_ERROR(mcpwm_generator_set_force_level(s.gen, 0, true), fail, TAG, "ckv force");   /* low until a frame */
    /* only count-down compare matches act; counting up (before the first XLE, after the frame) is silent */
    ESP_GOTO_ON_ERROR(mcpwm_generator_set_action_on_compare_event(s.gen,
        MCPWM_GEN_COMPARE_EVENT_ACTION(MCPWM_TIMER_DIRECTION_DOWN, s.cmp_rise, MCPWM_GEN_ACTION_HIGH)), fail, TAG, "act");
    ESP_GOTO_ON_ERROR(mcpwm_generator_set_action_on_compare_event(s.gen,
        MCPWM_GEN_COMPARE_EVENT_ACTION(MCPWM_TIMER_DIRECTION_DOWN, s.cmp_fall, MCPWM_GEN_ACTION_LOW)), fail, TAG, "act");

    /* XLE rising edge -> timer = peak, counting down. XLE stays an LCD output; this only taps its pad. */
    mcpwm_gpio_sync_src_config_t sc = { .group_id = 0, .gpio_num = PIN_XLE };
    ESP_GOTO_ON_ERROR(mcpwm_new_gpio_sync_src(&sc, &s.sync), fail, TAG, "xle sync");
    mcpwm_timer_sync_phase_config_t ph = { .sync_src = s.sync, .count_value = CKV_PEAK, .direction = MCPWM_TIMER_DIRECTION_DOWN };
    ESP_GOTO_ON_ERROR(mcpwm_timer_set_phase_on_sync(s.timer, &ph), fail, TAG, "phase");

    ESP_GOTO_ON_ERROR(mcpwm_timer_enable(s.timer), fail, TAG, "timer enable");
    s.timer_enabled = true;
    return ESP_OK;
fail:
    return ret;   /* epd_lcd_init's failure path frees whatever was created */
}

static void ckv_deinit(void)
{
    if (s.timer && s.timer_enabled) {
        mcpwm_timer_start_stop(s.timer, MCPWM_TIMER_STOP_EMPTY);
        mcpwm_timer_disable(s.timer);
        s.timer_enabled = false;
    }
    if (s.timer) {
        mcpwm_timer_sync_phase_config_t ph = { .sync_src = NULL };
        mcpwm_timer_set_phase_on_sync(s.timer, &ph);
    }
    if (s.sync) { mcpwm_del_sync_src(s.sync); s.sync = NULL; }
    if (s.gen) { mcpwm_del_generator(s.gen); s.gen = NULL; }
    if (s.cmp_rise) { mcpwm_del_comparator(s.cmp_rise); s.cmp_rise = NULL; }
    if (s.cmp_fall) { mcpwm_del_comparator(s.cmp_fall); s.cmp_fall = NULL; }
    if (s.oper) { mcpwm_del_operator(s.oper); s.oper = NULL; }
    if (s.timer) { mcpwm_del_timer(s.timer); s.timer = NULL; }
}

/* ---------------- LCD callbacks (ISR context) ---------------- */
/* VSYNC_END: on this chip it fires once the whole frame (incl. the blank lines) is out */
static bool IRAM_ATTR on_vsync(esp_lcd_panel_handle_t panel, const esp_lcd_rgb_panel_event_data_t *e, void *ctx)
{
    if (++g_epd_diag.vsync_isr > VSYNC_LIMIT) { storm_trip(); return false; }
    if (s.t_end) return false;
    if (s.timer) mcpwm_timer_start_stop(s.timer, MCPWM_TIMER_STOP_EMPTY);   /* last sync was one line ago: stops at 0 */
    s.t_end = esp_timer_get_time();
    BaseType_t woke = pdFALSE;
    xSemaphoreGiveFromISR(s.done, &woke);
    return woke == pdTRUE;
}

static bool IRAM_ATTR on_bounce_empty(esp_lcd_panel_handle_t panel, void *buf, int pos_px, int len_bytes, void *ctx)
{
    g_epd_diag.total_isr++;
    if (s.tail) {
        /* the frame's rows are all queued; this buffer only pads the DMA ring */
        uint32_t n = ++g_epd_diag.pad_fills;
        g_epd_diag.pad_us = (uint32_t)(esp_timer_get_time() - s.t_refresh);
        if (n == 2 && s.cfg.stop_dma_after_frame) {
            /* 2nd padding fill = DMA has finished reading the last real buffer into the LCD FIFO */
            lcd_dma_stop();
            g_epd_diag.dma_stops++;
        }
        if (n > PAD_FILL_LIMIT) {
            g_epd_diag.trip_us = (uint32_t)(esp_timer_get_time() - s.t_refresh);
            storm_trip();
        }
    } else if (++g_epd_diag.fills > (uint32_t)(s.cfg.height / ROWS_PER_BB + 8)) {
        storm_trip();                            /* more fills than a frame has buffers */
    }
    uint32_t c0 = esp_cpu_get_cycle_count();
    bool woke = false;
    uint8_t *p = buf;
    int y = pos_px / s.row_bytes;
    for (int i = 0; i < len_bytes / s.row_bytes; i++, y++, p += s.row_bytes) {
        if (s.tail || !s.cb || y >= s.cfg.height) {
            memset(p, 0, s.row_bytes);
        } else {
            woke |= s.cb(s.cb_ctx, y, p);
            s.rows_filled++;
        }
    }
    uint32_t dc = esp_cpu_get_cycle_count() - c0;
    if (dc > s.max_fill_cycles) s.max_fill_cycles = dc;
    return woke;
}

/* the last bounce buffer of the frame has been filled; later fills are padding */
static bool IRAM_ATTR on_frame_complete(esp_lcd_panel_handle_t panel, const esp_lcd_rgb_panel_event_data_t *e, void *ctx)
{
    g_epd_diag.frame_done++;
    s.tail = true;
    return false;
}

/* ---------------- public API ---------------- */
uint32_t epd_lcd_row_us_x10(void) { return s.row_ticks; }

void epd_lcd_set_oe_mode(bool xoe, bool mode)
{
    pin_level(PIN_XOE, xoe);
    pin_level(PIN_MODE, mode);
}

static void bus_idle(void)
{
    /* stock idle levels: data/XCL/XLE/CKV/XOE/MODE low, XSTL/SPV high */
    const int lo[] = { 8, 9, 10, 11, 12, 13, 14, 15, PIN_XCL, PIN_XLE, PIN_CKV, PIN_XOE, PIN_MODE };
    const int hi[] = { PIN_XSTL, PIN_SPV };
    for (int i = 0; i < sizeof(lo) / sizeof(lo[0]); i++) {
        gpio_hold_dis(lo[i]);
        esp_rom_gpio_connect_out_signal(lo[i], SIG_GPIO_OUT_IDX, false, false);
        gpio_set_level(lo[i], 0);
        gpio_set_direction(lo[i], GPIO_MODE_INPUT_OUTPUT);
    }
    for (int i = 0; i < sizeof(hi) / sizeof(hi[0]); i++) {
        gpio_hold_dis(hi[i]);
        esp_rom_gpio_connect_out_signal(hi[i], SIG_GPIO_OUT_IDX, false, false);
        gpio_set_level(hi[i], 1);
        gpio_set_direction(hi[i], GPIO_MODE_INPUT_OUTPUT);
    }
}

esp_err_t epd_lcd_init(const epd_lcd_config_t *cfg)
{
    ESP_RETURN_ON_FALSE(!s.inited, ESP_ERR_INVALID_STATE, TAG, "already initialised");
    memset(&s, 0, sizeof(s));
    s.cfg = *cfg;
    s.row_bytes = cfg->width_px / 4;
    int hbp = 4;
    int hfp = cfg->line_cycles - cfg->le_cycles - hbp - s.row_bytes;
    ESP_RETURN_ON_FALSE(hfp >= 2, ESP_ERR_INVALID_ARG, TAG, "line_cycles too short (front porch %d)", hfp);
    ESP_RETURN_ON_FALSE(cfg->height % ROWS_PER_BB == 0, ESP_ERR_INVALID_ARG, TAG, "height must be a multiple of %d", ROWS_PER_BB);
    ESP_RETURN_ON_FALSE(cfg->spv_lines >= 0 && cfg->spv_lines <= 3, ESP_ERR_INVALID_ARG, TAG, "spv_lines 0..3");
    ESP_RETURN_ON_FALSE(cfg->ckv_extra >= 1, ESP_ERR_INVALID_ARG, TAG, "ckv_extra must be >= 1");
    uint64_t t = (uint64_t)cfg->line_cycles * CKV_TICK_HZ;
    ESP_RETURN_ON_FALSE(t % cfg->pclk_hz == 0, ESP_ERR_INVALID_ARG, TAG, "line period is not a whole number of 0.1 us");
    s.row_ticks = t / cfg->pclk_hz;
    s.ckv_offset = cfg->ckv_offset_ticks ? cfg->ckv_offset_ticks : s.row_ticks - cfg->ckv_high_ticks - CKV_END_MARGIN;
    ESP_RETURN_ON_FALSE(cfg->ckv_high_ticks > 0 && s.ckv_offset > 0 &&
                        s.ckv_offset + cfg->ckv_high_ticks < s.row_ticks, ESP_ERR_INVALID_ARG, TAG,
                        "CKV pulse (offset %d + high %d) must end inside the line (%d)", s.ckv_offset, cfg->ckv_high_ticks, s.row_ticks);

    s.done = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(s.done, ESP_ERR_NO_MEM, TAG, "no mem");

    bus_idle();

    esp_lcd_rgb_panel_config_t pc = {
        .clk_src = LCD_CLK_SRC_PLL160M,
        .timings = {
            .pclk_hz = cfg->pclk_hz,
            .h_res = s.row_bytes,               /* one GRAY8 "pixel" = one bus byte = 4 e-ink pixels */
            .v_res = cfg->height,
            .hsync_pulse_width = cfg->le_cycles,
            .hsync_back_porch = hbp,
            .hsync_front_porch = hfp,
            .vsync_pulse_width = cfg->stock_start ? 1 : SPV_LINES(cfg),   /* SPV low for the first line(s) */
            .vsync_back_porch = cfg->stock_start ? V8_BLANK - 1 : 0,     /* v8: blank lines before row 0 */
            .vsync_front_porch = cfg->ckv_extra,/* blank lines -> extra CKV pulses after the last row */
            .flags = { .hsync_idle_low = 1, .vsync_idle_low = 0, .de_idle_high = 1,
                       .pclk_active_neg = 0, .pclk_idle_high = 0 },
        },
        .data_width = 8,
        .in_color_format = LCD_COLOR_FMT_GRAY8,
        .bounce_buffer_size_px = ROWS_PER_BB * s.row_bytes,
        .hsync_gpio_num = PIN_XLE,
        .vsync_gpio_num = cfg->stock_start ? -1 : PIN_SPV,   /* v8: SPV is a plain GPIO, as stock */
        .de_gpio_num = PIN_XSTL,
        .pclk_gpio_num = PIN_XCL,
        .disp_gpio_num = -1,
        .data_gpio_nums = { 8, 9, 10, 11, 12, 13, 14, 15 },
        .flags = { .refresh_on_demand = 1, .no_fb = 1 },
    };
    esp_err_t ret = esp_lcd_new_rgb_panel(&pc, &s.panel);
    ESP_GOTO_ON_ERROR(ret, fail, TAG, "rgb panel create failed");
    esp_lcd_rgb_panel_event_callbacks_t cbs = {
        .on_vsync = on_vsync,
        .on_bounce_empty = on_bounce_empty,
        .on_frame_buf_complete = on_frame_complete,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_rgb_panel_register_event_callbacks(s.panel, &cbs, NULL), fail, TAG, "callbacks");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_reset(s.panel), fail, TAG, "reset");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(s.panel), fail, TAG, "init");

    int ch = find_lcd_dma_channel();
    g_epd_diag.dma_ch = ch >= 0 ? (uint32_t)ch : 0xff;
    g_epd_diag.tripped = 0;
    ESP_LOGI(TAG, "LCD DMA: AXI out channel %d%s", ch, ch < 0 ? " (NOT found: DMA stop and storm stop unavailable)" : "");
    if (cfg->stop_dma_after_frame && ch < 0) { ret = ESP_ERR_NOT_FOUND; goto fail; }

    if (cfg->stock_start) {
        ckv_rmt_init();
        lcd_ll_enable_output_hsync_in_porch_region(&LCD_CAM, false);   /* stock: no XLE in blank lines */
    } else {
        ESP_GOTO_ON_ERROR(ckv_init(), fail, TAG, "CKV timer");
    }

    /* keep pad inputs on so bus signals can be observed (PCNT probes, MCPWM sync on XLE) */
    const int obs[] = { PIN_XCL, PIN_XLE, PIN_XSTL, PIN_SPV, PIN_CKV };
    for (int i = 0; i < sizeof(obs) / sizeof(obs[0]); i++) gpio_input_enable(obs[i]);

    s.inited = true;
    s.mux = (portMUX_TYPE)portMUX_INITIALIZER_UNLOCKED;
    s.lcd_delay_us = cfg->lcd_delay_us >= 0 ? cfg->lcd_delay_us : cfg->ckv_high_ticks / 10;
    /* default: V8_BLANK lines - (3 CKV periods + 16.15 us) = latch mid CKV-low of pulse 4, as stock */
    s.ckv_lead_ns = cfg->ckv_lead_ns > 0 ? cfg->ckv_lead_ns
                  : (int)(V8_BLANK * s.row_ticks * 100 - (3 * s.row_ticks * 100 + 16150));
    if (cfg->stock_start)
        ESP_LOGW(TAG, "v8 stock frame start: SPV GPIO, CKV = RMT ch%d free-running %lu pulses (%d.%d us high / %d.%d us low), "
                 "LCD start (%d blank lines) -> %d ns -> SPV low + CKV -> %d us -> SPV high; no XLE in blank lines",
                 CKV_RMT_CH, (unsigned long)(cfg->height + 5), cfg->ckv_high_ticks / 10, cfg->ckv_high_ticks % 10,
                 (s.row_ticks - cfg->ckv_high_ticks) / 10, (s.row_ticks - cfg->ckv_high_ticks) % 10,
                 V8_BLANK, s.ckv_lead_ns, (s.row_ticks + 9) / 10);
    ESP_LOGI(TAG, "ready: pclk %lu Hz, line %d clocks = %d.%d us (XLE %d, data %d, porch %d+%d), "
             "frame %d lines; CKV %d.%d us high, rising %d.%d us after XLE",
             (unsigned long)cfg->pclk_hz, cfg->line_cycles, s.row_ticks / 10, s.row_ticks % 10,
             cfg->le_cycles, s.row_bytes, hbp, hfp, LEAD_LINES(cfg) + cfg->height + cfg->ckv_extra,
             cfg->ckv_high_ticks / 10, cfg->ckv_high_ticks % 10, s.ckv_offset / 10, s.ckv_offset % 10);
    return ESP_OK;
fail:
    ckv_deinit();
    ckv_rmt_deinit();
    if (s.panel) { esp_lcd_panel_del(s.panel); s.panel = NULL; }
    vSemaphoreDelete(s.done);
    bus_idle();
    return ret;
}

void epd_lcd_deinit(void)
{
    if (!s.inited) return;
    ckv_deinit();
    ckv_rmt_deinit();
    esp_lcd_panel_del(s.panel);
    s.panel = NULL;
    vSemaphoreDelete(s.done);
    bus_idle();
    s.inited = false;
}

esp_err_t epd_lcd_draw_frame(epd_lcd_line_cb_t cb, void *ctx, epd_lcd_frame_stats_t *st)
{
    ESP_RETURN_ON_FALSE(s.inited, ESP_ERR_INVALID_STATE, TAG, "not initialised");
    ESP_RETURN_ON_FALSE(!g_epd_diag.tripped, ESP_ERR_INVALID_STATE, TAG, "storm guard fired: deinit first");
    g_epd_diag.frame_no++;
    g_epd_diag.vsync_isr = g_epd_diag.fills = g_epd_diag.pad_fills = 0;
    g_epd_diag.frame_done = g_epd_diag.dma_stops = 0;
    g_epd_diag.trip_us = g_epd_diag.pad_us = 0;
    s.cb = cb; s.cb_ctx = ctx;
    s.tail = false;
    s.t_end = 0;
    s.rows_filled = 0;
    s.max_fill_cycles = 0;
    xSemaphoreTake(s.done, 0);

    if (s.cfg.drive_oe_mode) { pin_level(PIN_MODE, 1); pin_level(PIN_XOE, 1); }
    esp_err_t err = ESP_OK;
    if (s.cfg.stock_start) {
        /* Stock order is SPV/CKV first, LCD start 32 us later, first latch 2 blank lines after that
         * (= in CKV low of the 4th pulse, ~66.6-67.6 us after the first CKV rise). IDF's LCD start
         * (reset, DMA reset, 8-row prefill, start) takes ~76 us and varies by a few us, so here the
         * LCD starts FIRST, with V8_BLANK blank lines before row 0, and SPV/CKV start a fixed,
         * cycle-counted ckv_lead_ns after IDF's start call returns. Same relative timing as stock. */
        lcd_ll_enable_output_hsync_in_porch_region(&LCD_CAM, false);
        ckv_rmt_arm(s.cfg.height + 5);
        const uint32_t mhz = (uint32_t)(esp_clk_cpu_freq() / 1000000);
        const uint32_t lead = (uint32_t)s.ckv_lead_ns * mhz / 1000;
        const uint32_t spv_low = (uint32_t)((s.row_ticks + 9) / 10) * mhz;     /* stock: 17 us */
        portENTER_CRITICAL(&s.mux);
        s.t_refresh = esp_timer_get_time();
        err = esp_lcd_rgb_panel_refresh(s.panel);
        uint32_t t0 = esp_cpu_get_cycle_count();
        while (esp_cpu_get_cycle_count() - t0 < lead) { }
        pin_level(PIN_SPV, 0);
        ckv_rmt_start(s.cfg.height + 5);
        uint32_t t1 = esp_cpu_get_cycle_count();
        while (esp_cpu_get_cycle_count() - t1 < spv_low) { }
        pin_level(PIN_SPV, 1);
        portEXIT_CRITICAL(&s.mux);
    } else {
        /* arm CKV: timer from 0 counting up (silent until the first XLE), then release the output */
        err = mcpwm_timer_start_stop(s.timer, MCPWM_TIMER_START_NO_STOP);
        if (err == ESP_OK) err = mcpwm_generator_set_force_level(s.gen, -1, true);
        s.t_refresh = esp_timer_get_time();
        if (err == ESP_OK) err = esp_lcd_rgb_panel_refresh(s.panel);
    }

    uint32_t frame_ms = (uint32_t)((1 + LEAD_LINES(&s.cfg) + s.cfg.height + s.cfg.ckv_extra) * (uint64_t)s.row_ticks / 10000) + 50;
    bool got = (err == ESP_OK) && xSemaphoreTake(s.done, pdMS_TO_TICKS(frame_ms)) == pdTRUE;
    if (s.cfg.stock_start) {
        if (!got) { rmt_ll_tx_stop(&RMT, CKV_RMT_CH); pin_level(PIN_SPV, 1); }
    } else {
        if (!got) mcpwm_timer_start_stop(s.timer, MCPWM_TIMER_STOP_EMPTY);
        mcpwm_generator_set_force_level(s.gen, 0, true);          /* CKV low between frames */
    }
    if (s.cfg.drive_oe_mode) { pin_level(PIN_XOE, 0); pin_level(PIN_MODE, 0); }

    if (st) {
        st->frame_us = s.t_end ? (uint32_t)(s.t_end - s.t_refresh) : 0;
        st->rows_filled = s.rows_filled;
        st->max_fill_us = s.max_fill_cycles / (esp_clk_cpu_freq() / 1000000);
        st->frame_end = got;
        st->storm = g_epd_diag.tripped;
    }
    if (!g_epd_diag.tripped) {
        g_epd_diag.dma_int_raw = lcd_dma_int_raw();
        g_epd_diag.lcd_int_raw = REG_READ(LCDCAM_LC_DMA_INT_RAW_REG);
    }
    s.cb = NULL;
    if (g_epd_diag.tripped) return ESP_ERR_INVALID_STATE;
    if (err != ESP_OK) return err;
    if (!got) return ESP_ERR_TIMEOUT;
    return ESP_OK;
}
