/*
 * Desk display: large clock, date, weather and one of your sleep pictures on one screen, for a reader on a stand. It
 * follows the way the device stands (portrait or landscape). Included by app_ui.inc after sleeppic.inc.
 *
 * The time is redrawn every minute (partial update); each hour the whole screen is, with the next picture. The weather comes over
 * Wi-Fi every `refresh` minutes, as on the Dashboard. Without pictures this month's calendar takes their place.
 * VOL+ / VOL- or a tap on the picture: another picture. POWER, HOME or a tap elsewhere: back.
 */
typedef struct { int x, y, w, h; } dk_rect_t;
static const dk_rect_t s_dk_pic[2] = { { 24, 440, 400, 711 }, { 24, 24, 358, 636 } };      /* portrait, landscape */
static const dk_rect_t s_dk_time[2] = { { 0, 30, SCR_W, 280 }, { 400, 30, 816, 250 } };
static int s_dk_k = -1;                                    /* the picture showing */

static void dk_time(const struct tm *t)
{
    const dk_rect_t r = s_dk_time[s_rot != 0];
    fb_rect(r.x, r.y, r.w, r.h, L_WHITE);
    char b[8];
    const char *ap;
    fmt_hm(b, sizeof(b), t, &ap);
    const int w = font_width(&font_clock, b), wa = ap ? font_width(&font_title, ap) + 12 : 0, x = r.x + (r.w - w - wa) / 2, y = r.y + 215;
    font_text(&font_clock, x, y, b, 3, 0);
    if (ap) font_text(&font_title, x + w + 12, y, ap, 3, 0);
}
static void dk_month(const struct tm *t, dk_rect_t r)
{
    static const char *const ab[7] = { "Su", "Mo", "Tu", "We", "Th", "Fr", "Sa" };
    const int wk0 = cfg_int("week_start", 1) ? 1 : 0, cw = r.w / 7, y0 = r.y + r.h / 2 - 230;
    char b[24];
    font_text_c(&font_title, r.x + r.w / 2, y0, s_mon[t->tm_mon], 3);
    for (int c = 0; c < 7; c++) font_text_c(&font_small, r.x + c * cw + cw / 2, y0 + 64, ab[(c + wk0) % 7], 2);
    struct tm a = *t;
    a.tm_mday = 1; a.tm_hour = 12; a.tm_isdst = -1;
    const time_t first = mktime(&a);
    struct tm z = a;
    z.tm_mon++; z.tm_isdst = -1;
    const int days = (int)((mktime(&z) - first + 43200) / 86400), lead = (a.tm_wday - wk0 + 7) % 7;
    for (int d = 1; d <= days; d++) {
        const int c = (lead + d - 1) % 7, y = y0 + 84 + (lead + d - 1) / 7 * 66, x = r.x + c * cw;
        if (d == t->tm_mday) { fb_rect(x + 1, y + 4, cw - 2, 56, L_LIGHT); fb_frame(x + 1, y + 4, cw - 2, 56, 3, L_BLACK); }
        snprintf(b, sizeof(b), "%d", d);
        font_text_c(&font_body, x + cw / 2, y + 43, b, 3);
    }
}
static void dk_day(int i, char *name, size_t n, char *hl, size_t hn)       /* "Fri", "41° / 30°" */
{
    struct tm d = { 0 };
    sscanf(s_wx.date[i], "%d-%d-%d", &d.tm_year, &d.tm_mon, &d.tm_mday);
    d.tm_year -= 1900; d.tm_mon -= 1; d.tm_hour = 12; d.tm_isdst = -1;
    mktime(&d);
    if (i) snprintf(name, n, "%.3s", s_wday[d.tm_wday]); else strlcpy(name, "Today", n);
    snprintf(hl, hn, "%.0f\xC2\xB0 / %.0f\xC2\xB0", s_wx.hi[i], s_wx.lo[i]);
}
/* Which picture to show: the one step places on (0: this one again) that can be shown; its converted copy in cov. */
static bool dk_choose(int step, char *cov, size_t cn)
{
    const int n = sp_count();
    if (!n) return false;
    if (s_dk_k < 0) { s_dk_k = (int)(esp_random() % (uint32_t)n); step = 0; }
    s_dk_k = ((s_dk_k + step) % n + n) % n;
    for (int t = 0; t < SP_TRIES && t < n && s_fatal == ESP_OK; t++) {
        char name[SP_NAME], img[300];
        int st = sp_state(s_dk_k, name, img, cov, cn);
        if (st == 0) {
            const int rot = s_rot;
            s_rot = 0;
            const bool ok = sp_make(img, cov);
            s_rot = rot;
            if (s_fatal != ESP_OK) return false;
            st = ok ? sp_state(s_dk_k, name, img, cov, cn) : 2;
        }
        if (st == 1) return true;
        s_dk_k = (s_dk_k + (step < 0 ? n - 1 : 1)) % n;
    }
    return false;
}
/* cov: the picture, or NULL for the calendar */
static void dk_draw(const struct tm *t, const char *cov)
{
    const bool land = s_rot != 0, f = !strcasecmp(cfg_get("units", "c"), "f");
    const dk_rect_t p = s_dk_pic[land];
    char b[80], hl[32];
    fb_fill(L_WHITE);
    if (cov && sp_thumb(cov, p.x, p.y, p.w, p.h)) fb_frame(p.x - 2, p.y - 2, p.w + 4, p.h + 4, 2, L_BLACK);
    else { fb_rect(p.x, p.y, p.w, p.h, L_WHITE); if (s_time_valid) dk_month(t, p); }
    if (s_time_valid) {
        dk_time(t);
        snprintf(b, sizeof(b), "%s, %d %s", s_wday[t->tm_wday], t->tm_mday, s_mon[t->tm_mon]);
        font_text_c(&font_title, land ? 808 : SCR_W / 2, land ? 330 : 380, b, 3);
    } else font_text_c(&font_title, land ? 808 : SCR_W / 2, 200, "Time not set", 3);
    const bool loc = coord_ok(cfg_get("lat", NULL));
    const int x = land ? 430 : 446, w = land ? 756 : VW - 446 - 12;
    if (!s_wx.ok) tx_wrap(&font_small, x, land ? 440 : 480, w, 34, 8, loc ? "No weather yet" : "For the weather, set a location in Settings", true);
    else if (land) {
        fb_rect(x, 366, w, 2, L_DARK);
        snprintf(b, sizeof(b), "%.0f\xC2\xB0%s", s_wx.temp, f ? "F" : "C");
        const int tw = font_text(&font_b56, x, 440, b, 3, 0);
        font_text(&font_body, x + tw + 28, 420, wmo_text(s_wx.code), 3, w - tw - 28);
        snprintf(b, sizeof(b), "Wind %.0f %s", s_wx.wind, f ? "mph" : "km/h");
        font_text(&font_small, x + tw + 28, 454, b, 2, 0);
        for (int i = 0; i < 4 && i < s_wx.days; i++) {
            const int cx = x + i * w / 4, cw = w / 4 - 12;
            dk_day(i, b, sizeof(b), hl, sizeof(hl));
            font_text(&font_b31, cx, 526, b, 3, cw);
            font_text(&font_body, cx, 568, hl, 3, cw);
            font_text(&font_small, cx, 604, wmo_text(s_wx.dcode[i]), 2, cw);
        }
    } else {
        snprintf(b, sizeof(b), "%.0f\xC2\xB0%s", s_wx.temp, f ? "F" : "C");
        font_text(&font_b56, x, 490, b, 3, 0);
        int y = 536 + 32 * tx_wrap(&font_small, x, 536, w, 32, 2, wmo_text(s_wx.code), true);
        snprintf(b, sizeof(b), "Wind %.0f %s", s_wx.wind, f ? "mph" : "km/h");
        font_text(&font_small, x, y, b, 2, w);
        for (int i = 0; i < 4 && i < s_wx.days; i++) {
            y = 654 + i * 132;
            fb_rect(x, y - 38, w, 2, L_LIGHT);
            dk_day(i, b, sizeof(b), hl, sizeof(hl));
            font_text(&font_b31, x, y, b, 3, w);
            font_text(&font_body, x, y + 40, hl, 3, w);
            font_text(&font_small, x, y + 74, wmo_text(s_wx.dcode[i]), 2, w);
        }
    }
    const battery_t bt = battery_read();
    b[0] = 0;
    if (bt.ok) snprintf(b, sizeof(b), "Battery %d%%%s", bt.soc, bt.ma > 20 ? ", charging" : "");
    if (s_dash_msg[0]) snprintf(b + strlen(b), sizeof(b) - strlen(b), "%s%s", b[0] ? "    " : "", s_dash_msg);
    if (land) font_text(&font_small, x, 656, b, 2, w); else font_text_c(&font_small, SCR_W / 2, SCR_H - 26, b, 2);
}
static void app_desk(void)
{
    const int saved = s_sleep_after_s;
    char cov[300];
    int step = 0, o;
    bool full = true;
    time_t now = time(NULL);
    struct tm t;
    s_dash_msg[0] = 0;
    accel_on(true);
    vTaskDelay(pdMS_TO_TICKS(250));                        /* its first measurements */
    if ((o = accel_orient()) >= 0) s_rot = o;
    localtime_r(&now, &t);
    bool pic = dk_choose(0, cov, sizeof(cov));
    if (s_fatal == ESP_OK) { dk_draw(&t, pic ? cov : NULL); show_full(); }
    int64_t next_wx = s_wx.ok && s_dash_updated && now >= s_dash_updated && now - s_dash_updated < 900 ? esp_timer_get_time() + 900000000LL : 0;
    int last_min = t.tm_min, last_hour = t.tm_hour;
    s_sleep_after_s = saved > 0 ? 3 : 0;
    while (s_fatal == ESP_OK) {
        if (esp_timer_get_time() >= next_wx && (coord_ok(cfg_get("lat", NULL)) || !s_time_valid)) {
            const int m = cfg_int("refresh", 30);
            dash_refresh();                                /* the screen's memory was lent out: draw it all */
            next_wx = esp_timer_get_time() + (m < 5 ? 5 : m) * 60000000LL;
            full = true;
            if (s_fatal != ESP_OK) break;
        }
        now = time(NULL);
        localtime_r(&now, &t);
        if ((o = accel_orient()) >= 0 && o != s_rot) { s_rot = o; full = true; }
        if (t.tm_hour != last_hour) { step = 1; full = true; }
        if (full || step) {
            pic = dk_choose(step, cov, sizeof(cov));
            if (s_fatal != ESP_OK) break;
            dk_draw(&t, pic ? cov : NULL);
            show_full();
        } else if (t.tm_min != last_min) {
            const dk_rect_t r = s_dk_time[s_rot != 0];
            if (pu_begin(r.x, r.y, r.w, r.h)) { dk_time(&t); show_partial_now(); }
            else { dk_draw(&t, pic ? cov : NULL); show_full(); }
        }
        step = 0; full = false;
        last_min = t.tm_min; last_hour = t.tm_hour;
        now = time(NULL);
        localtime_r(&now, &t);
        if (t.tm_min != last_min) continue;
        const event_t e = wait_event((60 - t.tm_sec) * 1000 + 300);
        if (e.type == EV_TIMER) continue;
        const dk_rect_t p = s_dk_pic[s_rot != 0];
        if (e.type == EV_DOWN || e.type == EV_NEXT || e.type == EV_SWIPE_L) step = 1;
        else if (e.type == EV_UP || e.type == EV_PREV || e.type == EV_SWIPE_R) step = -1;
        else if (e.type == EV_TAP && pic && e.x >= p.x && e.x < p.x + p.w && e.y >= p.y && e.y < p.y + p.h) step = 1;
        else break;
    }
    accel_on(false);
    s_rot = 0;
    s_dash_msg[0] = 0;
    s_sleep_after_s = saved;
}
