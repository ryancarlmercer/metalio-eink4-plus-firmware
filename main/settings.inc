/* Settings screen: every config.txt setting except the calendar address, changed on the device and saved
 * back to custom/config.txt on the card (comments and layout kept). Included from app_ui.inc. */

static void draw_message(const char *title, const char *l1, const char *l2);
static void app_wifi(void);

typedef struct {
    const char *key, *label, *def;
    int n;
    const char *const *names, *const *vals;
} opt_t;

static const char *const s_tz_names[] = { "Pacific", "Mountain", "Arizona (no daylight saving)", "Central", "Eastern",
                                          "Alaska", "Hawaii", "UTC", "UK", "Central Europe", "Stock's setting" };
static const char *const s_tz_vals[] = { "PST8PDT,M3.2.0,M11.1.0", "MST7MDT,M3.2.0,M11.1.0", "MST7", "CST6CDT,M3.2.0,M11.1.0",
                                         "EST5EDT,M3.2.0,M11.1.0", "AKST9AKDT,M3.2.0,M11.1.0", "HST10", "UTC0",
                                         "GMT0BST,M3.5.0/1,M10.5.0", "CET-1CEST,M3.5.0,M10.5.0/3", "" };
static const char *const s_c24_names[] = { "24-hour", "12-hour" };
static const char *const s_c24_vals[] = { "1", "0" };
static const char *const s_units_names[] = { "Fahrenheit (\xC2\xB0" "F, mph)", "Celsius (\xC2\xB0" "C, km/h)" };
static const char *const s_units_vals[] = { "f", "c" };
static const char *const s_sleep_names[] = { "After 1 minute", "After 2 minutes", "After 5 minutes", "After 10 minutes",
                                             "After 15 minutes", "After 30 minutes", "Never" };
static const char *const s_slscr_names[] = { "The book's cover", "\"Sleeping\"", "The last screen" };
static const char *const s_slscr_vals[] = { "1", "2", "0" };
static const char *const s_sleep_vals[] = { "60", "120", "300", "600", "900", "1800", "0" };
static const char *const s_off_names[] = { "After 15 minutes unused", "After 30 minutes unused", "After 1 hour unused",
                                           "After 2 hours unused", "After 4 hours unused", "Never" };
static const char *const s_off_vals[] = { "15", "30", "60", "120", "240", "0" };
static const char *const s_full_names[] = { "Every 4 pages", "Every 6 pages", "Every 8 pages", "Every 10 pages",
                                            "Every 15 pages", "Every 20 pages" };
static const char *const s_full_vals[] = { "4", "6", "8", "10", "15", "20" };
static const char *const s_lib_names[] = { "Covers", "A list" };
static const char *const s_lib_vals[] = { "covers", "list" };
static const char *const s_rsize_names[] = { "Small", "Medium", "Large", "Extra large" };
static const char *const s_rsize_vals[] = { "s", "m", "l", "xl" };
static const char *const s_rmarg_names[] = { "Narrow", "Normal", "Wide" };
static const char *const s_rmarg_vals[] = { "narrow", "normal", "wide" };
static const char *const s_orient_names[] = { "Portrait", "Landscape, keys on the left", "Landscape, keys on the right", "Turns with the device" };
static const char *const s_orient_vals[] = { "portrait", "left", "right", "auto" };
static const char *const s_vcom_names[] = { "1.20 V (normal)", "1.60 V", "2.00 V" };      /* stock's "Black depth" levels */
static const char *const s_vcom_vals[] = { "1200", "1600", "2000" };
static const char *const s_refr_names[] = { "Every 15 minutes", "Every 30 minutes", "Every hour", "Every 2 hours" };
static const char *const s_refr_vals[] = { "15", "30", "60", "120" };

