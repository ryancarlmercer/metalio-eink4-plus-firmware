/* Your own pictures on the sleep screen (sleep_screen = 3). Included by app_ui.inc, before the sleep screen.
 *
 * JPEG and PNG files in the card's sleep folder; each sleep shows another one, at random. A picture is decoded the
 * first time it is chosen (cover.inc: fitted, contrast stretched, dithered to 4 greys) and kept in custom/sleep as
 * <file name>.<size>.cov; an empty file there marks one that can't be decoded. */
#include "esp_random.h"
#define SP_DIR   SD_MOUNT "/sleep"
#define SP_CACHE CUSTOM_DIR "/sleep"
#define SP_NAME  160                                       /* longer file names are left out */
#define SP_TRIES 4

static bool sp_is_pic(const char *n)
{
    const char *dot = strrchr(n, '.');
    return dot && n[0] != '.' && strlen(n) < SP_NAME && (!strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg") || !strcasecmp(dot, ".png"));
}
/* the k-th picture in the folder, or with k < 0 only counts them */
static int sp_list(int k, char *name)
{
    DIR *d = opendir(SP_DIR);
    if (!d) return 0;
    int n = 0;
    for (struct dirent *e; (e = readdir(d)); ) {
        if (n % 16 == 0) hw_wdt_feed();
        if (!sp_is_pic(e->d_name)) continue;
        if (n++ == k) { strlcpy(name, e->d_name, SP_NAME); break; }
    }
    closedir(d);
    return n;
}
/* removes the converted copies whose picture is gone or was changed */
static void sp_clean(void)
{
    DIR *d = opendir(SP_CACHE);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d)); ) {
        hw_wdt_feed();
        char n[SP_NAME + 24], p[300];
        if (strlen(e->d_name) >= sizeof(n)) continue;
        strlcpy(n, e->d_name, sizeof(n));
        char *dot = strrchr(n, '.');
        if (!dot || strcmp(dot, ".cov")) continue;
        *dot = 0;
        if (!(dot = strrchr(n, '.'))) continue;
        *dot = 0;
        struct stat st;
        snprintf(p, sizeof(p), "%s/%s", SP_DIR, n);
        if (!stat(p, &st) && (long)st.st_size == atol(dot + 1)) continue;
        snprintf(p, sizeof(p), "%s/%s", SP_CACHE, e->d_name);
        unlink(p);
    }
    closedir(d);
}
/* The whole screen is the picture; what sticks out is cut off evenly on both sides. */
static bool sp_draw(const char *cov)
{
    FILE *f = fopen(cov, "rb");
    if (!f) return false;
    uint8_t h[8];
    bool ok = fread(h, 1, 8, f) == 8 && !memcmp(h, "COV", 3);
    const int w = ok ? h[4] | h[5] << 8 : 0, ht = ok ? h[6] | h[7] << 8 : 0;
    const size_t lb = (size_t)(w + 3) / 4;
    const int x0 = (SCR_W - w) / 2, y0 = (SCR_H - ht) / 2;
    uint8_t *line = w > 0 && ht > 0 ? malloc(lb) : NULL;
    if (!line) ok = false;
    if (ok) fb_fill(L_WHITE);
    for (int y = 0; ok && y < ht && y0 + y < SCR_H; y++) {
        if (y % 64 == 0) hw_wdt_feed();
        if (fread(line, 1, lb, f) != lb) { ok = false; break; }
        if (y0 + y < 0) continue;
        for (int x = x0 < 0 ? -x0 : 0; x < w && x0 + x < SCR_W; x++) fb_px(x0 + x, y0 + y, line[x >> 2] >> (2 * (x & 3)) & 3);
    }
    free(line);
    fclose(f);
    return ok;
}
/* Decoding borrows the framebuffer: only after the screen has been saved. False only for trouble that may pass. */
static bool sp_make(const char *img, const char *cov)
{
    mkdir(SP_CACHE, 0775);
    mkdir(EPUB_DIR, 0775);                                 /* the temporary files are there */
    sp_clean();
    fb_give();
    const bool was = s_busy;
    s_busy = true;                                         /* a press meanwhile is noticed */
    s_cv_w = SCR_W; s_cv_h = SCR_H; s_cv_fill = true;
    const char *err = cover_make(img, EP_TMP("cov"), EP_TMP("dct"), EP_TMP("gry"));
    s_cv_w = COV_W; s_cv_h = COV_H; s_cv_fill = false;
    s_busy = was;
    if (s_fatal == ESP_OK) s_fatal = fb_take();
    if (s_fatal != ESP_OK) return false;
    if (!err) { unlink(cov); return rename(EP_TMP("cov"), cov) == 0; }
    sdlog("sleep picture: %s", err);
    if (!strcmp(err, "not enough memory") || strstr(err, "SD card") || !strncmp(err, "can't open", 10)) return false;
    FILE *f = fopen(cov, "wb");                            /* it never will: don't try again */
    if (f) fclose(f);
    return true;
}
static bool sleep_picture(void)
{
    static uint32_t last;                                  /* the one shown before: not twice in a row */
    if (cfg_int("sleep_screen", 1) != 3) return false;
    mkdir(SP_DIR, 0775);                                   /* so there is a folder to put them in */
    const int n = sp_list(-1, NULL);
    if (n <= 0) return false;
    int k = (int)(esp_random() % (uint32_t)n);
    for (int t = 0; t < SP_TRIES && t < n && s_fatal == ESP_OK; k = (k + 1) % n) {
        char name[SP_NAME], img[300], cov[300];
        struct stat st;
        if (sp_list(k, name) != k + 1) return false;
        const uint32_t id = st_hash(name, strlen(name));
        if (id == last && n > 1) { last = 0; continue; }
        t++;
        snprintf(img, sizeof(img), "%s/%s", SP_DIR, name);
        if (stat(img, &st)) continue;
        snprintf(cov, sizeof(cov), "%s/%s.%ld.cov", SP_CACHE, name, (long)st.st_size);
        if (stat(cov, &st) && !sp_make(img, cov)) continue;
        if (s_fatal == ESP_OK && sp_draw(cov)) { last = id; return true; }
    }
    return false;
}

