/*
 * Partial-update (ghosting) test, included by app_ui.inc when POWERED_PARTIAL is defined.
 *
 * One full update draws the start screen. Then 7 partial updates follow, 2 s apart, each its own
 * short power cycle as a real UI would do. Only pixels inside the test region that changed are
 * driven; everything else gets "no change". Three columns use three methods side by side:
 *   A DIRECT: lighten by F[old]-F[new] frames or darken by F[new]-F[old] (no reset)
 *   B CLEAR : changed pixels lighten 12 frames (to white), then darken F[new]
 *   C FLASH : changed pixels lighten 12, darken 12, lighten 12, then darken F[new]
 * F = frames per level from the calibration (0 / 2 / 4 / 10).
 *
 * Each column has the same content: a box toggling black/white (ends white), a word changing
 * every step (ends "END"), and a grey patch cycling through levels (ends light grey) next to a
 * light-grey reference patch drawn once by the full update. Ghosts show as leftovers.
 *
 * The drive for a pixel depends only on (old level, new level, frame, method), so each frame uses
 * a 256-entry table indexed by two pixels' old and new levels (a nibble pair). The method is fixed
 * per panel row (= per portrait column), so the row callback picks the table by row.
 */
#define PT_STEPS   7
#define PT_LC      12                  /* lighten frames used by the B/C resets */
#define PT_NF      (3 * PT_LC + 10)    /* frames per partial update (method C is the longest) */
#define PT_PY0     228                 /* test region, portrait py (byte-aligned: /4) */
#define PT_PY1     804
#define PT_B0      (PT_PY0 / 4)
#define PT_BW      ((PT_PY1 - PT_PY0) / 4)
#define PT_COLW    200
static const int s_col_x[3] = { 24, 242, 460 };
static const char *const s_col_name[3] = { "A DIRECT", "B CLEAR", "C FLASH" };
#define PT_Y0      (HEIGHT - 1 - (s_col_x[2] + PT_COLW - 1))   /* lowest panel row in the region */
#define PT_YN      (s_col_x[2] + PT_COLW - s_col_x[0])          /* panel rows in the region */

static uint8_t *s_old;                                  /* region copy of the previous image */
static DRAM_ATTR uint8_t s_plut[3][PT_NF][256];
static DRAM_ATTR int8_t s_row_method[HEIGHT];

/* drive code (0 none, 1 dark, 2 light) for one pixel */
static int pt_drive(int m, int g, int o, int n)
{
    const int fo = s_level_frames[o], fn = s_level_frames[n];
    if (o == n) return 0;
    if (m == 0) {                                       /* direct: light phase 0..9, dark phase 10..19 */
        if (fo > fn) return g < fo - fn ? 2 : 0;
        return (g >= 10 && g < 10 + fn - fo) ? 1 : 0;
    }
    if (g < PT_LC) return 2;                            /* B and C: to white first */
    if (m == 1) return g < PT_LC + fn ? 1 : 0;
    if (g < 2 * PT_LC) return 1;                        /* C: black, white again, then the level */
    if (g < 3 * PT_LC) return 2;
    return g < 3 * PT_LC + fn ? 1 : 0;
}
static void pt_tables(void)
{
    for (int m = 0; m < 3; m++)
        for (int g = 0; g < PT_NF; g++)
            for (int i = 0; i < 256; i++) {
                const int o = i >> 4, n = i & 15;       /* two pixels each: bits 1..0 = pixel 0 */
                s_plut[m][g][i] = (uint8_t)(pt_drive(m, g, o & 3, n & 3) | pt_drive(m, g, o >> 2, n >> 2) << 2);
            }
    for (int y = 0; y < HEIGHT; y++) {
        const int px = HEIGHT - 1 - y;
        s_row_method[y] = -1;
        for (int c = 0; c < 3; c++) if (px >= s_col_x[c] && px < s_col_x[c] + PT_COLW) s_row_method[y] = (int8_t)c;
    }
}
static bool IRAM_ATTR pt_row(void *ctx, int y, uint8_t *line)
{
    const int g = (int)(intptr_t)ctx;
    uint32_t *d = (uint32_t *)line;
    for (int i = 0; i < ROW_BYTES / 4; i++) d[i] = 0;
    const int m = s_row_method[y];
    if (m < 0) return false;
    const uint8_t *t = s_plut[m][g];
    const uint8_t *nw = s_fbrow[y] + PT_B0;
    const uint8_t *od = s_old + (size_t)(y - PT_Y0) * PT_BW;
    uint8_t *out = line + PT_B0;
    for (int i = 0; i < PT_BW; i++) {
        const unsigned o = od[i], n = nw[i];
        out[i] = (uint8_t)(t[(o & 15) << 4 | (n & 15)] | t[(o & 0xF0) | (n >> 4)] << 4);
    }
    return false;
}
static void pt_save_old(void)
{
    for (int k = 0; k < PT_YN; k++) memcpy(s_old + (size_t)k * PT_BW, s_fbrow[PT_Y0 + k] + PT_B0, PT_BW);
}

