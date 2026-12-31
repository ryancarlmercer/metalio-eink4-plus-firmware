/*
 * Highlights, and following links. Included by reader.inc, after the dictionary.
 *
 * Each book's highlights are in highlights/<book's file name>.txt on the card, meant to be read by people too:
 *   Highlights from The Time Machine
 *
 *   43%  2026-12-24  [70123-70210]
 *   The text itself, with a line for each paragraph.
 *
 * The numbers in brackets are where it is in the text, for showing it on the page.
 */
#define HL_DIR  SD_MOUNT "/highlights"
#define HL_TEXT 4000                                       /* bytes in one highlight */

static void hl_path(const char *name, char *o, size_t n)
{
    snprintf(o, n, "%s/%s.txt", HL_DIR, name);
    for (char *p = o + strlen(HL_DIR) + 1; *p; p++) if (*p == '/') *p = '_';
}
static bool hl_head(const char *line, long *a, long *b)    /* the line above a highlight's text */
{
    int pc, at = 0;
    if (sscanf(line, "%d%%%n", &pc, &at) < 1 || !at) return false;
    const char *p = strrchr(line, '[');
    return p && sscanf(p, "[%ld-%ld]", a, b) == 2;
}
static void hl_load(const char *name)
{
    char p[300], line[256];
    s_nhl = 0;
    hl_path(name, p, sizeof(p));
    FILE *f = fopen(p, "r");
    if (!f) return;
    bool start = true;                                     /* a line can be longer than the buffer */
    while (s_nhl < HL_MAX && fgets(line, sizeof(line), f)) {
        if (start && hl_head(line, &s_hl[s_nhl].a, &s_hl[s_nhl].b)) s_nhl++;
        start = strchr(line, '\n') != NULL;
    }
    fclose(f);
    for (int i = 1; i < s_nhl; i++)
        for (int j = i; j > 0 && s_hl[j - 1].a > s_hl[j].a; j--) { const hl_t t = s_hl[j]; s_hl[j] = s_hl[j - 1]; s_hl[j - 1] = t; }
}
static bool hl_add(const char *name, long a, long b)
{
    char p[300], t[BOOK_NAME_MAX], day[16];
    struct stat st;
    if (b - a > HL_TEXT) b = a + HL_TEXT;
    char *s = malloc((size_t)(b - a) + 1);
    if (!s) return false;
    fseek(s_bf, a, SEEK_SET);
    const int n = (int)fread(s, 1, (size_t)(b - a), s_bf);
    int k = 0;
    for (int i = 0; i < n; i++) {                          /* no empty lines: one ends the highlight */
        if (s[i] == '\r' || (s[i] == '\n' && (!k || s[k - 1] == '\n'))) continue;
        if ((uint8_t)s[i] == 0xEF && i + 2 < n && !memcmp(s + i, PIC_CHAR, 3)) { i += 2; continue; }
        s[k++] = s[i];
    }
    while (k && (s[k - 1] == '\n' || s[k - 1] == ' ')) k--;
    mkdir(HL_DIR, 0775);
    hl_path(name, p, sizeof(p));
    const bool fresh = stat(p, &st) != 0;
    FILE *f = fopen(p, "a");
    book_title(name, t, sizeof(t));
    rs_today(day, sizeof(day));
    bool ok = f != NULL;
    if (ok && fresh) ok = fprintf(f, "Highlights from %s\n\n", t) > 0;
    if (ok) ok = fprintf(f, "%d%%  %s  [%ld-%ld]\n", rd_pct(a), day, a, b) > 0 && fwrite(s, 1, (size_t)k, f) == (size_t)k && fputs("\n\n", f) >= 0;
    if (f && fclose(f)) ok = false;
    free(s);
    hl_load(name);
    return ok;
}
static void hl_del(const char *name, long at)              /* removes the one that starts there */
{
    char p[300], q[310], line[256];
    int left = 0;
    hl_path(name, p, sizeof(p));
    snprintf(q, sizeof(q), "%s.tmp", p);
    FILE *in = fopen(p, "r"), *out = fopen(q, "w");
    if (!in || !out) { if (in) fclose(in); if (out) { fclose(out); unlink(q); } return; }
    bool skip = false, start = true;
    while (fgets(line, sizeof(line), in)) {
        long a, b;
        if (start && hl_head(line, &a, &b)) { skip = a == at; if (!skip) left++; }
        if (!skip) fputs(line, out);
        start = strchr(line, '\n') != NULL;
    }
    fclose(in);
    if (fclose(out)) { unlink(q); return; }
    unlink(p);
    if (left) rename(q, p); else unlink(q);
    hl_load(name);
}