/* ---- Sleep pictures (home menu, and in Settings): small previews, each on the whole screen, and deleting ---- */
#define SP_PER 9
#define SP_X0  18
#define SP_Y0  106
#define SP_CW  216
#define SP_IH  350
#define SP_TW  188                                         /* the screen's shape, small */
#define SP_TH  334
#define SP_BAR 112                                         /* the buttons under a picture */

static int sp_count(void) { return sp_list(-1, NULL); }
/* picture k's name, file and converted copy; 0 not converted yet, 1 ready, 2 can't be shown, -1 gone */
static int sp_state(int k, char *name, char *img, char *cov, size_t n)
{
    struct stat st;
    if (sp_list(k, name) != k + 1) return -1;
    snprintf(img, n, "%s/%s", SP_DIR, name);
    if (stat(img, &st)) return -1;
    snprintf(cov, n, "%s/%s.%ld.cov", SP_CACHE, name, (long)st.st_size);
    return stat(cov, &st) ? 0 : st.st_size > 8 ? 1 : 2;
}
/* The screen as it looks with this picture, tw x th: averaged, then dithered again. */
static bool sp_thumb(const char *cov, int x, int y, int tw, int th)
{
    FILE *f = fopen(cov, "rb");
    if (!f) return false;
    uint8_t h[8];
    bool ok = fread(h, 1, 8, f) == 8 && !memcmp(h, "COV", 3);
    const int w = ok ? h[4] | h[5] << 8 : 0, ht = ok ? h[6] | h[7] << 8 : 0;
    const size_t lb = (size_t)(w + 3) / 4;
    const int x0 = (SCR_W - w) / 2, y0 = (SCR_H - ht) / 2;
    uint8_t *line = w > 0 && ht > 0 ? malloc(lb) : NULL, *cnt = calloc((size_t)tw, 1);
    int32_t *acc = calloc((size_t)tw, sizeof(int32_t));          /* how much darker than white */
    int16_t *e0 = calloc((size_t)tw + 2, sizeof(int16_t)), *e1 = calloc((size_t)tw + 2, sizeof(int16_t));
    if (!line || !cnt || !acc || !e0 || !e1) ok = false;
    for (int sx = 0; ok && sx < SCR_W; sx++) cnt[sx * tw / SCR_W]++;
    if (ok && y0 < 0) ok = fseek(f, 8 + (long)-y0 * (long)lb, SEEK_SET) == 0;
    for (int sy = 0, rows = 0; ok && sy < SCR_H; sy++) {
        if (sy % 64 == 0) hw_wdt_feed();
        const int py = sy - y0, ty = sy * th / SCR_H;
        if (py >= 0 && py < ht) {
            if (fread(line, 1, lb, f) != lb) { ok = false; break; }
            for (int px = x0 < 0 ? -x0 : 0; px < w && x0 + px < SCR_W; px++) acc[(x0 + px) * tw / SCR_W] += 255 - s_cov_lum[line[px >> 2] >> (2 * (px & 3)) & 3];
        }
        rows++;
        if (sy + 1 < SCR_H && (sy + 1) * th / SCR_H == ty) continue;
        int16_t *e = e0 + 1, *n = e1 + 1;
        memset(e1, 0, ((size_t)tw + 2) * sizeof(int16_t));
        for (int i = 0; i < tw; i++) {
            const int v = 255 - (int)(acc[i] / (rows * cnt[i])) + e[i] / 16;
            int l = 0;
            for (int k = 1; k < 4; k++) if (abs(v - s_cov_lum[k]) < abs(v - s_cov_lum[l])) l = k;
            int q = v - s_cov_lum[l];
            q = q > 128 ? 128 : q < -128 ? -128 : q;
            e[i + 1] += q * 7; n[i - 1] += q * 3; n[i] += q * 5; n[i + 1] += q;
            fb_px(x + i, y + ty, l);
            acc[i] = 0;
        }
        int16_t *t = e0; e0 = e1; e1 = t;
        rows = 0;
    }
    free(line); free(cnt); free(acc); free(e0); free(e1);
    fclose(f);
    return ok;
}
static void sp_sel(int i, bool on)                         /* the frame around the chosen one; its picture stays */
{
    const int k = i % SP_PER;
    fb_frame(SP_X0 + k % 3 * SP_CW + 3, SP_Y0 + k / 3 * SP_IH, SP_CW - 6, SP_IH, 5, on ? L_BLACK : L_WHITE);
}
static uint16_t sp_page(int sel, int n)                    /* draws it; the ones still to be converted, one bit each */
{
    char name[SP_NAME], img[300], cov[300], s[48];
    uint16_t todo = 0;
    draw_header("Sleep pictures");
    if (!n) {
        font_text_c(&font_title, SCR_W / 2, 420, "No pictures yet", 3);
        font_text_c(&font_body, SCR_W / 2, 500, "Send some from Get books > From your phone,", 2);
        font_text_c(&font_body, SCR_W / 2, 545, "or copy them to the card's \"sleep\" folder.", 2);
        draw_footer("HOME: back");
        return 0;
    }
    const int pg = sel / SP_PER;
    for (int i = pg * SP_PER, k = 0; i < n && k < SP_PER; i++, k++) {
        const int x = SP_X0 + k % 3 * SP_CW + 14, y = SP_Y0 + k / 3 * SP_IH + 8;
        const int st = sp_state(i, name, img, cov, sizeof(img));
        if (st == 0) todo |= (uint16_t)(1 << k);
        if (st != 1 || !sp_thumb(cov, x, y, SP_TW, SP_TH)) {
            fb_rect(x, y, SP_TW, SP_TH, L_WHITE);
            tx_wrap(&font_small, x + 12, y + 50, SP_TW - 24, 32, 4, st == 0 ? "Getting it ready..." : "Can't be shown", true);
            if (st > 0) tx_wrap(&font_small, x + 12, y + 170, SP_TW - 24, 32, 4, name, true);
        }
        fb_frame(x, y, SP_TW, SP_TH, 1, L_BLACK);
    }
    sp_sel(sel, true);
    if (n > SP_PER) snprintf(s, sizeof(s), "Page %d of %d    ", pg + 1, (n + SP_PER - 1) / SP_PER); else s[0] = 0;
    char f[96];
    snprintf(f, sizeof(f), "%sTap a picture to see it or delete it", s);
    draw_footer(f);
    return todo;
}
static void sp_bar(bool ask, int sel)
{
    const char *const lab[2] = { ask ? "Keep it" : "Back", ask ? "Delete it" : "Delete picture" };
    const int y = SCR_H - SP_BAR - (ask ? 60 : 0);
    fb_rect(0, y, SCR_W, SCR_H - y, L_WHITE);
    fb_rect(0, y, SCR_W, 3, L_BLACK);
    if (ask) font_text_c(&font_body, SCR_W / 2, y + 48, "Delete this picture from the card?", 3);
    for (int i = 0; i < 2; i++) {
        const int x = 20 + i * (SCR_W / 2 - 10), y0 = SCR_H - SP_BAR + 16, w = SCR_W / 2 - 30, h = SP_BAR - 32;
        if (i == sel) fb_rect(x, y0, w, h, L_LIGHT);
        fb_frame(x, y0, w, h, i == sel ? 4 : 2, L_BLACK);
        font_text_c(&font_title, x + w / 2, y0 + 54, lab[i], 3);
    }
}
/* One picture as it looks while asleep, but for the buttons. VOL+ / VOL- or a swipe: the one before or after it. */
static void sp_view(int *sel, int *n)
{
    char name[SP_NAME], img[300], cov[300];
    bool ask = false, full = true;
    while (s_fatal == ESP_OK && *n > 0) {
        int st = sp_state(*sel, name, img, cov, sizeof(img));
        if (st == 0) { sp_make(img, cov); full = true; if (s_fatal != ESP_OK) return; st = sp_state(*sel, name, img, cov, sizeof(img)); }
        if (st != 1 || !sp_draw(cov)) {
            fb_fill(L_WHITE);
            font_text_c(&font_title, SCR_W / 2, 420, "This picture can't be shown", 3);
            tx_wrap(&font_body, 44, 500, SCR_W - 88, 46, 4, name, true);
        }
        sp_bar(ask, ask ? 0 : -1);
        if (!full && pu_begin_all(0, 0, SCR_W, SCR_H)) show_partial_now(); else show_full();
        full = true;
        const event_t e = wait_event(-1);
        const int b = e.type == EV_TAP && e.y >= SCR_H - SP_BAR ? (e.x >= SCR_W / 2) : -1;
        if (ask) {
            ask = false;
            if (b != 1) continue;                          /* only a tap on "Delete it" does */
            const bool ok = unlink(img) == 0;
            if (ok) unlink(cov);
            sdlog("a sleep picture was deleted%s", ok ? "" : ", but its file couldn't be");
            *n = sp_count();
            if (*sel >= *n) *sel = *n ? *n - 1 : 0;
            return;
        }
        if (b == 1) { ask = true; continue; }
        if (b == 0 || e.type == EV_HOME || e.type == EV_SELECT) return;
        if (e.type == EV_DOWN || e.type == EV_NEXT || e.type == EV_SWIPE_L) *sel = (*sel + 1) % *n;
        if (e.type == EV_UP || e.type == EV_PREV || e.type == EV_SWIPE_R) *sel = (*sel + *n - 1) % *n;
    }
}
static void app_sleep_pics(void)
{
    int n = sp_count(), sel = 0;
    bool redraw = true, blank = false, stop = false;       /* blank: converting used the framebuffer; stop: it failed */
    uint16_t todo = 0;
    mkdir(SP_DIR, 0775);
    while (s_fatal == ESP_OK) {
        if (redraw) { todo = sp_page(sel, n); if (stop) todo = 0; show_full(); redraw = blank = false; }
        const event_t e = wait_event(todo ? 60 : -1);
        const int pg = sel / SP_PER, np = n ? (n + SP_PER - 1) / SP_PER : 1;
        if (e.type == EV_TIMER) {                          /* the next one; the screen follows row by row */
            if (!todo) continue;
            char name[SP_NAME], img[300], cov[300];
            int k = 0;
            while (!(todo >> k & 1)) k++;
            if (sp_state(pg * SP_PER + k, name, img, cov, sizeof(img)) == 0 && !sp_make(img, cov)) { stop = true; todo = 0; }
            if (s_fatal != ESP_OK) return;
            blank = true;
            todo &= (uint16_t)~(1 << k);
            if (!todo || !(todo >> (k / 3 * 3) & 7)) redraw = true;
            continue;
        }
        if (e.type == EV_HOME || !n) return;
        int to = sel, open = -1;
        if (e.type == EV_DOWN) to = (sel + 1) % n;
        else if (e.type == EV_UP) to = (sel + n - 1) % n;
        else if (e.type == EV_NEXT || e.type == EV_SWIPE_L) to = (pg + 1) % np * SP_PER;
        else if (e.type == EV_PREV || e.type == EV_SWIPE_R) to = (pg + np - 1) % np * SP_PER;
        else if (e.type == EV_SELECT) open = sel;
        else if (e.type == EV_TAP && e.y >= SP_Y0 && e.y < SP_Y0 + 3 * SP_IH) {
            const int c = e.x < SP_X0 ? 0 : (e.x - SP_X0) / SP_CW, i = pg * SP_PER + (e.y - SP_Y0) / SP_IH * 3 + (c > 2 ? 2 : c);
            if (i < n) open = i;
        }
        if (open >= 0) { sel = open; sp_view(&sel, &n); redraw = true; continue; }
        if (blank || to / SP_PER != pg) { sel = to; redraw = true; continue; }
        if (to == sel) continue;
        const int a = (to < sel ? to : sel) % SP_PER, b = (to < sel ? sel : to) % SP_PER, r0 = a / 3, r1 = b / 3;
        const int c0 = r0 == r1 ? a % 3 : 0, c1 = r0 == r1 ? b % 3 : 2;
        partial_prepare(SP_X0 + c0 * SP_CW, SP_Y0 + r0 * SP_IH, (c1 - c0 + 1) * SP_CW, (r1 - r0 + 1) * SP_IH);
        sp_sel(sel, false);
        sp_sel(to, true);
        sel = to;
        partial_show();
    }
}
