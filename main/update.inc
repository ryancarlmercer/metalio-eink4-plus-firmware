/*
 * Updates over Wi-Fi: asks GitHub for the latest release, downloads its firmware file to the card, checks it
 * against the SHA-256 GitHub gives for it, and hands it to app_install() (app_ui.inc), as for update.bin.
 * It only looks when asked to; nothing is checked in the background. Included by app_ui.inc.
 */
#include "psa/crypto.h"
#include "release.h"

#define UPD_API  "https://api.github.com/repos/ryancarlmercer/metalio-eink4-plus-firmware/releases/latest"
#define UPD_FILE "Metalio-E-Ink4-Plus.bin"
#define UPD_PATH CUSTOM_DIR "/update-wifi.bin"            /* not update.bin: that one may be the user's own */

static void upd_busy(const char *l1, const char *l2)
{
    draw_message("Update", l1, l2);
    show_full();
}
static void upd_json(void *ctx, const char *d, int n) { rel_feed(ctx, d, n); }
typedef struct { release_t *rel; int status; } upd_check_t;
static void upd_do_check(void *a) { upd_check_t *c = a; c->status = http_get(UPD_API, upd_json, c->rel); }

/* The file on the card against the release: size, SHA-256 (read back from the card, so a bad write shows up
 * too), and that it is this program in that version. NULL when all is well. */
static const char *upd_verify(const release_t *rel)
{
    struct stat st;
    esp_app_desc_t d;
    if (stat(UPD_PATH, &st) != 0) return "Download failed: try again";
    if (st.st_size != rel->file.size) return "The download was cut short: try again";
    uint8_t *buf = heap_caps_malloc(SD_CHUNK, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    FILE *f = fopen(UPD_PATH, "rb");
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    uint8_t h[32];
    char hex[65];
    size_t hn = 0, n;
    bool ok = buf && f && psa_crypto_init() == PSA_SUCCESS && psa_hash_setup(&op, PSA_ALG_SHA_256) == PSA_SUCCESS;
    while (ok && (n = fread(buf, 1, SD_CHUNK, f)) > 0) { hw_wdt_feed(); ok = psa_hash_update(&op, buf, n) == PSA_SUCCESS; }
    if (ok && ferror(f)) ok = false;
    if (ok) ok = psa_hash_finish(&op, h, sizeof(h), &hn) == PSA_SUCCESS && hn == sizeof(h);
    psa_hash_abort(&op);
    if (f) fclose(f);
    free(buf);
    if (!ok) return "Couldn't check the download";
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", h[i]);
    if (strcasecmp(hex, rel->file.sha) != 0) return "The download is damaged: try again";
    const char *problem = fw_check(UPD_PATH, &d);
    if (problem) return problem;
    if (strcmp(d.project_name, esp_app_get_description()->project_name) || strcmp(d.version, rel->tag)) return "The release holds a different program";
    return NULL;
}

/* returns true when an update is staged and the device should restart into stock */
static bool app_update_wifi(void)
{
    const char *mine = esp_app_get_description()->version, *why = NULL, *err = NULL;
    char s[96];
    if (sd_mount() != ESP_OK) { upd_busy("Needs the SD card", NULL); vTaskDelay(pdMS_TO_TICKS(2000)); return false; }
    release_t *rel = calloc(1, sizeof(*rel));
    if (!rel) { s_fatal = ESP_ERR_NO_MEM; return false; }
    rel->want = UPD_FILE;
    upd_busy("Checking for a new version...", "This takes a few seconds");
    upd_check_t c = { .rel = rel, .status = -1 };
    gb_net(upd_do_check, &c, &why);
    bool install = false;
    if (s_fatal != ESP_OK) goto out;
    const int cmp = rel_compare(rel->tag, mine);
    sdlog("update check: status %d, latest %s, running %s", c.status, rel->tag[0] ? rel->tag : "?", mine);
    if (why) err = why;
    else if (c.status == 403 || c.status == 429) err = "GitHub is busy: try again in an hour";
    else if (c.status != 200 || !rel->done || !rel->tag[0]) err = "Couldn't reach GitHub: try again";
    else if (!rel->file.name[0] || !rel->file.url[0] || rel->file.size <= 0 || strlen(rel->file.sha) != 64) err = "The release has no file to install";
    if (err) {
        draw_message("Update", err, NULL);
        draw_footer("Any button: back");
        show_full();
        wait_event(-1);
        goto out;
    }
    for (;;) {
        draw_header("Update");
        snprintf(s, sizeof(s), cmp == 1 || cmp == 2 ? "%s is available" : cmp == 0 ? "You have the latest version" : "You have a newer version", rel->tag);
        font_text_c(&font_title, SCR_W / 2, 330, s, 3);
        snprintf(s, sizeof(s), "Installed now: %s", mine);
        font_text_c(&font_body, SCR_W / 2, 420, s, 3);
        snprintf(s, sizeof(s), "Latest release: %s, %ld KB", rel->tag, rel->file.size / 1024);
        font_text_c(&font_body, SCR_W / 2, 470, s, 3);
        font_text_c(&font_small, SCR_W / 2, 560, "Books, settings and reading positions stay on the card.", 2);
        if (err) font_text_c(&font_body, SCR_W / 2, 700, err, 3);
        fb_rect(60, 880, SCR_W - 120, 90, L_LIGHT); fb_frame(60, 880, SCR_W - 120, 90, 3, L_BLACK);
        font_text_c(&font_title, SCR_W / 2, 940, cmp > 0 ? "Download" : "Download anyway", 3);
        fb_frame(60, 990, SCR_W - 120, 90, 3, L_BLACK);
        font_text_c(&font_title, SCR_W / 2, 1050, "Back", 3);
        draw_footer("POWER: download   HOME: back");
        show_full();
        for (;;) {
            const event_t e = wait_event(-1);
            if (s_fatal != ESP_OK || e.type == EV_HOME || e.type == EV_PREV) goto out;
            if (e.type == EV_TAP && e.y >= 990 && e.y < 1080) goto out;
            if (e.type == EV_SELECT || (e.type == EV_TAP && e.y >= 880 && e.y < 970)) break;
        }
        upd_busy("Downloading...", "This can take a minute");
        err = upd_verify(rel);                             /* it may be there already, from a cancelled install */
        if (err) {
            gb_dl_t dl = { .url = rel->file.url, .path = UPD_PATH, .status = -1 };
            const int64_t t0 = esp_timer_get_time();
            why = NULL;
            gb_net(gb_do_download, &dl, &why);
            if (s_fatal != ESP_OK) goto out;
            err = why ? why : dl.fail ? "Couldn't write to the SD card" : dl.status != 200 ? "Download failed: try again" : upd_verify(rel);
            sdlog("update download: status %d, %ld bytes in %lld s: %s", dl.status, dl.bytes, (esp_timer_get_time() - t0) / 1000000, err ? err : "ok");
            if (err) { unlink(UPD_PATH); continue; }
        }
        install = app_install(UPD_PATH, "Update");
        break;
    }
out:
    free(rel);
    return install;
}

/* Home > Update */
static bool app_update(void)
{
    static const char *const rows[] = { "Check over Wi-Fi", "Install from SD card" };
    static const char *const subs[] = { "Looks for a new version on GitHub", "update.bin in the card's top folder" };
    const int c = gb_menu(rows, subs, 2, 2, "Update");
    return c == 0 ? app_update_wifi() : c == 1 ? app_update_from_sd() : false;
}
