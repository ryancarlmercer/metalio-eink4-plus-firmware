/*
 * The custom firmware's application (included by powered.c when POWERED_APP is defined; reuses its panel
 * power, I2C, watchdog, BORDER and boot-slot helpers). Built on the v8 driver.
 *
 *   gfx.inc     framebuffer, fonts, full and partial updates
 *   board.inc   buttons, touch, battery, RTC, SD card and settings file, sleep, input events
 *   net.inc     Wi-Fi (stock's saved networks, read-only), time sync, HTTPS
 *   reader.inc  Books: library and reader for .txt files
 *   clock.inc   Clock: big time and month calendar, sleeps between minutes
 *   dash.inc    Dashboard: weather and calendar over Wi-Fi
 *
 * Home menu: VOL+/VOL- move, POWER opens, or tap an item. A reset or crash restarts this firmware (the boot slot
 * stays here; three crashes in a row hand over to stock, see crash_guard); "Boot stock firmware" first saves this
 * firmware to the SD card so stock offers to switch back.
 */
#include "esp_chip_info.h"
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/sdmmc_host.h"
#include "esp_image_format.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include <errno.h>
#if defined(POWERED_PARTIAL) || defined(POWERED_PORDER)
#pragma GCC diagnostic ignored "-Wunused-function"   /* app screens unused by the tests */
#endif

#include "gfx.inc"
#include "board.inc"

/* ---------------- shared screen helpers ---------------- */
static esp_err_t s_fatal = ESP_OK;         /* a failed panel update stops the app (and returns to stock) */
static int s_clock24 = 1;
static bool s_pu_ready;
static void show_full(void) { if (s_fatal == ESP_OK) s_fatal = display_update(); }
static void show_partial_now(void) { if (s_fatal == ESP_OK) s_fatal = pu_update(); }
/* call before redrawing a region; partial_show() then updates just that region (or everything when due) */
static void partial_prepare(int x, int y, int w, int h) { s_pu_ready = s_partials_since_full < PU_FULL_EVERY && pu_begin(x, y, w, h); }
static void partial_show(void)
{
    if (s_fatal != ESP_OK) return;
    s_fatal = s_pu_ready ? pu_update() : display_update();
    s_pu_ready = false;
}
static void fmt_hm(char *b, size_t n, const struct tm *t, const char **ampm);
#define HDR_H 96
static void draw_status(void)
{
    char s[24];
    int x = SCR_W - 26;
    const battery_t bt = battery_read();
    if (bt.ok) {
        const int bw = 40, bh = 22, by = 38;
        fb_frame(x - bw, by, bw, bh, 3, L_BLACK);
        fb_rect(x, by + 6, 4, bh - 12, L_BLACK);
        fb_rect(x - bw + 5, by + 5, (bw - 10) * bt.soc / 100, bh - 10, bt.ma > 20 ? L_LIGHT : L_DARK);
        x -= bw + 12;
        snprintf(s, sizeof(s), "%d%%", bt.soc);
        font_text_r(&font_small, x, 58, s, 3);
        x -= font_width(&font_small, s) + 22;
    }
    if (s_time_valid) {
        const time_t now = time(NULL);
        struct tm t;
        localtime_r(&now, &t);
        const char *ap;
        fmt_hm(s, sizeof(s), &t, &ap);
        if (ap) { strlcat(s, " ", sizeof(s)); strlcat(s, ap, sizeof(s)); }
        font_text_r(&font_small, x, 58, s, 3);
    }
}
static void draw_header(const char *title)
{
    fb_fill(L_WHITE);
    font_text(&font_title, 28, 66, title, 3, SCR_W - 28 - 250);
    draw_status();
    fb_rect(20, HDR_H - 4, SCR_W - 40, 3, L_BLACK);
}
static void draw_footer(const char *s)
{
    if (s && *s) font_text_c(&font_small, SCR_W / 2, SCR_H - 30, s, 2);
}

#include "net.inc"
#include "light.inc"
#include "reader.inc"
#include "clock.inc"
#include "dash.inc"
#include "settings.inc"
#include "wifi.inc"
#include "notes.inc"
#include "cards.inc"
#include "sleeppic.inc"
#include "desk.inc"
#include "phone.inc"
#include "gutenberg.inc"
#include "mines.inc"
#include "usbdisk.inc"

/* ---------------- home ---------------- */
static const struct { const char *title, *sub; } s_home[] = {
    { "Books", "Read .txt and EPUB books from the SD card" },
    { "Get books", "From your phone, or free from Project Gutenberg" },
    { "Notes", "Short texts, typed here or sent from your phone" },
    { "Flashcards", "Anki-style decks, a few cards every day" },
    { "Minesweeper", "Find the mines without digging one up" },
    { "Clock", "Time and calendar; sleeps between minutes" },
    { "Desk display", "Time, weather and your pictures, on a stand" },
    { "Dashboard", "Weather and 7-day forecast over Wi-Fi" },
    { "Sleep pictures", "See or delete the ones it shows while asleep" },
    { "Settings", "Front light, reader, time, weather, sleep" },
    { "USB file transfer", "The SD card as a drive on your computer" },
    { "System", "Updates, about, and the stock firmware" },
    { "Power off", "Hold POWER to turn it on again" },
};
#define HOME_N  ((int)(sizeof(s_home) / sizeof(s_home[0])))
#define HOME_Y0 120
#define HOME_IH 80
enum { HOME_BOOKS, HOME_FREE, HOME_NOTES, HOME_CARDS, HOME_MINES, HOME_CLOCK, HOME_DESK, HOME_DASH, HOME_PICS, HOME_SETTINGS, HOME_USB, HOME_SYSTEM, HOME_POWEROFF };