/* ---- choosing what to highlight ---- */
static bool hl_punct(const char *s, int *len, bool back)   /* a quote mark, bracket or full stop next to a word */
{
    if (back) {
        if (s[-1] > ' ' && s[-1] < 127 && ispunct((unsigned char)s[-1])) { *len = 1; return true; }
        if ((uint8_t)s[-3] == 0xE2 && (uint8_t)s[-2] == 0x80 && (uint8_t)s[-1] >= 0x98 && (uint8_t)s[-1] <= 0x9F) { *len = 3; return true; }
        return false;
    }
    if (s[0] > ' ' && s[0] < 127 && ispunct((unsigned char)s[0])) { *len = 1; return true; }
    if ((uint8_t)s[0] == 0xE2 && (uint8_t)s[1] == 0x80 && (((uint8_t)s[2] >= 0x98 && (uint8_t)s[2] <= 0x9F) || (uint8_t)s[2] == 0xA6)) { *len = 3; return true; }
    return false;
}
static bool hl_stop(const char *b, int i)                  /* does a sentence end with the . ! or ? at i? */
{
    if (b[i] == '!' || b[i] == '?') return true;
    if (b[i] != '.') return false;
    int j = i;
    while (j > 0 && isalpha((unsigned char)b[j - 1])) j--;
    const int n = i - j;
    if (n == 1 && isupper((unsigned char)b[j])) return false;          /* an initial */
    static const char *const ab[] = { "Mr", "Mrs", "Ms", "Dr", "St", "Prof", "Capt", "Col", "Gen", "Rev", "Hon", "Sir", "vs", "etc", "No", "Vol" };
    for (size_t k = 0; k < sizeof(ab) / sizeof(ab[0]); k++) if ((int)strlen(ab[k]) == n && !memcmp(ab[k], b + j, (size_t)n)) return false;
    return true;
}
/* grows a..b to the whole sentence, or paragraph, that it is in */
static void hl_grow(long *a, long *b, bool para)
{
    enum { W = 3000 };
    const long from = *a > W ? *a - W : 0;
    char *t = malloc(3 * W + 8);
    if (!t) return;
    fseek(s_bf, from, SEEK_SET);
    long want = *b - from + W;
    if (want > 3 * W) want = 3 * W;
    const int n = (int)fread(t + 4, 1, (size_t)want, s_bf);
    char *s = t + 4;
    memset(t, 0, 4); memset(s + n, 0, 4);
    int i = (int)(*a - from), j = (int)(*b - from), l;
    if (j > n) j = n;
    while (j > i && hl_punct(s + j, &l, true)) j -= l;     /* it may already end with the full stop */
    while (i > 0 && s[i - 1] != '\n') {
        if (!para && s[i - 1] == ' ') {                    /* the start of a word: did a sentence end before it? */
            int k = i - 1;
            while (k > 0 && s[k] == ' ') k--;
            k++;
            while (k > 1 && hl_punct(s + k, &l, true) && !strchr(".!?", s[k - 1])) k -= l;
            if (k > 0 && hl_stop(s, k - 1)) break;
        }
        i--;
    }
    while (j < n && s[j] != '\n' && s[j] != '\r') {
        if (!para && hl_stop(s, j)) {
            int k = j + 1;
            while (hl_punct(s + k, &l, false)) k += l;
            if (s[k] == ' ' || s[k] == '\n' || s[k] == '\r' || k >= n) { j = k > n ? n : k; break; }
        }
        j++;
    }
    if (i > 0 || !from) *a = from + i;
    *b = from + j;
    free(t);
}
/* the sentence around a..b, on one line; the end is left off if it is too long */
static void rd_sentence(long a, long b, char *out, size_t n)
{
    const long wa = a;
    hl_grow(&a, &b, false);
    if (wa - a > (long)n - 60) a = wa;                     /* the word has to be in it */
    size_t o = 0;
    fseek(s_bf, a, SEEK_SET);
    for (int c; a < b && o + 5 < n && (c = fgetc(s_bf)) != EOF; a++) {
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        if (c == ' ' && (!o || out[o - 1] == ' ')) continue;
        out[o++] = (char)c;
    }
    out[o] = 0;
    if (a < b) {
        while (o && ((uint8_t)out[o - 1] & 0xC0) == 0x80) o--;
        if (o && (uint8_t)out[o - 1] >= 0xC0) o--;
        strcpy(out + o, "...");
    }
}
static void hl_edge(long *a, long *b)                      /* takes in the punctuation around the words */
{
    char t[24];
    const long f = *a > 9 ? *a - 9 : 0;
    int l, n = (int)(*a - f);
    memset(t, ' ', sizeof(t));
    fseek(s_bf, f, SEEK_SET);
    n = (int)fread(t + 6, 1, (size_t)n, s_bf);
    for (char *p = t + 6 + n; p > t + 6 && hl_punct(p, &l, true); p -= l) *a -= l;
    memset(t, ' ', sizeof(t));
    fseek(s_bf, *b, SEEK_SET);
    n = (int)fread(t, 1, 12, s_bf);
    for (char *p = t; p < t + n && hl_punct(p, &l, false); p += l) *b += l;
}
#define HB_H 64                                            /* the row of buttons, over the page's footer */
static void hl_bar(void)
{
    static const char *const lab[] = { "Sentence", "Paragraph", "Save", "Cancel" };
    const int w = (VW - 16) / 4, y = VH - HB_H;
    fb_rect(0, y, VW, HB_H, L_WHITE);
    for (int i = 0; i < 4; i++) {
        const int x = 8 + i * w;
        if (i == 2) fb_rect(x + 4, y + 2, w - 8, HB_H - 8, L_LIGHT);
        fb_frame(x + 4, y + 2, w - 8, HB_H - 8, 3, L_BLACK);
        font_text_c(&font_small, x + w / 2, y + 39, lab[i], 3);
    }
}
static void rd_show_part(void) { if (pu_begin_all(0, 0, VW, VH)) show_partial_now(); else show_full(); }
/* The page with a passage chosen on it. A tap on a word moves the nearer end there; the keys turn the page, for one
 * that goes on; Save or POWER keeps it. */
