/*
 * Pixel-order test, included by app_ui.inc when POWERED_PORDER is defined. One full update.
 *
 * Four bands draw the same sample (text at scales 1, 2, 3, 5 starting at odd and even py, and
 * 1-pixel lines every 3 px) with four candidate orders for the 4 pixels inside a bus byte:
 *   1: pixel k in bits 2k+1..2k (what the driver does now)
 *   2: mirrored (k -> 3-k)
 *   3: halves swapped (k -> k^2)
 *   4: pairs swapped (k -> k^1)
 * The right order gives sharp text and evenly spaced lines; the others give stripes and doubled
 * edges. Labels, title, border and band dividers have every edge on a multiple of 4 in py, so they
 * look the same in every order.
 */
static const uint8_t s_orders[4][4] = { { 0, 1, 2, 3 }, { 3, 2, 1, 0 }, { 2, 3, 0, 1 }, { 1, 0, 3, 2 } };

static void po_draw(void)
{
    static const uint8_t ident[4] = { 0, 1, 2, 3 };
    memcpy(s_pslot, ident, 4);
    fb_fill(L_WHITE);
    fb_frame(12, 12, HEIGHT - 24, WIDTH - 24, 8, L_BLACK);
    fb_text_c(48, "PIXEL ORDER TEST", 4, L_BLACK);
    fb_text_c(1144, "WHICH NUMBER IS SHARP", 4, L_BLACK);
    for (int i = 0; i < 4; i++) {
        const int y0 = 128 + i * 252;                  /* multiple of 4 */
        memcpy(s_pslot, ident, 4);
        fb_rect(28, y0 - 12, HEIGHT - 56, 4, L_BLACK);
        char d[2] = { (char)('1' + i), 0 };
        fb_text(40, y0 + 64, d, 12, L_BLACK);          /* 84 px tall, edges on multiples of 4 */
        memcpy(s_pslot, s_orders[i], 4);
        fb_text(130, y0 + 9,   "THE QUICK BROWN FOX 0123", 2, L_BLACK);
        fb_text(130, y0 + 31,  "JUMPS OVER 456789", 3, L_BLACK);
        fb_text(130, y0 + 58,  "SHARP TEXT", 5, L_BLACK);
        fb_text(130, y0 + 101, "ABCDEFGHIJKLMNOPQRSTUVWXYZ", 1, L_BLACK);
        fb_text(130, y0 + 115, "THE LINES BELOW ARE EVENLY SPACED", 1, L_BLACK);
        for (int k = 0; k < 12; k++) fb_rect(130, y0 + 129 + 3 * k, 500, 1, L_BLACK);
        fb_text(130, y0 + 171, "GREY TEXT", 3, L_DARK);
        fb_text(330, y0 + 170, "LIGHT", 3, L_LIGHT);
    }
    memcpy(s_pslot, ident, 4);
}

void app_main(void)
{
    bool fixed = pma_fix_flash_cacheable();
    esp_rom_printf("\n#### epd-porder: pixel-order test (same text in 4 orders) ####\n");
    ESP_LOGI(TAG, "reset reason %d, flash cache fix: %s", (int)esp_reset_reason(), fixed ? "OK" : "FAILED");
    return_to_stock();
    hw_wdt_start(4000);
    esp_err_t err = fixed ? app_init() : ESP_FAIL;
    if (err == ESP_OK) {
        po_draw();
        err = display_update();
    }
    power_off();
    hw_wdt_stop();
    if (err != ESP_OK) ESP_LOGE(TAG, "stopped: %s", esp_err_to_name(err));
    else ESP_LOGW(TAG, "PIXEL ORDER TEST DRAWN; panel power off; next reset boots stock");
    while (1) vTaskDelay(pdMS_TO_TICKS(10000));
}
