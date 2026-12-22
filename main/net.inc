/*
 * Network: Wi-Fi with the networks saved by stock (read-only), time sync, HTTPS GET.
 * Wi-Fi runs only while the dashboard refreshes and is shut down right after, which also gives its RAM back.
 */
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "freertos/event_groups.h"

#define NET_MAX 6
typedef struct { char ssid[33]; char pass[65]; } wifi_cred_t;

/* JSON string value after "key": with escapes; returns the position after it, or NULL */
static const char *json_str(const char *p, const char *end, const char *key, char *out, size_t n)
{
    char pat[24];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *k = strstr(p, pat);
    if (!k || k >= end) return NULL;
    const char *q = strchr(k + strlen(pat), '"');
    if (!q || q >= end) return NULL;
    size_t i = 0;
    for (q++; q < end && *q != '"'; q++) {
        char c = *q;
        if (c == '\\' && q + 1 < end) {
            c = *++q;
            if (c == 'n') c = '\n'; else if (c == 't') c = '\t';
            else if (c == 'u' && q + 4 < end) { unsigned v; sscanf(q + 1, "%4x", &v); q += 4; c = v < 0x80 ? (char)v : '?'; }
        }
        if (i + 1 < n) out[i++] = c;
    }
    out[i] = 0;
    return q < end ? q + 1 : NULL;
}

/* stock keeps its networks in namespace "wifi": newer versions as blob "config" = 1 flag byte + JSON
 * {"version":1,"networks":[{"ssid":..,"password":..}]}, older ones as strings ssid/password, ssid1/password1, ... */
static int stock_wifi_creds(wifi_cred_t *out, int max)
{
    nvs_handle_t h;
    int n = 0;
    if (!stock_nvs_open() || nvs_open_from_partition("nvs", "wifi", NVS_READONLY, &h) != ESP_OK) return 0;
    size_t size = 0;
    if (nvs_get_blob(h, "config", NULL, &size) == ESP_OK && size > 2 && size < 4096) {
        char *b = malloc(size + 1);
        if (b && nvs_get_blob(h, "config", b, &size) == ESP_OK) {
            b[size] = 0;
            const char *p = b + 1, *end = b + size;
            while (n < max && p) {
                const char *s = json_str(p, end, "ssid", out[n].ssid, sizeof(out[n].ssid));
                if (!s) break;
                p = json_str(s, end, "password", out[n].pass, sizeof(out[n].pass));
                if (out[n].ssid[0]) n++;
            }
        }
        free(b);
    }
    const bool had_blob = n > 0;
    for (int i = 0; !had_blob && i < 10 && n < max; i++) {  /* older format, only if there was no blob */
        char k[12];
        size_t l = sizeof(out[n].ssid);
        snprintf(k, sizeof(k), i ? "ssid%d" : "ssid", i);
        if (nvs_get_str(h, k, out[n].ssid, &l) != ESP_OK) { if (i) break; else continue; }
        l = sizeof(out[n].pass);
        snprintf(k, sizeof(k), i ? "password%d" : "password", i);
        if (nvs_get_str(h, k, out[n].pass, &l) != ESP_OK) out[n].pass[0] = 0;
        if (out[n].ssid[0]) n++;
    }
    nvs_close(h);
    return n;
}

static EventGroupHandle_t s_net_ev;
#define NET_GOT_IP BIT0
#define NET_FAIL   BIT1
static esp_netif_t *s_sta;
static bool s_wifi_on;

static void net_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) xEventGroupSetBits(s_net_ev, NET_FAIL);
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) xEventGroupSetBits(s_net_ev, NET_GOT_IP);
}

