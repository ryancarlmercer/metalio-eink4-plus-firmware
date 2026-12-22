/*
 * Dashboard: weather (Open-Meteo, no account) and upcoming calendar events (any iCal .ics address), refreshed
 * every `refresh` minutes over Wi-Fi. Wi-Fi uses the networks saved in stock and is off between refreshes.
 * Each refresh also sets the clock (NTP) and stores it in the RTC.
 *
 * Calendar support is deliberately simple: single events, and repeating events with FREQ DAILY / WEEKLY
 * (with or without BYDAY) / MONTHLY (same day) / YEARLY, INTERVAL, COUNT and UNTIL. Exceptions (EXDATE) and
 * rules like "2nd Tuesday" are not expanded. Times with a TZID are taken as the device's local time.
 *
 * Keys: VOL+ = refresh now, POWER or HOME = back.
 */

#include <math.h>

/* ---------- weather ---------- */
typedef struct {
    bool ok;
    float temp, wind;
    int code;
    int days;
    char date[4][11];
    float hi[4], lo[4];
    int dcode[4], pop[4];
} weather_t;
static weather_t s_wx;

typedef struct { char *b; int n, cap; } body_t;
static void body_sink(void *ctx, const char *d, int len)
{
    body_t *s = ctx;
    if (s->n + len >= s->cap) len = s->cap - 1 - s->n;
    if (len > 0) { memcpy(s->b + s->n, d, len); s->n += len; s->b[s->n] = 0; }
}
/* number after "key": inside [p, end) */
static bool json_num(const char *p, const char *end, const char *key, float *v)
{
    char pat[40];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *k = strstr(p, pat);
    if (!k || k >= end) return false;
    *v = strtof(k + strlen(pat), NULL);
    return true;
}
/* array of numbers or strings after "key":[ ; returns how many were read */
static int json_arr(const char *p, const char *end, const char *key, float *nums, char (*strs)[11], int max)
{
    char pat[40];
    snprintf(pat, sizeof(pat), "\"%s\":[", key);
    const char *k = strstr(p, pat);
    if (!k || k >= end) return 0;
    k += strlen(pat);
    int n = 0;
    while (n < max && *k && *k != ']') {
        if (strs) {
            const char *q = strchr(k, '"'), *r = q ? strchr(q + 1, '"') : NULL;
            if (!r) break;
            const int l = (int)(r - q - 1) < 10 ? (int)(r - q - 1) : 10;
            memcpy(strs[n], q + 1, l); strs[n][l] = 0;
            k = r + 1;
        } else {
            char *e;
            nums[n] = strtof(k, &e);
            if (e == k) nums[n] = NAN;                     /* null */
            k = e;
            while (*k && *k != ',' && *k != ']') k++;
        }
        n++;
        if (*k == ',') k++;
    }
    return n;
}
static bool coord_ok(const char *s)
{
    if (!s || !*s) return false;
    for (; *s; s++) if (!strchr("0123456789.-+", *s)) return false;
    return true;
}
static bool weather_fetch(void)
{
    const char *lat = cfg_get("lat", NULL), *lon = cfg_get("lon", NULL);
    const bool f = !strcasecmp(cfg_get("units", "c"), "f");
    if (!coord_ok(lat) || !coord_ok(lon)) return false;
    char url[400];
    snprintf(url, sizeof(url),
             "https://api.open-meteo.com/v1/forecast?latitude=%s&longitude=%s&current=temperature_2m,weather_code,wind_speed_10m"
             "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max&timezone=auto&forecast_days=4%s",
             lat, lon, f ? "&temperature_unit=fahrenheit&wind_speed_unit=mph" : "");
    body_t b = { malloc(8192), 0, 8192 };
    if (!b.b) return false;
    b.b[0] = 0;
    weather_t w = { 0 };
    if (http_get(url, body_sink, &b) == 200) {
        const char *end = b.b + b.n;
        const char *cur = strstr(b.b, "\"current\":{"), *daily = strstr(b.b, "\"daily\":{");
        float c = 0;
        if (cur && daily) {
            w.ok = json_num(cur, end, "temperature_2m", &w.temp) && json_num(cur, end, "weather_code", &c);
            w.code = (int)c;
            json_num(cur, end, "wind_speed_10m", &w.wind);
            float tmp[4];
            w.days = json_arr(daily, end, "time", NULL, w.date, 4);
            json_arr(daily, end, "temperature_2m_max", w.hi, NULL, 4);
            json_arr(daily, end, "temperature_2m_min", w.lo, NULL, 4);
            json_arr(daily, end, "weather_code", tmp, NULL, 4);
            for (int i = 0; i < 4; i++) w.dcode[i] = (int)tmp[i];
            json_arr(daily, end, "precipitation_probability_max", tmp, NULL, 4);
            for (int i = 0; i < 4; i++) w.pop[i] = isnan(tmp[i]) ? -1 : (int)tmp[i];
        }
    }
    free(b.b);
    if (w.ok) s_wx = w;
    ESP_LOGI(TAG, "weather: %s", w.ok ? "ok" : "failed");
    return w.ok;
}
static const char *wmo_text(int c)
{
    switch (c) {
    case 0: return "Clear";
    case 1: return "Mostly clear";
    case 2: return "Partly cloudy";
    case 3: return "Overcast";
    case 45: case 48: return "Fog";
    case 51: case 53: case 55: return "Drizzle";
    case 56: case 57: return "Freezing drizzle";
    case 61: return "Light rain";
    case 63: return "Rain";
    case 65: return "Heavy rain";
    case 66: case 67: return "Freezing rain";
    case 71: return "Light snow";
    case 73: return "Snow";
    case 75: return "Heavy snow";
    case 77: return "Snow grains";
    case 80: case 81: case 82: return "Showers";
    case 85: case 86: return "Snow showers";
    case 95: return "Thunderstorm";
    case 96: case 99: return "Thunder, hail";
    default: return "";
    }
}

