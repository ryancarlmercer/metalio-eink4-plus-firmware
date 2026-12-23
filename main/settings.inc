/* Settings screen: every config.txt setting except the calendar address, changed on the device and saved
 * back to custom/config.txt on the card (comments and layout kept). Included from app_ui.inc. */

static void draw_message(const char *title, const char *l1, const char *l2);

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
static const char *const s_wk_names[] = { "Monday", "Sunday" };
static const char *const s_wk_vals[] = { "1", "0" };
static const char *const s_units_names[] = { "Fahrenheit (\xC2\xB0" "F, mph)", "Celsius (\xC2\xB0" "C, km/h)" };
static const char *const s_units_vals[] = { "f", "c" };
static const char *const s_sleep_names[] = { "After 1 minute", "After 2 minutes", "After 5 minutes", "After 10 minutes",
                                             "After 15 minutes", "After 30 minutes", "Never" };
static const char *const s_sleep_vals[] = { "60", "120", "300", "600", "900", "1800", "0" };
static const char *const s_onoff_names[] = { "On", "Off" };
static const char *const s_onoff_vals[] = { "1", "0" };
static const char *const s_full_names[] = { "Every 4 pages", "Every 6 pages", "Every 8 pages", "Every 10 pages",
                                            "Every 15 pages", "Every 20 pages" };
static const char *const s_full_vals[] = { "4", "6", "8", "10", "15", "20" };
static const char *const s_refr_names[] = { "Every 15 minutes", "Every 30 minutes", "Every hour", "Every 2 hours" };
static const char *const s_refr_vals[] = { "15", "30", "60", "120" };

#define OPT(k, l, d, a) { k, l, d, (int)(sizeof(a##_names) / sizeof(a##_names[0])), a##_names, a##_vals }
static const opt_t s_opts[] = {
    OPT("tz", "Time zone", "", s_tz),
    OPT("clock24", "Clock", "1", s_c24),
    OPT("week_start", "Calendar week starts on", "1", s_wk),
    OPT("units", "Weather units", "c", s_units),
    { "lat", "Weather location", NULL, 0, NULL, NULL },     /* opens the number pad */
    OPT("sleep_after", "Sleep", "60", s_sleep),
    OPT("sleep_screen", "\"Sleeping\" screen", "1", s_onoff),
    OPT("full_every", "Reader: full refresh", "8", s_full),
    OPT("refresh", "Dashboard: refresh", "30", s_refr),
};
#define OPT_N   ((int)(sizeof(s_opts) / sizeof(s_opts[0])))
#define SET_N   (OPT_N + 1)                                 /* + "Done" */
#define SET_Y0  110
#define SET_IH  96

static int opt_index(const opt_t *o)
{
    const char *v = cfg_get(o->key, o->def);
    for (int i = 0; i < o->n; i++) if (!strcmp(v, o->vals[i])) return i;
    return -1;                                               /* a value typed into config.txt by hand */
}
static void opt_value_text(int i, char *b, size_t n)
{
    const opt_t *o = &s_opts[i];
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
    const int y = SET_Y0 + i * SET_IH;
    if (sel) { fb_rect(22, y + 6, SCR_W - 44, SET_IH - 12, L_LIGHT); fb_frame(22, y + 6, SCR_W - 44, SET_IH - 12, 3, L_BLACK); }
    if (i == OPT_N) { font_text_c(&font_title, SCR_W / 2, y + 68, "Done", 3); return; }
    char v[64];
    opt_value_text(i, v, sizeof(v));
    font_text(&font_small, 44, y + 38, s_opts[i].label, 2, SCR_W - 88);
    font_text(&font_body, 44, y + 76, v, 3, SCR_W - 88);
}
static void draw_settings(int sel)
{
    draw_header("Settings");
    for (int i = 0; i < SET_N; i++) set_item(i, i == sel);
    draw_footer("VOL+ / VOL-: move    POWER or tap: change");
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

static void settings_apply(void)
{
    time_zone_setup();
    s_clock24 = cfg_int("clock24", 1);
    s_sleep_after_s = cfg_int("sleep_after", 60);
    s_sleep_screen_on = cfg_int("sleep_screen", 1) != 0;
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
        if (e.type == EV_UP || e.type == EV_PREV) to = (sel + SET_N - 1) % SET_N;
        else if (e.type == EV_DOWN || e.type == EV_NEXT) to = (sel + 1) % SET_N;
        else if (e.type == EV_SELECT) act = sel;
        else if (e.type == EV_TAP && e.y >= SET_Y0 && (e.y - SET_Y0) / SET_IH < SET_N) act = (e.y - SET_Y0) / SET_IH;
        if (to != sel) {
            const int a = to < sel ? to : sel, b = to < sel ? sel : to;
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
        if (!o->n) {                                                      /* location: the number pad */
            edit_location();
            changed = true;
            redraw = true;
            continue;
        }
        const int k = opt_index(o);
        cfg_set(o->key, o->vals[(k + 1) % o->n]);
        changed = true;
        if (!strcmp(o->key, "tz") || !strcmp(o->key, "clock24")) settings_apply();   /* the header clock changes too */
        const int a = old < act ? old : act, b = old < act ? act : old;
        partial_prepare(0, 0, SCR_W, SET_Y0 + (b + 1) * SET_IH);
        (void)a;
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
