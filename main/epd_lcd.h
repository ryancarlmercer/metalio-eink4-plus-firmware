/*
 * E-ink panel bus driver for the Metalio E-Ink4 Plus (ESP32-S31), LCD_CAM + DMA.
 *
 * Signal mapping (same as the stock firmware's epdiy port):
 *   D0..D7 (GPIO8..15)  <- LCD_CAM RGB data, one byte = 4 pixels x 2-bit drive code
 *   XCL   (GPIO16)      <- LCD pixel clock (source driver shift clock)
 *   XLE   (GPIO17)      <- LCD HSYNC        (source driver latch, active high)
 *   XSTL  (GPIO4)       <- LCD DE           (source driver start, active low)
 *   CKV   (GPIO40)      <- MCPWM generator  (gate driver clock, one pulse per LCD line)
 *   SPV   (GPIO35)      <- LCD VSYNC        (gate driver start pulse, active low, first line)
 *
 * Gate timing is locked in hardware: every XLE rising edge syncs an MCPWM timer, which
 * raises CKV ckv_offset after the latch and drops it ckv_high later. SPV is the LCD's own
 * VSYNC, low for exactly the first line of the frame, so the first CKV rise samples it low.
 *   XOE   (GPIO18), MODE (GPIO19) <- GPIO   (source output enable / gate mode)
 *
 * This only clocks rows out. It never touches the panel power (TPS65185); the caller
 * owns power sequencing. With panel power off, nothing on the screen can change.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    uint32_t pclk_hz;        /* pixel clock; stock firmware uses 20 MHz */
    int      width_px;       /* 1216 */
    int      height;         /* 684 rows */
    int      line_cycles;    /* total pixel clocks per row incl. porches (row period) */
    int      le_cycles;      /* XLE (latch) pulse width, pixel clocks */
    int      ckv_high_ticks; /* CKV high time in 0.1 us */
    int      ckv_offset_ticks; /* XLE rise -> CKV rise in 0.1 us; 0 = auto: end 0.5 us before the next XLE */
    int      ckv_extra;      /* extra lines (and CKV pulses) after the last row */
    int      spv_lines;      /* SPV (VSYNC) low for this many lines at the frame start; 0 = 1 */
    /* v8: copy of the stock (epdiy) frame start instead of the XLE-locked gate path:
     * SPV is a plain GPIO, CKV is RMT channel 1 free-running (high ckv_high_ticks, low the rest of
     * the line) for height+5 pulses. SPV low -> CKV start -> 17 us -> SPV high -> 15 us -> LCD start.
     * No XLE in the blank lines (stock hs_blank_en = 0). Frame = 1 + (spv_lines-1) + height + ckv_extra. */
    bool     stock_start;
    int      lcd_delay_us;   /* unused (v8 now starts the LCD first); keep -1 */
    int      ckv_lead_ns;    /* v8: LCD start call returned -> SPV low + CKV start; 0 = computed default */
    bool     drive_oe_mode;  /* raise XOE+MODE during a frame (false = keep both low) */
    /* Stop the bounce-buffer DMA once the last row is in the LCD FIFO (the bounce chain is
     * circular). The bench showed the DMA idles by itself; this just makes it explicit. */
    bool     stop_dma_after_frame;
} epd_lcd_config_t;

#define EPD_LCD_DEFAULT_CONFIG() {          \
    .pclk_hz = 20000000, .width_px = 1216,  \
    .height = 684, .line_cycles = 320,      \
    .le_cycles = 4, .ckv_high_ticks = 60,   \
    .ckv_offset_ticks = 0, .ckv_extra = 4,  \
    .drive_oe_mode = true,  \
    .stop_dma_after_frame = true,           \
}

/* v3: stock firmware's timing, read live from the running stock driver (2026-12-21):
 *   line 338 clocks = 16.9 us (304 data + XLE 9 + porch 4 + 21 after the data),
 *   CKV LOW for ~1 us around each latch and HIGH for the rest of the line (stock: 15.9 us high,
 *   1.0 us low). Here: CKV rises 1.0 us after XLE and falls 0.2 us before the next XLE
 *   (15.7 us high, 1.2 us low; two ticks of margin so a sync landing one 0.1 us tick early
 *   cannot skip the falling edge), so every latch lands while CKV is low.
 *   Stock frames are 1 + 684 + 1 lines; one more blank line here so the last row's CKV pulse
 *   finishes before the frame-end interrupt stops the timer. Unlike stock, XLE also pulses in
 *   the blank lines: CKV is generated from XLE, and the SPV line needs its CKV pulse. */
#define EPD_LCD_STOCK_CONFIG() {            \
    .pclk_hz = 20000000, .width_px = 1216,  \
    .height = 684, .line_cycles = 338,      \
    .le_cycles = 9, .ckv_high_ticks = 157,  \
    .ckv_offset_ticks = 10, .ckv_extra = 2, \
    .drive_oe_mode = true,                  \
    .stop_dma_after_frame = true,           \
}

/* v6: stock timing, SPV low for TWO lines. Stock holds SPV low across a whole CKV cycle with
 * >= ~1 us margin on every CKV edge; with one line, SPV rose only ~0.2 us after the CKV fall.
 * Two lines put two CKV rises and two falls inside the window, the first fall 16+ us before SPV rises. */