/* ---------- calendar (.ics) ---------- */
#define CAL_MAX 7
typedef struct { time_t start; bool allday; char title[64]; } cal_ev_t;
typedef struct {
    char phys[600]; int pl;                /* physical line being received */
    char line[600]; int ll;                /* logical (unfolded) line */
    bool in_ev, cancelled;
    char dtstart[64], summary[64], rrule[200];
    time_t from, to;
    cal_ev_t ev[CAL_MAX]; int n;
    int events, skipped;
} ics_t;
static cal_ev_t s_cal[CAL_MAX];
static int s_ncal = -1;                    /* -1: not configured or never fetched */

static time_t epoch_utc(int y, int mo, int d, int h, int mi, int s)
{
    if (mo <= 2) { y--; mo += 12; }
    const int64_t days = 365LL * y + y / 4 - y / 100 + y / 400 + (153 * (mo - 3) + 2) / 5 + d - 719469;
    return (time_t)(days * 86400 + h * 3600 + mi * 60 + s);
}
/* "20261222", "20261222T150000", "20261222T150000Z" -> epoch; local unless Z */
static bool ics_time(const char *v, time_t *out, bool *allday)
{
    int y, mo, d, h = 0, mi = 0, s = 0;
    if (sscanf(v, "%4d%2d%2d", &y, &mo, &d) != 3) return false;
    *allday = strlen(v) < 15;
    if (!*allday) sscanf(v + 9, "%2d%2d%2d", &h, &mi, &s);
    if (!*allday && v[15] == 'Z') { *out = epoch_utc(y, mo, d, h, mi, s); return true; }
    struct tm t = { .tm_year = y - 1900, .tm_mon = mo - 1, .tm_mday = d, .tm_hour = h, .tm_min = mi, .tm_sec = s, .tm_isdst = -1 };
    *out = mktime(&t);
    return true;
}
static void ics_add(ics_t *c, time_t st, bool allday, const char *title)
{
    if (allday ? st + 86400 <= c->from : st < c->from - 1800) return;   /* already over */
    if (st >= c->to) return;
    for (int i = 0; i < c->n; i++) if (c->ev[i].start == st && !strcmp(c->ev[i].title, title)) return;
    int i = c->n < CAL_MAX ? c->n++ : CAL_MAX;
    if (i == CAL_MAX) { if (st >= c->ev[CAL_MAX - 1].start) return; i = CAL_MAX - 1; }
    while (i > 0 && c->ev[i - 1].start > st) { c->ev[i] = c->ev[i - 1]; i--; }
    c->ev[i].start = st; c->ev[i].allday = allday;
    strlcpy(c->ev[i].title, title, sizeof(c->ev[i].title));
}
static const char *rr_get(const char *rr, const char *key, char *out, size_t n)
{
    char pat[16];
    snprintf(pat, sizeof(pat), "%s=", key);
    const char *p = rr;
    while ((p = strstr(p, pat))) {
        if (p == rr || p[-1] == ';' || p[-1] == ':') {
            p += strlen(pat);
            size_t i = 0;
            while (*p && *p != ';' && i + 1 < n) out[i++] = *p++;
            out[i] = 0;
            return out;
        }
        p++;
    }
    return NULL;
}
static void ics_expand(ics_t *c, time_t st, bool allday, const char *rr)
{
    char v[64];
    const char *freq = rr_get(rr, "FREQ", v, sizeof(v)) ? v : "";
    const int f = !strcmp(freq, "DAILY") ? 1 : !strcmp(freq, "WEEKLY") ? 2 : !strcmp(freq, "MONTHLY") ? 3 : !strcmp(freq, "YEARLY") ? 4 : 0;
    char iv[8], cnt[8], until[24], byday[64];
    const int interval = rr_get(rr, "INTERVAL", iv, sizeof(iv)) ? atoi(iv) : 1;
    const int count = rr_get(rr, "COUNT", cnt, sizeof(cnt)) ? atoi(cnt) : 0;
    time_t until_t = c->to;
    bool ad;
    if (rr_get(rr, "UNTIL", until, sizeof(until))) { ics_time(until, &until_t, &ad); if (ad) until_t += 86399; }
    int days_mask = 0;
    if (rr_get(rr, "BYDAY", byday, sizeof(byday))) {
        static const char *const dn[7] = { "SU", "MO", "TU", "WE", "TH", "FR", "SA" };
        for (char *tok = strtok(byday, ","); tok; tok = strtok(NULL, ",")) {
            if (strlen(tok) != 2) { c->skipped++; return; }      /* "2TU" style: not supported */
            for (int i = 0; i < 7; i++) if (!strcmp(tok, dn[i])) days_mask |= 1 << i;
        }
        if (f != 2 && days_mask) { c->skipped++; return; }
    }
    if (!f || interval < 1) { ics_add(c, st, allday, c->summary); return; }
    struct tm base;
    localtime_r(&st, &base);
    const time_t stop = until_t < c->to ? until_t : c->to;
    long k0 = 0;                                            /* jump close to the window for long-running series */
    const long period = f == 1 ? 86400L * interval : f == 2 ? 7 * 86400L * interval : 0;
    if (period && c->from > st + 2 * period) k0 = (long)((c->from - st) / period) - 1;
    int occ = 0;
    for (long k = k0; k < k0 + 800; k++) {
        for (int wd = 0; wd < 7; wd++) {
            struct tm t = base;
            t.tm_isdst = -1;
            if (f == 1) { if (wd) break; t.tm_mday += (int)(k * interval); }
            else if (f == 2) {
                if (!days_mask) { if (wd) break; t.tm_mday += (int)(k * 7 * interval); }
                else { if (!(days_mask & (1 << wd))) continue; t.tm_mday += (int)(k * 7 * interval) - base.tm_wday + wd; }
            } else if (f == 3) { if (wd) break; t.tm_mon += (int)(k * interval); }
            else { if (wd) break; t.tm_year += (int)(k * interval); }
            const time_t o = mktime(&t);
            if (f >= 3 && t.tm_mday != base.tm_mday) continue;     /* e.g. the 31st in a shorter month */
            if (o < st) continue;
            if (o > stop) return;
            occ++;
            if (count && k0 == 0 && occ > count) return;
            ics_add(c, o, allday, c->summary);
        }
    }
}
static void ics_unescape(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '\\' && s[1]) { s++; *o++ = *s == 'n' || *s == 'N' ? ' ' : *s; }
        else *o++ = *s;
    }
    *o = 0;
}
static void ics_logical(ics_t *c, char *l)
{
    if (!strcmp(l, "BEGIN:VEVENT")) { c->in_ev = true; c->cancelled = false; c->dtstart[0] = c->summary[0] = c->rrule[0] = 0; return; }
    if (!c->in_ev) return;
    if (!strcmp(l, "END:VEVENT")) {
        c->in_ev = false;
        c->events++;
        const char *v = strrchr(c->dtstart, ':');
        time_t st; bool allday;
        if (c->cancelled || !v || !ics_time(v + 1, &st, &allday)) return;
        if (strstr(c->dtstart, "VALUE=DATE") && !strstr(c->dtstart, "DATE-TIME")) allday = true;
        if (!c->summary[0]) strcpy(c->summary, "(no title)");
        if (c->rrule[0]) ics_expand(c, st, allday, c->rrule);
        else ics_add(c, st, allday, c->summary);
        return;
    }
    if (!strncmp(l, "DTSTART", 7) && (l[7] == ':' || l[7] == ';')) strlcpy(c->dtstart, l, sizeof(c->dtstart));
    else if (!strncmp(l, "RRULE:", 6)) strlcpy(c->rrule, l + 6, sizeof(c->rrule));
    else if (!strcmp(l, "STATUS:CANCELLED")) c->cancelled = true;
    else if (!strncmp(l, "SUMMARY", 7) && (l[7] == ':' || l[7] == ';')) {
        const char *v = strchr(l, ':');
        if (v) { strlcpy(c->summary, v + 1, sizeof(c->summary)); ics_unescape(c->summary); }
    }
}
static void ics_physical(ics_t *c)
{
    c->phys[c->pl] = 0;
    if (c->pl && c->phys[c->pl - 1] == '\r') c->phys[--c->pl] = 0;
    if (c->phys[0] == ' ' || c->phys[0] == '\t') {         /* folded continuation */
        const int add = c->pl - 1 < (int)sizeof(c->line) - 1 - c->ll ? c->pl - 1 : (int)sizeof(c->line) - 1 - c->ll;
        if (add > 0) { memcpy(c->line + c->ll, c->phys + 1, add); c->ll += add; c->line[c->ll] = 0; }
    } else {
        if (c->ll) ics_logical(c, c->line);
        strlcpy(c->line, c->phys, sizeof(c->line));
        c->ll = (int)strlen(c->line);
    }
    c->pl = 0;
}
static void ics_sink(void *ctx, const char *d, int len)
{
    ics_t *c = ctx;
    for (int i = 0; i < len; i++) {
        if (d[i] == '\n') ics_physical(c);
        else if (c->pl < (int)sizeof(c->phys) - 1) c->phys[c->pl++] = d[i];
    }
}
static bool calendar_fetch(void)
{
    const char *url = cfg_get("ics", NULL);
    if (!url || strncmp(url, "http", 4)) return false;
    char *u = strdup(url);
    if (!u) return false;
    if (!strncmp(u, "webcal://", 9)) { memmove(u + 5, u + 6, strlen(u + 6) + 1); memcpy(u, "https", 5); }
    ics_t *c = calloc(1, sizeof(ics_t));
    if (!c) { free(u); return false; }
    c->from = time(NULL);
    c->to = c->from + 14 * 86400;
    const int st = http_get(u, ics_sink, c);
    ics_physical(c);
    if (c->ll) ics_logical(c, c->line);
    const bool ok = st == 200;
    if (ok) { memcpy(s_cal, c->ev, sizeof(s_cal)); s_ncal = c->n; }
    ESP_LOGI(TAG, "calendar: status %d, %d events read, %d upcoming, %d repeat rules not supported", st, c->events, c->n, c->skipped);
    free(c);
    free(u);
    return ok;
}