#define OPT(k, l, d, a) { k, l, d, (int)(sizeof(a##_names) / sizeof(a##_names[0])), a##_names, a##_vals }
#define TITLE_DEFAULT "Custom firmware"
static const opt_t s_opts[] = {
    { "title", "Home screen title", NULL, 0, NULL, NULL },  /* opens the keyboard */
    { "light", "Front light", NULL, 0, NULL, NULL },        /* opens the light screen */
    { "wifi", "Wi-Fi network", NULL, 0, NULL, NULL },       /* opens the Wi-Fi screen */
    OPT("tz", "Time zone", "", s_tz),
    OPT("clock24", "Clock", "1", s_c24),
    OPT("units", "Weather units", "c", s_units),
    { "lat", "Weather location", NULL, 0, NULL, NULL },     /* opens the number pad */
    OPT("sleep_after", "Sleep", "60", s_sleep),
    OPT("sleep_screen", "While asleep, show", "1", s_slscr),
    OPT("off_after", "Power off", "60", s_off),
    OPT("library", "Books, shown as", "covers", s_lib),
    OPT("read_size", "Reader: text size", "m", s_rsize),
    OPT("read_margins", "Reader: margins", "normal", s_rmarg),
    OPT("read_orient", "Reader: page", "portrait", s_orient),
    OPT("full_every", "Reader: full refresh", "8", s_full),
    OPT("refresh", "Dashboard: refresh", "30", s_refr),
    OPT("vcom", "Screen voltage", "1200", s_vcom),          /* each change redraws the whole screen with it */
};
#define OPT_N   ((int)(sizeof(s_opts) / sizeof(s_opts[0])))
#define SET_N   (OPT_N + 1)                                 /* + "Done" */
#define SET_Y0  110
#define SET_IH  88
#define SET_PER 11                                          /* rows per page */

static int opt_index(const opt_t *o)
{
    const char *v = cfg_get(o->key, o->def);
    for (int i = 0; i < o->n; i++) if (!strcmp(v, o->vals[i])) return i;
    return -1;                                               /* a value typed into config.txt by hand */
}
static void opt_value_text(int i, char *b, size_t n)
{
    const opt_t *o = &s_opts[i];
    if (!o->n && !strcmp(o->key, "title")) { strlcpy(b, cfg_get("title", TITLE_DEFAULT), n); return; }
    if (!o->n && !strcmp(o->key, "wifi")) {
        wifi_cred_t c[1];
        if (wifi_saved(c, 1)) { strlcpy(b, c[0].ssid, n); memset(c, 0, sizeof(c)); } else strlcpy(b, "Stock's saved network", n);
        return;
    }
    if (!o->n && !strcmp(o->key, "light")) {
        if (s_fl_bright > 0) snprintf(b, n, "On, %d%%, warmth %d%%", s_fl_bright, s_fl_warm); else strlcpy(b, "Off", n);
        return;
    }
    if (!o->n) {
        const char *la = cfg_get("lat", NULL), *lo = cfg_get("lon", NULL);
        if (la && *la && lo && *lo) snprintf(b, n, "%s, %s", la, lo); else strlcpy(b, "Not set", n);
        return;
    }
    const int k = opt_index(o);
    if (k >= 0) strlcpy(b, o->names[k], n);
    else snprintf(b, n, "%s (from config.txt)", cfg_get(o->key, ""));
}
static void set_item(int i, bool sel)
{
    const int y = SET_Y0 + i % SET_PER * SET_IH;
    if (sel) { fb_rect(22, y + 6, SCR_W - 44, SET_IH - 12, L_LIGHT); fb_frame(22, y + 6, SCR_W - 44, SET_IH - 12, 3, L_BLACK); }
    if (i == OPT_N) { font_text_c(&font_title, SCR_W / 2, y + 62, "Done", 3); return; }
    char v[64];
    opt_value_text(i, v, sizeof(v));
    font_text(&font_small, 44, y + 34, s_opts[i].label, 2, SCR_W - 88);
    font_text(&font_body, 44, y + 70, v, 3, SCR_W - 88);
}
static void draw_settings(int sel)
{
    draw_header("Settings");
    const int pg = sel / SET_PER, npg = (SET_N + SET_PER - 1) / SET_PER;
    for (int i = pg * SET_PER; i < SET_N && i < (pg + 1) * SET_PER; i++) set_item(i, i == sel);
    char f[80];
    snprintf(f, sizeof(f), "Page %d of %d    VOL+ / VOL-: move    POWER or tap: change", pg + 1, npg);
    draw_footer(f);
}

