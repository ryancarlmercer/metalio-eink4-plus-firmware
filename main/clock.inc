/*
 * Clock: large time, the date and this month's calendar. The device light-sleeps between minutes; each minute
 * only the time is redrawn (partial update of the digits), with a full refresh on the hour and at midnight.
 * Any button or tap goes back to the menu.
 */
#define CLK_TIME_Y   320                   /* baseline of the digits */
#define CLK_REGION_Y 90
#define CLK_REGION_H 300

static void fmt_hm(char *b, size_t n, const struct tm *t, const char **ampm)
{
    if (s_clock24) { snprintf(b, n, "%d:%02d", t->tm_hour, t->tm_min); if (ampm) *ampm = NULL; return; }
    const int h = t->tm_hour % 12 ? t->tm_hour % 12 : 12;
    snprintf(b, n, "%d:%02d", h, t->tm_min);
    if (ampm) *ampm = t->tm_hour < 12 ? "AM" : "PM";
}

static const char *const s_wday[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char *const s_mon[12] = { "January", "February", "March", "April", "May", "June", "July", "August",
                                       "September", "October", "November", "December" };

static void clock_draw_time(const struct tm *t)
{
    fb_rect(0, CLK_REGION_Y, SCR_W, CLK_REGION_H, L_WHITE);
    char b[8];
    const char *ampm;
    fmt_hm(b, sizeof(b), t, &ampm);
    const int w = font_width(&font_clock, b), wa = ampm ? font_width(&font_title, ampm) + 12 : 0;
    const int x = (SCR_W - w - wa) / 2;
    font_text(&font_clock, x, CLK_TIME_Y, b, 3, 0);
    if (ampm) font_text(&font_title, x + w + 12, CLK_TIME_Y, ampm, 3, 0);
}

static void clock_draw(const struct tm *t)
{
    fb_fill(L_WHITE);
    if (!s_time_valid) {
        font_text_c(&font_title, SCR_W / 2, 260, "Time not set", 3);
        font_text_c(&font_body, SCR_W / 2, 340, "Open the Dashboard once:", 3);
        font_text_c(&font_body, SCR_W / 2, 390, "it sets the clock over Wi-Fi.", 3);
        draw_footer("Any button: back");
        return;
    }
    clock_draw_time(t);
    char b[40];
    font_text_c(&font_title, SCR_W / 2, 440, s_wday[t->tm_wday], 3);
    snprintf(b, sizeof(b), "%d %s %d", t->tm_mday, s_mon[t->tm_mon], t->tm_year + 1900);
    font_text_c(&font_body, SCR_W / 2, 494, b, 2);

    /* month grid */
    const int wk0 = cfg_int("week_start", 1) ? 1 : 0;
    const int cx0 = 34, cw = (SCR_W - 68) / 7, gy = 600, rh = 74;
    fb_rect(cx0, 540, SCR_W - 68, 2, L_DARK);
    static const char *const ab[7] = { "Su", "Mo", "Tu", "We", "Th", "Fr", "Sa" };
    for (int c = 0; c < 7; c++) font_text_c(&font_small, cx0 + c * cw + cw / 2, gy, ab[(c + wk0) % 7], 2);
    struct tm first = *t;
    first.tm_mday = 1; first.tm_hour = 12; first.tm_isdst = -1;
    mktime(&first);
    struct tm nx = first;
    nx.tm_mon++; nx.tm_isdst = -1;
    mktime(&nx);
    const int days = (int)((mktime(&nx) - mktime(&first) + 43200) / 86400);
    const int lead = (first.tm_wday - wk0 + 7) % 7;
    for (int d = 1; d <= days; d++) {
        const int cell = lead + d - 1, r = cell / 7, c = cell % 7;
        const int x = cx0 + c * cw, y = gy + 20 + r * rh;
        if (d == t->tm_mday) { fb_rect(x + 6, y + 4, cw - 12, rh - 8, L_LIGHT); fb_frame(x + 6, y + 4, cw - 12, rh - 8, 3, L_BLACK); }
        snprintf(b, sizeof(b), "%d", d);
        font_text_c(&font_body, x + cw / 2, y + 50, b, 3);
    }
    const battery_t bt = battery_read();
    if (bt.ok) snprintf(b, sizeof(b), "Battery %d%%%s", bt.soc, bt.ma > 20 ? ", charging" : "");
    else b[0] = 0;
    draw_footer(b);
}

static void app_clock(void)
{
    const int saved = s_sleep_after_s;
    s_sleep_after_s = 3;                                   /* sleep between minutes almost at once */
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    clock_draw(&t);
    show_full();
    int last_min = t.tm_min, last_hour = t.tm_hour, last_day = t.tm_mday;
    while (s_fatal == ESP_OK) {
        now = time(NULL);
        localtime_r(&now, &t);
        const int ms = (60 - t.tm_sec) * 1000 + 300;
        const event_t e = wait_event(s_time_valid ? ms : -1);
        if (e.type != EV_TIMER) break;
        now = time(NULL);
        localtime_r(&now, &t);
        if (t.tm_min == last_min) continue;
        if (t.tm_hour != last_hour || t.tm_mday != last_day) {
            clock_draw(&t);
            show_full();
        } else if (pu_begin(0, CLK_REGION_Y, SCR_W, CLK_REGION_H)) {
            clock_draw_time(&t);
            show_partial_now();
        } else {
            clock_draw(&t);
            show_full();
        }
        last_min = t.tm_min; last_hour = t.tm_hour; last_day = t.tm_mday;
    }
    s_sleep_after_s = saved;
}