#define EPD_LCD_V6_CONFIG() {              \
    .pclk_hz = 20000000, .width_px = 1216,  \
    .height = 684, .line_cycles = 338,      \
    .le_cycles = 9, .ckv_high_ticks = 157,  \
    .ckv_offset_ticks = 10, .ckv_extra = 2, \
    .spv_lines = 2,                         \
    .drive_oe_mode = true,                  \
    .stop_dma_after_frame = true,           \
}

/* v8: stock's frame-start mechanism with stock's exact CKV pulse (15.9 us high / 1.0 us low) and
 * stock's LCD vertical timing (vsync 1 + back porch 1 + 684 + front porch 1 = 687 lines). */
#define EPD_LCD_V8_CONFIG() {              \
    .pclk_hz = 20000000, .width_px = 1216,  \
    .height = 684, .line_cycles = 338,      \
    .le_cycles = 9, .ckv_high_ticks = 159,  \
    .ckv_offset_ticks = 5, .ckv_extra = 1,  \
    .spv_lines = 2, .stock_start = true,    \
    .lcd_delay_us = -1,                     \
    .ckv_lead_ns = 21025,  /* v8 check: all 684 latches in CKV low for 20650..21400 ns */ \
    .drive_oe_mode = true,                  \
    .stop_dma_after_frame = true,           \
}
uint32_t  epd_lcd_ckv_pulses(void);   /* v8: CKV pulses started per frame (height + 5) */
void      epd_lcd_rmt_dump(const char *when);
int       epd_lcd_rmt_try(int variant);
void      epd_lcd_rmt_try_regs(int variant, uint32_t out[5]); /* conf0 before, conf0/status/tx_lim/int_raw after */           /* v8 check: start CKV one way (0-5), count rises */   /* v8: log the CKV RMT channel registers */
void      epd_lcd_set_lcd_delay_us(int us);
void      epd_lcd_set_ckv_lead_ns(int ns);         /* v8: change the LCD-start -> CKV-start lead (check sweeps) */
int       epd_lcd_get_ckv_lead_ns(void);   /* v8: change the SPV-high -> LCD-start delay (check sweeps) */

/* Diagnostics, all 32-bit so a debugger can read the struct while the chip runs
 * (symbol g_epd_diag; word offsets are listed in regcompare/live-monitor.cfg). */
typedef struct {
    volatile uint32_t magic;          /* 0  0xEBD1A600 | stage */
    volatile uint32_t frame_no;       /* 1  frames started since boot */
    volatile uint32_t vsync_isr;      /* 2  on_vsync calls this frame */
    volatile uint32_t fills;          /* 3  bounce fills this frame (real rows) */
    volatile uint32_t pad_fills;      /* 4  bounce fills after the frame's last row */
    volatile uint32_t frame_done;     /* 5  on_frame_buf_complete calls this frame */
    volatile uint32_t dma_stops;      /* 6  DMA stopped after the frame (fix active) */
    volatile uint32_t tripped;        /* 7  storm guard fired (1) */
    volatile uint32_t trip_cpu_int;   /* 8  CPU interrupt line the guard disabled */
    volatile uint32_t trip_us;        /* 9  time from frame start to the trip */
    volatile uint32_t pad_us;         /* 10 time from frame start to the last padding fill */
    volatile uint32_t dma_ch;         /* 11 AXI-DMA out channel used by the LCD (0xff unknown) */
    volatile uint32_t dma_int_raw;    /* 12 DMA int raw at the trip / after the frame */
    volatile uint32_t lcd_int_raw;    /* 13 LCD int raw at the trip / after the frame */
    volatile uint32_t total_isr;      /* 14 all fills since boot (keeps counting in a storm) */
} epd_lcd_diag_t;
extern epd_lcd_diag_t g_epd_diag;

/* Fills one row (width_px/4 bytes) for row y. Runs in an ISR: must be IRAM_ATTR and fast
 * (the whole frame has ~64 us per 4 rows). Return true if a task was woken. */
typedef bool (*epd_lcd_line_cb_t)(void *ctx, int y, uint8_t *line);

typedef struct {
    uint32_t frame_us;       /* refresh call -> LCD frame-end interrupt (VSYNC_END) */
    uint32_t rows_filled;    /* rows handed to the DMA by the line callback */
    uint32_t max_fill_us;    /* longest bounce-buffer fill (budget: 4 rows) */
    bool     frame_end;      /* the frame-end interrupt came and stopped the CKV timer */
    bool     storm;          /* the interrupt-storm guard fired; the driver must be deinit'ed */
} epd_lcd_frame_stats_t;

esp_err_t epd_lcd_init(const epd_lcd_config_t *cfg);
void      epd_lcd_deinit(void);
uint32_t  epd_lcd_row_us_x10(void);   /* row period in 0.1 us */

/* Set XOE and MODE directly (GPIO). With drive_oe_mode = false the caller owns them, e.g. to hold
 * both high across a whole update as the stock firmware does. Safe to call before init / after
 * deinit (the pins are plain GPIO outputs then too). */
void      epd_lcd_set_oe_mode(bool xoe, bool mode);

/* Draw one frame, blocking. cb fills each row; NULL sends all-zero rows (no drive). */
esp_err_t epd_lcd_draw_frame(epd_lcd_line_cb_t cb, void *ctx, epd_lcd_frame_stats_t *stats);