/* ---- number pad for the weather location ---- */
#define KP_Y0 470
#define KP_KH 118
#define KP_KW ((SCR_W - 60) / 3)
static const char *const s_keys[15] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "-", "0", ".", "Delete", "Cancel", "Save" };
static void draw_keypad(const char *lat, const char *lon, int field, const char *msg)
{
    draw_header("Weather location");
    font_text(&font_small, 40, 150, "Decimal degrees. South and west are negative.", 2, SCR_W - 80);
    for (int f = 0; f < 2; f++) {
        const int y = 180 + f * 130;
        font_text(&font_small, 40, y + 26, f ? "Longitude" : "Latitude", 2, 0);
        fb_frame(36, y + 38, SCR_W - 72, 72, f == field ? 5 : 2, L_BLACK);
        const char *t = f ? lon : lat;
        font_text(&font_title, 56, y + 92, *t ? t : " ", 3, SCR_W - 120);
    }
    if (msg) font_text_c(&font_small, SCR_W / 2, 450, msg, 3);
    for (int k = 0; k < 15; k++) {
        const int x = 30 + (k % 3) * KP_KW, y = KP_Y0 + (k / 3) * KP_KH;
        fb_frame(x + 6, y + 6, KP_KW - 12, KP_KH - 12, 2, L_BLACK);
        font_text_c(k < 12 ? &font_title : &font_body, x + KP_KW / 2, y + (k < 12 ? 80 : 72), s_keys[k], 3);
    }
}
static bool coord_valid(const char *s, double lim)
{
    if (!*s) return false;
    char *end;
    const double v = strtod(s, &end);
    return *end == 0 && v >= -lim && v <= lim;
}
static void edit_location(void)
{
    char f[2][16];
    strlcpy(f[0], cfg_get("lat", ""), sizeof(f[0]));
    strlcpy(f[1], cfg_get("lon", ""), sizeof(f[1]));
    int field = 0;
    const char *msg = NULL;
    draw_keypad(f[0], f[1], field, msg);
    show_full();
    while (s_fatal == ESP_OK) {
        const event_t e = wait_event(-1);
        if (e.type == EV_HOME || e.type == EV_SELECT) return;            /* cancel */
        if (e.type == EV_UP || e.type == EV_DOWN) field ^= 1;
        else if (e.type == EV_TAP) {
            if (e.y >= 180 && e.y < 440) field = e.y < 310 ? 0 : 1;
            else if (e.y >= KP_Y0 && e.y < KP_Y0 + 5 * KP_KH && e.x >= 30 && e.x < 30 + 3 * KP_KW) {
                const int k = (e.y - KP_Y0) / KP_KH * 3 + (e.x - 30) / KP_KW;
                char *t = f[field];
                const size_t n = strlen(t);
                msg = NULL;
                if (k < 12) {
                    const char c = s_keys[k][0];
                    if (c == '-') { if (n == 0) strlcat(t, "-", sizeof(f[0])); }
                    else if (c == '.') { if (!strchr(t, '.')) strlcat(t, n == 0 || (n == 1 && t[0] == '-') ? "0." : ".", sizeof(f[0])); }
                    else if (n < 10) { const char d[2] = { c, 0 }; strlcat(t, d, sizeof(f[0])); }
                } else if (k == 12) { if (n) t[n - 1] = 0; }
                else if (k == 13) return;
                else {
                    if (!coord_valid(f[0], 90)) msg = "Latitude must be between -90 and 90";
                    else if (!coord_valid(f[1], 180)) msg = "Longitude must be between -180 and 180";
                    else { cfg_set("lat", f[0]); cfg_set("lon", f[1]); return; }
                }
            } else continue;
        } else continue;
        partial_prepare(0, 140, SCR_W, 330);
        draw_keypad(f[0], f[1], field, msg);
        partial_show();
    }
}

/* ---- on-screen keyboard (home screen title, Wi-Fi passwords) ---- */
#define KB_Y0   330
#define KB_KH   104
#define KB_COLS 10
#define KB_KW   ((SCR_W - 24) / KB_COLS)
#define KB_MAX  28                                          /* the title */
#define KB_LONG 64                                          /* longest text: a WPA password is up to 63 */
static const char *const s_kb_rows[3][4] = {
    { "1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm,.-" },
    { "1234567890", "QWERTYUIOP", "ASDFGHJKL!", "ZXCVBNM?&:" },
    { "1234567890", "!@#$%^&*()", "-_=+[]{};:", "'\",./\\?|~`" },
};
static const char *s_kb_ok = "Save";                        /* the last key's label */
/* The keys, from y0 down, kh high each. Bottom rows: Shift (2 keys wide), #+= (2), Space (3), Delete (3); then
 * two wide ones (5 each). */