static void pt_draw(int s)
{
    static const char *const words[PT_STEPS + 1] = { "ONE", "TWO", "SIX", "TEN", "BAD", "FOX", "MAP", "END" };
    static const int grey[PT_STEPS + 1] = { L_BLACK, L_LIGHT, L_DARK, L_WHITE, L_BLACK, L_DARK, L_WHITE, L_LIGHT };
    fb_fill(L_WHITE);
    fb_frame(12, 12, HEIGHT - 24, WIDTH - 24, 6, L_BLACK);
    fb_text_c(50, "PARTIAL UPDATE TEST", 4, L_BLACK);
    fb_rect(40, 110, HEIGHT - 80, 4, L_BLACK);
    for (int c = 0; c < 3; c++) {
        const int x0 = s_col_x[c];
        fb_text(x0 + (PT_COLW - text_width(s_col_name[c], 3)) / 2, 170, s_col_name[c], 3, L_BLACK);
        fb_rect(x0 + 25, 255, 150, 150, (s % 2 == 0) ? L_BLACK : L_WHITE);
        fb_text(x0 + (PT_COLW - text_width(words[s], 8)) / 2, 470, words[s], 8, L_BLACK);
        fb_rect(x0 + 12, 622, 82, 166, grey[s]);
        fb_rect(x0 + 106, 622, 82, 166, L_LIGHT);
        fb_frame(x0 + 8, 618, 90, 174, 4, L_BLACK);
        fb_frame(x0 + 102, 618, 90, 174, 4, L_BLACK);
        fb_text(x0 + 53 - text_width("NOW", 2) / 2, 815, "NOW", 2, L_DARK);
        fb_text(x0 + 147 - text_width("REF", 2) / 2, 815, "REF", 2, L_DARK);
    }
    fb_text_c(900, "1 FULL UPDATE, THEN 7 PARTIAL", 3, L_BLACK);
    fb_text_c(945, "AT THE END: BOX WHITE, WORD END,", 3, L_BLACK);
    fb_text_c(990, "NOW PATCH SAME AS REF", 3, L_BLACK);
    fb_text_c(1060, "LEFTOVER SHAPES = GHOSTING", 3, L_DARK);
}

static esp_err_t pt_update(int s)
{
    int64_t t0 = esp_timer_get_time();
    uint32_t worst_fill = 0;
    epd_lcd_set_oe_mode(true, false);
    esp_err_t err = power_on();
    if (err == ESP_OK) {
        epd_lcd_set_oe_mode(true, true);
        for (int g = 0; g < PT_NF && err == ESP_OK; g++) {
            hw_wdt_feed();
            err = frame_checked_cb(pt_row, g, &worst_fill);
            if (err == ESP_OK && g % 5 == 4 && !power_still_good()) err = ESP_FAIL;
        }
        for (int i = 0; i < NEUTRAL_FRAMES && err == ESP_OK; i++) {
            epd_lcd_frame_stats_t st = { 0 };
            err = epd_lcd_draw_frame(NULL, NULL, &st);
        }
    }
    epd_lcd_set_oe_mode(false, false);
    power_off();
    s_updates++;
    ESP_LOGW(TAG, "partial update step %d: %s, %d frames, %lld ms in all, slowest 4-row fill %lu us", s, esp_err_to_name(err),
             PT_NF, (esp_timer_get_time() - t0) / 1000, (unsigned long)worst_fill);
    return err;
}