static void wifi_off(void)
{
    if (!s_wifi_on) return;
    esp_wifi_disconnect();
    esp_wifi_stop();
    esp_wifi_deinit();
    s_wifi_on = false;
    ESP_LOGI(TAG, "wifi off, heap free %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

/* the long-lived network objects are created at start-up, before the framebuffer, so they don't split the
 * heap where the framebuffer goes back after a refresh */
static void net_init_once(void)
{
    esp_netif_init();
    esp_event_loop_create_default();
    s_sta = esp_netif_create_default_wifi_sta();
    s_net_ev = xEventGroupCreate();
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, net_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, net_event, NULL);
}

/* returns ESP_OK when connected; *why gets a short reason for the screen otherwise */
static esp_err_t wifi_on(const char **why)
{
    wifi_cred_t *cr = calloc(NET_MAX, sizeof(wifi_cred_t));
    if (!cr) { *why = "Out of memory"; return ESP_ERR_NO_MEM; }
    const int n = stock_wifi_creds(cr, NET_MAX);
    ESP_LOGI(TAG, "wifi: %d network(s) saved by stock", n);
    if (n == 0) { free(cr); *why = "No Wi-Fi saved: connect once in stock"; return ESP_ERR_NOT_FOUND; }
    wifi_init_config_t wc = WIFI_INIT_CONFIG_DEFAULT();
    wc.nvs_enable = 0;                                     /* never touch stock's NVS */
    esp_err_t err = esp_wifi_init(&wc);
    if (err != ESP_OK) { free(cr); *why = "Wi-Fi start failed"; return err; }
    s_wifi_on = true;
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_start();
    err = ESP_FAIL;
    for (int i = 0; i < n && err != ESP_OK; i++) {
        wifi_config_t c = { 0 };
        memcpy(c.sta.ssid, cr[i].ssid, strlen(cr[i].ssid));
        memcpy(c.sta.password, cr[i].pass, strlen(cr[i].pass));
        c.sta.threshold.authmode = cr[i].pass[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
        esp_wifi_set_config(WIFI_IF_STA, &c);
        xEventGroupClearBits(s_net_ev, NET_GOT_IP | NET_FAIL);
        esp_wifi_connect();
        const EventBits_t b = xEventGroupWaitBits(s_net_ev, NET_GOT_IP | NET_FAIL, pdTRUE, pdFALSE, pdMS_TO_TICKS(15000));
        ESP_LOGI(TAG, "wifi: network %d of %d: %s", i + 1, n, b & NET_GOT_IP ? "connected" : "failed");
        if (b & NET_GOT_IP) err = ESP_OK; else esp_wifi_disconnect();
    }
    memset(cr, 0, NET_MAX * sizeof(wifi_cred_t));
    free(cr);
    if (err != ESP_OK) { *why = "Couldn't join the saved Wi-Fi"; wifi_off(); }
    return err;
}

static bool net_sync_time(void)
{
    esp_sntp_config_t c = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    esp_netif_sntp_init(&c);
    const bool ok = esp_netif_sntp_sync_wait(pdMS_TO_TICKS(10000)) == ESP_OK;
    esp_netif_sntp_deinit();
    if (ok) { s_time_valid = true; rtc_store_system_time(); }
    ESP_LOGI(TAG, "time sync: %s", ok ? "ok" : "failed");
    return ok;
}

/* GET url; every chunk of the body goes to on_data. Follows redirects. Returns the HTTP status or -1. */
typedef void (*http_data_cb_t)(void *ctx, const char *data, int len);
typedef struct { http_data_cb_t cb; void *ctx; } http_sink_t;
static esp_err_t http_event(esp_http_client_event_t *e)
{
    http_sink_t *s = e->user_data;
    if (e->event_id == HTTP_EVENT_ON_DATA && s && s->cb && esp_http_client_get_status_code(e->client) == 200)
        s->cb(s->ctx, e->data, e->data_len);
    return ESP_OK;
}
static int http_get(const char *url, http_data_cb_t cb, void *ctx)
{
    http_sink_t sink = { cb, ctx };
    esp_http_client_config_t c = {
        .url = url, .event_handler = http_event, .user_data = &sink, .timeout_ms = 15000,
        .crt_bundle_attach = esp_crt_bundle_attach, .buffer_size = 2048, .buffer_size_tx = 1024,
        .max_redirection_count = 5,
    };
    esp_http_client_handle_t h = esp_http_client_init(&c);
    if (!h) return -1;
    esp_err_t err = esp_http_client_perform(h);
    const int status = err == ESP_OK ? esp_http_client_get_status_code(h) : -1;
    ESP_LOGI(TAG, "GET %.40s...: %s, status %d", url, esp_err_to_name(err), status);
    esp_http_client_cleanup(h);
    return status;
}
