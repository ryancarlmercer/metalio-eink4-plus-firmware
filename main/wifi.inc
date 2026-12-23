/* Settings > Wi-Fi network: scan, pick a network, type its password, test it and save it to custom/wifi.txt.
 * Wi-Fi needs the framebuffer's RAM (as the Dashboard does), so each scan or connection test runs with the
 * framebuffer given back and the panel keeping its last picture; the screen is drawn again afterwards. */
#define WF_MAX 12
#define WF_Y0  150
#define WF_IH  76
#define WF_BTN_Y 1060

static void wifi_busy(const char *l1, const char *l2)
{
    draw_message("Wi-Fi", l1, l2);
    show_full();
}
/* runs fn with Wi-Fi started and the framebuffer given back */
static void wifi_with_radio(void (*fn)(void *), void *arg)
{
    hw_wdt_stop();
    fb_give();
    if (wifi_start() == ESP_OK) fn(arg);
    wifi_off();
    if (s_fatal == ESP_OK) s_fatal = fb_take();
    hw_wdt_start(4000);
}

typedef struct { wifi_ap_t *ap; int n; } wf_scan_t;
static void wf_do_scan(void *a) { wf_scan_t *s = a; s->n = wifi_scan(s->ap, WF_MAX); }
typedef struct { const char *ssid, *pass; bool ok; } wf_join_t;
static void wf_do_join(void *a)
{
    wf_join_t *j = a;
    j->ok = wifi_join(j->ssid, j->pass);
    if (j->ok) net_sync_time();                            /* while we're on: set the clock */
}

static void wf_bars(int x, int y, int rssi)
{
    const int lv = rssi > -55 ? 4 : rssi > -65 ? 3 : rssi > -75 ? 2 : 1;
    for (int i = 0; i < 4; i++) {
        const int h = 10 + i * 8;
        if (i < lv) fb_rect(x + i * 14, y - h, 10, h, L_BLACK);
        else fb_frame(x + i * 14, y - h, 10, h, 2, L_DARK);
    }
}
static void wf_draw(const wifi_ap_t *ap, int n)
{
    draw_header("Wi-Fi networks");
    wifi_cred_t c[1];
    const bool have = wifi_saved(c, 1) > 0;
    char line[80];
    snprintf(line, sizeof(line), "In use: %s", have ? c[0].ssid : "stock's saved network");
    memset(c, 0, sizeof(c));
    font_text(&font_small, 34, 132, line, 2, SCR_W - 68);
    if (!n) font_text_c(&font_body, SCR_W / 2, 400, "No networks found", 3);
    for (int i = 0; i < n; i++) {
        const int y = WF_Y0 + i * WF_IH;
        fb_rect(34, y + WF_IH - 2, SCR_W - 68, 1, L_LIGHT);
        font_text(&font_body, 40, y + 50, ap[i].ssid, 3, SCR_W - 220);
        if (!ap[i].open) font_text_r(&font_small, SCR_W - 110, y + 48, "lock", 2);
        wf_bars(SCR_W - 96, y + 52, ap[i].rssi);
    }
    for (int i = 0; i < 2; i++) {
        const int w = (SCR_W - 60) / 2, x = 24 + i * (w + 12);
        fb_frame(x, WF_BTN_Y, w, 84, 3, L_BLACK);
        font_text_c(&font_body, x + w / 2, WF_BTN_Y + 56, i ? "Back" : "Scan again", 3);
    }
    draw_footer("Tap a network to connect");
}

/* one network chosen: password, test, save */
static void wf_connect(const wifi_ap_t *ap)
{
    char pass[KB_LONG + 1] = "";
    wifi_known(ap->ssid, pass, sizeof(pass));
    if (!ap->open) {
        char label[48];
        snprintf(label, sizeof(label), "Password: %s", ap->ssid);
        if (!edit_text_ex(label, "Type the Wi-Fi password, then Save. #+= has the symbols.", pass, pass, sizeof(pass), false)) {
            memset(pass, 0, sizeof(pass));
            return;
        }
    } else pass[0] = 0;
    wifi_busy("Connecting to", ap->ssid);
    wf_join_t j = { ap->ssid, pass, false };
    wifi_with_radio(wf_do_join, &j);
    ESP_LOGI(TAG, "wifi setup: %s", j.ok ? "connected" : "failed");
    if (s_fatal != ESP_OK) { memset(pass, 0, sizeof(pass)); return; }
    if (j.ok) {
        const bool saved = wifi_save(ap->ssid, pass);
        draw_message("Wi-Fi", saved ? "Connected and saved." : "Connected, but saving failed.",
                     saved ? "The Dashboard will use it." : "Is the SD card in?");
    } else draw_message("Wi-Fi", "Couldn't connect.", ap->open ? "Try again closer to it." : "Check the password and try again.");
    memset(pass, 0, sizeof(pass));
    draw_footer("Press any key");
    show_full();
    while (s_fatal == ESP_OK && wait_event(-1).type == EV_NONE) { }
}

static void app_wifi(void)
{
    wifi_ap_t *ap = calloc(WF_MAX, sizeof(*ap));
    if (!ap) return;
    for (bool scan = true; s_fatal == ESP_OK; ) {
        wf_scan_t sc = { ap, 0 };
        if (scan) {
            wifi_busy("Looking for networks...", NULL);
            wifi_with_radio(wf_do_scan, &sc);
            ESP_LOGI(TAG, "wifi setup: %d networks", sc.n);
            if (s_fatal != ESP_OK) break;
            scan = false;
        }
        static int n;
        if (sc.n || !n) n = sc.n;
        wf_draw(ap, n);
        show_full();
        int pick = -1;
        while (s_fatal == ESP_OK && pick < 0 && !scan) {
            const event_t e = wait_event(-1);
            if (e.type == EV_HOME || e.type == EV_SELECT) { free(ap); return; }
            if (e.type == EV_UP) { scan = true; break; }
            if (e.type != EV_TAP) continue;
            if (e.y >= WF_BTN_Y && e.y < WF_BTN_Y + 84) { if (e.x < SCR_W / 2) scan = true; else { free(ap); return; } }
            else if (e.y >= WF_Y0 && (e.y - WF_Y0) / WF_IH < n) pick = (e.y - WF_Y0) / WF_IH;
        }
        if (pick >= 0) {
            wf_connect(&ap[pick]);
            wifi_cred_t c[1];
            const bool done = wifi_saved(c, 1) && !strcmp(c[0].ssid, ap[pick].ssid);
            memset(c, 0, sizeof(c));
            if (done) break;                               /* connected and saved: back to Settings */
        }
    }
    free(ap);
}
