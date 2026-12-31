/*
 * Search inside a book, and the dictionary. Included by reader.inc, after the page layout.
 * The matching itself is in textfind.h.
 */

/* ---- search: every place the text appears, with a line or two around it ---- */
#define SR_MAX 400
#define SR_PER 10
#define SR_Y0  130
#define SR_IH  98
typedef struct { long off; int len; } sr_hit_t;
static char s_sr_text[KB_LONG + 1];                        /* the last search, offered again */
static int sr_scan(const char *q, sr_hit_t *h, int max, bool *more)
{
    tf_t *t = malloc(sizeof(*t));
    char *b = malloc(RD_BUF);
    int n = 0;
    *more = false;
    if (t && b && tf_start(t, q)) {
        long base = 0;                                     /* text offset of b[0] */
        int have = 0;
        fseek(s_bf, 0, SEEK_SET);
        while (!*more) {
            hw_wdt_feed();
            const int got = (int)fread(b + have, 1, RD_BUF - 1 - have, s_bf);
            have += got;
            b[have] = 0;
            const bool last = got == 0;
            const char *p = b, *end = last ? b + have : b + have - 4;    /* keep a character that is cut off for the next round */
            while (p < end) {
                const long off = base + (p - b);
                const long a = tf_feed(t, utf8_next(&p), off);
                if (a < 0) continue;
                if (n == max) { *more = true; break; }
                h[n].off = a; h[n].len = (int)(base + (p - b) - a); n++;
            }
            if (last) break;
            const int used = (int)(p - b);
            have = have > used ? have - used : 0;
            memmove(b, b + used, (size_t)have);
            base += used;
        }
    }
    free(t); free(b);
    return n;
}
static void sr_row(int y, const sr_hit_t *h)               /* two lines of text around a match, the match in bold */
{
    char b[260];
    const long from = h->off > 60 ? h->off - 60 : 0;
    fseek(s_bf, from, SEEK_SET);
    const int n = (int)fread(b, 1, sizeof(b) - 1, s_bf);
    b[n] = 0;
    int i = 0;
    if (from) {                                            /* start on a word */
        while (i < n && from + i < h->off && !rd_space(b[i]) && !rd_eol(b[i])) i++;
        if (from + i >= h->off) i = (int)(h->off - from);
    }
    const int x0 = 44, x1 = SCR_W - 120;
    int x = x0, line = 0;
    while (i < n && line < 2) {
        while (i < n && (rd_space(b[i]) || rd_eol(b[i]))) i++;
        int j = i, w = 0;
        #define SR_FONT(k) (from + (k) >= h->off && from + (k) < h->off + h->len ? &font_b24 : &font_small)
        while (j < n && !rd_space(b[j]) && !rd_eol(b[j])) { const font_t *f = SR_FONT(j); const char *p = b + j; w += font_cp_width(f, utf8_next(&p)); j = (int)(p - b); }
        if (j >= n && from + n < s_bsize) break;           /* the last word may be cut off */
        if (x > x0 && x + w > x1) { x = x0; if (++line == 2) break; }
        while (i < j) { const font_t *f = SR_FONT(i); const char *p = b + i; const uint32_t c = utf8_next(&p); if (x + font_cp_width(f, c) <= x1) x += font_draw_cp(f, x, y + 38 + line * 34, c, 3); i = (int)(p - b); }
        x += font_cp_width(&font_small, ' ');
        #undef SR_FONT
    }
}
static void sr_draw(const sr_hit_t *h, int n, bool more, int sel)
{
    char s[KB_LONG + 40];
    snprintf(s, sizeof(s), "\"%s\"", s_sr_text);
    draw_header(s);
    if (!n) {
        font_text_c(&font_body, SCR_W / 2, 400, "Not found in this book.", 3);
        font_text_c(&font_small, SCR_W / 2, 460, "Try fewer words, or just the start of a word.", 2);
        draw_footer("Any button: back");
        return;
    }
    const int page = sel / SR_PER;
    for (int i = page * SR_PER; i < n && i < (page + 1) * SR_PER; i++) {
        const int y = SR_Y0 + (i % SR_PER) * SR_IH;
        if (i == sel) { fb_rect(22, y + 4, SCR_W - 44, SR_IH - 8, L_LIGHT); fb_frame(22, y + 4, SCR_W - 44, SR_IH - 8, 3, L_BLACK); }
        else fb_rect(30, y + SR_IH - 1, SCR_W - 60, 1, L_LIGHT);
        sr_row(y, &h[i]);
        snprintf(s, sizeof(s), "%d%%", rd_pct(h[i].off));
        font_text_r(&font_small, SCR_W - 40, y + 54, s, 2);
    }
    if (more) snprintf(s, sizeof(s), "First %d places", n); else snprintf(s, sizeof(s), n == 1 ? "%d place" : "%d places", n);
    const size_t k = strlen(s);
    snprintf(s + k, sizeof(s) - k, ", page %d of %d    POWER or tap: go", page + 1, (n + SR_PER - 1) / SR_PER);
    draw_footer(s);
}
/* a page start that puts the text at off near the top: its paragraph if that begins close by, else a word */
static long sr_page(long off)
{
    char b[200];
    const long from = off > (long)sizeof(b) ? off - (long)sizeof(b) : 0;
    fseek(s_bf, from, SEEK_SET);
    const int n = (int)fread(b, 1, off - from, s_bf);
    long p = from;
    int i = n;
    while (i > 0 && b[i - 1] != '\n') i--;
    if (i > 0) p = from + i;
    else if (from) { for (i = 0; i < n && b[i] != ' '; i++) ; p = i < n ? from + i + 1 : off; }
    for (int k = 0; k < 4; k++) {                          /* large text on a small page: it may still be further on */
        const long nx = rd_layout(p, false);
        if (nx > off || nx <= p) break;
        p = nx;
    }
    return p;
}
/* Returns the page to go to (and marks the match on it), or -1. */
static long rd_search(long off)
{
    char q[KB_LONG + 1];
    s_kb_ok = "Search";
    const bool go = edit_text_ex("Search this book", "A word or a few words. Capitals and accents don't matter.", s_sr_text, q, sizeof(q), true);
    s_kb_ok = "Save";
    if (!go || !q[0]) return -1;
    strlcpy(s_sr_text, q, sizeof(s_sr_text));
    if (s_bsize > 1500000) { draw_message("Search", "Searching...", NULL); show_full(); }
    sr_hit_t *h = malloc(SR_MAX * sizeof(*h));
    if (!h) return -1;
    bool more;
    const int64_t t0 = esp_timer_get_time();
    const int n = sr_scan(q, h, SR_MAX, &more);
    sdlog("search: %d places in %ld KB, %lld ms", n, s_bsize / 1024, (esp_timer_get_time() - t0) / 1000);
    int sel = 0;
    while (sel < n - 1 && h[sel].off < off) sel++;         /* start at the first one from here on */
    if (n && h[sel].off < off) sel = 0;
    long to = -1;
    sr_draw(h, n, more, sel);
    show_full();
    while (s_fatal == ESP_OK) {
        const event_t e = wait_event(-1);
        if (e.type == EV_HOME || !n) break;
        int ns = sel;
        if (e.type == EV_UP) ns = (sel + n - 1) % n;
        else if (e.type == EV_DOWN) ns = (sel + 1) % n;
        else if (e.type == EV_NEXT || e.type == EV_SWIPE_L) ns = (sel / SR_PER + 1) * SR_PER < n ? (sel / SR_PER + 1) * SR_PER : 0;
        else if (e.type == EV_PREV || e.type == EV_SWIPE_R) ns = sel >= SR_PER ? (sel / SR_PER - 1) * SR_PER : ((n - 1) / SR_PER) * SR_PER;
        else if (e.type == EV_SELECT) to = sel;
        else if (e.type == EV_TAP && e.y >= SR_Y0 && (e.y - SR_Y0) / SR_IH < SR_PER && sel / SR_PER * SR_PER + (e.y - SR_Y0) / SR_IH < n)
            to = sel / SR_PER * SR_PER + (e.y - SR_Y0) / SR_IH;
        if (to >= 0) { s_mark_a = h[to].off; s_mark_b = h[to].off + h[to].len; to = h[to].off; break; }
        if (ns == sel) continue;
        const bool same = ns / SR_PER == sel / SR_PER;
        if (same) {
            const int a = (ns < sel ? ns : sel) % SR_PER, z = (ns > sel ? ns : sel) % SR_PER;
            partial_prepare(20, SR_Y0 + a * SR_IH, SCR_W - 40, (z - a + 1) * SR_IH);
        }
        sel = ns;
        sr_draw(h, n, more, sel);
        if (same) partial_show(); else show_full();
    }
    free(h);
    return to;
}

