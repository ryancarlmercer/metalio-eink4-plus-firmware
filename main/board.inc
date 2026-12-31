/*
 * Board: buttons, touch, battery gauge, RTC and time zone, SD card and settings file, read-only access to
 * stock's settings, light sleep, and one input-event loop for all of it. Addresses and pins are in
 * docs/HARDWARE.md; most come from stock's main/boards/metalio-e-ink4-plus/config.h.
 */
#include <sys/time.h>
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>
#include "esp_sleep.h"
#include "nvs_flash.h"
#include "nvs.h"

#define BTN_UP     (1 << 0)            /* TCA P10, VOL+ */
#define BTN_DOWN   (1 << 1)            /* TCA P11, VOL- */
#define BTN_SELECT (1 << 7)            /* TCA P17, POWER */
#define BTN_ALL    (BTN_UP | BTN_DOWN | BTN_SELECT)

#define PIN_TCA_INT    2               /* TCA9555 INT, low while an input differs from its last read */
#define PIN_TOUCH_INT  5               /* FT6336U INT, low while touched */
#define TOUCH_ADDR     0x38
#define GAUGE_ADDR     0x55            /* BQ27220 */
#define RTC_ADDR       0x51            /* PCF8563, holds UTC (stock does the same) */

static i2c_master_dev_handle_t s_touch, s_gauge, s_rtc;
static bool s_touch_ok, s_gauge_ok, s_rtc_ok;
static void sdlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static esp_err_t reg_read_n(i2c_master_dev_handle_t d, uint8_t r, uint8_t *v, size_t n)
{
    return i2c_master_transmit_receive(d, &r, 1, v, n, 50);
}
static esp_err_t board_add(uint8_t addr, i2c_master_dev_handle_t *out, bool *ok)
{
    *ok = false;
    if (i2c_master_probe(s_bus, addr, 30) != ESP_OK) return ESP_ERR_NOT_FOUND;
    i2c_device_config_t dc = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr, .scl_speed_hz = 100000 };
    esp_err_t err = i2c_master_bus_add_device(s_bus, &dc, out);
    *ok = err == ESP_OK;
    return err;
}

#define ACCEL_Y_POS_ROT 2                              /* landscape with gravity along +Y: which s_rot (1 was upside down on the device) */
/* ---------------- accelerometer: keep it off the shared interrupt line ----------------
 * The SC7A20H accelerometer's INT1 is wired-AND with the TCA9555 INT on GPIO2 (stock config.h).
 * Stock sets it to latch a motion interrupt (LIR_INT1) until AOI1_SRC is read, so after the device
 * has been moved the line stays low and every "button" wake fires at once. We don't use motion:
 * turn its interrupt off, clear the latch, and leave INT1 open-drain (released when idle). */
static i2c_master_dev_handle_t s_accel;              /* kept for the reader's auto-rotate */
static void accel_quiet(void)
{
    i2c_master_dev_handle_t a = NULL; bool ok = false; uint8_t addr = 0x19;
    if (board_add(0x19, &a, &ok) != ESP_OK) { addr = 0x18; board_add(0x18, &a, &ok); }
    if (!ok) { ESP_LOGW(TAG, "accelerometer: not found at 0x19 or 0x18"); return; }
    const int before = gpio_get_level(GPIO_NUM_2);
    uint8_t who = 0, src = 0, c3 = 0, c5 = 0, c6 = 0;
    reg_read(a, 0x0F, &who); reg_read(a, 0x22, &c3); reg_read(a, 0x24, &c5); reg_read(a, 0x25, &c6);
    reg_write(a, 0x30, 0x00);                          /* AOI1_CFG: no motion detection */
    reg_write(a, 0x22, 0x00);                          /* CTRL_REG3: nothing routed to INT1 */
    reg_write(a, 0x24, 0x00);                          /* CTRL_REG5: no latching */
    reg_read(a, 0x31, &src);                           /* AOI1_SRC: reading clears a latched interrupt */
    reg_write(a, 0x20, 0x10);                          /* CTRL_REG1: 1 Hz, axes off (stock: not full power-down) */
    reg_write(a, 0x25, 0x03);                          /* CTRL_REG6: INT1 open-drain, active low: idle = released */
    vTaskDelay(pdMS_TO_TICKS(2));
    ESP_LOGW(TAG, "accelerometer @0x%02x (id 0x%02x): was CTRL3 %02x CTRL5 %02x CTRL6 %02x, AOI1_SRC %02x; GPIO2 %d -> %d",
             addr, who, c3, c5, c6, src, before, gpio_get_level(GPIO_NUM_2));
    sdlog("accelerometer @0x%02x quieted: was CTRL3 %02x CTRL5 %02x CTRL6 %02x, AOI1_SRC %02x; GPIO2 %d -> %d",
          addr, c3, c5, c6, src, before, gpio_get_level(GPIO_NUM_2));
    s_accel = a;
}
/* Measuring, for auto-rotate: 10 Hz, X/Y/Z, block data update + high resolution (stock CTRL_REG4 0x88, ±2 g,
 * 1 mg a step after >> 4). Interrupts stay off, so the shared GPIO2 line stays quiet. Off = accel_quiet's 1 Hz. */
static int s_accel_st = -1;
static void accel_on(bool on)
{
    if (!s_accel || s_accel_st == (int)on) return;
    s_accel_st = on;
    if (on) { reg_write(s_accel, 0x23, 0x88); reg_write(s_accel, 0x20, 0x27); }
    else reg_write(s_accel, 0x20, 0x10);
}
/* Which way up, as stock decides it (accelerometer.cc: 550 mg on one axis, 150 mg more than the other):
 * 0 = portrait, 1 or 2 = landscape (s_rot values), -1 = flat or unsure. */
static int accel_orient(void)
{
    uint8_t b[6];
    if (!s_accel || reg_read_n(s_accel, 0x28 | 0x80, b, 6) != ESP_OK) return -1;
    const int x = (int16_t)(b[1] << 8 | b[0]) >> 4, y = (int16_t)(b[3] << 8 | b[2]) >> 4;
    const int ax = abs(x), ay = abs(y);
    int o = -1;
    if (ay >= 550 && ay >= ax + 150) o = y > 0 ? ACCEL_Y_POS_ROT : 3 - ACCEL_Y_POS_ROT;
    else if (ax >= 550 && ax >= ay + 150) o = 0;
    static int last = -2;
    if (o != last) { ESP_LOGI(TAG, "accelerometer: x %d y %d mg -> %d", x, y, o); last = o; }
    return o;
}

