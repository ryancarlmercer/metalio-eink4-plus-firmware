/*
 * Minesweeper (rules in mines.h). Squares are big enough for a finger: 91, 80 or 64 pixels (about 7, 6 and 5 mm).
 * A tap digs or sets a flag, whichever is chosen below the board; holding a finger on a square always sets or
 * takes away a flag. VOL switches between the two, POWER opens the game's menu. A game waits while you're away.
 */
#include "mines.h"
static const struct { const char *name, *sub; int w, h, mines, px; } s_mn_levels[3] = {
    { "Easy", "7 x 9 big squares, 9 mines", 7, 9, 9, 91 },
    { "Medium", "8 x 11 squares, 14 mines", 8, 11, 14, 80 },
    { "Hard", "10 x 13 small squares, 25 mines", 10, 13, 25, 64 },
};
#define MN_Y0  156
#define MN_BY  1060                                        /* the Dig and Flag buttons */
#define MN_BH  90
static mines_t s_mn;
static int s_mn_lv;
static bool s_mn_flagging;

static void mn_square(int i)
{
    const int px = s_mn_levels[s_mn_lv].px, x0 = (SCR_W - s_mn.w * px) / 2;
    const int x = x0 + i % s_mn.w * px, y = MN_Y0 + i / s_mn.w * px;
    const uint8_t c = s_mn.c[i];
    const bool lost = s_mn.state == MN_LOST, mine = c & MN_MINE, flag = (c & MN_FLAG) || (s_mn.state == MN_WON && mine);
    const bool show = (c & MN_OPEN) || (lost && mine && !flag);
    fb_rect(x, y, px, px, show ? L_WHITE : L_LIGHT);
    fb_frame(x, y, px + 1, px + 1, 1, L_DARK);
    const int cx = x + px / 2, cy = y + px / 2, u = px / 16;
    if (show && mine) {
        if (c & MN_HIT) fb_rect(x + 2, y + 2, px - 3, px - 3, L_DARK);
        const int r = 4 * u;
        for (int dy = -r; dy <= r; dy++) for (int dx = -r; dx <= r; dx++) if (dx * dx + dy * dy <= r * r) fb_px(cx + dx, cy + dy, L_BLACK);
        fb_rect(cx - 6 * u, cy - 1, 12 * u, 3, L_BLACK); fb_rect(cx - 1, cy - 6 * u, 3, 12 * u, L_BLACK);
    } else if (show) {
        const char s[2] = { (char)('0' + (c & MN_COUNT)), 0 };
        if (c & MN_COUNT) font_text_c(px > 70 ? &font_b46 : &font_b38, cx, cy + (px > 70 ? 17 : 14), s, 3);
    } else {
        fb_rect(x + 2, y + 2, px - 3, 3, L_WHITE); fb_rect(x + 2, y + 2, 3, px - 3, L_WHITE);     /* raised */
        if (flag) {
            fb_rect(cx - 3 * u, cy - 5 * u, 3, 10 * u, L_BLACK);
            for (int k = 0; k < 6 * u; k++) fb_rect(cx - 3 * u, cy - 5 * u + k, (k < 3 * u ? k : 6 * u - k) * 2, 1, L_BLACK);
            fb_rect(cx - 5 * u, cy + 5 * u, 6 * u, 3, L_BLACK);
            if (lost && !mine) for (int k = -5 * u; k <= 5 * u; k++) { fb_rect(cx + k - 1, cy + k, 4, 2, L_BLACK); fb_rect(cx - k - 1, cy + k, 4, 2, L_BLACK); }   /* wrong */
        }
    }
}
static void mn_draw(void)
{
    draw_header("Minesweeper");
    char s[48];
    snprintf(s, sizeof(s), "%d mine%s to find", s_mn.mines - s_mn.flags, s_mn.mines - s_mn.flags == 1 ? "" : "s");
    font_text_c(&font_body, SCR_W / 2, 140, s_mn.state == MN_WON ? "You found them all!" : s_mn.state == MN_LOST ? "That was a mine." : s, 3);
    for (int i = 0; i < s_mn.w * s_mn.h; i++) mn_square(i);
    const bool over = s_mn.state > MN_PLAY;
    for (int k = 0; k < 2; k++) {
        const int w = SCR_W / 2 - 36, x = k ? SCR_W / 2 + 12 : 24;
        const bool on = !over && k == s_mn_flagging;
        if (on) fb_rect(x, MN_BY, w, MN_BH, L_LIGHT);
        fb_frame(x, MN_BY, w, MN_BH, on ? 6 : 2, L_BLACK);
        font_text_c(&font_title, x + w / 2, MN_BY + 61, over ? (k ? "Level" : "New game") : k ? "Flag" : "Dig", 3);
    }
    draw_footer(over ? "POWER: new game    HOME: back" : "Hold a square: flag    VOL: Dig / Flag    POWER: menu");
}
static void mn_start(int lv) { s_mn_lv = lv; s_mn_flagging = false; mn_new(&s_mn, s_mn_levels[lv].w, s_mn_levels[lv].h, s_mn_levels[lv].mines); }
static bool mn_level(void)                                 /* false: back without choosing */
{
    const char *rows[3], *subs[3];
    for (int i = 0; i < 3; i++) { rows[i] = s_mn_levels[i].name; subs[i] = s_mn_levels[i].sub; }
    const int c = gb_menu(rows, subs, 3, 3, "Minesweeper");
    if (c >= 0) mn_start(c);
    return c >= 0;
}
static bool mn_menu(void)                                  /* false: leave the game */
{
    static const char *const rows[] = { "Carry on", "New game", "Change level", "Leave" };
    const int c = gb_menu(rows, NULL, 4, 4, "Minesweeper");
    if (c == 1) mn_start(s_mn_lv);
    if (c == 2) mn_level();
    return c >= 0 && c != 3;
}
static void app_mines(void)
{
    if (!s_mn.w && !mn_level()) return;
    mn_draw();
    show_full();
    while (s_fatal == ESP_OK) {
        const event_t e = wait_event_hold(-1);
        const bool over = s_mn.state > MN_PLAY;
        const int px = s_mn_levels[s_mn_lv].px, x0 = (SCR_W - s_mn.w * px) / 2;
        int sq = -1, btn = -1;
        if (e.type == EV_HOME) return;
        if (e.type == EV_TAP || e.type == EV_HOLD) {
            if (e.x >= x0 && e.x < x0 + s_mn.w * px && e.y >= MN_Y0 && e.y < MN_Y0 + s_mn.h * px) sq = (e.y - MN_Y0) / px * s_mn.w + (e.x - x0) / px;
            else if (e.type == EV_TAP && e.y >= MN_BY - 10 && e.y < MN_BY + MN_BH + 10) btn = e.x >= SCR_W / 2;
        }
        if (over) {
            if (e.type == EV_SELECT || btn == 0) mn_start(s_mn_lv);
            else if (btn == 1) mn_level();
            else continue;
            mn_draw(); show_full();
            continue;
        }
        if (e.type == EV_SELECT) {
            if (!mn_menu()) return;
            mn_draw(); show_full();
            continue;
        }
        const mines_t was = s_mn;
        const bool wasf = s_mn_flagging;
        if (e.type == EV_UP || e.type == EV_DOWN) s_mn_flagging = !s_mn_flagging;
        else if (btn >= 0) s_mn_flagging = btn;
        else if (sq >= 0 && (e.type == EV_HOLD || s_mn_flagging) && !(s_mn.c[sq] & MN_OPEN)) mn_flag(&s_mn, sq);
        else if (sq >= 0 && e.type == EV_TAP) mn_dig(&s_mn, sq, esp_random);
        int y0 = SCR_H, y1 = 0;                            /* only the rows that change */
        for (int i = 0; i < s_mn.w * s_mn.h; i++)
            if (s_mn.c[i] != was.c[i]) { const int y = MN_Y0 + i / s_mn.w * px; if (y < y0) y0 = y; if (y + px + 1 > y1) y1 = y + px + 1; }
        if (s_mn.flags != was.flags) y0 = HDR_H;
        if (s_mn_flagging != wasf) { if (y0 > MN_BY) y0 = MN_BY; y1 = MN_BY + MN_BH; }
        if (s_mn.state > MN_PLAY) { y0 = HDR_H; y1 = SCR_H; }
        if (y1 <= y0) continue;
        const bool part = s_partials_since_full < 20 && (pu_begin(0, y0, SCR_W, y1 - y0) || pu_begin_all(0, y0, SCR_W, y1 - y0));
        mn_draw();
        if (part) show_partial_now(); else show_full();
    }
}