/* ---------- screen ---------- */
static char s_dash_msg[64];
static time_t s_dash_updated;

static void dash_draw(void)
{
    const time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    char b[96];
    if (s_time_valid) snprintf(b, sizeof(b), "%s %d %.3s", s_wday[t.tm_wday], t.tm_mday, s_mon[t.tm_mon]);
    else strcpy(b, "Dashboard");
    draw_header(b);
    const bool f = !strcasecmp(cfg_get("units", "c"), "f");
    int y = 170;
    if (!coord_ok(cfg_get("lat", NULL))) {
        font_text(&font_body, 34, y, "Weather: add lat and lon to", 3, 0); y += 44;
        font_text(&font_body, 34, y, "custom/config.txt on the SD card.", 3, 0);
    } else if (!s_wx.ok) {
        font_text(&font_body, 34, y, "No weather yet", 3, 0);
    } else {
        snprintf(b, sizeof(b), "%.0f\xC2\xB0%s", s_wx.temp, f ? "F" : "C");
        const int w = font_text(&font_title, 34, y + 6, b, 3, 0);
        font_text(&font_body, 34 + w + 24, y, wmo_text(s_wx.code), 3, SCR_W - 34 - w - 58);
        snprintf(b, sizeof(b), "Wind %.0f %s", s_wx.wind, f ? "mph" : "km/h");
        font_text(&font_small, 34 + w + 24, y + 36, b, 2, 0);
        const int cw = (SCR_W - 68) / 4;
        for (int i = 0; i < s_wx.days && i < 4; i++) {
            const int x = 34 + i * cw + cw / 2, yy = y + 110;
            struct tm dt = { 0 };
            sscanf(s_wx.date[i], "%d-%d-%d", &dt.tm_year, &dt.tm_mon, &dt.tm_mday);
            dt.tm_year -= 1900; dt.tm_mon -= 1; dt.tm_hour = 12; dt.tm_isdst = -1;
            mktime(&dt);
            font_text_c(&font_body, x, yy, i == 0 ? "Today" : (char[4]){ s_wday[dt.tm_wday][0], s_wday[dt.tm_wday][1], s_wday[dt.tm_wday][2], 0 }, 3);
            const char *wt = wmo_text(s_wx.dcode[i]);
            if (font_width(&font_small, wt) > cw - 8) font_text(&font_small, x - (cw - 8) / 2, yy + 40, wt, 2, cw - 8);
            else font_text_c(&font_small, x, yy + 40, wt, 2);
            snprintf(b, sizeof(b), "%.0f\xC2\xB0 / %.0f\xC2\xB0", s_wx.hi[i], s_wx.lo[i]);
            font_text_c(&font_body, x, yy + 88, b, 3);
            if (s_wx.pop[i] >= 0) { snprintf(b, sizeof(b), "Rain %d%%", s_wx.pop[i]); font_text_c(&font_small, x, yy + 124, b, 2); }
        }
    }
    y = 470;
    fb_rect(24, y, SCR_W - 48, 2, L_DARK);
    y += 56;
    font_text(&font_title, 34, y, "Coming up", 3, 0);
    y += 30;
    if (!cfg_get("ics", NULL)) {
        y += 50;
        font_text(&font_body, 34, y, "Calendar: add an iCal (.ics) address", 3, 0); y += 44;
        font_text(&font_body, 34, y, "as ics = ... in custom/config.txt.", 3, 0);
    } else if (s_ncal < 0) {
        font_text(&font_body, 34, y + 50, "No calendar yet", 3, 0);
    } else if (s_ncal == 0) {
        font_text(&font_body, 34, y + 50, "Nothing in the next two weeks", 3, 0);
    } else {
        for (int i = 0; i < s_ncal; i++) {
            struct tm et;
            localtime_r(&s_cal[i].start, &et);
            char hm[12];
            const char *ap;
            fmt_hm(hm, sizeof(hm), &et, &ap);
            if (s_cal[i].allday) snprintf(b, sizeof(b), "%.3s %d %.3s, all day", s_wday[et.tm_wday], et.tm_mday, s_mon[et.tm_mon]);
            else snprintf(b, sizeof(b), "%.3s %d %.3s, %s%s%s", s_wday[et.tm_wday], et.tm_mday, s_mon[et.tm_mon], hm, ap ? " " : "", ap ? ap : "");
            font_text(&font_small, 34, y + 34, b, 2, 0);
            font_text(&font_body, 34, y + 74, s_cal[i].title, 3, SCR_W - 68);
            y += 86;
        }
    }
    if (s_dash_msg[0]) snprintf(b, sizeof(b), "%s", s_dash_msg);
    else if (s_dash_updated) {
        struct tm u; localtime_r(&s_dash_updated, &u);
        char hm[12]; const char *ap;
        fmt_hm(hm, sizeof(hm), &u, &ap);
        snprintf(b, sizeof(b), "Updated %s%s%s   VOL+: refresh   POWER: back", hm, ap ? " " : "", ap ? ap : "");
    } else b[0] = 0;
    draw_footer(b);
}