/* ---------------- buttons ---------------- */
static uint8_t s_btn_idle, s_btn_held;                     /* port 1 with nothing pressed; buttons down at the last poll */
static uint8_t btn_read_raw(bool *ok)
{
    uint8_t v = 0;
    *ok = reg_read(s_tca, 0x01, &v) == ESP_OK;
    return v;
}
/* returns a newly pressed button (debounced: two equal reads 20 ms apart), or 0 */
static uint8_t btn_poll(void)
{
    static uint8_t last_raw;
    bool ok1, ok2;
    uint8_t a = btn_read_raw(&ok1);
    vTaskDelay(pdMS_TO_TICKS(20));
    uint8_t b = btn_read_raw(&ok2);
    if (!ok1 || !ok2 || a != b) return 0;
    if (a != last_raw) { ESP_LOGI(TAG, "TCA port1 raw 0x%02x -> 0x%02x", last_raw, a); last_raw = a; }
    uint8_t pressed = (uint8_t)((a ^ s_btn_idle) & BTN_ALL);
    uint8_t fresh = (uint8_t)(pressed & ~s_btn_held);
    s_btn_held = pressed;
    if (fresh & BTN_SELECT) return BTN_SELECT;
    if (fresh & BTN_UP) return BTN_UP;
    if (fresh & BTN_DOWN) return BTN_DOWN;
    return 0;
}

/* ---------------- touch (FT6336U) ----------------
 * Registers from 0x02: touch count, then XH (event in bits 7-6), XL, YH, YL. Coordinates are portrait screen
 * pixels. Below the screen the cover glass has three printed keys that report y ~1600 (stock config.h:
 * TOUCH_VK_Y 1600, HOME x 100, PREV x 200, NEXT x 300). */
enum { TOUCH_NONE, TOUCH_DOWN, TOUCH_UP };
static int touch_read(int *x, int *y)
{
    uint8_t b[5];
    if (!s_touch_ok || reg_read_n(s_touch, 0x02, b, 5) != ESP_OK) return TOUCH_NONE;
    const int n = b[0] & 0x0F;
    if (n == 0 || n > 2) return TOUCH_UP;
    *x = ((b[1] & 0x0F) << 8) | b[2];
    *y = ((b[3] & 0x0F) << 8) | b[4];
    return ((b[1] >> 6) & 3) == 1 ? TOUCH_UP : TOUCH_DOWN;
}

/* ---------------- battery (BQ27220) ---------------- */
typedef struct { bool ok; int soc, mv, ma; } battery_t;
static battery_t battery_read(void)
{
    battery_t bt = { 0 };
    uint8_t v[2];
    if (!s_gauge_ok) return bt;
    if (reg_read_n(s_gauge, 0x2C, v, 2) != ESP_OK) return bt;
    bt.soc = v[0] | v[1] << 8;
    if (reg_read_n(s_gauge, 0x08, v, 2) == ESP_OK) bt.mv = v[0] | v[1] << 8;
    if (reg_read_n(s_gauge, 0x0C, v, 2) == ESP_OK) bt.ma = (int16_t)(v[0] | v[1] << 8);
    bt.ok = bt.soc <= 100;
    return bt;
}

/* ---------------- RTC (PCF8563, UTC) and time zone ---------------- */
static int bcd(uint8_t v) { return (v >> 4) * 10 + (v & 15); }
static uint8_t tobcd(int v) { return (uint8_t)((v / 10) << 4 | v % 10); }
static bool s_time_valid;

static bool rtc_load_system_time(void)
{
    uint8_t r[7];
    if (!s_rtc_ok || reg_read_n(s_rtc, 0x02, r, 7) != ESP_OK) return false;
    if (r[0] & 0x80) { ESP_LOGW(TAG, "RTC: clock integrity flag set, time not trusted"); return false; }
    struct tm t = { .tm_sec = bcd(r[0] & 0x7F), .tm_min = bcd(r[1] & 0x7F), .tm_hour = bcd(r[2] & 0x3F),
                    .tm_mday = bcd(r[3] & 0x3F), .tm_mon = bcd(r[5] & 0x1F) - 1, .tm_year = 100 + bcd(r[6]) };
    if (t.tm_mon < 0 || t.tm_mon > 11 || t.tm_mday < 1 || t.tm_hour > 23 || t.tm_min > 59 || t.tm_sec > 59) return false;
    /* UTC -> epoch without touching TZ */
    int y = t.tm_year + 1900, m = t.tm_mon + 1;
    if (m <= 2) { y--; m += 12; }
    const int64_t days = 365LL * y + y / 4 - y / 100 + y / 400 + (153 * (m - 3) + 2) / 5 + t.tm_mday - 719469;
    struct timeval tv = { .tv_sec = (time_t)(days * 86400 + t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec) };
    settimeofday(&tv, NULL);
    ESP_LOGI(TAG, "RTC: %04d-%02d-%02d %02d:%02d:%02d UTC", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
    return true;
}
static void rtc_store_system_time(void)
{
    time_t now = time(NULL);
    struct tm u;
    gmtime_r(&now, &u);
    uint8_t b[8] = { 0x02, tobcd(u.tm_sec), tobcd(u.tm_min), tobcd(u.tm_hour), tobcd(u.tm_mday), (uint8_t)u.tm_wday,
                     tobcd(u.tm_mon + 1), tobcd(u.tm_year % 100) };
    if (s_rtc_ok && i2c_master_transmit(s_rtc, b, sizeof(b), 50) == ESP_OK) ESP_LOGI(TAG, "RTC <- system time (UTC)");
}

/* ---------------- stock's settings, read-only ----------------
 * nvs belongs to stock and is never written: it's opened through a copy of the partition entry marked
 * read-only, so both the NVS library and the partition layer refuse any write. Wi-Fi and PHY data storage in
 * NVS are disabled in sdkconfig.defaults for the same reason. */
static bool s_stock_nvs_ok;
static bool stock_nvs_open(void)
{
    static esp_partition_t ro;
    static bool tried;
    if (tried) return s_stock_nvs_ok;
    tried = true;
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, "nvs");
    if (!p) return false;
    ro = *p;
    ro.readonly = true;
    esp_err_t err = nvs_flash_init_partition_ptr(&ro);
    ESP_LOGI(TAG, "stock settings (read-only): %s", esp_err_to_name(err));
    s_stock_nvs_ok = err == ESP_OK;
    return s_stock_nvs_ok;
}
static bool stock_nvs_i32(const char *ns, const char *key, int32_t *v)
{
    nvs_handle_t h;
    if (!stock_nvs_open() || nvs_open_from_partition("nvs", ns, NVS_READONLY, &h) != ESP_OK) return false;
    esp_err_t err = nvs_get_i32(h, key, v);
    nvs_close(h);
    return err == ESP_OK;
}