/* ---- dictionary: custom/dictionary.txt (made by tools/mkdict.py) ---- */
#define DICT_PATH CUSTOM_DIR "/dictionary.txt"
/* wraps s from x, y (first baseline) in width w, at most max lines; returns the lines used */
static int tx_wrap(const font_t *f, int x, int y, int w, int lh, int max, const char *s, bool draw)
{
    int ln = 0;
    while (*s == ' ') s++;
    while (*s && ln < max) {
        const size_t n = strlen(s);
        size_t fit = 0;
        for (size_t k = 1; k <= n; k++) {
            if (s[k] != ' ' && s[k] != 0) continue;
            if (font_width_n(f, s, k) > w) break;
            fit = k;
        }
        const bool cut = !fit || (ln == max - 1 && fit < n);     /* a word too wide, or the last line: "..." */
        if (draw) {
            char b[200];
            if (cut) strlcpy(b, s, sizeof(b)); else snprintf(b, sizeof(b), "%.*s", (int)fit, s);
            font_text(f, x, y + ln * lh, b, 3, w);
        }
        ln++;
        if (cut) { s += strcspn(s, " "); if (ln == max) break; } else s += fit;
        while (*s == ' ') s++;
    }
    return ln;
}
/* One entry's meanings from y on, not past y1. Returns the next free y. */
static int dc_draw(char *line, const char *word, int x, int y, int w, int y1)
{
    char *text = strchr(line, '\t');
    if (!text) return y;
    *text++ = 0;
    font_text(&font_b31, x, y, word, 3, w); y += 40;
    if (line[0]) {                                         /* an irregular form: went -> go */
        char b[120];
        snprintf(b, sizeof(b), "a form of: %s", line);
        for (char *p = b; *p; p++) if (*p == ',') *p = ' ';
        font_text(&font_i24, x, y, b, 2, w); y += 36;
    }
    char pos = 0;
    int no = 0;
    for (char *m = text; m && *m; ) {
        char *end = strchr(m, '|');
        if (end) *end++ = 0;
        if (m[1] == ':') {
            if (y > y1) return y;
            if (m[0] != pos) {
                pos = m[0]; no = 0;
                font_text(&font_i24, x, y, pos == 'n' ? "noun" : pos == 'v' ? "verb" : pos == 'a' ? "adjective" : pos == 'r' ? "adverb" : "", 2, 0);
                y += 36;
                if (y > y1) return y;
            }
            char k[12];
            snprintf(k, sizeof(k), "%d", ++no);
            font_text(&font_small, x, y, k, 2, 0);
            y += 34 * tx_wrap(&font_small, x + 34, y, w - 34, 34, (y1 - y) / 34 + 1, m + 2, true) + 4;
        }
        m = end;
    }
    return y + 10;
}
#define DB_BTN 72                                          /* a button across the bottom of a box */
static bool s_db_more;                                     /* the box is over a page: offer to highlight */
static bool s_db_ask;                                      /* a word typed in: offer to make a card only */
static bool s_db_card;                                     /* it was found: "Make a card" is there */
static const char *cd_add_word(const char *word, const char *sentence);    /* cards.inc */
static int s_db_y;
static void db_button(const char *lab, int y1)             /* y1: the bottom of the box */
{
    s_db_y = y1 - DB_BTN;
    fb_frame(38, s_db_y, VW - 76, DB_BTN - 14, 3, L_BLACK);
    font_text_c(&font_small, VW / 2, s_db_y + 38, lab, 3);
}
static void db_buttons(int y1)
{
    if (!s_db_card) { if (s_db_more) db_button("Highlight...", y1); return; }
    if (!s_db_more) { db_button("Make a card", y1); return; }
    s_db_y = y1 - DB_BTN;
    const int w = (VW - 76 - 14) / 2;
    for (int i = 0; i < 2; i++) {
        const int x = 38 + i * (w + 14);
        fb_frame(x, s_db_y, w, DB_BTN - 14, 3, L_BLACK);
        font_text_c(&font_small, x + w / 2, s_db_y + 38, i ? "Make a card" : "Highlight...", 3);
    }
}
static bool db_hit(int x, int y) { return x >= 20 && x < VW - 20 && y >= s_db_y - 8 && y < s_db_y + DB_BTN; }
/* Draws the meaning of word in a box on the page (view coordinates), in the half that doesn't hold line y. */
static void dict_box(const char *word, int hit_y)
{
    const int bh = VH * 11 / 20, by = hit_y < VH / 2 ? VH - bh - 8 : 8, bx = 14, bw = VW - 28, x = bx + 24, w = bw - 48, y1 = by + bh - (s_db_more || s_db_ask ? DB_BTN + 16 : 24);
    s_db_card = false;
    fb_rect(bx, by, bw, bh, L_WHITE);
    fb_frame(bx, by, bw, bh, 4, L_BLACK);
    int y = by + 48;
    FILE *f = fopen(DICT_PATH, "rb");
    if (!f) {
        db_buttons(by + bh);
        font_text(&font_b31, x, y, word, 3, w);
        tx_wrap(&font_small, x, y + 50, w, 36, 6, "The dictionary isn't on the card yet. Copy dictionary.txt into the \"custom\" folder of the SD card.", true);
        return;
    }
    char *line = malloc(DC_LINE), *base = malloc(DC_LINE);
    char key[DC_WORD + 4];
    const int64_t t0 = esp_timer_get_time();
    if (!line || !base) font_text(&font_body, x, y, "Out of memory", 3, w);
    else if (!dc_lookup(f, word, key, line)) {
        font_text(&font_b31, x, y, word, 3, w);
        font_text(&font_body, x, y + 56, "Not in the dictionary.", 3, w);
    } else {
        s_db_card = s_db_more || s_db_ask;
        char refs[80];
        snprintf(refs, sizeof(refs), "%.*s", (int)strcspn(line, "\t"), line);
        y = dc_draw(line, key, x, y, w, y1);
        for (char *r = refs; r && *r && y + 80 < y1; ) {   /* then the words it is a form of */
            char *c = strchr(r, ',');
            if (c) *c++ = 0;
            if (dc_find(f, r, base)) y = dc_draw(base, r, x, y, w, y1);
            r = c;
        }
    }
    db_buttons(by + bh);
    ESP_LOGI(TAG, "dictionary: %lld ms", (esp_timer_get_time() - t0) / 1000);
    free(line); free(base);
    fclose(f);
}
/* reader menu > Dictionary: type a word */
static void dict_ask(void)
{
    static char w[KB_LONG + 1];
    char q[KB_LONG + 1];
    while (s_fatal == ESP_OK) {
        s_kb_ok = "Look up";
        const bool go = edit_text_ex("Dictionary", "Type a word. While reading, hold a finger on one.", w, q, sizeof(q), true);
        s_kb_ok = "Save";
        if (!go || !q[0]) return;
        draw_header("Dictionary");
        s_db_ask = true;
        dict_box(q, 0);
        s_db_ask = false;
        draw_footer("");
        font_text_c(&font_small, SCR_W / 2, 200, "Tap or POWER: another word", 2);
        font_text_c(&font_small, SCR_W / 2, 240, "HOME: back", 2);
        show_full();
        event_t e = wait_event(-1);
        if (e.type == EV_TAP && s_db_card && db_hit(e.x, e.y)) {
            const char *say = cd_add_word(q, NULL);
            partial_prepare(0, 270, SCR_W, 60);
            fb_rect(0, 270, SCR_W, 60, L_WHITE);
            font_text_c(&font_body, SCR_W / 2, 310, say, 3);
            partial_show();
            e = wait_event(-1);
        }
        if (e.type == EV_HOME) return;
        w[0] = 0;
    }
}