static void dash_refresh(void)
{
    const char *why = NULL;
    hw_wdt_stop();                                         /* network calls block for longer than the watchdog */
    fb_give();                                             /* Wi-Fi and TLS need the RAM; the panel keeps its picture */
    ESP_LOGI(TAG, "dashboard refresh: heap free %u KB, largest block %u KB", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
    esp_err_t err = wifi_on(&why);
    if (err == ESP_OK) {
        net_sync_time();
        weather_fetch();
        calendar_fetch();
        s_dash_updated = time(NULL);
        s_dash_msg[0] = 0;
    } else {
        snprintf(s_dash_msg, sizeof(s_dash_msg), "%s", why ? why : "Wi-Fi failed");
    }
    wifi_off();
    if (s_fatal == ESP_OK) s_fatal = fb_take();
    hw_wdt_start(4000);
}

static void app_dashboard(void)
{
    strcpy(s_dash_msg, "Connecting to Wi-Fi...");
    dash_draw();
    show_full();
    for (;;) {
        dash_refresh();
        if (s_fatal != ESP_OK) return;
        dash_draw();
        show_full();
        const int minutes = cfg_int("refresh", 30) < 5 ? 5 : cfg_int("refresh", 30);
        const int saved = s_sleep_after_s;
        s_sleep_after_s = 5;
        event_t e;
        do e = wait_event(minutes * 60 * 1000);
        while (e.type != EV_TIMER && e.type != EV_UP && e.type != EV_SELECT && e.type != EV_HOME);
        s_sleep_after_s = saved;
        if (e.type == EV_SELECT || e.type == EV_HOME) return;
    }
}