/* ---------------- SD card and the settings file ---------------- */
#define SD_MOUNT     "/sdcard"
#define CUSTOM_DIR   SD_MOUNT "/custom"
#define CONFIG_PATH  CUSTOM_DIR "/config.txt"
#define BOOKS_DIR    SD_MOUNT "/books"
static sdmmc_card_t *s_card;

static esp_err_t sd_mount(void)
{
    if (s_card) return ESP_OK;
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk = GPIO_NUM_24; slot.cmd = GPIO_NUM_25;
    slot.d0 = GPIO_NUM_20; slot.d1 = GPIO_NUM_21; slot.d2 = GPIO_NUM_22; slot.d3 = GPIO_NUM_23;
    slot.width = 4;
    slot.flags = SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    esp_vfs_fat_sdmmc_mount_config_t mc = { .format_if_mount_failed = false, .max_files = 10, .allocation_unit_size = 16 * 1024 };
    hw_wdt_feed();
    esp_err_t err = esp_vfs_fat_sdmmc_mount(SD_MOUNT, &host, &slot, &mc, &s_card);
    hw_wdt_feed();
    if (err != ESP_OK) { ESP_LOGE(TAG, "SD mount failed: %s", esp_err_to_name(err)); s_card = NULL; }
    return err;
}
static void sd_unmount(void)
{
    if (!s_card) return;
    esp_vfs_fat_sdcard_unmount(SD_MOUNT, s_card);
    s_card = NULL;
}

/* A small event log on the card (custom/log.txt), for what happens while USB is down: the chip's
 * USB port stops answering once it has been in light sleep, so the serial log ends there. */
#include <stdarg.h>
#include "driver/usb_serial_jtag.h"
#include "hal/usb_serial_jtag_ll.h"
static void sdlog(const char *fmt, ...)
{
    if (!s_card) return;
    FILE *f = fopen(CUSTOM_DIR "/log.txt", "a");
    if (!f) return;
    fprintf(f, "[%8lld ms] ", esp_timer_get_time() / 1000);
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fputc('\n', f);
    fclose(f);
}

/* config.txt: "key = value" lines, '#' starts a comment */
#define CFG_MAX 40                          /* 26 settings so far; more than this are not kept */
static struct { char key[16]; char val[200]; } s_cfg[CFG_MAX];
static int s_cfg_n;
static const char *cfg_get(const char *key, const char *def)
{
    for (int i = 0; i < s_cfg_n; i++) if (!strcmp(s_cfg[i].key, key)) return s_cfg[i].val;
    return def;
}
static int cfg_int(const char *key, int def) { const char *v = cfg_get(key, NULL); return v && *v ? atoi(v) : def; }
static const char s_cfg_template[] =
    "# Settings for the custom firmware. Lines are \"key = value\"; '#' starts a comment.\n"
    "#\n"
    "# Time zone as a POSIX TZ string. Without it, stock's UTC offset is used (no daylight saving).\n"
    "#   US Eastern:  EST5EDT,M3.2.0,M11.1.0     US Central:  CST6CDT,M3.2.0,M11.1.0\n"
    "#   US Mountain: MST7MDT,M3.2.0,M11.1.0     US Pacific:  PST8PDT,M3.2.0,M11.1.0\n"
    "#   UK: GMT0BST,M3.5.0/1,M10.5.0            Central Europe: CET-1CEST,M3.5.0,M10.5.0/3\n"
    "# tz = EST5EDT,M3.2.0,M11.1.0\n"
    "#\n"
    "# 24-hour clock (1) or 12-hour (0)\n"
    "clock24 = 1\n"
    "#\n"
    "# Dashboard weather (Open-Meteo, no account needed): your latitude and longitude, and c or f\n"
    "# lat = 51.50\n"
    "# lon = -0.12\n"
    "units = c\n"
    "#\n"
    "# Minutes between dashboard refreshes\n"
    "refresh = 30\n"
    "#\n"
    "# Reader: page turns between full refreshes, and seconds without input before the device sleeps\n"
    "full_every = 8\n"
    "sleep_after = 60\n"
    "#\n"
    "# While asleep, show the cover of the book you're reading (1),\n"
    "# your own pictures from the sleep folder (3), a plain \"Sleeping\" screen (2) or the last screen (0)\n"
    "sleep_screen = 1\n";

