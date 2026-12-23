/*
 * Dashboard: current weather and a 7-day forecast (Open-Meteo, no account), refreshed every `refresh` minutes
 * over Wi-Fi. Wi-Fi uses the networks saved in stock and is off between refreshes.
 * Each refresh also sets the clock (NTP) and stores it in the RTC.
 *
 * Keys: VOL+ = refresh now, POWER or HOME = back.
 */

#include <math.h>

/* ---------- weather ---------- */
#define WX_DAYS 7
typedef struct {
    bool ok;
    float temp, wind;
    int code;
    int days;
    char date[WX_DAYS][11];
    float hi[WX_DAYS], lo[WX_DAYS];
    int dcode[WX_DAYS], pop[WX_DAYS];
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
             "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max&timezone=auto&forecast_days=7%s",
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
            float tmp[WX_DAYS];
            w.days = json_arr(daily, end, "time", NULL, w.date, WX_DAYS);
            json_arr(daily, end, "temperature_2m_max", w.hi, NULL, WX_DAYS);
            json_arr(daily, end, "temperature_2m_min", w.lo, NULL, WX_DAYS);
            json_arr(daily, end, "weather_code", tmp, NULL, WX_DAYS);
            for (int i = 0; i < WX_DAYS; i++) w.dcode[i] = (int)tmp[i];
            json_arr(daily, end, "precipitation_probability_max", tmp, NULL, WX_DAYS);
            for (int i = 0; i < WX_DAYS; i++) w.pop[i] = isnan(tmp[i]) ? -1 : (int)tmp[i];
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
    int y = 190;
    if (!coord_ok(cfg_get("lat", NULL))) {
        font_text(&font_body, 34, y, "Weather: set a location in Settings,", 3, 0); y += 44;
        font_text(&font_body, 34, y, "or lat and lon in custom/config.txt.", 3, 0);
    } else if (!s_wx.ok) {
        font_text(&font_body, 34, y, "No weather yet", 3, 0);
    } else {
        /* now: big temperature, conditions, wind */
        snprintf(b, sizeof(b), "%.0f\xC2\xB0%s", s_wx.temp, f ? "F" : "C");
        const int w = font_text(&font_title, 34, y + 10, b, 3, 0);
        font_text(&font_body, 34 + w + 28, y - 4, wmo_text(s_wx.code), 3, SCR_W - 34 - w - 62);
        snprintf(b, sizeof(b), "Wind %.0f %s", s_wx.wind, f ? "mph" : "km/h");
        font_text(&font_small, 34 + w + 28, y + 34, b, 2, 0);
        /* the week: one row per day */
        y = 290;
        fb_rect(24, y, SCR_W - 48, 2, L_DARK);
        y += 60;
        font_text(&font_title, 34, y, "This week", 3, 0);
        y += 20;
        for (int i = 0; i < s_wx.days && i < WX_DAYS; i++) {
            struct tm dt = { 0 };
            sscanf(s_wx.date[i], "%d-%d-%d", &dt.tm_year, &dt.tm_mon, &dt.tm_mday);
            dt.tm_year -= 1900; dt.tm_mon -= 1; dt.tm_hour = 12; dt.tm_isdst = -1;
            mktime(&dt);
            const int yy = y + 52;
            font_text(&font_body, 34, yy, i == 0 ? "Today" : s_wday[dt.tm_wday], 3, 170);
            snprintf(b, sizeof(b), "%.0f\xC2\xB0 / %.0f\xC2\xB0", s_wx.hi[i], s_wx.lo[i]);
            font_text_r(&font_body, SCR_W - 34, yy, b, 3);
            const int rw = font_width(&font_body, b);
            font_text(&font_small, 214, yy - 8, wmo_text(s_wx.dcode[i]), 2, SCR_W - 34 - rw - 230);
            if (s_wx.pop[i] >= 0) {
                snprintf(b, sizeof(b), "Rain %d%%", s_wx.pop[i]);
                font_text(&font_small, 214, yy + 24, b, 2, 0);
            }
            y += 106;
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
