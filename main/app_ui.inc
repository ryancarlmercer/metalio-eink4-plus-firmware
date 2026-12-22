/*
 * Firmware skeleton (included by powered.c when POWERED_APP is defined; reuses its power, I2C,
 * watchdog, BORDER and boot-slot helpers). Built on the v8 driver.
 *
 *   - Framebuffer: 2 bits per pixel, 4 levels (white, light grey, dark grey, black), stored in the
 *     panel's own row format (684 rows x 304 bytes), split in two halves so neither allocation is
 *     over ~104 KB. Drawing uses portrait coordinates: px 0..683 left -> right, py 0..1215 top -> bottom
 *     (panel row = 683 - px, panel x = py; the pixel at py%4 == k sits in bits 7-2k..6-2k).
 *   - Update: full clear (lighten 15, darken 15, lighten 20) then the image, darkened per level for
 *     0 / 2 / 4 / 10 frames (calibration 2026-12-22), via a 256-entry table per frame. ~0.75 s of drive.
 *   - Buttons: TCA9555 port 1: P10 VOL+, P11 VOL-, P17 POWER (pin map). Polarity is learned from the
 *     idle level at start-up; raw changes are logged.
 *   - Menu: Boot stock firmware / Grey levels / About. Any reset boots stock (boot slot set at start);
 *     after 5 minutes with no button the app returns to stock by itself.
 */
#include "esp_chip_info.h"
#include <unistd.h>
#include <errno.h>
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/sdmmc_host.h"
#include "esp_image_format.h"
#if defined(POWERED_PARTIAL) || defined(POWERED_PORDER)
#pragma GCC diagnostic ignored "-Wunused-function"   /* menu screens unused by the test */
#endif

#define APP_IDLE_TO_STOCK_S  300
#define APP_CLR_L1  15
#define APP_CLR_D   15
#define APP_CLR_L2  20
#define APP_DRAW    10
#define APP_FILL_LIMIT_US 40

#define BTN_UP     (1 << 0)            /* TCA P10 */
#define BTN_DOWN   (1 << 1)            /* TCA P11 */
#define BTN_SELECT (1 << 7)            /* TCA P17 */
#define BTN_ALL    (BTN_UP | BTN_DOWN | BTN_SELECT)

enum { L_WHITE = 0, L_LIGHT = 1, L_DARK = 2, L_BLACK = 3 };
static const int s_level_frames[4] = { 0, 2, 4, 10 };

/* ---------------- framebuffer ---------------- */
static uint8_t *s_fb_half[2];
static uint8_t *s_fbrow[HEIGHT];
static DRAM_ATTR uint8_t s_lut[APP_DRAW][256];