static void kb_keys(int y0, int kh, int layer, const char *left, const char *right)
{
    char k[2] = { 0, 0 };
    const int dy = kh * 2 / 3;                              /* baseline in a key */
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < KB_COLS; c++) {
            const int x = 12 + c * KB_KW, y = y0 + r * kh;
            fb_frame(x + 4, y + 4, KB_KW - 8, kh - 8, 2, L_BLACK);
            k[0] = s_kb_rows[layer][r][c];
            font_text_c(&font_title, x + KB_KW / 2, y + dy, k, 3);
        }
    static const struct { int c0, w; const char *t; } bot[4] = { { 0, 2, "Shift" }, { 2, 2, "#+=" }, { 4, 3, "Space" }, { 7, 3, "Delete" } };
    for (int i = 0; i < 4; i++) {
        const int x = 12 + bot[i].c0 * KB_KW, y = y0 + 4 * kh;
        if ((i == 0 && layer == 1) || (i == 1 && layer == 2)) fb_rect(x + 4, y + 4, bot[i].w * KB_KW - 8, kh - 8, L_LIGHT);
        fb_frame(x + 4, y + 4, bot[i].w * KB_KW - 8, kh - 8, 2, L_BLACK);
        font_text_c(&font_body, x + bot[i].w * KB_KW / 2, y + dy - 4, bot[i].t, 3);
    }
    for (int i = 0; i < 2; i++) {
        const int w = 5 * KB_KW, x = 12 + i * w, y = y0 + 5 * kh;
        fb_frame(x + 4, y + 4, w - 8, kh - 8, 3, L_BLACK);
        font_text_c(&font_body, x + w / 2, y + dy - 4, i ? right : left, 3);
    }
}
static bool kb_tap(const event_t *e, int y0, int kh, int *r, int *c)     /* which key a tap is on */
{
    if (e->type != EV_TAP || e->y < y0 || e->y >= y0 + 6 * kh || e->x < 12 || e->x >= 12 + KB_COLS * KB_KW) return false;
    *r = (e->y - y0) / kh; *c = (e->x - 12) / KB_KW;
    return true;
}
static void draw_keyboard(const char *label, const char *hint, const char *t, int layer)
{
    draw_header(label);
    fb_frame(24, 150, SCR_W - 48, 90, 4, L_BLACK);
    const int tw = SCR_W - 88;
    const char *v = t;                                      /* long text: show its end */
    while (*v && font_width(&font_title, v) > tw) v++;
    font_text(&font_title, 44, 212, *v ? v : " ", 3, tw);
    font_text(&font_small, 28, 290, hint, 2, SCR_W - 56);
    kb_keys(KB_Y0, KB_KH, layer, "Cancel", s_kb_ok);
}
/* Returns true and fills out (outsz bytes, at most KB_LONG + 1) when the user saves. trim drops leading and
 * trailing spaces (a title; never a password). */
static bool edit_text_ex(const char *label, const char *hint, const char *start, char *out, size_t outsz, bool trim)
{
    char t[KB_LONG + 1];
    const size_t max = (outsz < sizeof(t) ? outsz : sizeof(t)) - 1;
    strlcpy(t, start, max + 1);
    int layer = 0;
    draw_keyboard(label, hint, t, layer);
    show_full();
    while (s_fatal == ESP_OK) {
        const event_t e = wait_event(-1);
        if (e.type == EV_HOME || e.type == EV_SELECT) { memset(t, 0, sizeof(t)); return false; }
        int r, c;
        if (!kb_tap(&e, KB_Y0, KB_KH, &r, &c)) continue;
        const size_t n = strlen(t);
        bool redraw_keys = false;
        if (r < 4) {
            if (n < max) { t[n] = s_kb_rows[layer][r][c]; t[n + 1] = 0; }
            if (layer == 1) { layer = 0; redraw_keys = true; }      /* one capital, like a phone */
        } else if (r == 4) {
            if (c < 2) { layer = layer == 1 ? 0 : 1; redraw_keys = true; }
            else if (c < 4) { layer = layer == 2 ? 0 : 2; redraw_keys = true; }
            else if (c < 7) { if (n < max && (n > 0 || !trim)) { t[n] = ' '; t[n + 1] = 0; } }
            else if (n) t[n - 1] = 0;
        } else {
            if (c < 5) { memset(t, 0, sizeof(t)); return false; }
            if (trim) for (char *e2 = t + strlen(t); e2 > t && e2[-1] == ' '; ) *--e2 = 0;
            strlcpy(out, t, outsz);
            memset(t, 0, sizeof(t));
            return true;
        }
        if (redraw_keys) partial_prepare(0, 140, SCR_W, KB_Y0 + 5 * KB_KH - 140);
        else partial_prepare(24, 150, SCR_W - 48, 90);
        draw_keyboard(label, hint, t, layer);
        partial_show();
    }
    memset(t, 0, sizeof(t));
    return false;
}
static bool edit_text(const char *label, const char *start, char *out)
{
    return edit_text_ex(label, "Tap the keys. Save keeps it, Cancel leaves it as it was.", start, out, KB_MAX + 1, true);
}