static void rd_choose(const char *name, long *off, long *next, long a, long b)
{
    hl_grow(&a, &b, false);
    s_mark_fill = true;
    for (bool draw = true; s_fatal == ESP_OK; ) {
        if (draw) {
            s_mark_a = a; s_mark_b = b;
            rd_draw(name, *off, next);
            hl_bar();
            rd_show_part();
        }
        draw = true;
        const event_t e = wait_event(-1);
        int act = -1;
        if (e.type == EV_HOME) act = 3;
        else if (e.type == EV_SELECT) act = 2;
        else if (e.type == EV_TAP && e.y >= VH - HB_H - 8) act = (e.x - 8) * 4 / (VW - 16);
        else if (e.type == EV_TAP) {
            char w[DC_WORD * 2];
            long wa, wb;
            if (!rd_word_at(*off, e.x, e.y, w, sizeof(w), &wa, &wb)) { draw = false; continue; }
            hl_edge(&wa, &wb);
            if (wa < a) a = wa;
            else if (wb > b) b = wb;
            else if (wa - a < b - wb) a = wa;
            else b = wb;
            if (b - a > HL_TEXT) { if (wa == a) b = a + HL_TEXT; else a = b - HL_TEXT; }
            continue;
        } else if ((e.type == EV_NEXT || e.type == EV_DOWN || e.type == EV_SWIPE_L) && *next < s_bsize) {
            if (s_nhist == RD_HIST) { memmove(s_hist, s_hist + 1, sizeof(long) * (RD_HIST - 1)); s_nhist--; }
            s_hist[s_nhist++] = *off;
            *off = *next;
            continue;
        } else if ((e.type == EV_PREV || e.type == EV_UP || e.type == EV_SWIPE_R) && *off > 0) { *off = rd_prev(*off); continue; }
        if (act == 0 || act == 1) hl_grow(&a, &b, act == 1);
        else if (act == 2) {
            if (!hl_add(name, a, b)) sdlog("highlight: can't write to the SD card");
            break;
        } else if (act >= 3) break;
        else draw = false;
    }
    s_mark_fill = false;
}

/* ---- notes and links ---- */
#define BK_MAX 8
static long s_back[BK_MAX];                                /* pages left through links */
static bool s_away;                                        /* looking something up: the place in the book stays where it was */
static int s_back_turns;
static void bk_clear(void) { s_nback = 0; s_away = false; s_back_turns = 0; }
static bool lk_note(const lnk_t *l)                        /* "1", "[12]", "*", "a": a mark, not words */
{
    char t[13];
    if (l->b - l->a > 12) return false;
    fseek(s_bf, (long)l->a, SEEK_SET);
    const int n = (int)fread(t, 1, l->b - l->a, s_bf);
    int run = 0;
    for (int i = 0; i < n; i++) { run = isalpha((unsigned char)t[i]) ? run + 1 : 0; if (run > 1) return false; }
    return n > 0;
}
/* the note in a box over the page; returns the y of its button, in *h its height */
static int nt_box(long to, int hit_y)
{
    char t[1300];
    fseek(s_bf, to, SEEK_SET);
    const int n = (int)fread(t, 1, sizeof(t) - 1, s_bf);
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (t[i] == '\r') continue;
        if (t[i] == '\n') { if (k > 8) break; if (k && t[k - 1] != ' ') t[k++] = ' '; continue; }    /* the number may have a line of its own */
        t[k++] = t[i];
    }
    while (k && ((uint8_t)t[k - 1] & 0xC0) == 0x80 && k == n) k--;
    t[k] = 0;
    const int bh = VH * 11 / 20, by = hit_y < VH / 2 ? VH - bh - 8 : 8, bx = 14, bw = VW - 28;
    fb_rect(bx, by, bw, bh, L_WHITE);
    fb_frame(bx, by, bw, bh, 4, L_BLACK);
    tx_wrap(&font_body, bx + 24, by + 52, bw - 48, 42, (bh - 52 - DB_BTN - 16) / 42 + 1, t, true);
    db_button("Go there", by + bh);
    return by + bh - DB_BTN;
}
static long lk_page(long to)                               /* the page to show for a link */
{
    fseek(s_bf, to > 0 ? to - 1 : 0, SEEK_SET);
    return to <= 0 || fgetc(s_bf) == '\n' ? to : sr_page(to);
}