static esp_err_t fb_alloc(void)
{
    ESP_LOGI(TAG, "heap before framebuffer: free %u, largest block %u bytes",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    const int half = HEIGHT / 2;
    for (int h = 0; h < 2; h++) {
        s_fb_half[h] = heap_caps_malloc(half * ROW_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!s_fb_half[h]) { ESP_LOGE(TAG, "framebuffer: out of memory"); return ESP_ERR_NO_MEM; }
        for (int y = 0; y < half; y++) s_fbrow[h * half + y] = s_fb_half[h] + y * ROW_BYTES;
    }
    for (int g = 0; g < APP_DRAW; g++)
        for (int v = 0; v < 256; v++) {
            uint8_t o = 0;
            for (int k = 0; k < 4; k++) if (g < s_level_frames[(v >> (2 * k)) & 3]) o |= (uint8_t)(1u << (2 * k));
            s_lut[g][v] = o;
        }
    return ESP_OK;
}
static void fb_fill(int level)
{
    uint8_t v = (uint8_t)(level * 0x55);
    for (int y = 0; y < HEIGHT; y++) memset(s_fbrow[y], v, ROW_BYTES);
}
/* bit slot of the pixel at py%4: MIRRORED, the pixel at py%4 == k goes in bits 7-2k..6-2k
 * (pixel-order test 2026-12-22: band 2 was the sharp one) */
static uint8_t s_pslot[4] = { 3, 2, 1, 0 };
static inline void fb_px(int px, int py, int level)
{
    if ((unsigned)px >= HEIGHT || (unsigned)py >= WIDTH) return;
    uint8_t *b = s_fbrow[HEIGHT - 1 - px] + (py >> 2);
    int sh = 2 * s_pslot[py & 3];
    *b = (uint8_t)((*b & ~(3u << sh)) | ((unsigned)level << sh));
}
static void fb_rect(int x, int y, int w, int h, int level)
{
    for (int px = x; px < x + w; px++)
        for (int py = y; py < y + h; py++) fb_px(px, py, level);
}
static void fb_frame(int x, int y, int w, int h, int t, int level)
{
    fb_rect(x, y, w, t, level); fb_rect(x, y + h - t, w, t, level);
    fb_rect(x, y, t, h, level); fb_rect(x + w - t, y, t, h, level);
}

/* ---------------- 5x7 font (bit 4 = left column) ---------------- */
static const char s_glyph_chars[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:/>%(),+";
static const uint8_t s_glyphs[][7] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* space */
    {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, /* A B */
    {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, {0x1E,0x11,0x11,0x11,0x11,0x11,0x1E}, /* C D */
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, /* E F */
    {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, /* G H */
    {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, /* I J */
    {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, /* K L */
    {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, {0x11,0x11,0x19,0x15,0x13,0x11,0x11}, /* M N */
    {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, /* O P */
    {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, /* Q R */
    {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, /* S T */
    {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, /* U V */
    {0x11,0x11,0x11,0x15,0x15,0x15,0x0A}, {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, /* W X */
    {0x11,0x11,0x11,0x0A,0x04,0x04,0x04}, {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, /* Y Z */
    {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, /* 0 1 */
    {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}, {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}, /* 2 3 */
    {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, /* 4 5 */
    {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, /* 6 7 */
    {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, /* 8 9 */
    {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}, {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}, /* . - */
    {0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00}, {0x00,0x01,0x02,0x04,0x08,0x10,0x00}, /* : / */
    {0x08,0x04,0x02,0x01,0x02,0x04,0x08}, {0x18,0x19,0x02,0x04,0x08,0x13,0x03}, /* > % */
    {0x02,0x04,0x08,0x08,0x08,0x04,0x02}, {0x08,0x04,0x02,0x02,0x02,0x04,0x08}, /* ( ) */
    {0x00,0x00,0x00,0x00,0x0C,0x04,0x08}, {0x00,0x04,0x04,0x1F,0x04,0x04,0x00}, /* , + */
};
static int text_width(const char *s, int scale) { int n = (int)strlen(s); return n ? (n * 6 - 1) * scale : 0; }
static void fb_text(int x, int y, const char *s, int scale, int level)
{
    for (; *s; s++, x += 6 * scale) {
        char c = *s;
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        const char *at = strchr(s_glyph_chars, c);
        if (!at || !c) continue;
        const uint8_t *g = s_glyphs[at - s_glyph_chars];
        for (int r = 0; r < 7; r++)
            for (int col = 0; col < 5; col++)
                if (g[r] & (0x10 >> col)) fb_rect(x + col * scale, y + r * scale, scale, scale, level);
    }
}
static void fb_text_c(int y, const char *s, int scale, int level) { fb_text((HEIGHT - text_width(s, scale)) / 2, y, s, scale, level); }

/* ---------------- display update ---------------- */
/* ctx: -1 = lighten all, -2 = darken all, 0..APP_DRAW-1 = image frame */
static bool IRAM_ATTR app_row(void *ctx, int y, uint8_t *line)
{
    const int m = (int)(intptr_t)ctx;
    uint32_t *d = (uint32_t *)line;
    if (m < 0) {
        const uint32_t v = m == -1 ? 0xAAAAAAAAu : 0x55555555u;
        for (int i = 0; i < ROW_BYTES / 4; i++) d[i] = v;
        return false;
    }
    const uint8_t *src = s_fbrow[y], *lut = s_lut[m];
    for (int i = 0; i < ROW_BYTES; i += 4)
        d[i >> 2] = (uint32_t)lut[src[i]] | (uint32_t)lut[src[i + 1]] << 8 | (uint32_t)lut[src[i + 2]] << 16 | (uint32_t)lut[src[i + 3]] << 24;
    return false;
}
static uint32_t s_expect_us;
static int s_updates;
static int s_partials, s_partials_since_full;

static uint32_t s_fill_limit_us = APP_FILL_LIMIT_US;
static esp_err_t frame_checked_cb(epd_lcd_line_cb_t cb, int mode, uint32_t *worst_fill)
{
    epd_lcd_frame_stats_t st = { 0 };
    esp_err_t err = epd_lcd_draw_frame(cb, (void *)(intptr_t)mode, &st);
    if (err != ESP_OK) return err;
    if (st.rows_filled != HEIGHT || st.max_fill_us > s_fill_limit_us) {
        ESP_LOGE(TAG, "frame (mode %d): rows filled %lu/%d, slowest fill %lu us", mode, (unsigned long)st.rows_filled, HEIGHT, (unsigned long)st.max_fill_us);
        return ESP_ERR_INVALID_STATE;
    }
    if (st.frame_us > s_expect_us * 105 / 100) { ESP_LOGE(TAG, "frame too slow: %lu us", (unsigned long)st.frame_us); return ESP_ERR_TIMEOUT; }
    if (st.max_fill_us > *worst_fill) *worst_fill = st.max_fill_us;
    return ESP_OK;
}
static esp_err_t frame_checked(int mode, uint32_t *worst_fill) { return frame_checked_cb(app_row, mode, worst_fill); }
static esp_err_t display_update(void)
{
    int64_t t0 = esp_timer_get_time();
    uint32_t worst_fill = 0;
    epd_lcd_set_oe_mode(true, false);                      /* stock order: XOE, power, MODE */
    esp_err_t err = power_on();
    if (err == ESP_OK) {
        epd_lcd_set_oe_mode(true, true);
        static const struct { int mode, n; } seq[] = {
            { -1, APP_CLR_L1 }, { -2, APP_CLR_D }, { -1, APP_CLR_L2 },
        };
        int f = 0;
        for (size_t p = 0; p < sizeof(seq) / sizeof(seq[0]) && err == ESP_OK; p++)
            for (int i = 0; i < seq[p].n && err == ESP_OK; i++, f++) {
                hw_wdt_feed();
                err = frame_checked(seq[p].mode, &worst_fill);
                if (err == ESP_OK && f % 5 == 4 && !power_still_good()) err = ESP_FAIL;
            }
        for (int g = 0; g < APP_DRAW && err == ESP_OK; g++, f++) {
            hw_wdt_feed();
            err = frame_checked(g, &worst_fill);
            if (err == ESP_OK && f % 5 == 4 && !power_still_good()) err = ESP_FAIL;
        }
        for (int i = 0; i < NEUTRAL_FRAMES && err == ESP_OK; i++) {
            epd_lcd_frame_stats_t st = { 0 };
            err = epd_lcd_draw_frame(NULL, NULL, &st);
        }
    }
    epd_lcd_set_oe_mode(false, false);
    power_off();
    s_updates++;
    s_partials_since_full = 0;
    ESP_LOGW(TAG, "update %d: %s, %lld ms in all, slowest 4-row fill %lu us", s_updates, esp_err_to_name(err),
             (esp_timer_get_time() - t0) / 1000, (unsigned long)worst_fill);
    return err;
}

/* ---------------- partial update (white-first, method B of the 2026-12-22 ghosting test) ----------------
 * pu_begin(rect) saves the current image of a rectangle; the caller then draws the new image; pu_update()
 * drives only pixels in that rectangle that changed: lighten PU_LC frames, then darken to the new level.
 * Everything else gets "no change". The drive depends only on (old, new, frame): one 256-entry table per
 * frame, indexed by two pixels' old and new levels (nibble pair), so pixel order inside a byte doesn't matter. */
#define PU_LC        12
#define PU_NF        (PU_LC + 10)
#define PU_MAX_BYTES (64 * 1024)
#define PU_FILL_LIMIT_US 55                  /* 4 rows = 67.6 us of bus time */
#define PU_FULL_EVERY 10                     /* a full refresh after this many partial updates */
static uint8_t *s_pu_old;
static int s_pu_y0, s_pu_yn, s_pu_b0, s_pu_bw;
static DRAM_ATTR uint8_t s_pu_lut[PU_NF][256];

static int pu_drive(int g, int o, int n)
{
    if (o == n) return 0;
    if (g < PU_LC) return 2;
    return g < PU_LC + s_level_frames[n] ? 1 : 0;
}
static esp_err_t pu_alloc(void)
{
    s_pu_old = heap_caps_malloc(PU_MAX_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s_pu_old) return ESP_ERR_NO_MEM;
    for (int g = 0; g < PU_NF; g++)
        for (int i = 0; i < 256; i++) {
            const int o = i >> 4, n = i & 15;
            s_pu_lut[g][i] = (uint8_t)(pu_drive(g, o & 3, n & 3) | pu_drive(g, o >> 2, n >> 2) << 2);
        }
    /* table check: every changed pixel gets PU_LC light frames then F[new] dark frames */
    for (int o = 0; o < 4; o++) for (int n = 0; n < 4; n++) {
        int dk = 0, lt = 0;
        for (int g = 0; g < PU_NF; g++) for (int a = 0; a < 4; a++) {   /* every slot of a byte */
            const int ob = o << (2 * a), nb = n << (2 * a);
            const int v = s_pu_lut[g][((ob & 15) << 4) | (nb & 15)] | s_pu_lut[g][(ob & 0xF0) | (nb >> 4)] << 4;
            const int d = (v >> (2 * a)) & 3;
            dk += d == 1; lt += d == 2;
        }
        const int wdk = o == n ? 0 : 4 * s_level_frames[n], wlt = o == n ? 0 : 4 * PU_LC;
        if (dk != wdk || lt != wlt) { ESP_LOGE(TAG, "partial table check: %d->%d dark %d light %d", o, n, dk, lt); return ESP_FAIL; }
    }
    return ESP_OK;
}
/* portrait rectangle; returns false if it is too big (caller does a full update) */
static bool pu_begin(int x, int y, int w, int h)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > HEIGHT) w = HEIGHT - x;
    if (y + h > WIDTH) h = WIDTH - y;
    if (w <= 0 || h <= 0) return false;
    const int py0 = y & ~3, py1 = (y + h + 3) & ~3;
    s_pu_b0 = py0 / 4; s_pu_bw = (py1 - py0) / 4;
    s_pu_y0 = HEIGHT - (x + w); s_pu_yn = w;
    if ((size_t)s_pu_yn * s_pu_bw > PU_MAX_BYTES) { s_pu_yn = 0; return false; }
    for (int k = 0; k < s_pu_yn; k++) memcpy(s_pu_old + (size_t)k * s_pu_bw, s_fbrow[s_pu_y0 + k] + s_pu_b0, s_pu_bw);
    return true;
}
static bool IRAM_ATTR pu_row(void *ctx, int y, uint8_t *line)
{
    const int g = (int)(intptr_t)ctx;
    uint32_t *d = (uint32_t *)line;
    for (int i = 0; i < ROW_BYTES / 4; i++) d[i] = 0;
    const int k = y - s_pu_y0;
    if ((unsigned)k >= (unsigned)s_pu_yn) return false;
    const uint8_t *t = s_pu_lut[g];
    const uint8_t *nw = s_fbrow[y] + s_pu_b0;
    const uint8_t *od = s_pu_old + (size_t)k * s_pu_bw;
    uint8_t *out = line + s_pu_b0;
    for (int i = 0; i < s_pu_bw; i++) {
        const unsigned o = od[i], n = nw[i];
        out[i] = (uint8_t)(t[(o & 15) << 4 | (n & 15)] | t[(o & 0xF0) | (n >> 4)] << 4);
    }
    return false;
}
static esp_err_t pu_update(void)
{
    int64_t t0 = esp_timer_get_time();
    uint32_t worst_fill = 0, saved = s_fill_limit_us;
    s_fill_limit_us = PU_FILL_LIMIT_US;
    epd_lcd_set_oe_mode(true, false);
    esp_err_t err = power_on();
    if (err == ESP_OK) {
        epd_lcd_set_oe_mode(true, true);
        for (int g = 0; g < PU_NF && err == ESP_OK; g++) {
            hw_wdt_feed();
            err = frame_checked_cb(pu_row, g, &worst_fill);
            if (err == ESP_OK && g % 5 == 4 && !power_still_good()) err = ESP_FAIL;
        }
        for (int i = 0; i < NEUTRAL_FRAMES && err == ESP_OK; i++) {
            epd_lcd_frame_stats_t st = { 0 };
            err = epd_lcd_draw_frame(NULL, NULL, &st);
        }
    }
    epd_lcd_set_oe_mode(false, false);
    power_off();
    s_fill_limit_us = saved;
    s_updates++; s_partials++; s_partials_since_full++;
    ESP_LOGW(TAG, "update %d (partial, rows %d..%d, bytes %d..%d): %s, %lld ms in all, slowest 4-row fill %lu us",
             s_updates, s_pu_y0, s_pu_y0 + s_pu_yn - 1, s_pu_b0, s_pu_b0 + s_pu_bw - 1, esp_err_to_name(err),
             (esp_timer_get_time() - t0) / 1000, (unsigned long)worst_fill);
    return err;
}

/* ---------------- buttons ---------------- */
static uint8_t s_btn_idle;
static uint8_t btn_read_raw(bool *ok)
{
    uint8_t v = 0;
    *ok = reg_read(s_tca, 0x01, &v) == ESP_OK;
    return v;
}
/* returns a newly pressed button (debounced: two equal reads 20 ms apart), or 0 */
static uint8_t btn_poll(void)
{
    static uint8_t last_raw, held;
    bool ok1, ok2;
    uint8_t a = btn_read_raw(&ok1);
    vTaskDelay(pdMS_TO_TICKS(20));
    uint8_t b = btn_read_raw(&ok2);
    if (!ok1 || !ok2 || a != b) return 0;
    if (a != last_raw) { ESP_LOGI(TAG, "TCA port1 raw 0x%02x -> 0x%02x", last_raw, a); last_raw = a; }
    uint8_t pressed = (uint8_t)((a ^ s_btn_idle) & BTN_ALL);
    uint8_t fresh = (uint8_t)(pressed & ~held);
    held = pressed;
    if (fresh & BTN_SELECT) return BTN_SELECT;
    if (fresh & BTN_UP) return BTN_UP;
    if (fresh & BTN_DOWN) return BTN_DOWN;
    return 0;
}

/* ---------------- screens ---------------- */
static const char *const s_menu[] = { "BOOT STOCK FIRMWARE", "GREY LEVELS", "ABOUT" };
#define MENU_N 3
/* everything a highlight move can change: the three item bars */
#define MENU_RX 40
#define MENU_RY 295
#define MENU_RW (HEIGHT - 80)
#define MENU_RH (320 + (MENU_N - 1) * 130 + 65 - MENU_RY)

static void draw_header(const char *title)
{
    fb_fill(L_WHITE);
    fb_frame(12, 12, HEIGHT - 24, WIDTH - 24, 6, L_BLACK);
    fb_text_c(70, title, 5, L_BLACK);
    fb_rect(40, 150, HEIGHT - 80, 6, L_BLACK);
}
static void draw_menu(int sel)
{
    draw_header("CUSTOM FIRMWARE");
    fb_text_c(185, "VOL+ / VOL- : MOVE", 3, L_DARK);
    fb_text_c(220, "POWER : SELECT", 3, L_DARK);
    for (int i = 0; i < MENU_N; i++) {
        int y = 320 + i * 130;
        if (i == sel) {
            fb_rect(40, y - 25, HEIGHT - 80, 90, L_LIGHT);
            fb_frame(40, y - 25, HEIGHT - 80, 90, 4, L_BLACK);
            fb_text(60, y, ">", 4, L_BLACK);
        }
        fb_text(110, y, s_menu[i], 4, L_BLACK);
    }
    fb_text_c(1000, "MOVES: PARTIAL UPDATE", 3, L_DARK);
    fb_text_c(1040, "FULL REFRESH EVERY 10 MOVES", 3, L_DARK);
    fb_text_c(1080, "ANY RESET BOOTS STOCK", 3, L_DARK);
    fb_text_c(1120, "IDLE 5 MIN: BACK TO STOCK", 3, L_DARK);
}
static void draw_greys(void)
{
    draw_header("GREY LEVELS");
    static const char *const names[4] = { "WHITE", "LIGHT GREY", "DARK GREY", "BLACK" };
    for (int l = 0; l < 4; l++) {
        int y = 220 + l * 190;
        fb_rect(60, y, 220, 150, l);
        fb_frame(60, y, 220, 150, 3, L_BLACK);
        char s[32];
        fb_text(310, y + 30, names[l], 4, L_BLACK);
        snprintf(s, sizeof(s), "%d FRAMES", s_level_frames[l]);
        fb_text(310, y + 85, s, 3, L_DARK);
    }
    fb_text_c(1120, "ANY BUTTON: BACK", 3, L_DARK);
}
static void draw_about(void)
{
    draw_header("ABOUT");
    esp_chip_info_t ci; esp_chip_info(&ci);
    char s[48];
    int y = 220;
    const int sc = 3, dy = 50;
    fb_text(50, y, "PANEL 1216 X 684, 4 GREYS", sc, L_BLACK); y += dy;
    snprintf(s, sizeof(s), "CPU CORES %d, REV %d", ci.cores, ci.revision); fb_text(50, y, s, sc, L_BLACK); y += dy;
    snprintf(s, sizeof(s), "FREE RAM %u KB", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024)); fb_text(50, y, s, sc, L_BLACK); y += dy;
    snprintf(s, sizeof(s), "UPTIME %lld S", esp_timer_get_time() / 1000000); fb_text(50, y, s, sc, L_BLACK); y += dy;
    snprintf(s, sizeof(s), "SCREEN UPDATES %d", s_updates + 1); fb_text(50, y, s, sc, L_BLACK); y += dy;
    snprintf(s, sizeof(s), "OF THEM PARTIAL %d", s_partials); fb_text(50, y, s, sc, L_BLACK); y += dy;
    const esp_partition_t *run = esp_ota_get_running_partition();
    snprintf(s, sizeof(s), "RUNNING FROM %s", run ? run->label : "?"); fb_text(50, y, s, sc, L_BLACK); y += dy;
    fb_text(50, y, "STOCK FIRMWARE: OTA_0", sc, L_BLACK); y += dy;
    fb_text_c(1120, "ANY BUTTON: BACK", 3, L_DARK);
}

/* ---------------- SD self-copy ----------------
 * Before handing over to stock, the custom firmware copies its own image (only the image, verified by
 * esp_image_verify) to the SD card root as Metalio-E-Ink4-Plus.bin. Stock looks for that file at boot and
 * offers "Upgrade" (= switch to custom: installs it into ota_1) or "Cancel" (= stay in stock, file kept).
 * Pins and mount settings as stock (main/boards/metalio-e-ink4-plus/config.h, SdCardManager.cc).
 * Written as .part, read back and compared, then renamed; the card is unmounted before restarting. */
#define SD_MOUNT   "/sdcard"
#define SD_FW_PATH SD_MOUNT "/Metalio-E-Ink4-Plus.bin"
#define SD_FW_TMP  SD_MOUNT "/Metalio-E-Ink4-Plus.bin.part"
#define SD_CHUNK   4096

static esp_err_t sd_self_copy(size_t *out_len)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    ESP_RETURN_ON_FALSE(run, ESP_FAIL, TAG, "no running partition");
    esp_partition_pos_t pos = { .offset = run->address, .size = run->size };
    esp_image_metadata_t md = { 0 };
    hw_wdt_feed();
    ESP_RETURN_ON_ERROR(esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &pos, &md), TAG, "own image does not verify");
    const size_t len = md.image_len;
    *out_len = len;
    ESP_LOGW(TAG, "sd copy: own image in %s is %u bytes", run->label, (unsigned)len);

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk = GPIO_NUM_24; slot.cmd = GPIO_NUM_25;
    slot.d0 = GPIO_NUM_20; slot.d1 = GPIO_NUM_21; slot.d2 = GPIO_NUM_22; slot.d3 = GPIO_NUM_23;
    slot.width = 4;
    slot.flags = SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    esp_vfs_fat_sdmmc_mount_config_t mc = { .format_if_mount_failed = false, .max_files = 2, .allocation_unit_size = 16 * 1024 };
    sdmmc_card_t *card = NULL;
    hw_wdt_feed();
    esp_err_t err = esp_vfs_fat_sdmmc_mount(SD_MOUNT, &host, &slot, &mc, &card);
    hw_wdt_feed();
    if (err != ESP_OK) { ESP_LOGE(TAG, "sd copy: mount failed: %s", esp_err_to_name(err)); return err; }

    uint8_t *a = heap_caps_malloc(SD_CHUNK, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    uint8_t *b = heap_caps_malloc(SD_CHUNK, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    FILE *f = NULL;
    int64_t t0 = esp_timer_get_time();
    if (!a || !b) { err = ESP_ERR_NO_MEM; goto out; }
    f = fopen(SD_FW_TMP, "wb");
    if (!f) { ESP_LOGE(TAG, "sd copy: open for write failed errno %d", errno); err = ESP_FAIL; goto out; }
    for (size_t off = 0; off < len && err == ESP_OK; off += SD_CHUNK) {
        const size_t n = len - off < SD_CHUNK ? len - off : SD_CHUNK;
        hw_wdt_feed();
        err = esp_partition_read(run, off, a, n);
        if (err == ESP_OK && fwrite(a, 1, n, f) != n) { ESP_LOGE(TAG, "sd copy: write failed at %u errno %d", (unsigned)off, errno); err = ESP_FAIL; }
    }
    if (err == ESP_OK && (fflush(f) != 0 || fsync(fileno(f)) != 0)) { ESP_LOGE(TAG, "sd copy: flush failed errno %d", errno); err = ESP_FAIL; }
    if (fclose(f) != 0 && err == ESP_OK) { ESP_LOGE(TAG, "sd copy: close failed errno %d", errno); err = ESP_FAIL; }
    f = NULL;
    if (err != ESP_OK) goto out;
    /* read back and compare with the partition */
    f = fopen(SD_FW_TMP, "rb");
    if (!f) { ESP_LOGE(TAG, "sd copy: reopen failed errno %d", errno); err = ESP_FAIL; goto out; }
    for (size_t off = 0; off < len && err == ESP_OK; off += SD_CHUNK) {
        const size_t n = len - off < SD_CHUNK ? len - off : SD_CHUNK;
        hw_wdt_feed();
        err = esp_partition_read(run, off, a, n);
        if (err == ESP_OK && (fread(b, 1, n, f) != n || memcmp(a, b, n) != 0)) {
            ESP_LOGE(TAG, "sd copy: read-back MISMATCH at %u", (unsigned)off); err = ESP_ERR_INVALID_CRC;
        }
    }
    if (err == ESP_OK && fgetc(f) != EOF) { ESP_LOGE(TAG, "sd copy: file longer than image"); err = ESP_ERR_INVALID_SIZE; }
    fclose(f); f = NULL;
    if (err != ESP_OK) goto out;
    if (unlink(SD_FW_PATH) != 0 && errno != ENOENT) ESP_LOGW(TAG, "sd copy: removing old file failed errno %d", errno);
    if (rename(SD_FW_TMP, SD_FW_PATH) != 0) { ESP_LOGE(TAG, "sd copy: rename failed errno %d", errno); err = ESP_FAIL; goto out; }
    ESP_LOGW(TAG, "sd copy: %s written and verified, %u bytes in %lld ms", SD_FW_PATH, (unsigned)len, (esp_timer_get_time() - t0) / 1000);
out:
    if (f) fclose(f);
    if (err != ESP_OK) unlink(SD_FW_TMP);
    free(a); free(b);
    esp_err_t uerr = esp_vfs_fat_sdcard_unmount(SD_MOUNT, card);
    ESP_LOGI(TAG, "sd copy: unmount %s", esp_err_to_name(uerr));
    return err;
}

static void draw_message(const char *title, const char *l1, const char *l2)
{
    draw_header(title);
    if (l1) fb_text_c(420, l1, 3, L_BLACK);
    if (l2) fb_text_c(470, l2, 3, L_BLACK);
}

/* ---------------- main ---------------- */
static esp_err_t app_init(void)
{
    ESP_RETURN_ON_ERROR(i2c_open(), TAG, "i2c");
    ESP_RETURN_ON_ERROR(power_precheck(), TAG, "power precheck");
    border_low();
    epd_lcd_config_t cfg = EPD_LCD_V8_CONFIG();
    cfg.drive_oe_mode = false;                             /* XOE/MODE held across each update */
    ESP_RETURN_ON_ERROR(epd_lcd_init(&cfg), TAG, "lcd init");
    s_expect_us = (5 + cfg.height + cfg.ckv_extra) * epd_lcd_row_us_x10() / 10;
    ESP_RETURN_ON_ERROR(fb_alloc(), TAG, "framebuffer");
    /* dry frames, power off: bus timing, then the real row conversion */
    draw_menu(0);
    epd_lcd_frame_stats_t st = { 0 };
    esp_err_t err = epd_lcd_draw_frame(NULL, NULL, &st);
    ESP_LOGI(TAG, "dry frame (power off): %s, %lu us (expect ~%lu)", esp_err_to_name(err), (unsigned long)st.frame_us, (unsigned long)s_expect_us);
    ESP_RETURN_ON_FALSE(err == ESP_OK && st.frame_us >= s_expect_us * 98 / 100 && st.frame_us <= s_expect_us * 102 / 100 + 100,
                        ESP_ERR_INVALID_STATE, TAG, "dry frame out of spec: not powering the panel");
    static const int dry_modes[] = { -2, -1, 0, APP_DRAW - 1 };
    for (size_t k = 0; k < sizeof(dry_modes) / sizeof(dry_modes[0]); k++) {
        const int m = dry_modes[k];
        err = epd_lcd_draw_frame(app_row, (void *)(intptr_t)m, &st);
        ESP_LOGI(TAG, "dry frame mode %d (power off): %s, %lu us, rows %lu/%d, slowest 4-row fill %lu us",
                 m, esp_err_to_name(err), (unsigned long)st.frame_us, (unsigned long)st.rows_filled, HEIGHT, (unsigned long)st.max_fill_us);
        ESP_RETURN_ON_FALSE(err == ESP_OK && st.rows_filled == HEIGHT && st.max_fill_us <= APP_FILL_LIMIT_US,
                            ESP_ERR_INVALID_STATE, TAG, "row conversion dry run out of spec: not powering the panel");
    }
    /* buttons: idle levels now (nothing should be pressed); config logged, never written */
    uint8_t cfg1 = 0; bool ok;
    reg_read(s_tca, 0x07, &cfg1);
    s_btn_idle = btn_read_raw(&ok);
    ESP_LOGW(TAG, "buttons: TCA port1 cfg 0x%02x, idle 0x%02x (VOL+ P10, VOL- P11, POWER P17)", cfg1, s_btn_idle);
    /* partial update: tables, then a dry run with power off on the menu region (menu 0 -> menu 1) */
    ESP_RETURN_ON_ERROR(pu_alloc(), TAG, "partial update tables/buffer");
    draw_menu(0);
    ESP_RETURN_ON_FALSE(pu_begin(MENU_RX, MENU_RY, MENU_RW, MENU_RH), ESP_ERR_NO_MEM, TAG, "menu region too big for a partial update");
    draw_menu(1);
    static const int dry_g[] = { 0, PU_LC, PU_NF - 1 };
    for (size_t k = 0; k < sizeof(dry_g) / sizeof(dry_g[0]); k++) {
        err = epd_lcd_draw_frame(pu_row, (void *)(intptr_t)dry_g[k], &st);
        ESP_LOGI(TAG, "dry partial frame %d (power off): %s, %lu us, rows %lu/%d, slowest 4-row fill %lu us",
                 dry_g[k], esp_err_to_name(err), (unsigned long)st.frame_us, (unsigned long)st.rows_filled, HEIGHT, (unsigned long)st.max_fill_us);
        ESP_RETURN_ON_FALSE(err == ESP_OK && st.rows_filled == HEIGHT && st.max_fill_us <= PU_FILL_LIMIT_US && st.frame_us <= s_expect_us * 105 / 100,
                            ESP_ERR_INVALID_STATE, TAG, "partial dry run out of spec: not powering the panel");
    }
    ESP_LOGI(TAG, "partial update ready: menu region rows %d..%d, bytes %d..%d (%d KB copy), heap free %u",
             s_pu_y0, s_pu_y0 + s_pu_yn - 1, s_pu_b0, s_pu_b0 + s_pu_bw - 1, s_pu_yn * s_pu_bw / 1024,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    draw_menu(0);                                          /* the first screen */
    return ESP_OK;
}

#if !defined(POWERED_PARTIAL) && !defined(POWERED_PORDER)
void app_main(void)
{
    bool fixed = pma_fix_flash_cacheable();
    esp_rom_printf("\n#### epd-app: firmware skeleton (menu, buttons, 4 greys, boot-stock entry) ####\n");
    ESP_LOGI(TAG, "reset reason %d, flash cache fix: %s", (int)esp_reset_reason(), fixed ? "OK" : "FAILED");
    return_to_stock();                                     /* any reset from here boots stock */
    hw_wdt_start(4000);
    esp_err_t err = fixed ? app_init() : ESP_FAIL;
    if (err == ESP_OK) err = display_update();             /* menu */
    int screen = 0, sel = 0;                               /* 0 menu, 1 greys, 2 about */
    int64_t last_input = esp_timer_get_time();
    while (err == ESP_OK) {
        hw_wdt_feed();
        uint8_t b = btn_poll();
        if (!b) {
            if (esp_timer_get_time() - last_input > (int64_t)APP_IDLE_TO_STOCK_S * 1000000) {
                ESP_LOGW(TAG, "idle %d s: returning to stock", APP_IDLE_TO_STOCK_S);
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(30));
            continue;
        }
        last_input = esp_timer_get_time();
        ESP_LOGW(TAG, "button %s on screen %d", b == BTN_UP ? "VOL+" : b == BTN_DOWN ? "VOL-" : "POWER", screen);
        if (screen != 0) { screen = 0; draw_menu(sel); err = display_update(); continue; }
        if (b == BTN_UP || b == BTN_DOWN) {
            sel = (sel + (b == BTN_UP ? MENU_N - 1 : 1)) % MENU_N;
            if (s_partials_since_full < PU_FULL_EVERY && pu_begin(MENU_RX, MENU_RY, MENU_RW, MENU_RH)) {
                draw_menu(sel);
                err = pu_update();
            } else {
                draw_menu(sel);
                err = display_update();
            }
            continue;
        }
        if (sel == 0) { ESP_LOGW(TAG, "menu: boot stock firmware"); break; }
        if (sel == 1) { screen = 1; draw_greys(); err = display_update(); continue; }
        if (sel == 2) { screen = 2; draw_about(); err = display_update(); continue; }
    }
    power_off();                                           /* no-op unless something left it on */
    if (err != ESP_OK) ESP_LOGE(TAG, "stopping: %s", esp_err_to_name(err));
    else {
        /* leave a copy of this firmware on the SD card, so stock offers to switch back */
        draw_message("BOOTING STOCK", "SAVING CUSTOM FIRMWARE", "TO THE SD CARD...");
        esp_err_t uerr = display_update();
        size_t len = 0;
        esp_err_t cerr = sd_self_copy(&len);
        char l2[40];
        if (cerr == ESP_OK) snprintf(l2, sizeof(l2), "SAVED, %u KB", (unsigned)(len / 1024));
        else snprintf(l2, sizeof(l2), "SD COPY FAILED (%d)", (int)cerr);
        if (uerr == ESP_OK) {
            draw_message("BOOTING STOCK", l2, cerr == ESP_OK ? "STOCK WILL OFFER TO SWITCH BACK" : "COPY THE FILE BY HAND");
            display_update();
        }
        for (int i = 0; i < 15; i++) { hw_wdt_feed(); vTaskDelay(pdMS_TO_TICKS(100)); }
    }
    ESP_LOGW(TAG, "restarting into the stock firmware");
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();                                         /* boot slot is ota_0 since start-up */
}
#endif /* menu app_main */

#if defined(POWERED_PARTIAL)
#include "partial_test.inc"
#endif
#if defined(POWERED_PORDER)
#include "porder_test.inc"
#endif