void app_main(void)
{
    bool fixed = pma_fix_flash_cacheable();
    esp_rom_printf("\n#### epd-partial: partial-update (ghosting) test, 3 methods side by side ####\n");
    ESP_LOGI(TAG, "reset reason %d, flash cache fix: %s", (int)esp_reset_reason(), fixed ? "OK" : "FAILED");
    return_to_stock();
    hw_wdt_start(4000);
    esp_err_t err = fixed ? app_init() : ESP_FAIL;
    if (err == ESP_OK) {
        s_old = heap_caps_malloc((size_t)PT_YN * PT_BW, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!s_old) { ESP_LOGE(TAG, "region copy: out of memory"); err = ESP_ERR_NO_MEM; }
    }
    if (err == ESP_OK) {
        pt_tables();
        ESP_LOGI(TAG, "region: panel rows %d..%d, bytes %d..%d (%d KB copy), %d frames per partial update; heap free %u",
                 PT_Y0, PT_Y0 + PT_YN - 1, PT_B0, PT_B0 + PT_BW - 1, PT_YN * PT_BW / 1024, PT_NF,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        /* dry run with power off: old = step 0, new = step 1 (every pixel of every cell changes) */
        s_fill_limit_us = 55;                              /* 4 rows = 67.6 us of bus time */
        pt_draw(0); pt_save_old(); pt_draw(1);
        static const int dry_g[] = { 0, 11, 15, 30, 40, PT_NF - 1 };
        for (size_t k = 0; k < sizeof(dry_g) / sizeof(dry_g[0]) && err == ESP_OK; k++) {
            epd_lcd_frame_stats_t st = { 0 };
            err = epd_lcd_draw_frame(pt_row, (void *)(intptr_t)dry_g[k], &st);
            ESP_LOGI(TAG, "dry partial frame %d (power off): %s, %lu us, rows %lu/%d, slowest 4-row fill %lu us",
                     dry_g[k], esp_err_to_name(err), (unsigned long)st.frame_us, (unsigned long)st.rows_filled, HEIGHT, (unsigned long)st.max_fill_us);
            if (err == ESP_OK && (st.rows_filled != HEIGHT || st.max_fill_us > s_fill_limit_us || st.frame_us > s_expect_us * 105 / 100)) {
                ESP_LOGE(TAG, "partial dry run out of spec: not powering the panel");
                err = ESP_ERR_INVALID_STATE;
            }
        }
        /* table check: changed pixels get the expected number of drive frames */
        int bad = 0;
        for (int m = 0; m < 3 && !bad; m++)
            for (int o = 0; o < 4; o++) for (int n = 0; n < 4; n++) {
                int dk = 0, lt = 0;
                for (int g = 0; g < PT_NF; g++) { int d = pt_drive(m, g, o, n); dk += d == 1; lt += d == 2; }
                int fo = s_level_frames[o], fn = s_level_frames[n], wdk, wlt;
                if (o == n) { wdk = 0; wlt = 0; }
                else if (m == 0) { wdk = fn > fo ? fn - fo : 0; wlt = fo > fn ? fo - fn : 0; }
                else if (m == 1) { wdk = fn; wlt = PT_LC; }
                else { wdk = PT_LC + fn; wlt = 2 * PT_LC; }
                if (dk != wdk || lt != wlt) { ESP_LOGE(TAG, "table check: method %d %d->%d dark %d light %d", m, o, n, dk, lt); bad++; }
            }
        ESP_LOGI(TAG, "table check: %s", bad ? "FAILED" : "OK");
        if (bad) err = ESP_FAIL;
    }
    if (err == ESP_OK) {
        pt_draw(0);
        err = display_update();                            /* full update: start screen */
        pt_save_old();
    }
    for (int s = 1; s <= PT_STEPS && err == ESP_OK; s++) {
        for (int i = 0; i < 20; i++) { hw_wdt_feed(); vTaskDelay(pdMS_TO_TICKS(100)); }
        pt_draw(s);
        err = pt_update(s);
        pt_save_old();
    }
    power_off();
    hw_wdt_stop();
    if (err != ESP_OK) ESP_LOGE(TAG, "stopped: %s", esp_err_to_name(err));
    else ESP_LOGW(TAG, "PARTIAL TEST DONE: %d updates; panel power off; next reset boots stock", s_updates);
    while (1) vTaskDelay(pdMS_TO_TICKS(10000));
}
