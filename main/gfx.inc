/*
 * Graphics: 2-bit framebuffer, drawing, anti-aliased fonts, full and partial display updates.
 * Portrait coordinates: x 0..SCR_W-1 left -> right, y 0..SCR_H-1 top -> bottom
 * (panel row = 683 - x, panel column = y; see docs/DISPLAY.md).
 */
#include "fonts.h"
#define SCR_W HEIGHT                   /* 684: portrait width = panel rows */
#define SCR_H WIDTH                    /* 1216: portrait height = panel columns */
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
#define FB_CHUNKS 36                        /* the 208 KB framebuffer in 5.8 KB pieces (19 rows): after Wi-Fi the heap is in
                                             * pieces too, and six 35 KB ones didn't fit in 298 KB free (2026-12-23) */
static uint8_t *s_fb_half[FB_CHUNKS];
static uint8_t *s_fbrow[HEIGHT];
static DRAM_ATTR uint8_t s_lut[APP_DRAW][256];

static esp_err_t fb_alloc(void)
{
    ESP_LOGI(TAG, "heap before framebuffer: free %u, largest block %u bytes",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    const int rows = HEIGHT / FB_CHUNKS;
    for (int h = 0; h < FB_CHUNKS; h++) {
        s_fb_half[h] = heap_caps_malloc(rows * ROW_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!s_fb_half[h]) { ESP_LOGE(TAG, "framebuffer: out of memory"); return ESP_ERR_NO_MEM; }
        for (int y = 0; y < rows; y++) s_fbrow[h * rows + y] = s_fb_half[h] + y * ROW_BYTES;
    }
    for (int g = 0; g < APP_DRAW; g++)
        for (int v = 0; v < 256; v++) {
            uint8_t o = 0;
            for (int k = 0; k < 4; k++) if (g < s_level_frames[(v >> (2 * k)) & 3]) o |= (uint8_t)(1u << (2 * k));
            s_lut[g][v] = o;
        }
    return ESP_OK;
}
/* The panel keeps its picture without power, so the framebuffer can be given back while Wi-Fi needs the RAM.
 * Nothing may draw until fb_take() succeeds; the caller redraws the whole screen afterwards. */
static void fb_give(void)
{
    for (int h = 0; h < FB_CHUNKS; h++) { free(s_fb_half[h]); s_fb_half[h] = NULL; }
    memset(s_fbrow, 0, sizeof(s_fbrow));
}
static esp_err_t fb_take(void)
{
    const int rows = HEIGHT / FB_CHUNKS;
    for (int h = 0; h < FB_CHUNKS; h++) {
        s_fb_half[h] = heap_caps_malloc(rows * ROW_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!s_fb_half[h]) { ESP_LOGE(TAG, "framebuffer: out of memory after Wi-Fi (largest block %u)", (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)); return ESP_ERR_NO_MEM; }
        for (int y = 0; y < rows; y++) s_fbrow[h * rows + y] = s_fb_half[h] + y * ROW_BYTES;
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
/* Landscape (the reader only): s_rot 1 = turned clockwise (keys below the screen end up on the left),
 * 2 = anticlockwise (keys on the right). Drawing then uses landscape coordinates, VW x VH, and every pixel,
 * partial-update rectangle and touch is turned back into portrait here and in touch_poll(). */
static int s_rot;
#define VW (s_rot ? SCR_H : SCR_W)
#define VH (s_rot ? SCR_W : SCR_H)
static inline void rot_pt(int *x, int *y)                   /* view -> portrait */
{
    const int lx = *x, ly = *y;
    if (s_rot == 1) { *x = ly; *y = SCR_H - 1 - lx; }
    else if (s_rot == 2) { *x = SCR_W - 1 - ly; *y = lx; }
}
static void rot_rect(int *x, int *y, int *w, int *h)        /* view rectangle -> portrait rectangle */
{
    if (!s_rot) return;
    const int lx = *x, ly = *y, lw = *w, lh = *h;
    if (s_rot == 1) { *x = ly; *y = SCR_H - (lx + lw); }
    else { *x = SCR_W - (ly + lh); *y = lx; }
    *w = lh; *h = lw;
}
static inline uint8_t fb_get(int px, int py)
{
    if (s_rot) rot_pt(&px, &py);
    if ((unsigned)px >= HEIGHT || (unsigned)py >= WIDTH) return 0;
    return (s_fbrow[HEIGHT - 1 - px][py >> 2] >> (2 * s_pslot[py & 3])) & 3;
}
static inline void fb_px(int px, int py, int level)
{
    if (s_rot) rot_pt(&px, &py);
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
__attribute__((unused)) static int text_width(const char *s, int scale) { int n = (int)strlen(s); return n ? (n * 6 - 1) * scale : 0; }
__attribute__((unused)) static void fb_text(int x, int y, const char *s, int scale, int level)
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
__attribute__((unused)) static void fb_text_c(int y, const char *s, int scale, int level) { fb_text((HEIGHT - text_width(s, scale)) / 2, y, s, scale, level); }

/* ---------------- anti-aliased fonts (tools/mkfont.py) ----------------
 * Strings are UTF-8; a byte that isn't valid UTF-8 is read as Windows-1252, so plain old text files work too. */
static uint32_t utf8_next(const char **ps)
{
    const uint8_t *p = (const uint8_t *)*ps;
    uint32_t c = p[0];
    int n = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
    if (n > 0) {
        uint32_t v = c & (0x3F >> n);
        int i = 1;
        for (; i <= n && (p[i] & 0xC0) == 0x80; i++) v = v << 6 | (p[i] & 0x3F);
        if (i > n && v >= 0x80) { *ps += n + 1; return v; }
    }
    *ps += 1;
    if (c < 0x80 || c >= 0xA0) return c;
    static const uint16_t cp1252[32] = {                    /* 0x80..0x9F */
        0x20AC,0,0x201A,0x0192,0x201E,0x2026,0x2020,0x2021,0x02C6,0x2030,0x0160,0x2039,0x0152,0,0x017D,0,
        0,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,0x02DC,0x2122,0x0161,0x203A,0x0153,0,0x017E,0x0178 };
    return cp1252[c - 0x80] ? cp1252[c - 0x80] : '?';
}
static const font_glyph_t *font_glyph(const font_t *f, uint32_t cp)
{
    if (cp == 0xFFFC) return NULL;                         /* stands for a picture in a book's text */
    int lo = 0, hi = f->count - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (f->glyphs[m].cp == cp) return &f->glyphs[m];
        if (f->glyphs[m].cp < cp) lo = m + 1; else hi = m - 1;
    }
    switch (cp) {                                          /* close substitutes before giving up */
    case 0x201A: case 0x2039: case 0x203A: return font_glyph(f, cp == 0x201A ? ',' : cp == 0x2039 ? '<' : '>');
    case 0x201E: return font_glyph(f, '"');
    case 0x2212: return font_glyph(f, '-');
    case 0x00A0: case '\t': return font_glyph(f, ' ');
    }
    return cp == '?' ? NULL : font_glyph(f, '?');
}
static int font_cp_width(const font_t *f, uint32_t cp) { const font_glyph_t *g = font_glyph(f, cp); return g ? g->adv : 0; }
static int font_width_n(const font_t *f, const char *s, size_t n)
{
    int w = 0;
    const char *end = s + n;
    while (s < end && *s) w += font_cp_width(f, utf8_next(&s));
    return w;
}
static int font_width(const font_t *f, const char *s) { return font_width_n(f, s, strlen(s)); }
/* draws one glyph with its baseline at y; color 1..3 scales the glyph's levels; returns the advance */
static int font_draw_cp(const font_t *f, int x, int y, uint32_t cp, int color)
{
    const font_glyph_t *g = font_glyph(f, cp);
    if (!g) return 0;
    const uint8_t *bits = f->bits + g->off;
    int i = 0;
    for (int r = 0; r < g->h; r++)
        for (int c = 0; c < g->w; c++, i++) {
            int v = (bits[i >> 2] >> (2 * (i & 3))) & 3;
            if (!v) continue;
            v = (v * color + 1) / 3;
            const int px = x + g->xoff + c, py = y + g->yoff + r;
            if (v > fb_get(px, py)) fb_px(px, py, v);
        }
    return g->adv;
}
/* baseline at y; stops before max_w pixels (0 = no limit), ending with "..." if cut; returns the width drawn */
static int font_text(const font_t *f, int x, int y, const char *s, int color, int max_w)
{
    const int x0 = x;
    if (max_w > 0 && font_width(f, s) > max_w) {
        const int dots = font_width(f, "...");
        const char *p = s;
        while (*p) {
            const char *q = p;
            const uint32_t cp = utf8_next(&q);
            if (x - x0 + font_cp_width(f, cp) + dots > max_w) break;
            x += font_draw_cp(f, x, y, cp, color);
            p = q;
        }
        x += font_draw_cp(f, x, y, '.', color); x += font_draw_cp(f, x, y, '.', color); x += font_draw_cp(f, x, y, '.', color);
        return x - x0;
    }
    while (*s) x += font_draw_cp(f, x, y, utf8_next(&s), color);
    return x - x0;
}
static void font_text_c(const font_t *f, int cx, int y, const char *s, int color)
{
    font_text(f, cx - font_width(f, s) / 2, y, s, color, 0);
}
static void font_text_r(const font_t *f, int rx, int y, const char *s, int color)
{
    font_text(f, rx - font_width(f, s), y, s, color, 0);
}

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
#define PU_MAX_BYTES (200 * 1024)            /* allocated per update, freed after it */
#define PU_FILL_LIMIT_US 55                  /* 4 rows = 67.6 us of bus time */
#define PU_FULL_EVERY 10                     /* a full refresh after this many partial updates */
static uint8_t *s_pu_old;
static bool s_pu_all;                       /* drive every pixel of the region (no old copy needed) */
static DRAM_ATTR uint8_t s_pu_lut_all[PU_NF][256];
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
    for (int g = 0; g < PU_NF; g++)                         /* "all" mode: lighten PU_LC frames, then darken F[new] */
        for (int v = 0; v < 256; v++) {
            uint8_t o = 0;
            for (int k = 0; k < 4; k++) {
                const int n = (v >> (2 * k)) & 3;
                const int d = g < PU_LC ? 2 : g < PU_LC + s_level_frames[n] ? 1 : 0;
                o |= (uint8_t)(d << (2 * k));
            }
            s_pu_lut_all[g][v] = o;
        }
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
static bool pu_region(int x, int y, int w, int h)
{
    rot_rect(&x, &y, &w, &h);
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > HEIGHT) w = HEIGHT - x;
    if (y + h > WIDTH) h = WIDTH - y;
    if (w <= 0 || h <= 0) return false;
    const int py0 = y & ~3, py1 = (y + h + 3) & ~3;
    s_pu_b0 = py0 / 4; s_pu_bw = (py1 - py0) / 4;
    s_pu_y0 = HEIGHT - (x + w); s_pu_yn = w;
    return true;
}
/* "all" mode: every pixel in the rectangle goes white then to its new level. No copy of the old image is
 * needed, so any size works; unchanged dark pixels blink. Used for page turns. */
static bool pu_begin_all(int x, int y, int w, int h)
{
    free(s_pu_old); s_pu_old = NULL;
    s_pu_all = pu_region(x, y, w, h);
    return s_pu_all;
}
static bool pu_begin(int x, int y, int w, int h)
{
    s_pu_all = false;
    rot_rect(&x, &y, &w, &h);
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > HEIGHT) w = HEIGHT - x;
    if (y + h > WIDTH) h = WIDTH - y;
    if (w <= 0 || h <= 0) return false;
    const int py0 = y & ~3, py1 = (y + h + 3) & ~3;
    s_pu_b0 = py0 / 4; s_pu_bw = (py1 - py0) / 4;
    s_pu_y0 = HEIGHT - (x + w); s_pu_yn = w;
    const size_t need = (size_t)s_pu_yn * s_pu_bw;
    if (need > PU_MAX_BYTES) { s_pu_yn = 0; return false; }
    free(s_pu_old);
    s_pu_old = heap_caps_malloc(need, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s_pu_old) {
        ESP_LOGW(TAG, "partial update: no %u bytes free (largest %u), doing a full update", (unsigned)need,
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        s_pu_yn = 0; return false;
    }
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
    const uint8_t *nw = s_fbrow[y] + s_pu_b0;
    uint8_t *out = line + s_pu_b0;
    if (s_pu_all) {
        const uint8_t *ta = s_pu_lut_all[g];
        for (int i = 0; i < s_pu_bw; i++) out[i] = ta[nw[i]];
        return false;
    }
    const uint8_t *t = s_pu_lut[g];
    const uint8_t *od = s_pu_old + (size_t)k * s_pu_bw;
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
    free(s_pu_old); s_pu_old = NULL;
    s_fill_limit_us = saved;
    s_updates++; s_partials++; s_partials_since_full++;
    ESP_LOGW(TAG, "update %d (partial, rows %d..%d, bytes %d..%d): %s, %lld ms in all, slowest 4-row fill %lu us",
             s_updates, s_pu_y0, s_pu_y0 + s_pu_yn - 1, s_pu_b0, s_pu_b0 + s_pu_bw - 1, esp_err_to_name(err),
             (esp_timer_get_time() - t0) / 1000, (unsigned long)worst_fill);
    return err;
}