static void home_item(int i, bool sel)
{
    const int y = HOME_Y0 + i * HOME_IH;
    if (sel) { fb_rect(22, y + 2, SCR_W - 44, HOME_IH - 4, L_LIGHT); fb_frame(22, y + 2, SCR_W - 44, HOME_IH - 4, 3, L_BLACK); }
    font_text(&font_title, 52, y + 41, s_home[i].title, 3, SCR_W - 100);
    font_text(&font_small, 54, y + 68, s_home[i].sub, 2, SCR_W - 100);
}
static void draw_home(int sel)
{
    draw_header(cfg_get("title", "Custom firmware"));
    for (int i = 0; i < HOME_N; i++) home_item(i, i == sel);
    draw_footer("VOL+ / VOL-: move    POWER: open    or tap");
}

/* ---------------- battery ----------------
 * BQ27220 standard commands, and the rate of use worked out from custom/battery.csv (board.inc) */
static int gauge16(uint8_t reg, bool sign)
{
    uint8_t v[2];
    if (!s_gauge_ok || reg_read_n(s_gauge, reg, v, 2) != ESP_OK) return -1;
    return sign ? (int16_t)(v[0] | v[1] << 8) : (v[0] | v[1] << 8);
}
/* percent used per day since the last charge, from the log; false if there isn't enough yet */
static bool battery_rate(float *pct_day, float *hours)
{
    FILE *f = fopen(BATTERY_LOG, "r");
    if (!f) return false;
    long long t, t0 = 0, t1 = 0;
    int soc, mv, ma, s0 = -1, s1 = -1, prev = -1;
    char line[64];
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "%lld,%d,%d,%d", &t, &soc, &mv, &ma) != 4) continue;
        if (s0 < 0 || soc > prev || ma > 30 || t < t1) { t0 = t; s0 = soc; }   /* charging: start over */
        t1 = t; s1 = soc; prev = soc;
    }
    fclose(f);
    *hours = (t1 - t0) / 3600.0f;
    if (s0 < 0 || *hours < 2 || s0 - s1 < 1) return false;
    *pct_day = (s0 - s1) / *hours * 24;
    return true;
}
static void battery_lines(int *py)
{
    char s[96];
    int y = *py;
    #define BLINE(...) do { snprintf(s, sizeof(s), __VA_ARGS__); font_text(&font_body, 34, y, s, 3, SCR_W - 68); y += 50; } while (0)
    const battery_t bt = battery_read();
    if (!bt.ok) { BLINE("Battery gauge not found"); *py = y; return; }
    const int temp = gauge16(0x06, false), rem = gauge16(0x10, false), full = gauge16(0x12, false);
    const int tte = gauge16(0x16, false), ttf = gauge16(0x18, false), cyc = gauge16(0x2A, false), soh = gauge16(0x2E, false);
    BLINE("Battery %d%%, %s", bt.soc, bt.ma > 20 ? "charging" : bt.ma < -5 ? "in use" : "not charging");
    BLINE("%d.%02d V, %d mA, %d.%d \xC2\xB0" "C", bt.mv / 1000, bt.mv % 1000 / 10, bt.ma, (temp - 2731) / 10, abs(temp - 2731) % 10);
    if (rem >= 0 && full > 0) BLINE("%d of %d mAh, health %d%%, %d cycles", rem, full, soh, cyc);
    if (bt.ma > 20 && ttf > 0 && ttf < 65535) BLINE("Full in %d h %02d min", ttf / 60, ttf % 60);
    else if (bt.ma < -5 && tte > 0 && tte < 65535) BLINE("At this draw (awake): %d h %02d min left", tte / 60, tte % 60);
    float rate, hours;
    if (battery_rate(&rate, &hours)) {
        BLINE("Use: %.1f%% a day (over %.0f h)", rate, hours);
        if (rate > 0.1f) BLINE("About %.0f days left at that rate", bt.soc / rate);
    } else BLINE("Use per day: not enough data yet");
    #undef BLINE
    *py = y + 10;
}