/* The word under a finger: what was hit on the page at off, and where it is in the text. */
static bool rd_word_at(long off, int x, int y, char *out, size_t n, long *a, long *b)
{
    s_hx = x; s_hy = y; s_hoff = -1;
    rd_layout(off, false);
    s_hx = -1;
    if (s_hoff < 0) return false;
    int i = (int)(s_hoff - off), j;
    #define RD_PART(c) (!rd_space(c) && !rd_eol(c) && (c) && !strchr("\"()[]{}<>,;:!?/*_=", (c)))
    if (i < 0 || i >= RD_BUF || !RD_PART(s_rbuf[i])) return false;
    #define RD_DASH(k) ((k) >= 0 && (uint8_t)s_rbuf[k] == 0xE2 && (uint8_t)s_rbuf[(k) + 1] == 0x80 && ((uint8_t)s_rbuf[(k) + 2] & 0xFC) == 0x94)   /* U+2014..2017 */
    if (RD_DASH(i)) return false;
    while (i > 0 && RD_PART(s_rbuf[i - 1]) && !RD_DASH(i - 3)) i--;
    j = i;
    while (RD_PART(s_rbuf[j]) && !RD_DASH(j)) j++;
    #undef RD_PART
    #undef RD_DASH
    if (j - i >= (int)n) return false;
    memcpy(out, s_rbuf + i, (size_t)(j - i)); out[j - i] = 0;
    *a = off + i; *b = off + j;
    char k[DC_WORD];
    dc_key(out, k);                                        /* punctuation alone isn't a word */
    return k[0] != 0;
}