static void cfg_load(void)
{
    s_cfg_n = 0;
    if (sd_mount() != ESP_OK) return;
    mkdir(CUSTOM_DIR, 0775);
    FILE *f = fopen(CONFIG_PATH, "r");
    if (!f && rename(CONFIG_PATH ".tmp", CONFIG_PATH) == 0) f = fopen(CONFIG_PATH, "r");   /* switched off while saving */
    if (!f) {
        f = fopen(CONFIG_PATH, "w");
        if (f) { fputs(s_cfg_template, f); fclose(f); ESP_LOGW(TAG, "wrote a settings template to %s", CONFIG_PATH); }
        f = fopen(CONFIG_PATH, "r");
        if (!f) return;
    }
    char line[256];
    while (fgets(line, sizeof(line), f) && s_cfg_n < CFG_MAX) {
        char *h = strchr(line, '#'); if (h) *h = 0;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = line, *v = eq + 1;
        while (*k == ' ' || *k == '\t') k++;
        while (*v == ' ' || *v == '\t') v++;
        for (char *e = k + strlen(k); e > k && (e[-1] == ' ' || e[-1] == '\t'); ) *--e = 0;
        for (char *e = v + strlen(v); e > v && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'); ) *--e = 0;
        if (!*k) continue;
        strlcpy(s_cfg[s_cfg_n].key, k, sizeof(s_cfg[0].key));
        strlcpy(s_cfg[s_cfg_n].val, v, sizeof(s_cfg[0].val));
        s_cfg_n++;
    }
    fclose(f);
    ESP_LOGI(TAG, "settings: %d entries from %s", s_cfg_n, CONFIG_PATH);
}

static void cfg_set(const char *key, const char *val)
{
    for (int i = 0; i < s_cfg_n; i++)
        if (!strcmp(s_cfg[i].key, key)) { strlcpy(s_cfg[i].val, val, sizeof(s_cfg[0].val)); return; }
    if (s_cfg_n == CFG_MAX) return;
    strlcpy(s_cfg[s_cfg_n].key, key, sizeof(s_cfg[0].key));
    strlcpy(s_cfg[s_cfg_n].val, val, sizeof(s_cfg[0].val));
    s_cfg_n++;
}
/* Writes the settings back into config.txt, keeping its comments and layout: each "key = value" line
 * gets the current value, and keys that had no line are added at the end. */
static esp_err_t cfg_save(void)
{
    if (sd_mount() != ESP_OK) return ESP_FAIL;
    FILE *in = fopen(CONFIG_PATH, "r");
    FILE *out = fopen(CONFIG_PATH ".tmp", "w");
    if (!out) { if (in) fclose(in); return ESP_FAIL; }
    bool done[CFG_MAX] = { 0 };
    char line[256];
    while (in && fgets(line, sizeof(line), in)) {
        const char *k = line;
        while (*k == ' ' || *k == '\t') k++;
        int hit = -1;
        if (*k != '#')
            for (int i = 0; i < s_cfg_n; i++) {
                const size_t n = strlen(s_cfg[i].key);
                if (!strncmp(k, s_cfg[i].key, n) && (k[n] == ' ' || k[n] == '\t' || k[n] == '=')) { hit = i; break; }
            }
        if (*k != '#' && !strncmp(k, "ics", 3) && (k[3] == ' ' || k[3] == '\t' || k[3] == '=')) continue;   /* calendar: removed */
        if (*k == '#' && (strstr(k, "iCal") || !strncmp(k, "# ics =", 7))) continue;
        if (hit >= 0 && !done[hit]) { fprintf(out, "%s = %s\n", s_cfg[hit].key, s_cfg[hit].val); done[hit] = true; }
        else if (hit < 0) fputs(line, out);
    }
    if (in) fclose(in);
    for (int i = 0; i < s_cfg_n; i++) if (!done[i]) fprintf(out, "%s = %s\n", s_cfg[i].key, s_cfg[i].val);
    if (fclose(out) != 0) { unlink(CONFIG_PATH ".tmp"); return ESP_FAIL; }
    unlink(CONFIG_PATH);
    if (rename(CONFIG_PATH ".tmp", CONFIG_PATH) != 0) return ESP_FAIL;
    sdlog("settings saved");
    return ESP_OK;
}

static void time_zone_setup(void)
{
    const char *tz = cfg_get("tz", NULL);
    char buf[32];
    int32_t off;
    if (!tz || !*tz) {
        if (stock_nvs_i32("clock", "offset", &off) && off > -14 * 3600 && off < 15 * 3600) {
            const int a = off < 0 ? -off : off;
            snprintf(buf, sizeof(buf), "UTC%c%d:%02d", off < 0 ? '+' : '-', a / 3600, a / 60 % 60);   /* POSIX sign is reversed */
            tz = buf;
        } else tz = "UTC0";
    }
    setenv("TZ", tz, 1);
    tzset();
    ESP_LOGI(TAG, "time zone: %s", tz);
}

/* ---------------- light sleep ----------------
 * RAM, the framebuffer and the picture on the panel all survive (the panel needs no power to hold it).
 * Wakes on a button (any TCA input change pulls GPIO2 low), a touch (GPIO5 low) or the timer. */
typedef enum { WAKE_TIMER, WAKE_INPUT, WAKE_NONE } wake_t;
static bool s_slept_no_touch;                              /* the last sleep_once ignored a stuck touch line */
/* no_btn: leave the button line out of the wake sources and the log quiet (see board_sleep) */
static wake_t sleep_once(int64_t max_us, bool no_btn)
{
    uint8_t v;
    reg_read(s_tca, 0x00, &v);                              /* reading both input ports re-arms the TCA INT line */
    reg_read(s_tca, 0x01, &v);
    for (int i = 0; i < 10 && !gpio_get_level(PIN_TCA_INT); i++) { vTaskDelay(pdMS_TO_TICKS(10)); reg_read(s_tca, 0x00, &v); reg_read(s_tca, 0x01, &v); }
    /* An input line that is already low would wake us at once: report it as a wake, and board_sleep looks for a
     * button behind it. A touch line that stays low with no touch (seen after a touch) is left out. */
    static int64_t s_touch_low_since;
    const int64_t t_now = esp_timer_get_time();
    const bool tca_low = !gpio_get_level(PIN_TCA_INT), touch_low = s_touch_ok && !gpio_get_level(PIN_TOUCH_INT);
    if (!touch_low) s_touch_low_since = 0; else if (!s_touch_low_since) s_touch_low_since = t_now;
    const bool tca_stuck = no_btn;
    const bool touch_stuck = touch_low && t_now - s_touch_low_since > 2000000;
    s_slept_no_touch = touch_stuck;
    if ((tca_low && !tca_stuck) || (touch_low && !touch_stuck)) { vTaskDelay(pdMS_TO_TICKS(20)); return WAKE_INPUT; }
    if (touch_stuck && !no_btn) {
        uint8_t g = 0xff, p0 = 0xff, p1 = 0xff, p0b = 0xff, p1b = 0xff;
        if (s_touch_ok) reg_read(s_touch, 0xA4, &g);
        reg_read(s_tca, 0x00, &p0); reg_read(s_tca, 0x01, &p1);
        vTaskDelay(pdMS_TO_TICKS(5));
        reg_read(s_tca, 0x00, &p0b); reg_read(s_tca, 0x01, &p1b);
        const int lvl = gpio_get_level(PIN_TCA_INT);
        ESP_LOGW(TAG, "sleep: %s INT stuck low, not used as a wake source this time (TCA in %02x %02x then %02x %02x, INT now %d; touch G_MODE 0x%02x)",
                 "touch", p0, p1, p0b, p1b, lvl, g);
        sdlog("%s INT stuck low: TCA in %02x %02x then %02x %02x, INT now %d, touch G_MODE %02x",
              "touch", p0, p1, p0b, p1b, lvl, g);
    }
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    if (!tca_stuck) gpio_wakeup_enable(PIN_TCA_INT, GPIO_INTR_LOW_LEVEL);
    if (s_touch_ok && !touch_stuck) gpio_wakeup_enable(PIN_TOUCH_INT, GPIO_INTR_LOW_LEVEL);
    esp_sleep_enable_gpio_wakeup();
    if (max_us > 0) esp_sleep_enable_timer_wakeup(max_us);
    if (!no_btn) ESP_LOGI(TAG, "sleep (%lld s max)", max_us / 1000000);
    if (!no_btn) sdlog("sleep (%lld s max), wake on%s%s%s", max_us / 1000000, tca_stuck ? "" : " buttons", s_touch_ok && !touch_stuck ? " touch" : "", max_us > 0 ? " timer" : "");
    fflush(stdout);
    hw_wdt_stop();
    const int64_t t0 = esp_timer_get_time();
    esp_err_t err = esp_light_sleep_start();
    hw_wdt_start(4000);
    gpio_wakeup_disable(PIN_TCA_INT);
    if (s_touch_ok) gpio_wakeup_disable(PIN_TOUCH_INT);
    const uint32_t causes = esp_sleep_get_wakeup_causes();
    const wake_t w = err != ESP_OK ? WAKE_NONE : (causes & BIT(ESP_SLEEP_WAKEUP_TIMER)) && !(causes & BIT(ESP_SLEEP_WAKEUP_GPIO)) ? WAKE_TIMER : WAKE_INPUT;
    if (no_btn && w == WAKE_TIMER) return w;
    ESP_LOGI(TAG, "woke after %lld ms: %s (causes 0x%lx)", (esp_timer_get_time() - t0) / 1000,
             err != ESP_OK ? esp_err_to_name(err) : w == WAKE_TIMER ? "timer" : "input", (unsigned long)causes);
    sdlog("woke after %lld ms: %s (causes 0x%lx, buttons INT %d, touch INT %d)", (esp_timer_get_time() - t0) / 1000,
          err != ESP_OK ? esp_err_to_name(err) : w == WAKE_TIMER ? "timer" : "input", (unsigned long)causes,
          gpio_get_level(PIN_TCA_INT), gpio_get_level(PIN_TOUCH_INT));
    return w;
}
/* Sleeps until a real press or touch, or the timer. The button line (GPIO2) is shared with the accelerometer and
 * with the expander's other inputs, so a wake with that line low, no button down and no touch is not the user:
 * back to sleep. The accelerometer stops measuring meanwhile (auto-rotate had left it on, and the device woke 5 ms
 * after falling asleep). If the line keeps doing it, it is left out and the buttons are looked at once a second. */
#define WAKE_FALSE_MAX 20
static wake_t board_sleep(int64_t max_us)
{
    const int64_t t0 = esp_timer_get_time();
    const int accel_was = s_accel_st;
    accel_on(false);
    wake_t w;
    for (int n = 0;;) {
        hw_wdt_feed();
        int64_t left = 0;
        if (max_us > 0 && (left = max_us - (esp_timer_get_time() - t0)) <= 0) { w = WAKE_TIMER; break; }
        const bool look = n >= WAKE_FALSE_MAX;
        if (look && (left == 0 || left > 1000000)) left = 1000000;
        w = sleep_once(left, look);
        if (w == WAKE_NONE) break;
        const bool line_low = !gpio_get_level(PIN_TCA_INT);
        bool ok;
        uint8_t p1 = btn_read_raw(&ok), p0 = 0, src = 0;
        if (!ok) p1 = btn_read_raw(&ok);
        if (ok && (~p1 & BTN_ALL)) { w = WAKE_INPUT; break; }
        if (s_touch_ok && !s_slept_no_touch && !gpio_get_level(PIN_TOUCH_INT)) { w = WAKE_INPUT; break; }
        if (w == WAKE_TIMER) { if (look) continue; break; }
        if (!ok || !line_low) break;                       /* can't tell, or a very short tap: take it as input */
        reg_read(s_tca, 0x00, &p0);
        if (s_accel) reg_read(s_accel, 0x31, &src);
        n++;
        if (n <= 3 || n == WAKE_FALSE_MAX) {
            ESP_LOGW(TAG, "false wake %d: TCA in %02x %02x, AOI1_SRC %02x, INT now %d", n, p0, p1, src, gpio_get_level(PIN_TCA_INT));
            sdlog("false wake %d: TCA in %02x %02x, AOI1_SRC %02x, INT now %d%s", n, p0, p1, src, gpio_get_level(PIN_TCA_INT),
                  n == WAKE_FALSE_MAX ? "; checking the buttons once a second from here" : "");
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (accel_was == 1) accel_on(true);
    return w;
}

/* ---------------- front light ----------------
 * As stock (boards/common/display/frontlight.cc, config.h): two LED strings behind the panel's light guide,
 * cool on GPIO6 and warm on GPIO7, each switched by a YX6016N driver whose EN pin takes PWM. LEDC at 20 kHz,
 * 10-bit; stock caps each channel at 10 % duty (BOARD_FRONTLIGHT_MAX_OUTPUT_PERCENT), and so does this.
 * Warmth mixes the two as stock does: 0 = all cool, 50 = both full, 100 = all warm.
 * The light is turned off while the device sleeps until input, and comes back on wake. */
#include "driver/ledc.h"
#define PIN_FL_COOL   6
#define PIN_FL_WARM   7
#define FL_MAX_PCT    10
#define FL_DUTY_MAX   1023
static bool s_fl_ok;
static int s_fl_bright, s_fl_warm = 50;                     /* 0..100 each; bright 0 = off */
static void fl_init(void);
static bool s_fl_inited;
static void fl_output(int bright)
{
    if (!s_fl_inited) { if (bright == 0) return; fl_init(); }
    if (!s_fl_ok) return;
    const uint32_t duty = (uint32_t)FL_DUTY_MAX * bright * FL_MAX_PCT / 10000;
    const uint32_t cool_mix = 2 * (100 - s_fl_warm) > 100 ? 100 : 2 * (100 - s_fl_warm);
    const uint32_t warm_mix = 2 * s_fl_warm > 100 ? 100 : 2 * s_fl_warm;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty * cool_mix / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, duty * warm_mix / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1);
}
static void fl_init(void)
{
    s_fl_inited = true;
    ESP_LOGW(TAG, "front light: setting up LEDC on GPIO%d/%d", PIN_FL_COOL, PIN_FL_WARM);
    const ledc_timer_config_t t = { .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
                                    .timer_num = LEDC_TIMER_0, .freq_hz = 20000, .clk_cfg = LEDC_AUTO_CLK };
    esp_err_t err = ledc_timer_config(&t);
    ledc_channel_config_t ch = { .gpio_num = PIN_FL_COOL, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_0,
                                 .intr_type = LEDC_INTR_DISABLE, .timer_sel = LEDC_TIMER_0, .duty = 0, .hpoint = 0 };
    if (err == ESP_OK) err = ledc_channel_config(&ch);
    ch.gpio_num = PIN_FL_WARM; ch.channel = LEDC_CHANNEL_1;
    if (err == ESP_OK) err = ledc_channel_config(&ch);
    s_fl_ok = err == ESP_OK;
    if (!s_fl_ok) ESP_LOGE(TAG, "front light: LEDC setup failed: %s", esp_err_to_name(err));
}
/* bright and warmth from config.txt (light, light_warmth) */
static void fl_set(int bright, int warm)
{
    s_fl_bright = bright < 0 ? 0 : bright > 100 ? 100 : bright;
    s_fl_warm = warm < 0 ? 0 : warm > 100 ? 100 : warm;
    fl_output(s_fl_bright);
}

/* ---------------- input events ---------------- */
typedef enum { EV_NONE, EV_UP, EV_DOWN, EV_SELECT, EV_TAP, EV_SWIPE_L, EV_SWIPE_R, EV_HOME, EV_PREV, EV_NEXT, EV_TIMER, EV_HOLD } ev_type_t;
typedef struct { ev_type_t type; int x, y; } event_t;

static int s_sleep_after_s = 60;
static int s_off_after_s = 3600;                           /* asleep this long without input: power off (0 = never) */
static void (*s_auto_off)(void);                           /* app_ui's power off; returns only if still on */
static int64_t s_last_input_us;
static bool s_off_failed;                                 /* power off didn't work: don't retry until input */

/* custom/battery.csv: "unix time,percent,mV,mA" at most every 15 minutes, written around sleeps, so the
 * battery screen can work out how fast the charge goes */
#define BATTERY_LOG CUSTOM_DIR "/battery.csv"
static void battery_log(void)
{
    static int64_t last = -1;
    const int64_t now = esp_timer_get_time();
    if (!s_card || !s_time_valid || (last >= 0 && now - last < 15LL * 60 * 1000000)) return;
    const battery_t b = battery_read();
    if (!b.ok) return;
    FILE *f = fopen(BATTERY_LOG, "a");
    if (!f) return;
    fprintf(f, "%lld,%d,%d,%d\n", (long long)time(NULL), b.soc, b.mv, b.ma);
    fclose(f);
    last = now;
}

/* A finger held still for half a second is an EV_HOLD, at once and not on lifting, but only for screens that ask
 * (wait_event_hold); elsewhere it stays a tap. */
#define HOLD_US 500000
static bool s_hold_ok;
static void touch_view(int *x, int *y)                      /* portrait -> the view's coordinates, inside the screen */
{
    const int a = *x, b = *y;
    if (s_rot == 1) { *x = SCR_H - 1 - b; *y = a; } else if (s_rot == 2) { *x = b; *y = SCR_W - 1 - a; }
    *x = *x < 0 ? 0 : *x < VW ? *x : VW - 1;
    *y = *y < 0 ? 0 : *y < VH ? *y : VH - 1;
}
static event_t touch_poll(void)
{
    static bool down, held;
    static int x0, y0, x1, y1;
    static int64_t t_down;
    event_t e = { EV_NONE, 0, 0 };
    if (!s_touch_ok) return e;
    /* the INT line is only a hint, as in stock (touch_input.c): also poll every 20 ms, so a missed or stuck
     * interrupt can't leave touch dead */
    static int64_t last_poll;
    const int64_t tnow = esp_timer_get_time();
    if (gpio_get_level(PIN_TOUCH_INT) && !down && tnow - last_poll < 20000) return e;
    last_poll = tnow;
    int x, y;
    const int t = touch_read(&x, &y);
    if (t == TOUCH_DOWN) {
        if (!down) { down = true; held = false; x0 = x; y0 = y; t_down = tnow; }
        x1 = x; y1 = y;
        if (s_hold_ok && !held && tnow - t_down > HOLD_US && y0 < SCR_H && abs(x1 - x0) < 30 && abs(y1 - y0) < 30) {
            held = true;
            ESP_LOGI(TAG, "touch (%d,%d) held", x0, y0);
            e.type = EV_HOLD; e.x = x0; e.y = y0;
            touch_view(&e.x, &e.y);
        }
    } else if (t == TOUCH_UP && down) {
        down = false;
        if (held) { held = false; return e; }             /* already reported */
        const int dx = x1 - x0, dy = y1 - y0;
        ESP_LOGI(TAG, "touch (%d,%d) -> (%d,%d)", x0, y0, x1, y1);
        if (y0 >= SCR_H + 100) {                            /* printed keys below the screen */
            e.type = x0 < 150 ? EV_HOME : x0 < 250 ? EV_PREV : EV_NEXT;
        } else {
            if (s_rot) {                                    /* landscape: into the view's coordinates */
                const int a = x0, b = x1;
                if (s_rot == 1) { x0 = SCR_H - 1 - y0; y0 = a; x1 = SCR_H - 1 - y1; y1 = b; }
                else { x0 = y0; y0 = SCR_W - 1 - a; x1 = y1; y1 = SCR_W - 1 - b; }
            }
            const int vx = x1 - x0, vy = y1 - y0;
            if (vx > 120 && abs(vy) < vx) e.type = EV_SWIPE_R;
            else if (-vx > 120 && abs(vy) < -vx) e.type = EV_SWIPE_L;
            else { e.type = EV_TAP; e.x = x0 < 0 ? 0 : x0 < VW ? x0 : VW - 1; e.y = y0 < 0 ? 0 : y0 < VH ? y0 : VH - 1; }
            (void)dx; (void)dy;
        }
    }
    return e;
}
/* Set by the app: draws a sleep screen (true) or puts the previous screen back (false).
 * Returns false if it could not, in which case the screen is left as it was. */
static bool (*s_sleep_screen)(bool entering);
static bool s_sleep_screen_on = true;

/* After a wake from the sleep screen, swallow the press or touch that woke the device. */
static void input_drain(void)
{
    const int64_t until = esp_timer_get_time() + 3000000;
    bool ok;
    while (esp_timer_get_time() < until) {
        hw_wdt_feed();
        touch_poll(); btn_poll();
        if (btn_read_raw(&ok) == s_btn_idle && (!s_touch_ok || gpio_get_level(PIN_TOUCH_INT))) break;
        vTaskDelay(pdMS_TO_TICKS(15));
    }
    touch_poll(); btn_poll();
}

/* After light sleep the USB-Serial/JTAG port stops answering (Windows: "device not functioning") until a
 * restart. Dropping the USB pad and bringing it back makes the computer see an unplug and a fresh plug-in, as
 * USB file transfer does when it hands the cable back. Done after every sleep long enough to matter. */
static void usj_reconnect(void)
{
    /* Same as handing the cable back after USB file transfer, which the computer does see as a fresh plug-in:
     * the analog switch (GPIO36) disconnects the data lines outright for a moment. */
    usb_serial_jtag_ll_enable_bus_clock(true);
    usb_serial_jtag_ll_phy_enable_pad(false);
    gpio_set_level(36, 0);
    gpio_set_direction(36, GPIO_MODE_OUTPUT);
    vTaskDelay(pdMS_TO_TICKS(300));
    gpio_set_level(36, 1);
    vTaskDelay(pdMS_TO_TICKS(250));
    usb_serial_jtag_ll_phy_set_defaults();
    usb_serial_jtag_ll_phy_enable_pad(true);
    vTaskDelay(pdMS_TO_TICKS(100));
    sdlog("USB reconnected after sleep");
    ESP_LOGW(TAG, "USB reconnected after sleep");
}

/* Long work that can be interrupted (covers for the library) calls busy_poll() now and then: a press or touch made
 * meanwhile is kept, and the next wait_event() returns it. */
static bool s_busy;
static event_t s_busy_ev;
static void busy_poll(void)
{
    static int64_t last;
    const int64_t now = esp_timer_get_time();
    if (!s_busy || s_busy_ev.type != EV_NONE || now - last < 80000) return;
    s_hold_ok = true;
    s_busy_ev = touch_poll();
    s_hold_ok = false;
    if (s_busy_ev.type == EV_NONE) {
        const uint8_t b = btn_poll();
        s_busy_ev.type = b == BTN_UP ? EV_UP : b == BTN_DOWN ? EV_DOWN : b == BTN_SELECT ? EV_SELECT : EV_NONE;
    }
    last = esp_timer_get_time();
}

/* Waits for input up to timeout_ms (-1 = forever). After sleep_after seconds without input the device
 * light-sleeps; a timer wake past the timeout returns EV_TIMER. */
static event_t wait_event(int timeout_ms)
{
    const int64_t deadline = timeout_ms < 0 ? INT64_MAX : esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    for (;;) {
        hw_wdt_feed();
        event_t e = s_busy_ev;
        s_busy_ev.type = EV_NONE;
        if (e.type == EV_NONE) e = touch_poll();
        if (e.type == EV_NONE) {
            const uint8_t b = btn_poll();
            e.type = b == BTN_UP ? EV_UP : b == BTN_DOWN ? EV_DOWN : b == BTN_SELECT ? EV_SELECT : EV_NONE;
        }
        const int64_t now = esp_timer_get_time();
        if (e.type != EV_NONE) { s_last_input_us = now; s_off_failed = false; sdlog("input %d (%d,%d)", e.type, e.x, e.y); return e; }
        if (now >= deadline) return (event_t){ EV_TIMER, 0, 0 };
        /* The port can look disconnected for a moment (it slept on a computer once): only 10 s without it count. */
        static int64_t s_usb_seen = -10000000;
        if (usb_serial_jtag_is_connected()) s_usb_seen = now;
        /* Plugged into a computer: stay awake, as light sleep would kill the USB serial port (logs, flashing), unless
         * usb_sleep = 1. The clock's and dashboard's timed waits always stay awake: the port would drop every minute. */
        if (s_sleep_after_s > 0 && now - s_last_input_us > (int64_t)s_sleep_after_s * 1000000 && now - s_usb_seen < 10000000 &&
            (deadline != INT64_MAX || !cfg_int("usb_sleep", 0))) {
            static int64_t s_usb_noted;
            if (now - s_usb_noted > 600000000) { s_usb_noted = now; ESP_LOGI(TAG, "USB host connected: not sleeping"); }
            vTaskDelay(pdMS_TO_TICKS(15));
            continue;
        }
        if (s_sleep_after_s > 0 && now - s_last_input_us > (int64_t)s_sleep_after_s * 1000000 && s_fl_bright > 0 && deadline != INT64_MAX) {
            vTaskDelay(pdMS_TO_TICKS(15));                 /* light on and a timed wait (the clock): stay awake, keep it lit */
            continue;
        }
        if (s_sleep_after_s > 0 && now - s_last_input_us > (int64_t)s_sleep_after_s * 1000000) {
            const int64_t left = deadline == INT64_MAX ? 0 : deadline - now;
            /* sleeping until input: wake on a timer to power off once idle for off_after (never for the clock's
             * or dashboard's timed sleeps) */
            const bool may_off = left == 0 && s_off_after_s > 0 && s_auto_off && !s_off_failed;
            int64_t max_us = left;
            if (may_off) {
                max_us = (int64_t)s_off_after_s * 1000000 - (now - s_last_input_us);
                if (max_us < 1000000) max_us = 1000000;
            }
            battery_log();
            fl_output(0);                                  /* dark while asleep; back on below */
            /* the sleep screen only for sleeping until input: not for the clock's or dashboard's timed sleeps */
            const bool screen = left == 0 && s_sleep_screen_on && s_sleep_screen && s_sleep_screen(true);
            const int64_t slept0 = esp_timer_get_time();
            /* a press while a sleep picture was being made: the user is back */
            const wake_t w = screen && s_busy_ev.type != EV_NONE ? WAKE_INPUT : board_sleep(max_us);
            s_busy_ev.type = EV_NONE;
            if (may_off && w == WAKE_TIMER && esp_timer_get_time() - s_last_input_us >= (int64_t)s_off_after_s * 1000000 - 2000000) {
                sdlog("idle %d min: powering off", s_off_after_s / 60);
                battery_log();
                s_auto_off();                              /* returns only if the power stayed on (USB power) */
                s_off_failed = true;
                fl_output(s_fl_bright);
                usj_reconnect();
                if (screen) s_sleep_screen(false);
                input_drain();
                s_last_input_us = esp_timer_get_time();
                continue;
            }
            fl_output(s_fl_bright);
            if (esp_timer_get_time() - slept0 > 2000000) usj_reconnect();
            battery_log();
            if (screen) {
                if (w == WAKE_NONE) { ESP_LOGE(TAG, "light sleep failed: staying awake"); s_sleep_after_s = 0; }
                s_sleep_screen(false);
                input_drain();
                s_last_input_us = esp_timer_get_time();     /* a full idle period before the next sleep */
                continue;
            }
            if (w == WAKE_NONE) { ESP_LOGE(TAG, "light sleep failed: staying awake"); s_sleep_after_s = 0; }
            if (w == WAKE_TIMER && esp_timer_get_time() >= deadline - 50000) return (event_t){ EV_TIMER, 0, 0 };
            if (w == WAKE_INPUT && s_sleep_after_s > 0)       /* stay up a few seconds so the press or touch gets read */
                s_last_input_us = esp_timer_get_time() - (int64_t)(s_sleep_after_s > 5 ? s_sleep_after_s - 5 : 0) * 1000000;
            continue;                                      /* input wake: poll it */
        }
        vTaskDelay(pdMS_TO_TICKS(15));
    }
}

static event_t wait_event_hold(int timeout_ms)
{
    s_hold_ok = true;
    const event_t e = wait_event(timeout_ms);
    s_hold_ok = false;
    return e;
}

static void board_init(void)
{
    gpio_config_t io = { .pin_bit_mask = BIT64(PIN_TCA_INT) | BIT64(PIN_TOUCH_INT), .mode = GPIO_MODE_INPUT, .pull_up_en = 1 };
    gpio_config(&io);
    /* reset the touch chip (TCA P12, active low, shared with the camera/4G reset; stock config.h EPD_IO_TP_RST):
     * it keeps its state across our restarts, and twice came up after a flash without reporting touches */
    uint8_t out1 = 0, cfgp1 = 0xFF;
    if (reg_read(s_tca, 0x03, &out1) == ESP_OK && reg_read(s_tca, 0x07, &cfgp1) == ESP_OK && !(cfgp1 & 0x04)) {
        reg_write(s_tca, 0x03, out1 & ~0x04);
        vTaskDelay(pdMS_TO_TICKS(10));
        reg_write(s_tca, 0x03, out1 | 0x04);
        vTaskDelay(pdMS_TO_TICKS(300));
        ESP_LOGI(TAG, "touch: reset pulse on TCA P12");
    } else ESP_LOGW(TAG, "touch: P12 is not an output (cfg 0x%02x): no reset", cfgp1);
    board_add(TOUCH_ADDR, &s_touch, &s_touch_ok);
    board_add(GAUGE_ADDR, &s_gauge, &s_gauge_ok);
    board_add(RTC_ADDR, &s_rtc, &s_rtc_ok);
    uint8_t cfg1 = 0; bool ok;
    reg_read(s_tca, 0x07, &cfg1);
    /* the buttons are active low. POWER is still held right after switching on with it: that is neither the idle
     * level nor a press */
    const uint8_t b0 = btn_read_raw(&ok);
    s_btn_idle = b0 | BTN_ALL;
    s_btn_held = ok ? (uint8_t)(~b0 & BTN_ALL) : 0;
    const battery_t bt = battery_read();
    ESP_LOGW(TAG, "board: buttons idle 0x%02x (cfg 0x%02x), touch %s, gauge %s (%d%% %d mV %d mA), RTC %s",
             s_btn_idle, cfg1, s_touch_ok ? "ok" : "MISSING", s_gauge_ok ? "ok" : "MISSING", bt.soc, bt.mv, bt.ma, s_rtc_ok ? "ok" : "MISSING");
    s_time_valid = rtc_load_system_time();
    cfg_load();
    vcom_set(cfg_int("vcom", VCOM_MV));
    if (cfg_get("ics", NULL)) {                            /* the calendar feature is gone: don't keep the private link */
        for (int i = 0; i < s_cfg_n; i++) if (!strcmp(s_cfg[i].key, "ics")) { s_cfg[i] = s_cfg[--s_cfg_n]; break; }
        ESP_LOGW(TAG, "removed the calendar address from config.txt: %s", esp_err_to_name(cfg_save()));
        unlink(CONFIG_PATH ".bak");                        /* a hand-made backup of the file would still hold it */
    }
    sdlog("---- boot: custom firmware, reset reason %d", (int)esp_reset_reason());
    accel_quiet();
    time_zone_setup();
    s_sleep_after_s = cfg_int("sleep_after", 60);
    s_off_after_s = cfg_int("off_after", 60) * 60;
    s_sleep_screen_on = cfg_int("sleep_screen", 1) != 0;
    s_fl_ok = true;                                        /* LEDC is set up on first use */
    fl_set(cfg_int("light", 0), cfg_int("light_warmth", 50));
    s_last_input_us = esp_timer_get_time();
}