/* ---------------- about ---------------- */
static void screen_test(void);
static void screen_about(void)
{
    draw_header("About");
    char s[96];
    int y = 170;
    const int dy = 50;
    #define LINE(...) do { snprintf(s, sizeof(s), __VA_ARGS__); font_text(&font_body, 34, y, s, 3, SCR_W - 68); y += dy; } while (0)
    const esp_app_desc_t *d = esp_app_get_description();
    LINE("Firmware %s, built %s", d->project_name, d->date);
    const esp_partition_t *run = esp_ota_get_running_partition();
    LINE("Running from %s; stock is in ota_0", run ? run->label : "?");
    battery_lines(&y);
    if (s_time_valid) {
        const time_t now = time(NULL); struct tm t; localtime_r(&now, &t);
        LINE("Time %04d-%02d-%02d %02d:%02d (%s)", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, getenv("TZ"));
    } else LINE("Time not set (open the Dashboard)");
    LINE("Touch %s, RTC %s", s_touch_ok ? "ok" : "not found", s_rtc_ok ? "ok" : "not found");
    uint64_t total = 0, freeb = 0;
    if (sd_mount() == ESP_OK && esp_vfs_fat_info(SD_MOUNT, &total, &freeb) == ESP_OK)
        LINE("SD card %llu MB, %llu MB free", total >> 20, freeb >> 20);
    else LINE("No SD card");
    LINE("Free RAM %u KB (largest block %u KB)", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
         (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
    LINE("Uptime %lld min, screen updates %d (%d partial)", esp_timer_get_time() / 60000000, s_updates + 1, s_partials);
    #undef LINE
    y += 20;
    font_text(&font_small, 34, y, "Source and docs:", 2, 0); y += 36;
    font_text(&font_small, 34, y, "github.com/ryancarlmercer/metalio-eink4-plus-firmware", 3, SCR_W - 68);
    draw_footer("VOL+: display test    Other buttons: back");
    show_full();
    if (wait_event(-1).type == EV_UP) screen_test();
}

/* ---------------- display test ---------------- */
static void screen_test(void)
{
    draw_header("Display test");
    static const char *const names[4] = { "White", "Light grey", "Dark grey", "Black" };
    for (int l = 0; l < 4; l++) {
        const int y = 130 + l * 130;
        fb_rect(40, y, 180, 100, l);
        fb_frame(40, y, 180, 100, 3, L_BLACK);
        char s[32];
        font_text(&font_body, 250, y + 46, names[l], 3, 0);
        snprintf(s, sizeof(s), "%d frames", s_level_frames[l]);
        font_text(&font_small, 250, y + 84, s, 2, 0);
    }
    int y = 700;
    font_text(&font_small, 34, y, "Small: The quick brown fox jumps over the lazy dog.", 3, SCR_W - 68); y += 60;
    font_text(&font_body, 34, y, "Body: The quick brown fox jumps over", 3, SCR_W - 68); y += 70;
    font_text(&font_title, 34, y, "Title: Quick brown fox", 3, SCR_W - 68); y += 70;
    font_text(&font_body, 34, y, "\xC3\xA9 \xC3\xBC \xC3\xB1 \xC3\x9F \xE2\x80\x9Cquotes\xE2\x80\x9D \xE2\x80\x94 \xE2\x80\xA6 \xE2\x82\xAC 25\xC2\xB0", 3, SCR_W - 68);
    draw_footer("VOL+: display test    Other buttons: back");
    show_full();
    if (wait_event(-1).type == EV_UP) screen_test();
}

/* ---------------- SD self-copy ---------------- */
#define SD_FW_PATH SD_MOUNT "/Metalio-E-Ink4-Plus.bin"
#define SD_FW_TMP  SD_MOUNT "/Metalio-E-Ink4-Plus.bin.part"
#define SD_CHUNK   4096

static esp_err_t sd_self_copy(size_t *out_len)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    ESP_RETURN_ON_FALSE(run, ESP_FAIL, TAG, "no running partition");
    esp_partition_pos_t pos = { .offset = run->address, .size = run->size };
    esp_image_metadata_t md = { 0 };
    hw_wdt_feed();
    ESP_RETURN_ON_ERROR(esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &pos, &md), TAG, "own image does not verify");
    const size_t len = md.image_len;
    *out_len = len;
    ESP_LOGW(TAG, "sd copy: own image in %s is %u bytes", run->label, (unsigned)len);

    esp_err_t err = sd_mount();
    if (err != ESP_OK) return err;

    uint8_t *a = heap_caps_malloc(SD_CHUNK, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    uint8_t *b = heap_caps_malloc(SD_CHUNK, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    FILE *f = NULL;
    int64_t t0 = esp_timer_get_time();
    if (!a || !b) { err = ESP_ERR_NO_MEM; goto out; }
    f = fopen(SD_FW_TMP, "wb");
    if (!f) { ESP_LOGE(TAG, "sd copy: open for write failed errno %d", errno); err = ESP_FAIL; goto out; }
    for (size_t off = 0; off < len && err == ESP_OK; off += SD_CHUNK) {
        const size_t n = len - off < SD_CHUNK ? len - off : SD_CHUNK;
        hw_wdt_feed();
        err = esp_partition_read(run, off, a, n);
        if (err == ESP_OK && fwrite(a, 1, n, f) != n) { ESP_LOGE(TAG, "sd copy: write failed at %u errno %d", (unsigned)off, errno); err = ESP_FAIL; }
    }
    if (err == ESP_OK && (fflush(f) != 0 || fsync(fileno(f)) != 0)) { ESP_LOGE(TAG, "sd copy: flush failed errno %d", errno); err = ESP_FAIL; }
    if (fclose(f) != 0 && err == ESP_OK) { ESP_LOGE(TAG, "sd copy: close failed errno %d", errno); err = ESP_FAIL; }
    f = NULL;
    if (err != ESP_OK) goto out;
    /* read back and compare with the partition */
    f = fopen(SD_FW_TMP, "rb");
    if (!f) { ESP_LOGE(TAG, "sd copy: reopen failed errno %d", errno); err = ESP_FAIL; goto out; }
    for (size_t off = 0; off < len && err == ESP_OK; off += SD_CHUNK) {
        const size_t n = len - off < SD_CHUNK ? len - off : SD_CHUNK;
        hw_wdt_feed();
        err = esp_partition_read(run, off, a, n);
        if (err == ESP_OK && (fread(b, 1, n, f) != n || memcmp(a, b, n) != 0)) {
            ESP_LOGE(TAG, "sd copy: read-back MISMATCH at %u", (unsigned)off); err = ESP_ERR_INVALID_CRC;
        }
    }
    if (err == ESP_OK && fgetc(f) != EOF) { ESP_LOGE(TAG, "sd copy: file longer than image"); err = ESP_ERR_INVALID_SIZE; }
    fclose(f); f = NULL;
    if (err != ESP_OK) goto out;
    if (unlink(SD_FW_PATH) != 0 && errno != ENOENT) ESP_LOGW(TAG, "sd copy: removing old file failed errno %d", errno);
    if (rename(SD_FW_TMP, SD_FW_PATH) != 0) { ESP_LOGE(TAG, "sd copy: rename failed errno %d", errno); err = ESP_FAIL; goto out; }
    ESP_LOGW(TAG, "sd copy: %s written and verified, %u bytes in %lld ms", SD_FW_PATH, (unsigned)len, (esp_timer_get_time() - t0) / 1000);
out:
    if (f) fclose(f);
    if (err != ESP_OK) unlink(SD_FW_TMP);
    free(a); free(b);
    sd_unmount();
    return err;
}


static void draw_message(const char *title, const char *l1, const char *l2)
{
    draw_header(title);
    if (l1) font_text_c(&font_body, SCR_W / 2, 440, l1, 3);
    if (l2) font_text_c(&font_body, SCR_W / 2, 500, l2, 3);
}

/* The SD copy is what stock installs when "Upgrade" is chosen at its start-up prompt. If it is an older build
 * than the one running (e.g. this one was flashed over USB), accepting that prompt would quietly put the old
 * build back. So at start-up an older copy is replaced with this one. A newer copy (a staged update) is kept. */
static time_t build_time(const esp_app_desc_t *d)
{
    static const char mon[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char m[4] = { 0 };
    struct tm t = { 0 };
    if (sscanf(d->date, "%3s %d %d", m, &t.tm_mday, &t.tm_year) != 3) return 0;
    const char *p = strstr(mon, m);
    if (!p) return 0;
    t.tm_mon = (p - mon) / 3;
    t.tm_year -= 1900;
    sscanf(d->time, "%d:%d:%d", &t.tm_hour, &t.tm_min, &t.tm_sec);
    return mktime(&t);
}
static void sd_copy_refresh(void)
{
    FILE *f = fopen(SD_FW_PATH, "rb");
    if (!f) return;                                        /* none: written when booting stock, as before */
    esp_app_desc_t d;
    const bool ok = fseek(f, sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t), SEEK_SET) == 0 &&
                    fread(&d, 1, sizeof(d), f) == sizeof(d) && d.magic_word == ESP_APP_DESC_MAGIC_WORD;
    fclose(f);
    const esp_app_desc_t *me = esp_app_get_description();
    if (ok && !memcmp(d.app_elf_sha256, me->app_elf_sha256, sizeof(d.app_elf_sha256))) return;   /* already this one */
    if (ok) { d.date[sizeof(d.date) - 1] = 0; d.time[sizeof(d.time) - 1] = 0; }
    if (ok && !strcmp(d.project_name, me->project_name) && build_time(&d) > build_time(me)) {
        ESP_LOGW(TAG, "sd copy: newer build on the card (%s %s), kept", d.date, d.time);
        return;
    }
    size_t len = 0;
    const esp_err_t err = sd_self_copy(&len);
    sdlog("sd copy refreshed (was %s %s): %s", ok ? d.date : "?", ok ? d.time : "", esp_err_to_name(err));
    ESP_LOGW(TAG, "sd copy: replaced an older copy (%s %s): %s", ok ? d.date : "?", ok ? d.time : "", esp_err_to_name(err));
}

/* ---------------- updates ----------------
 * A running app can't overwrite its own flash slot, and the other slot is stock's, so the install itself is
 * done by stock's SD upgrade: the new file is checked, moved to the name stock looks for, and the device
 * restarts into stock, which offers Upgrade and installs it into this slot. */
#define SD_UPDATE SD_MOUNT "/update.bin"
static bool s_no_self_copy;
/* is path firmware that could go in our slot? Fills in *desc; returns what's wrong, or NULL */
static const char *fw_check(const char *path, esp_app_desc_t *desc)
{
    struct stat st;
    uint8_t hdr[32 + sizeof(esp_app_desc_t)];
    const esp_partition_t *me = esp_ota_get_running_partition();
    FILE *f = fopen(path, "rb");
    const size_t got = f ? fread(hdr, 1, sizeof(hdr), f) : 0;
    if (f) fclose(f);
    const esp_image_header_t *ih = (const esp_image_header_t *)hdr;
    if (got != sizeof(hdr) || ih->magic != ESP_IMAGE_HEADER_MAGIC) return "The file is not a firmware image";
    memcpy(desc, hdr + 32, sizeof(*desc));
    if (ih->chip_id != ESP_CHIP_ID_ESP32S31) return "The file is for a different chip";
    if (desc->magic_word != ESP_APP_DESC_MAGIC_WORD) return "The file has no app description";
    if (!me || stat(path, &st) != 0 || (size_t)st.st_size > me->size) return "The file is too big for the slot";
    desc->project_name[sizeof(desc->project_name) - 1] = 0; desc->version[sizeof(desc->version) - 1] = 0;
    desc->date[sizeof(desc->date) - 1] = 0; desc->time[sizeof(desc->time) - 1] = 0;
    return NULL;
}
/* shows what path holds and asks; true when it is staged and the device should restart into stock */
static bool app_install(const char *path, const char *title)
{
    char l1[160], l2[80];
    struct stat st;
    esp_app_desc_t desc;
    const char *problem = fw_check(path, &desc);
    if (problem || stat(path, &st) != 0) {
        draw_message(title, problem ? problem : "The file can't be read", NULL);
        draw_footer("Any button: back");
        show_full();
        wait_event(-1);
        return false;
    }
    const esp_app_desc_t *cur = esp_app_get_description();
    draw_header(title);
    int y = 190;
    #define L(font, col, ...) do { snprintf(l1, sizeof(l1), __VA_ARGS__); font_text(font, 34, y, l1, col, SCR_W - 68); y += 48; } while (0)
    L(&font_body, 3, "Ready to install, %ld KB", (long)(st.st_size / 1024));
    L(&font_body, 3, "%s %s", desc.project_name, desc.version);
    L(&font_body, 3, "built %s %s", desc.date, desc.time);
    y += 20;
    L(&font_small, 2, "Installed now: %s, built %s %s", cur->version, cur->date, cur->time);
    if (strcmp(desc.project_name, cur->project_name)) { y += 10; L(&font_small, 3, "Note: this is a different program (%s).", desc.project_name); }
    if (!memcmp(desc.app_elf_sha256, cur->app_elf_sha256, sizeof(desc.app_elf_sha256))) { y += 10; L(&font_small, 3, "Note: this is the version already installed."); }
    y += 40;
    L(&font_body, 3, "To install, the device restarts into the");
    L(&font_body, 3, "stock firmware: choose Upgrade there.");
    L(&font_body, 3, "It installs this and starts it.");
    #undef L
    draw_footer("POWER: install    VOL+ / VOL-: cancel");
    show_full();
    event_t e;
    do e = wait_event(-1); while (e.type != EV_SELECT && e.type != EV_UP && e.type != EV_DOWN && e.type != EV_HOME && e.type != EV_TAP);
    if (e.type != EV_SELECT) return false;
    unlink(SD_FW_PATH);
    if (rename(path, SD_FW_PATH) != 0) {
        snprintf(l2, sizeof(l2), "Could not rename the file (errno %d)", errno);
        draw_message(title, l2, NULL);
        show_full();
        vTaskDelay(pdMS_TO_TICKS(3000));
        return false;
    }
    sdlog("update staged: %s %s", desc.project_name, desc.version);
    ESP_LOGW(TAG, "update staged as %s: %s %s", SD_FW_PATH, desc.project_name, desc.version);
    draw_message("Installing", "Restarting into the stock firmware.", "Choose Upgrade there.");
    show_full();
    for (int i = 0; i < 15; i++) { hw_wdt_feed(); vTaskDelay(pdMS_TO_TICKS(100)); }
    return true;
}
static bool app_update_from_sd(void)
{
    struct stat st;
    const char *problem = sd_mount() != ESP_OK ? "No SD card" : stat(SD_UPDATE, &st) != 0 ? "No update.bin in the top folder of the card" : NULL;
    if (!problem) return app_install(SD_UPDATE, "Update from SD card");
    draw_message("Update from SD card", problem, "Copy update.bin to the card's top folder");
    draw_footer("Any button: back");
    show_full();
    wait_event(-1);
    return false;
}
#include "update.inc"

/* Home > System; true when the device should restart into stock */
static bool app_system(void)
{
    static const char *const rows[] = { "Update", "About", "Boot stock firmware" };
    static const char *const subs[] = { "New versions over Wi-Fi or from the SD card", "Battery, memory, storage", "Saves this firmware to SD, then restarts" };
    while (s_fatal == ESP_OK) {
        const int c = gb_menu(rows, subs, 3, 3, "System");
        if (c < 0) break;
        if (c == 0 && app_update()) { s_no_self_copy = true; return true; }
        if (c == 1) screen_about();
        if (c == 2) return true;
    }
    return false;
}

/* ---------------- sleep screen ----------------
 * The framebuffer is saved to the card, a "Sleeping" screen is drawn, and on wake the saved screen is
 * read back and shown again. No card, no sleep screen: the last screen just stays up. */
#define SLEEP_SAVE CUSTOM_DIR "/screen.bin"
/* The cover of the book read last (made when the EPUB was converted), with its title and how far you are. */
static bool sleep_cover(int soc)
{
    char name[BOOK_NAME_MAX], path[300], cov[300], t[BOOK_NAME_MAX], line[64];
    long off; bool done;
    if ((cfg_int("sleep_screen", 1) & 1) == 0 || !progress_last(name, sizeof(name), &off, &done) || !is_epub(name)) return false;
    if (!epub_text_path(name, path, sizeof(path))) return false;
    epub_side_path(path, ".cov", cov, sizeof(cov));
    fb_fill(L_WHITE);
    if (!cover_draw(cov, SCR_H - 124)) return false;
    char key[BOOK_NAME_MAX + 16];
    ep_meta_t m;
    if (epub_meta_known(name, &m, key, sizeof(key)) && m.title[0]) strlcpy(t, m.title, sizeof(t)); else book_title(name, t, sizeof(t));
    if (font_width(&font_body, t) > SCR_W - 60) font_text(&font_body, 30, SCR_H - 72, t, 3, SCR_W - 60);
    else font_text_c(&font_body, SCR_W / 2, SCR_H - 72, t, 3);
    const int p = book_pct(name, off, done);
    int k = snprintf(line, sizeof(line), "Sleeping    ");
    k += p == PCT_DONE ? snprintf(line + k, sizeof(line) - k, "Finished") : snprintf(line + k, sizeof(line) - k, "%d%% read", p);
    if (soc >= 0) snprintf(line + k, sizeof(line) - k, "    Battery %d%%", soc);
    font_text_c(&font_small, SCR_W / 2, SCR_H - 28, line, 2);
    return true;
}
static bool sleep_screen(bool entering)
{
    const size_t chunk = (size_t)(HEIGHT / FB_CHUNKS) * ROW_BYTES;
    if (s_fatal != ESP_OK || !s_fb_half[0]) return false;
    if (entering) {
        if (!s_card) return false;
        FILE *f = fopen(SLEEP_SAVE, "wb");
        if (!f) return false;
        bool ok = true;
        for (int h = 0; h < FB_CHUNKS && ok; h++) { hw_wdt_feed(); ok = fwrite(s_fb_half[h], 1, chunk, f) == chunk; }
        if (fclose(f) != 0) ok = false;
        if (!ok) { ESP_LOGE(TAG, "sleep screen: saving the screen failed"); return false; }
        char line[64];
        const int rot = s_rot;
        s_rot = 0;                                          /* the sleep screen is always portrait */
        const battery_t b = battery_read();
        if (!sleep_picture() && s_fatal == ESP_OK && !sleep_cover(b.ok ? b.soc : -1)) {
            fb_fill(0);
            fb_frame(24, 24, SCR_W - 48, SCR_H - 48, 3, 3);
            font_text_c(&font_title, SCR_W / 2, 500, "Sleeping", 3);
            font_text_c(&font_body, SCR_W / 2, 590, "Press a button or touch the screen", 2);
            font_text_c(&font_body, SCR_W / 2, 635, "to wake up", 2);
            if (b.ok) { snprintf(line, sizeof(line), "Battery %d%%", b.soc); font_text_c(&font_small, SCR_W / 2, SCR_H - 90, line, 2); }
        }
        s_rot = rot;
        show_full();
        return s_fatal == ESP_OK;
    }
    FILE *f = fopen(SLEEP_SAVE, "rb");
    bool ok = f != NULL;
    for (int h = 0; h < FB_CHUNKS && ok; h++) { hw_wdt_feed(); ok = fread(s_fb_half[h], 1, chunk, f) == chunk; }
    if (f) fclose(f);
    if (!ok) {                                              /* can't happen often: say how to get going again */
        ESP_LOGE(TAG, "sleep screen: reading the screen back failed");
        const int rot = s_rot;
        s_rot = 0;
        fb_fill(0);
        draw_message("Awake", "The last screen could not be restored.", "POWER goes back to the menu.");
        s_rot = rot;
    }
    show_full();
    return true;
}

/* ---------------- power off ----------------
 * As stock does it (boards/common/display/epdiy/panel/epd_board_adapter.c, pwr_key_pulse_train): pulse the
 * TCA9555's P13 (port 1 bit 3, an output, low by default) high/low 15 times, 100 ms each, which tells the
 * power-switch chip to cut the power. The next power-on comes back to this firmware. */
static void power_off_device(void)
{
    const int rot = s_rot;
    s_rot = 0;                                              /* portrait, also when it happens while reading */
    draw_header("Powered off");
    font_text_c(&font_title, SCR_W / 2, 520, "Powered off", 3);
    font_text_c(&font_body, SCR_W / 2, 600, "Hold POWER to turn it on", 2);
    show_full();
    if (s_fatal != ESP_OK) return;
    fl_output(0);
    sdlog("power off");
    const esp_partition_t *me = esp_ota_get_running_partition();
    if (me) ESP_LOGW(TAG, "power off: next boot -> %s: %s", me->label, esp_err_to_name(esp_ota_set_boot_partition(me)));
    sd_unmount();
    uint8_t out = 0;
    reg_read(s_tca, 0x03, &out);
    for (int round = 0; round < 5; round++) {                 /* stock keeps pulsing; the power goes within the first */
        for (int i = 0; i < 15; i++) {
            hw_wdt_feed();
            reg_write(s_tca, 0x03, out | 0x08); vTaskDelay(pdMS_TO_TICKS(100));
            reg_write(s_tca, 0x03, out & ~0x08); vTaskDelay(pdMS_TO_TICKS(100));
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    /* still running (e.g. the power chip keeps it on while USB power is connected): carry on */
    ESP_LOGW(TAG, "power off: still on after the pulses");
    sd_mount();
    sdlog("power off: still on after the pulses");
    draw_message("Still on", "The device did not switch off.", "It may stay on while plugged in.");
    show_full();
    vTaskDelay(pdMS_TO_TICKS(3000));
    s_rot = rot;
}

/* ---------------- start-up ---------------- */
static esp_err_t app_init(void)
{
    ESP_RETURN_ON_ERROR(i2c_open(), TAG, "i2c");
    ESP_RETURN_ON_ERROR(power_precheck(), TAG, "power precheck");
    border_low();
    epd_lcd_config_t cfg = EPD_LCD_V8_CONFIG();
    cfg.drive_oe_mode = false;                             /* XOE/MODE held across each update */
    ESP_RETURN_ON_ERROR(epd_lcd_init(&cfg), TAG, "lcd init");
    s_expect_us = (5 + cfg.height + cfg.ckv_extra) * epd_lcd_row_us_x10() / 10;
    net_init_once();                                       /* before the framebuffer: see net.inc */
    ESP_RETURN_ON_ERROR(fb_alloc(), TAG, "framebuffer");
    ESP_RETURN_ON_ERROR(pu_alloc(), TAG, "partial update tables");
    board_init();
    sd_copy_refresh();
    s_sleep_screen = sleep_screen;
    s_auto_off = power_off_device;
    s_clock24 = cfg_int("clock24", 1);
    /* dry frames with panel power off: bus timing, then each row conversion, before anything is powered */
    fb_fill(L_WHITE);
    font_text(&font_title, 30, 200, "Dry run: Wg", 3, 0);
    epd_lcd_frame_stats_t st = { 0 };
    esp_err_t err = epd_lcd_draw_frame(NULL, NULL, &st);
    ESP_LOGI(TAG, "dry frame (power off): %s, %lu us (expect ~%lu)", esp_err_to_name(err), (unsigned long)st.frame_us, (unsigned long)s_expect_us);
    ESP_RETURN_ON_FALSE(err == ESP_OK && st.frame_us >= s_expect_us * 98 / 100 && st.frame_us <= s_expect_us * 102 / 100 + 100,
                        ESP_ERR_INVALID_STATE, TAG, "dry frame out of spec: not powering the panel");
    static const int dry_modes[] = { -2, -1, 0, APP_DRAW - 1 };
    for (size_t k = 0; k < sizeof(dry_modes) / sizeof(dry_modes[0]); k++) {
        err = epd_lcd_draw_frame(app_row, (void *)(intptr_t)dry_modes[k], &st);
        ESP_RETURN_ON_FALSE(err == ESP_OK && st.rows_filled == HEIGHT && st.max_fill_us <= APP_FILL_LIMIT_US,
                            ESP_ERR_INVALID_STATE, TAG, "row conversion dry run out of spec (mode %d: rows %lu, %lu us): not powering the panel",
                            dry_modes[k], (unsigned long)st.rows_filled, (unsigned long)st.max_fill_us);
    }
    /* partial updates, both kinds, full screen (the worst case for the row callback) */
    static const int dry_g[] = { 0, PU_LC, PU_NF - 1 };
    for (int kind = 0; kind < 2; kind++) {
        const bool ok = kind ? pu_begin_all(0, 0, SCR_W, SCR_H) : pu_begin(0, 300, SCR_W, 400);
        ESP_RETURN_ON_FALSE(ok, ESP_ERR_NO_MEM, TAG, "partial dry run: no buffer");
        for (size_t k = 0; k < sizeof(dry_g) / sizeof(dry_g[0]); k++) {
            err = epd_lcd_draw_frame(pu_row, (void *)(intptr_t)dry_g[k], &st);
            ESP_LOGI(TAG, "dry partial (%s) frame %d (power off): %s, rows %lu, slowest 4-row fill %lu us", kind ? "all" : "diff", dry_g[k],
                     esp_err_to_name(err), (unsigned long)st.rows_filled, (unsigned long)st.max_fill_us);
            ESP_RETURN_ON_FALSE(err == ESP_OK && st.rows_filled == HEIGHT && st.max_fill_us <= PU_FILL_LIMIT_US && st.frame_us <= s_expect_us * 105 / 100,
                                ESP_ERR_INVALID_STATE, TAG, "partial dry run out of spec: not powering the panel");
        }
    }
    free(s_pu_old); s_pu_old = NULL;
    ESP_LOGW(TAG, "ready: heap free %u KB, largest block %u KB", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
    return ESP_OK;
}

#if !defined(POWERED_PARTIAL) && !defined(POWERED_PORDER)
/* After a crash, the automatic restart used to go to stock (the boot slot was set to stock at start-up), and
 * stock then failed to start its PSRAM and kept restarting until the device was switched off (2026-12-23).
 * Now the boot slot stays on this firmware and a crash restarts it. If it crashes 3 times in a row, each
 * within a minute of starting, it hands over to stock (see restart_into_stock).
 * The count lives in RTC memory, which keeps its contents across restarts but not across power off. */
#define CRASH_MAGIC 0x6d43724bu
static RTC_NOINIT_ATTR uint32_t s_crash_magic, s_crashes, s_gave_up;   /* s_gave_up: we stopped on an error ourselves */
/* Stock can fail to start its PSRAM ("PSRAM chip is not connected") after esp_restart(), and then restarts forever.
 * So hand over with the LP watchdog's reset of the whole chip, the nearest thing to switching it off and on. */
static void restart_into_stock(void)
{
    return_to_stock();
    wdt_hal_init(&s_rwdt, WDT_RWDT, 0, false);
    wdt_hal_write_protect_disable(&s_rwdt);
    wdt_hal_config_stage(&s_rwdt, WDT_STAGE0, (uint32_t)((uint64_t)300 * rtc_clk_slow_freq_get_hz() / 1000), WDT_STAGE_ACTION_RESET_RTC);
    wdt_hal_enable(&s_rwdt);
    wdt_hal_feed(&s_rwdt);
    wdt_hal_write_protect_enable(&s_rwdt);
    vTaskDelay(pdMS_TO_TICKS(3000));
    esp_restart();                                         /* only if the watchdog didn't */
}
static void crash_ok(void *arg) { s_crashes = 0; }
static void crash_guard(void)
{
    const esp_reset_reason_t r = esp_reset_reason();
    const bool crash = r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT
        || (r == ESP_RST_SW && s_crash_magic == CRASH_MAGIC && s_gave_up == CRASH_MAGIC);
    s_gave_up = 0;
    if (s_crash_magic != CRASH_MAGIC) { s_crash_magic = CRASH_MAGIC; s_crashes = 0; }
    s_crashes = crash ? s_crashes + 1 : 0;
    if (crash) ESP_LOGW(TAG, "restarted after a crash (reset reason %d): %u in a row", (int)r, (unsigned)s_crashes);
    if (s_crashes >= 3) {
        s_crashes = 0;
        ESP_LOGE(TAG, "3 crashes in a row: handing over to the stock firmware");
        restart_into_stock();
    }
    const esp_partition_t *me = esp_ota_get_running_partition(), *boot = esp_ota_get_boot_partition();
    if (me && boot != me)                                  /* written only when it differs: flash wear */
        ESP_LOGW(TAG, "boot slot -> %s: %s (a reset or crash restarts this firmware)", me->label, esp_err_to_name(esp_ota_set_boot_partition(me)));
    static esp_timer_handle_t t;                           /* up for a minute: the run of crashes is over */
    const esp_timer_create_args_t a = { .callback = crash_ok, .name = "crash_ok" };
    if (esp_timer_create(&a, &t) == ESP_OK) esp_timer_start_once(t, 60 * 1000000LL);
}
void app_main(void)
{
    bool fixed = pma_fix_flash_cacheable();
    esp_rom_printf("\n#### metalio-custom: books, clock, dashboard ####\n");
    ESP_LOGI(TAG, "reset reason %d, flash cache fix: %s", (int)esp_reset_reason(), fixed ? "OK" : "FAILED");
    crash_guard();
    hw_wdt_start(4000);
    s_fatal = fixed ? app_init() : ESP_FAIL;
    int sel = 0;
    bool redraw = true;
    while (s_fatal == ESP_OK) {
        if (redraw) { draw_home(sel); show_full(); redraw = false; }
        const event_t e = wait_event(-1);
        int open = -1;
        if (e.type == EV_UP || e.type == EV_DOWN) {
            const int to = (sel + (e.type == EV_UP ? HOME_N - 1 : 1)) % HOME_N;
            const int a = to < sel ? to : sel, b = to < sel ? sel : to;
            partial_prepare(22, HOME_Y0 + a * HOME_IH, SCR_W - 44, (b - a + 1) * HOME_IH);
            sel = to;
            draw_home(sel);
            partial_show();
            continue;
        }
        if (e.type == EV_TAP && e.y < HOME_Y0 && e.x > SCR_W - 230) { screen_about(); redraw = true; continue; }   /* battery: About */
        if (e.type == EV_TAP && e.y < HOME_Y0) { fl_toggle(); continue; }      /* title bar: front light on/off */
        if (e.type == EV_SELECT) open = sel;
        else if (e.type == EV_TAP && e.y >= HOME_Y0 && (e.y - HOME_Y0) / HOME_IH < HOME_N) open = (e.y - HOME_Y0) / HOME_IH;
        if (open < 0) continue;
        sel = open;
        ESP_LOGW(TAG, "open: %s", s_home[open].title);
        bool stock = false;
        switch (open) {
        case HOME_BOOKS: app_books(); break;
        case HOME_FREE: app_gutenberg(); break;
        case HOME_NOTES: app_notes(); break;
        case HOME_CARDS: app_cards(); break;
        case HOME_MINES: app_mines(); break;
        case HOME_CLOCK: app_clock(); break;
        case HOME_DESK: app_desk(); break;
        case HOME_DASH: app_dashboard(); break;
        case HOME_PICS: app_sleep_pics(); break;
        case HOME_SETTINGS: app_settings(); break;
        case HOME_USB: app_usb_disk(); break;
        case HOME_SYSTEM: stock = app_system(); break;
        case HOME_POWEROFF: power_off_device(); break;
        }
        if (stock) break;
        redraw = true;
    }
    power_off();                                           /* no-op unless something left it on */
    if (s_fatal != ESP_OK) ESP_LOGE(TAG, "stopping: %s", esp_err_to_name(s_fatal));
    else if (!s_no_self_copy) {
        /* leave a copy of this firmware on the SD card, so stock offers to switch back */
        draw_message("Booting stock", "Saving this firmware", "to the SD card...");
        esp_err_t uerr = display_update();
        size_t len = 0;
        esp_err_t cerr = sd_self_copy(&len);
        char l2[48];
        if (cerr == ESP_OK) snprintf(l2, sizeof(l2), "Saved, %u KB", (unsigned)(len / 1024));
        else snprintf(l2, sizeof(l2), "SD copy failed (%d)", (int)cerr);
        if (uerr == ESP_OK) {
            draw_message("Booting stock", l2, cerr == ESP_OK ? "Stock will offer to switch back" : "Copy the file by hand");
            display_update();
        }
        for (int i = 0; i < 15; i++) { hw_wdt_feed(); vTaskDelay(pdMS_TO_TICKS(100)); }
    }
    fl_output(0);
    sd_unmount();
    if (s_fatal != ESP_OK) {                               /* start again here; crash_guard counts it */
        ESP_LOGW(TAG, "restarting this firmware after an error");
        s_gave_up = CRASH_MAGIC;
        vTaskDelay(pdMS_TO_TICKS(300));
        esp_restart();
    }
    ESP_LOGW(TAG, "restarting into the stock firmware");
    vTaskDelay(pdMS_TO_TICKS(300));
    restart_into_stock();
}
#endif /* app_main */

#if defined(POWERED_PARTIAL)
#include "partial_test.inc"
#endif
#if defined(POWERED_PORDER)
#include "porder_test.inc"
#endif