static void settings_apply(void)
{
    time_zone_setup();
    s_clock24 = cfg_int("clock24", 1);
    s_sleep_after_s = cfg_int("sleep_after", 60);
    s_off_after_s = cfg_int("off_after", 60) * 60;
    s_sleep_screen_on = cfg_int("sleep_screen", 1) != 0;
    vcom_set(cfg_int("vcom", VCOM_MV));
}

static void app_settings(void)
{
    int sel = 0;
    bool changed = false, redraw = true;
    while (s_fatal == ESP_OK) {
        if (redraw) { draw_settings(sel); show_full(); redraw = false; }
        const event_t e = wait_event(-1);
        int act = -1, to = sel;
        if (e.type == EV_HOME) break;
        const int pg = sel / SET_PER, npg = (SET_N + SET_PER - 1) / SET_PER;
        if (e.type == EV_UP) to = (sel + SET_N - 1) % SET_N;
        else if (e.type == EV_DOWN) to = (sel + 1) % SET_N;
        else if (e.type == EV_NEXT || e.type == EV_SWIPE_L) to = (pg + 1) % npg * SET_PER;
        else if (e.type == EV_PREV || e.type == EV_SWIPE_R) to = (pg + npg - 1) % npg * SET_PER;
        else if (e.type == EV_SELECT) act = sel;
        else if (e.type == EV_TAP && e.y >= SET_Y0) {
            const int k = (e.y - SET_Y0) / SET_IH, i = pg * SET_PER + k;
            if (k < SET_PER && i < SET_N) act = i;
        }
        if (to != sel && to / SET_PER != pg) { sel = to; redraw = true; continue; }
        if (to != sel) {
            const int a = (to < sel ? to : sel) % SET_PER, b = (to < sel ? sel : to) % SET_PER;
            partial_prepare(22, SET_Y0 + a * SET_IH, SCR_W - 44, (b - a + 1) * SET_IH);
            sel = to;
            draw_settings(sel);
            partial_show();
            continue;
        }
        if (act < 0) continue;
        if (act == OPT_N) break;                                          /* Done */
        const int old = sel;
        sel = act;
        const opt_t *o = &s_opts[act];
        if (!o->n && !strcmp(o->key, "title")) {                          /* title: the keyboard */
            char t[KB_MAX + 1];
            if (edit_text("Home screen title", cfg_get("title", TITLE_DEFAULT), t)) cfg_set("title", *t ? t : TITLE_DEFAULT);
            changed = true;
            redraw = true;
            continue;
        }
        if (!o->n && !strcmp(o->key, "wifi")) {                           /* Wi-Fi: its own screen, saves to wifi.txt */
            app_wifi();
            redraw = true;
            continue;
        }
        if (!o->n && !strcmp(o->key, "light")) {                          /* front light: its own screen, saves itself */
            app_light();
            redraw = true;
            continue;
        }
        if (!o->n) {                                                      /* location: the number pad */
            edit_location();
            changed = true;
            redraw = true;
            continue;
        }
        const int k = opt_index(o);
        cfg_set(o->key, o->vals[(k + 1) % o->n]);
        changed = true;
        if (!strcmp(o->key, "vcom")) { settings_apply(); redraw = true; continue; }  /* seen at once, on the whole screen */
        const bool hdr = !strcmp(o->key, "tz") || !strcmp(o->key, "clock24");        /* the header clock changes too */
        if (hdr) settings_apply();
        const int r0 = (old < act ? old : act) % SET_PER, r1 = (old > act ? old : act) % SET_PER;
        const int y0 = hdr ? 0 : SET_Y0 + r0 * SET_IH;      /* only the rows that change: a small region needs little RAM */
        partial_prepare(0, y0, SCR_W, SET_Y0 + (r1 + 1) * SET_IH - y0);
        draw_settings(sel);
        partial_show();
    }
    if (changed) {
        settings_apply();
        const esp_err_t err = cfg_save();
        ESP_LOGW(TAG, "settings saved: %s", esp_err_to_name(err));
        if (err != ESP_OK) {
            draw_message("Settings", "Could not save to the SD card.", "They apply until the next restart.");
            show_full();
            vTaskDelay(pdMS_TO_TICKS(2500));
        }
    }
}
