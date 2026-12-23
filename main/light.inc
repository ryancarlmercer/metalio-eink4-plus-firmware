/* Front light screen: brightness and warmth, applied as you change them and saved to config.txt
 * (light, light_warmth). Reached from Settings, the reader's menu, and a tap on the home screen's title bar,
 * which instead just switches the light on or off. Included from app_ui.inc. */

#define LT_BAR_X0 60
#define LT_BAR_X1 (SCR_W - 60)
static int s_fl_last = 40;                                  /* brightness the on/off toggle comes back to */

static void fl_save(void)
{
    char v[8];
    snprintf(v, sizeof(v), "%d", s_fl_bright); cfg_set("light", v);
    snprintf(v, sizeof(v), "%d", s_fl_warm); cfg_set("light_warmth", v);
    const esp_err_t err = cfg_save();
    ESP_LOGI(TAG, "front light %d%%, warmth %d: saved %s", s_fl_bright, s_fl_warm, esp_err_to_name(err));
}
static void fl_toggle(void)
{
    if (s_fl_bright > 0) { s_fl_last = s_fl_bright; fl_set(0, s_fl_warm); }
    else fl_set(s_fl_last > 0 ? s_fl_last : 40, s_fl_warm);
    fl_save();
}

/* one slider block: label, value, [-] [+] buttons and a bar; y = top */
static void lt_block(int y, const char *label, const char *lo, const char *hi, int v)
{
    char s[24];
    font_text(&font_body, 40, y + 34, label, 3, 0);
    snprintf(s, sizeof(s), "%d%%", v);
    font_text_c(&font_title, SCR_W / 2, y + 128, s, 3);
    fb_frame(40, y + 64, 150, 96, 3, L_BLACK);
    font_text_c(&font_title, 40 + 75, y + 130, "-", 3);
    fb_frame(SCR_W - 190, y + 64, 150, 96, 3, L_BLACK);
    font_text_c(&font_title, SCR_W - 190 + 75, y + 130, "+", 3);
    fb_frame(LT_BAR_X0, y + 190, LT_BAR_X1 - LT_BAR_X0, 36, 2, L_BLACK);
    fb_rect(LT_BAR_X0 + 4, y + 194, (LT_BAR_X1 - LT_BAR_X0 - 8) * v / 100, 28, L_DARK);
    font_text(&font_small, LT_BAR_X0, y + 262, lo, 2, 0);
    font_text_r(&font_small, LT_BAR_X1, y + 262, hi, 2);
}
#define LT_B_Y  150
#define LT_W_Y  480
#define LT_T_Y  820
#define LT_D_Y  960
static void draw_light(void)
{
    draw_header("Front light");
    lt_block(LT_B_Y, "Brightness", "Off", "Brightest", s_fl_bright);
    lt_block(LT_W_Y, "Warmth", "Cool (white)", "Warm (amber)", s_fl_warm);
    fb_frame(40, LT_T_Y, SCR_W - 80, 100, 3, L_BLACK);
    font_text_c(&font_title, SCR_W / 2, LT_T_Y + 66, s_fl_bright > 0 ? "Turn off" : "Turn on", 3);
    fb_frame(40, LT_D_Y, SCR_W - 80, 100, 3, L_BLACK);
    font_text_c(&font_title, SCR_W / 2, LT_D_Y + 66, "Done", 3);
    if (!s_fl_ok) font_text_c(&font_small, SCR_W / 2, 1110, "The light driver did not start (see the log).", 3);
    draw_footer("VOL+ / VOL-: brightness    POWER: done");
}
static int lt_bar_value(int x)
{
    int v = (x - LT_BAR_X0) * 100 / (LT_BAR_X1 - LT_BAR_X0);
    v = v < 0 ? 0 : v > 100 ? 100 : v;
    return (v + 2) / 5 * 5;
}

static void app_light(void)
{
    const int b0 = s_fl_bright, w0 = s_fl_warm;
    draw_light();
    show_full();
    while (s_fatal == ESP_OK) {
        const event_t e = wait_event(-1);
        int b = s_fl_bright, w = s_fl_warm;
        if (e.type == EV_HOME || e.type == EV_SELECT) break;
        if (e.type == EV_UP || e.type == EV_NEXT) b += 5;
        else if (e.type == EV_DOWN || e.type == EV_PREV) b -= 5;
        else if (e.type == EV_TAP) {
            const int y = e.y, x = e.x;
            if (y >= LT_D_Y && y < LT_D_Y + 100) break;
            if (y >= LT_T_Y && y < LT_T_Y + 100) {
                if (b > 0) { s_fl_last = b; b = 0; } else b = s_fl_last > 0 ? s_fl_last : 40;
            }
            for (int k = 0; k < 2; k++) {
                const int y0 = k ? LT_W_Y : LT_B_Y;
                int *v = k ? &w : &b;
                if (y >= y0 + 54 && y < y0 + 170) {
                    if (x < 220) *v -= 5;
                    else if (x > SCR_W - 220) *v += 5;
                } else if (y >= y0 + 170 && y < y0 + 240) *v = lt_bar_value(x);
            }
        } else continue;
        b = b < 0 ? 0 : b > 100 ? 100 : b;
        w = w < 0 ? 0 : w > 100 ? 100 : w;
        if (b == s_fl_bright && w == s_fl_warm) continue;
        if (b > 0) s_fl_last = b;
        fl_set(b, w);
        partial_prepare(0, HDR_H, SCR_W, LT_T_Y + 100 - HDR_H);
        draw_light();
        partial_show();
    }
    if (s_fl_bright != b0 || s_fl_warm != w0) fl_save();
}
