/*
 * Books: a library of .txt and .epub files in /books on the SD card, and a reader.
 * EPUBs are converted to text once, the first time they are opened (epub.inc).
 *
 * Text is UTF-8 (or Windows-1252), word-wrapped in Lato. Pages are laid out on the fly from a byte offset, so
 * books of any size work and nothing is pre-processed. The reading position of each book is kept in
 * /custom/progress.txt on the card; its last line is the book read last, which is how the library is ordered.
 * EPUBs also have bold, italics, headings, centring and quotes (the .fmt file, see epub.inc).
 *
 * Reader keys: VOL- or a tap on the right two thirds / swipe left / the NEXT key = next page; VOL+, a tap on the
 * left third, swipe right or PREV = previous page; holding a finger on a word = its meaning; POWER or a tap at the top of the page = the reader menu
 * (chapters, search, dictionary, text size, margins, go to, bookmarks, front light); HOME = back to the library.
 * Text size and margins are config.txt settings (read_size s/m/l/xl, read_margins narrow/normal/wide).
 * Bookmarks are kept in /custom/bookmarks.txt as "offset<TAB>file name" lines.
 */
#define BOOKS_MAX     120
#define BOOK_NAME_MAX 96
#define RD_Y0         44
#define RD_Y1         (VH - 78)            /* last baseline must fit above this */
#define RD_MENU_Y     110                  /* a tap above this opens the reader menu */
/* the text sizes (small to extra large, then one more for headings): line height and faces */
static const struct { int line; const font_t *r, *b, *i, *bi; } s_faces[] = {
    { 36, &font_small,  &font_b24, &font_i24, &font_bi24 },
    { 44, &font_body,   &font_b31, &font_i31, &font_bi31 },
    { 54, &font_read_l, &font_b38, &font_i38, &font_bi38 },
    { 64, &font_title,  &font_b46, &font_i46, &font_bi46 },
    { 76, &font_b56,    &font_b56, &font_b56, &font_b56 },
};
static int s_rsize = 1;                                 /* index of the text's size */
static int s_rline = 44, s_rgap = 10, s_rx0 = 34, s_rx1 = SCR_W - 34;
#define RD_X0         s_rx0
#define RD_X1         s_rx1
#define RD_LINE       s_rline
#define RD_PARA_GAP   s_rgap
static void rd_style(void)
{
    const char *z = cfg_get("read_size", "m"), *m = cfg_get("read_margins", "normal");
    s_rsize = !strcmp(z, "s") ? 0 : !strcmp(z, "l") ? 2 : !strcmp(z, "xl") ? 3 : 1;
    s_rline = s_faces[s_rsize].line;
    s_rgap = s_rline / 4;
    const int mx = !strcmp(m, "narrow") ? 18 : !strcmp(m, "wide") ? 72 : 34;
    s_rx0 = mx; s_rx1 = VW - mx;
}
/* read_orient: portrait, left (turned clockwise, keys on the left) or right (keys on the right) */
static int s_auto_rot;                                  /* "auto": the way up last seen */
static bool rd_auto(void) { return !strcmp(cfg_get("read_orient", "portrait"), "auto"); }
static int rd_orient(void)
{
    const char *o = cfg_get("read_orient", "portrait");
    return !strcmp(o, "left") ? 1 : !strcmp(o, "right") ? 2 : !strcmp(o, "auto") ? s_auto_rot : 0;
}
#define RD_BUF        8192
#define RD_HIST       64

static char (*s_books)[BOOK_NAME_MAX];
static char (*s_titles)[BOOK_NAME_MAX];               /* shown names, same order as s_books */
static int s_nbooks;

static const char s_welcome[] =
    "Welcome\n\n"
    "This is the reader in the custom firmware for the Metalio E-Ink4 Plus. It shows plain text files (.txt) and EPUB books "
    "from the \"books\" folder on the SD card, in UTF-8 or older Windows encodings, and remembers where you "
    "stopped in each one.\n\n"
    "Turning pages\n\n"
    "Next page: VOL\xE2\x80\x93, a tap on the right two thirds of the screen, a swipe to the left, or the right-hand key "
    "printed below the screen. Previous page: VOL+, a tap on the left third, a swipe to the right, or the middle key "
    "below the screen. POWER or the left-hand key below the screen goes back to the list of books.\n\n"
    "Pages turn with a quick partial update. Every few pages the whole screen refreshes once, with a short black "
    "flash, to clear the faint ghost that e-ink builds up. You can change how often in custom/config.txt "
    "(full_every).\n\n"
    "Hold a finger on a word to see its meaning, if the dictionary is on the card. The menu (POWER, or a tap at the top of "
    "the page) has search, chapters, text size and more.\n\n"
    "Adding books\n\n"
    "Choose Get books, then From your phone. Or copy .txt or .epub files into the books folder on the SD card, with a card "
    "reader or with USB file transfer. "
    "Project Gutenberg (gutenberg.org) has tens of thousands of free books as EPUB or \"Plain Text UTF-8\". An EPUB "
    "is converted to text the first time you open it, which takes a few seconds. Long file names "
    "and accented letters are fine.\n\n"
    "Sleep\n\n"
    "After a minute without input the device sleeps. The page stays on the screen, because e-ink needs no power to "
    "hold a picture. Press any button or touch the screen to carry on.\n\n"
    "Going back to the stock firmware\n\n"
    "Choose \"Boot stock firmware\" on the home screen. Before restarting, this firmware saves a copy of itself to "
    "the SD card. Stock then asks at every start-up whether to install it: Upgrade switches back here, Cancel stays "
    "in stock.\n\n"
    "Source code and documentation: github.com/ryancarlmercer/metalio-eink4-plus-firmware\n\n"
    "\xE2\x80\x94\n\n"
    "A short passage to try the pages with, from Pride and Prejudice by Jane Austen (1813, public domain):\n\n"
    "It is a truth universally acknowledged, that a single man in possession of a good fortune, must be in want of a wife.\n\n"
    "However little known the feelings or views of such a man may be on his first entering a neighbourhood, this truth "
    "is so well fixed in the minds of the surrounding families, that he is considered the rightful property of some one "
    "or other of their daughters.\n\n"
    "\xE2\x80\x9CMy dear Mr. Bennet,\xE2\x80\x9D said his lady to him one day, \xE2\x80\x9Chave you heard that Netherfield Park is let at last?\xE2\x80\x9D\n\n"
    "Mr. Bennet replied that he had not.\n\n"
    "\xE2\x80\x9C" "But it is,\xE2\x80\x9D returned she; \xE2\x80\x9C" "for Mrs. Long has just been here, and she told me all about it.\xE2\x80\x9D\n\n"
    "Mr. Bennet made no answer.\n\n"
    "\xE2\x80\x9C" "Do not you want to know who has taken it?\xE2\x80\x9D cried his wife impatiently.\n\n"
    "\xE2\x80\x9CYou want to tell me, and I have no objection to hearing it.\xE2\x80\x9D\n\n"
    "This was invitation enough.\n";

#include "textfind.h"
#include "cover.inc"
#include "epub.inc"

/* books are sorted by shown title: each entry of the sort is a title followed by its file name */
static int name_cmp(const void *a, const void *b) { return strcasecmp((const char *)a, (const char *)b); }
static bool ends_txt(const char *n)
{
    const size_t l = strlen(n);
    return n[0] != '.' && ((l > 4 && !strcasecmp(n + l - 4, ".txt")) || is_epub(n));
}
/* the book's name to show: an EPUB's own title, else the file name without .txt or .epub */
static void book_title(const char *name, char *t, size_t sz)
{
    for (int i = 0; s_titles && i < s_nbooks; i++)
        if (!strcmp(s_books[i], name)) { strlcpy(t, s_titles[i], sz); return; }
    strlcpy(t, name, sz);
    char *dot = strrchr(t, '.');
    if (dot && (!strcasecmp(dot, ".txt") || !strcasecmp(dot, ".epub"))) *dot = 0;
}
static int books_scan_az(void)
{
    s_nbooks = 0;
    free(s_titles); s_titles = NULL;               /* book_title() falls back to file names while scanning */
    if (!s_books) s_books = calloc(BOOKS_MAX, BOOK_NAME_MAX);
    if (!s_books || sd_mount() != ESP_OK) return -1;
    DIR *d = opendir(BOOKS_DIR);
    if (!d) { mkdir(BOOKS_DIR, 0775); d = opendir(BOOKS_DIR); }
    if (!d) return -1;
    struct dirent *e;
    while ((e = readdir(d)) && s_nbooks < BOOKS_MAX)
        if (e->d_type != DT_DIR && ends_txt(e->d_name) && strlen(e->d_name) < BOOK_NAME_MAX)
            strlcpy(s_books[s_nbooks++], e->d_name, BOOK_NAME_MAX);
    closedir(d);
    if (s_nbooks == 0) {                                   /* an empty library gets a short guide to read */
        FILE *f = fopen(BOOKS_DIR "/Welcome.txt", "w");
        if (f) { fputs(s_welcome, f); fclose(f); strlcpy(s_books[s_nbooks++], "Welcome.txt", BOOK_NAME_MAX); }
    }
    /* titles (an EPUB's own, else the file name), then sort (title, file) pairs and split them back */
    if (!s_titles) s_titles = calloc(BOOKS_MAX, BOOK_NAME_MAX);
    if (!s_titles) { qsort(s_books, s_nbooks, BOOK_NAME_MAX, name_cmp); return s_nbooks; }
    for (int i = 0; i < s_nbooks; i++)
        if (!is_epub(s_books[i]) || !epub_title(s_books[i], s_titles[i], BOOK_NAME_MAX)) {
            strlcpy(s_titles[i], s_books[i], BOOK_NAME_MAX);
            char *dot = strrchr(s_titles[i], '.');
            if (dot) *dot = 0;
        }
    char (*pair)[2 * BOOK_NAME_MAX] = malloc(s_nbooks * 2 * BOOK_NAME_MAX + 1);
    if (!pair) { free(s_titles); s_titles = NULL; qsort(s_books, s_nbooks, BOOK_NAME_MAX, name_cmp); return s_nbooks; }
    for (int i = 0; i < s_nbooks; i++) {
        strlcpy(pair[i], s_titles[i], BOOK_NAME_MAX);
        strlcpy(pair[i] + BOOK_NAME_MAX, s_books[i], BOOK_NAME_MAX);
    }
    qsort(pair, s_nbooks, 2 * BOOK_NAME_MAX, name_cmp);
    for (int i = 0; i < s_nbooks; i++) {
        strlcpy(s_titles[i], pair[i], BOOK_NAME_MAX);
        strlcpy(s_books[i], pair[i] + BOOK_NAME_MAX, BOOK_NAME_MAX);
    }
    free(pair);
    return s_nbooks;
}

/* ---- reading positions: lines "offset<TAB>file name", the book read last at the end; "offset+" = read to the end ---- */
#define PROGRESS_PATH CUSTOM_DIR "/progress.txt"
#define PCT_NEW  -1                                       /* never opened */
#define PCT_DONE 101
static int8_t s_bpct[BOOKS_MAX];                       /* how far each book has been read, same order as s_books */
static void book_front(int i)                           /* moves a book to the top of the library */
{
    char t[BOOK_NAME_MAX];
    if (i <= 0) return;
    memcpy(t, s_books[i], BOOK_NAME_MAX); memmove(s_books[1], s_books[0], (size_t)i * BOOK_NAME_MAX); memcpy(s_books[0], t, BOOK_NAME_MAX);
    if (s_titles) { memcpy(t, s_titles[i], BOOK_NAME_MAX); memmove(s_titles[1], s_titles[0], (size_t)i * BOOK_NAME_MAX); memcpy(s_titles[0], t, BOOK_NAME_MAX); }
    const int8_t p = s_bpct[i];
    memmove(s_bpct + 1, s_bpct, (size_t)i);
    s_bpct[0] = p;
}
static int book_pct(const char *name, long off, bool done)
{
    if (done) return PCT_DONE;
    char path[300];
    struct stat st;
    if (is_epub(name)) { if (!epub_text_path(name, path, sizeof(path))) return 0; }
    else snprintf(path, sizeof(path), "%s/%s", BOOKS_DIR, name);
    if (stat(path, &st) || st.st_size <= 0) return 0;
    const int p = (int)((int64_t)off * 100 / st.st_size);
    return p < 0 ? 0 : p > 99 ? 99 : p;
}
/* one line of progress.txt -> the name (in line) and the offset; NULL if it isn't one */
static char *progress_line(char *line, long *off, bool *done)
{
    char *tab = strchr(line, '\t');
    if (!tab) return NULL;
    tab[strcspn(tab, "\r\n")] = 0;
    *off = atol(line);
    *done = tab > line && tab[-1] == '+';
    return tab + 1;
}
/* after the alphabetical sort: books that have been opened come first, the latest at the top */
static void books_by_recent(void)
{
    memset(s_bpct, PCT_NEW, sizeof(s_bpct));
    FILE *f = fopen(PROGRESS_PATH, "r");
    if (!f) return;
    char line[BOOK_NAME_MAX + 24];
    while (fgets(line, sizeof(line), f)) {
        long off; bool done;
        const char *nm = progress_line(line, &off, &done);
        for (int i = 0; nm && i < s_nbooks; i++)
            if (!strcmp(s_books[i], nm)) { s_bpct[i] = (int8_t)book_pct(nm, off, done); book_front(i); break; }
    }
    fclose(f);
}
/* the book read last, if it is still on the card */
static bool progress_last(char *name, size_t sz, long *off, bool *done)
{
    FILE *f = fopen(PROGRESS_PATH, "r");
    if (!f) return false;
    char line[BOOK_NAME_MAX + 24];
    name[0] = 0;
    while (fgets(line, sizeof(line), f)) {
        long o; bool d;
        const char *nm = progress_line(line, &o, &d);
        if (nm) { strlcpy(name, nm, sz); *off = o; *done = d; }
    }
    fclose(f);
    char path[300];
    struct stat st;
    snprintf(path, sizeof(path), "%s/%s", BOOKS_DIR, name);
    return name[0] && !stat(path, &st);
}
static long progress_get(const char *name)
{
    FILE *f = fopen(PROGRESS_PATH, "r");
    if (!f) return 0;
    char line[BOOK_NAME_MAX + 24];
    long off = 0;
    while (fgets(line, sizeof(line), f)) {
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        tab[strcspn(tab, "\r\n")] = 0;
        if (!strcmp(tab + 1, name)) off = atol(line);
    }
    fclose(f);
    return off;
}
static void progress_set(const char *name, long off, bool done)
{
    FILE *in = fopen(PROGRESS_PATH, "r"), *out = fopen(PROGRESS_PATH ".tmp", "w");
    if (!out) { if (in) fclose(in); return; }
    char line[BOOK_NAME_MAX + 24];
    while (in && fgets(line, sizeof(line), in)) {
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        char nm[BOOK_NAME_MAX];
        strlcpy(nm, tab + 1, sizeof(nm));
        nm[strcspn(nm, "\r\n")] = 0;
        if (strcmp(nm, name)) fputs(line, out);
    }
    fprintf(out, "%ld%s\t%s\n", off, done ? "+" : "", name);
    if (in) fclose(in);
    fclose(out);
    unlink(PROGRESS_PATH);
    rename(PROGRESS_PATH ".tmp", PROGRESS_PATH);
}

/* ---- layout ---- */
static FILE *s_bf;
static char s_toc[300];                              /* the open book's chapter list file, or "" */
static long s_bsize;
static char *s_rbuf;

/* ---- styles of the page being laid out (see "styles" in epub.inc) ---- */
#define FM_MAX 700
static FILE *s_ff;                                     /* the open book's .fmt file, or NULL */
static long s_fn;                                      /* its length in words */
static uint32_t *s_fm;                                 /* the words that matter for this page */
static int s_fmn, s_fmk;
static void fm_load(long off)                          /* from the last change at or before off */
{
    s_fmn = s_fmk = 0;
    if (!s_ff || !s_fm || !s_fn) return;
    long lo = 0, hi = s_fn;                            /* the first change after off is in lo..hi */
    while (lo < hi) {
        const long m = (lo + hi) / 2;
        uint32_t w;
        if (fseek(s_ff, m * 4, SEEK_SET) || fread(&w, 4, 1, s_ff) != 1) return;
        if ((long)(w & 0xFFFFFF) <= off) lo = m + 1; else hi = m;
    }
    if (lo > 0) lo--;
    if (fseek(s_ff, lo * 4, SEEK_SET)) return;
    s_fmn = (int)fread(s_fm, 4, FM_MAX, s_ff);
}
static uint8_t fm_at(long pos)                         /* the style at a text offset; quick when asked in order */
{
    if (!s_fmn) return 0;
    while (s_fmk > 0 && (long)(s_fm[s_fmk] & 0xFFFFFF) > pos) s_fmk--;
    while (s_fmk + 1 < s_fmn && (long)(s_fm[s_fmk + 1] & 0xFFFFFF) <= pos) s_fmk++;
    return (long)(s_fm[s_fmk] & 0xFFFFFF) <= pos ? (uint8_t)(s_fm[s_fmk] >> 24) : 0;
}
static int rd_size(uint8_t st) { const int l = ST_LEVEL(st), z = s_rsize + (l == 1 ? 2 : l == 2 ? 1 : 0); return z > 4 ? 4 : z; }
static const font_t *rd_font(uint8_t st)
{
    const int z = rd_size(st);
    return st & ST_B ? (st & ST_I ? s_faces[z].bi : s_faces[z].b) : st & ST_I ? s_faces[z].i : s_faces[z].r;
}
static bool rd_space(char c) { return c == ' ' || c == '\t'; }
static bool rd_eol(char c) { return c == '\n' || c == '\r'; }

static long s_mark_a = -1, s_mark_b = -1;               /* text to underline: a search match, a word looked up */
static int s_mark_y;                                    /* where its first line was drawn */
static int s_hx = -1, s_hy;                             /* set: look for the character at this point instead of drawing */
static long s_hoff;                                    /* its text offset, or -1 */

/* Lays out one page starting at byte offset off; draws it if draw is set. Returns the offset of the first
 * byte that didn't fit (== s_bsize at the end of the book). Each line is measured first, then drawn, because a
 * centred one needs its width; its style at the first character decides its height, side and margins. */
static long rd_layout(long off, bool draw)
{
    if (off >= s_bsize) return s_bsize;
    fseek(s_bf, off, SEEK_SET);
    const int n = (int)fread(s_rbuf, 1, RD_BUF - 1, s_bf);
    s_rbuf[n] = 0;
    const bool at_eof = off + n >= s_bsize;
    fm_load(off);
    int y = RD_Y0, i = 0;                                  /* y: top of the line */
    while (i < n && (rd_eol(s_rbuf[i]) || rd_space(s_rbuf[i]))) i++;   /* page starts on text */
    bool first = true, para_end = false;
    int nl_count = 0;
    for (;;) {
        if (i >= n) return at_eof ? s_bsize : off + (i > 0 ? i : n);
        /* the line's own look */
        const uint8_t st = fm_at(off + i);
        const font_t *lf = rd_font((uint8_t)(st & ~ST_I));
        const int lh = s_faces[rd_size(st)].line, in = st & ST_QUOTE ? s_rline : 0;
        const int maxw = RD_X1 - RD_X0 - 2 * in, space = font_cp_width(rd_font(st & ST_H), ' ');
        if (!first && para_end && !(st & ST_BR)) y += RD_PARA_GAP + (nl_count > 1 ? RD_LINE / 2 : 0);
        if (!first && y + lf->ascent > RD_Y1) return off + i;
        if (!first && para_end && ST_LEVEL(st) && y + 2 * lh + lf->ascent > RD_Y1) return off + i;   /* no heading alone at the bottom */
        /* measure: take words while they fit */
        const int a = i;
        int x = 0, w = 0, z = i;                           /* w, z: width and end of the last word taken */
        bool cut = false;                                  /* the word runs past the buffer: the next page starts with it */
        para_end = false; nl_count = 0;
        while (i < n) {
            const char c = s_rbuf[i];
            if (c == '\r') { i++; continue; }
            if (c == '\n') { i++; nl_count++; para_end = true; break; }
            if (rd_space(c)) { if (x) x += space; while (i < n && rd_space(s_rbuf[i])) i++; continue; }
            int j = i, ww = 0;
            while (j < n && !rd_space(s_rbuf[j]) && !rd_eol(s_rbuf[j])) {
                const char *p = s_rbuf + j;
                const font_t *f = rd_font(fm_at(off + j));
                ww += font_cp_width(f, utf8_next(&p));
                j = (int)(p - s_rbuf);
            }
            if (j >= n && !at_eof) { cut = true; break; }
            if (x + ww > maxw) {
                if (x > 0) break;                          /* wrap before this word */
                while (i < j) {                            /* a single word wider than the line: break it */
                    const char *p = s_rbuf + i;
                    const font_t *f = rd_font(fm_at(off + i));
                    const int cw = font_cp_width(f, utf8_next(&p));
                    if (x + cw > maxw && x > 0) break;
                    x += cw;
                    i = (int)(p - s_rbuf);
                }
                w = x; z = i;
                break;
            }
            x += ww;
            i = j;
            w = x; z = i;
        }
        if (draw || (s_hx >= 0 && s_hy >= y && s_hy < y + lh)) {
            int xx = RD_X0 + in + (st & ST_CENTER ? (maxw - w) / 2 : st & ST_RIGHT ? maxw - w : 0);
            for (int k = a; k < z; ) {
                if (s_rbuf[k] == '\r') { k++; continue; }
                if (rd_space(s_rbuf[k])) { if (k > a) xx += space; while (k < z && rd_space(s_rbuf[k])) k++; continue; }
                const char *p = s_rbuf + k;
                const font_t *f = rd_font(fm_at(off + k));
                const uint32_t c = utf8_next(&p);
                const int cw = font_cp_width(f, c);
                if (!draw) { if (s_hx >= xx && s_hx < xx + cw) s_hoff = off + k; }
                else {
                    font_draw_cp(f, xx, y + lf->ascent, c, 3);
                    if (off + k == s_mark_a) s_mark_y = y;
                    if (off + k >= s_mark_a && off + k < s_mark_b) fb_rect(xx, y + lf->ascent + 6, cw, 3, L_BLACK);
                }
                xx += cw;
                k = (int)(p - s_rbuf);
            }
        }
        if (cut) return off + (i > 0 ? i : n);
        /* blank lines between paragraphs become a small gap; runs of them collapse */
        while (para_end && i < n && rd_eol(s_rbuf[i])) { if (s_rbuf[i] == '\n') nl_count++; i++; }
        if (i >= n && at_eof) return s_bsize;
        y += lh;
        first = false;
        while (i < n && rd_space(s_rbuf[i])) i++;
    }
}

/* previous page start: from history if we came forward, otherwise lay out from an earlier paragraph */
static long s_hist[RD_HIST];
static int s_nhist;
static long rd_prev(long cur)
{
    if (cur <= 0) return 0;
    if (s_nhist > 0) return s_hist[--s_nhist];
    long start = cur > 9000 ? cur - 9000 : 0;
    if (start > 0) {                                       /* start just after a line break */
        fseek(s_bf, start, SEEK_SET);
        int c;
        while ((c = fgetc(s_bf)) != EOF && c != '\n' && start < cur) start++;
        start++;
        if (start >= cur) {                                /* one paragraph longer than that: start after a space instead */
            start = cur - 9000;
            fseek(s_bf, start, SEEK_SET);
            while ((c = fgetc(s_bf)) != EOF && c != ' ' && start < cur - 4000) start++;
            start++;
        }
    }
    long p = start, prev = start;
    for (int k = 0; k < 40 && p < cur; k++) {
        prev = p;
        const long nx = rd_layout(p, false);
        if (nx <= p) break;
        p = nx;
    }
    return prev;
}

static int bmk_list(const char *name, long *out, int max);
static long s_bm[40];                                      /* this book's bookmarks, for the page ribbon */
static int s_nbm;
static void rd_draw(const char *name, long off, long *next)
{
    fb_fill(L_WHITE);
    *next = rd_layout(off, true);
    for (int i = 0; i < s_nbm; i++)
        if (s_bm[i] == off) {                              /* a bookmark ribbon in the top right corner */
            fb_rect(VW - 62, 0, 30, 44, L_BLACK);
            for (int r = 0; r < 12; r++) { fb_rect(VW - 62, 44 + r, 14 - r, 1, L_BLACK); fb_rect(VW - 46 + r, 44 + r, 14 - r, 1, L_BLACK); }
        }
    /* footer: title, progress bar, percentage */
    char t[BOOK_NAME_MAX];
    book_title(name, t, sizeof(t));
    const int pct = s_bsize ? (int)((*next >= s_bsize ? 100 : (int64_t)off * 100 / s_bsize)) : 100;
    char p[16];
    snprintf(p, sizeof(p), "%d%%", pct);
    fb_rect(RD_X0, VH - 56, RD_X1 - RD_X0, 2, L_LIGHT);
    fb_rect(RD_X0, VH - 58, (RD_X1 - RD_X0) * pct / 100, 6, L_DARK);
    font_text(&font_small, RD_X0, VH - 16, t, 2, RD_X1 - RD_X0 - 90);
    font_text_r(&font_small, RD_X1, VH - 16, p, 3);
}

/* ---- bookmarks: lines "offset<TAB>file name" ---- */
#define BMK_PATH CUSTOM_DIR "/bookmarks.txt"
#define BMK_MAX  40
static int bmk_list(const char *name, long *out, int max)
{
    FILE *f = fopen(BMK_PATH, "r");
    if (!f) return 0;
    char line[BOOK_NAME_MAX + 24];
    int n = 0;
    while (fgets(line, sizeof(line), f) && n < max) {
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        tab[strcspn(tab, "\r\n")] = 0;
        if (!strcmp(tab + 1, name)) out[n++] = atol(line);
    }
    fclose(f);
    for (int i = 1; i < n; i++)                             /* in book order */
        for (int j = i; j > 0 && out[j - 1] > out[j]; j--) { const long t = out[j]; out[j] = out[j - 1]; out[j - 1] = t; }
    return n;
}
/* add (add = true) or remove one bookmark of a book */
static void bmk_edit(const char *name, long off, bool add)
{
    FILE *in = fopen(BMK_PATH, "r"), *out = fopen(BMK_PATH ".tmp", "w");
    if (!out) { if (in) fclose(in); return; }
    char line[BOOK_NAME_MAX + 24];
    while (in && fgets(line, sizeof(line), in)) {
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        char nm[BOOK_NAME_MAX];
        strlcpy(nm, tab + 1, sizeof(nm));
        nm[strcspn(nm, "\r\n")] = 0;
        if (!strcmp(nm, name) && atol(line) == off) continue;   /* drop it (and never keep a duplicate) */
        fputs(line, out);
    }
    if (add) fprintf(out, "%ld\t%s\n", off, name);
    if (in) fclose(in);
    fclose(out);
    unlink(BMK_PATH);
    rename(BMK_PATH ".tmp", BMK_PATH);
}
/* a short line of the book's text at off, for the bookmark list */
static void rd_snippet(long off, char *out, size_t n)
{
    char b[96];
    fseek(s_bf, off, SEEK_SET);
    const size_t k = fread(b, 1, sizeof(b) - 1, s_bf);
    b[k] = 0;
    size_t j = 0;
    bool sp = true;
    for (size_t i = 0; i < k && j + 1 < n; i++) {
        const char c = b[i] == '\n' || b[i] == '\r' || b[i] == '\t' ? ' ' : b[i];
        if (c == ' ' && sp) continue;
        sp = c == ' ';
        out[j++] = c;
    }
    while (j > 0 && (out[j - 1] & 0xC0) == 0x80) j--;     /* don't end inside a UTF-8 character */
    if (j > 0 && (out[j - 1] & 0x80)) j--;
    out[j] = 0;
}
static int rd_pct(long off) { return s_bsize ? (int)((int64_t)off * 100 / s_bsize) : 0; }

/* page start near a byte offset: after the next line break if one is close, else after the next space */
static long rd_align(long off)
{
    if (off <= 0) return 0;
    if (off >= s_bsize) off = s_bsize - 1;
    fseek(s_bf, off, SEEK_SET);
    long sp = -1;
    for (int i = 0; i < 3000; i++) {
        const int c = fgetc(s_bf);
        if (c == EOF) break;
        if (c == '\n') return off + i + 1 < s_bsize ? off + i + 1 : off;
        if (c == ' ' && sp < 0) sp = off + i + 1;
    }
    return sp >= 0 ? sp : off;
}

#define KB_LONG 64                                          /* the keyboard, in settings.inc */
static const char *s_kb_ok;
static bool edit_text_ex(const char *label, const char *hint, const char *start, char *out, size_t outsz, bool trim);
#include "lookup.inc"

/* ---- "Go to" screen: a bar to tap and -10/-1/+1/+10 buttons. Returns the percentage, or -1. ---- */
#define GO_BAR_Y 330
static void draw_goto(int pct)
{
    draw_header("Go to");
    char s[24];
    snprintf(s, sizeof(s), "%d%%", pct);
    font_text_c(&font_title, SCR_W / 2, 260, s, 3);
    fb_frame(40, GO_BAR_Y, SCR_W - 80, 70, 3, L_BLACK);
    fb_rect(46, GO_BAR_Y + 6, (SCR_W - 92) * pct / 100, 58, L_DARK);
    font_text_c(&font_small, SCR_W / 2, GO_BAR_Y + 110, "Tap the bar, or use the buttons", 2);
    static const char *const lab[4] = { "-10", "-1", "+1", "+10" };
    const int bw = (SCR_W - 80) / 4;
    for (int i = 0; i < 4; i++) {
        fb_frame(40 + i * bw + 6, 500, bw - 12, 110, 3, L_BLACK);
        font_text_c(&font_title, 40 + i * bw + bw / 2, 572, lab[i], 3);
    }
    fb_frame(40, 700, (SCR_W - 80) / 2 - 10, 110, 3, L_BLACK);
    font_text_c(&font_title, 40 + (SCR_W - 80) / 4, 772, "Cancel", 3);
    fb_frame(SCR_W / 2 + 10, 700, (SCR_W - 80) / 2 - 10, 110, 3, L_BLACK);
    font_text_c(&font_title, SCR_W / 2 + 10 + (SCR_W - 80) / 4, 772, "Go", 3);
    draw_footer("VOL+ / VOL-: 1%    POWER: go");
}
static int rd_goto(int pct)
{
    draw_goto(pct);
    show_full();
    while (s_fatal == ESP_OK) {
        const event_t e = wait_event(-1);
        int p = pct;
        if (e.type == EV_HOME) return -1;
        if (e.type == EV_SELECT) return pct;
        if (e.type == EV_UP) p++;
        else if (e.type == EV_DOWN) p--;
        else if (e.type == EV_TAP) {
            if (e.y >= GO_BAR_Y - 20 && e.y < GO_BAR_Y + 90) p = (e.x - 46) * 100 / (SCR_W - 92);
            else if (e.y >= 500 && e.y < 610) { static const int d[4] = { -10, -1, 1, 10 }; p += d[(e.x - 40) * 4 / (SCR_W - 80) & 3]; }
            else if (e.y >= 700 && e.y < 810) return e.x < SCR_W / 2 ? -1 : pct;
            else continue;
        } else continue;
        p = p < 0 ? 0 : p > 100 ? 100 : p;
        if (p == pct) continue;
        pct = p;
        partial_prepare(0, HDR_H, SCR_W, GO_BAR_Y + 80 - HDR_H);
        draw_goto(pct);
        partial_show();
    }
    return -1;
}

/* ---- chapter list (EPUBs: from the book's contents, saved at conversion as "offset<TAB>label" lines) ----
 * VOL moves, POWER or a tap goes there, NEXT/PREV or a swipe pages. Opens on the chapter being read. */
#define CH_Y0  120
#define CH_IH  96
#define CH_PER 10
#define CH_MAX 300
#define CH_LAB 64
typedef struct { long off; char lab[CH_LAB]; } chap_t;
static int ch_load(chap_t *c, int max)
{
    FILE *f = s_toc[0] ? fopen(s_toc, "r") : NULL;
    if (!f) return 0;
    char line[CH_LAB + 24];
    int n = 0;
    while (n < max && fgets(line, sizeof(line), f)) {
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        line[strcspn(line, "\r\n")] = 0;
        c[n].off = strtol(line, NULL, 10);
        strlcpy(c[n].lab, tab + 1, CH_LAB);
        n++;
    }
    fclose(f);
    return n;
}
static void draw_chaps(const chap_t *c, int n, int sel, int cur)
{
    draw_header("Chapters");
    if (!n) {
        font_text_c(&font_body, SCR_W / 2, 400, "This book has no chapter list.", 3);
        font_text_c(&font_small, SCR_W / 2, 460, "Plain text books and some EPUBs don't have one.", 2);
    }
    const int page = sel / CH_PER;
    for (int i = page * CH_PER; i < n && i < (page + 1) * CH_PER; i++) {
        const int y = CH_Y0 + (i % CH_PER) * CH_IH;
        if (i == sel) { fb_rect(22, y + 4, SCR_W - 44, CH_IH - 8, L_LIGHT); fb_frame(22, y + 4, SCR_W - 44, CH_IH - 8, 3, L_BLACK); }
        char p[16];
        snprintf(p, sizeof(p), "%d%%", rd_pct(c[i].off));
        font_text(&font_body, 44, y + 60, c[i].lab, 3, SCR_W - 44 - 130);
        font_text_r(&font_small, SCR_W - 44, y + 60, p, 2);
        if (i == cur) fb_rect(30, y + 20, 6, CH_IH - 40, L_BLACK);   /* the chapter you're in */
    }
    char f[80];
    if (n > CH_PER) snprintf(f, sizeof(f), "Page %d of %d    VOL: move   POWER: go   HOME: back", page + 1, (n + CH_PER - 1) / CH_PER);
    else strlcpy(f, "VOL: move    POWER or tap: go there    HOME: back", sizeof(f));
    draw_footer(f);
}
/* Returns the offset to go to, or -1. */
static long rd_chapters(long off)
{
    chap_t *c = malloc(CH_MAX * sizeof(chap_t));
    if (!c) return -1;
    const int n = ch_load(c, CH_MAX);
    int cur = 0;
    for (int i = 0; i < n; i++) if (c[i].off <= off) cur = i;
    int sel = n ? cur : 0;
    long to = -1;
    draw_chaps(c, n, sel, cur);
    show_full();
    while (s_fatal == ESP_OK) {
        const event_t e = wait_event(-1);
        if (e.type == EV_HOME || (!n && e.type != EV_NONE)) break;
        int ns = sel;
        if (e.type == EV_UP) ns = (sel + n - 1) % n;
        else if (e.type == EV_DOWN) ns = (sel + 1) % n;
        else if (e.type == EV_NEXT || e.type == EV_SWIPE_L) ns = ((sel / CH_PER + 1) * CH_PER) < n ? (sel / CH_PER + 1) * CH_PER : 0;
        else if (e.type == EV_PREV || e.type == EV_SWIPE_R) ns = sel >= CH_PER ? (sel / CH_PER - 1) * CH_PER : ((n - 1) / CH_PER) * CH_PER;
        else if (e.type == EV_SELECT) { to = c[sel].off; break; }
        else if (e.type == EV_TAP && e.y >= CH_Y0 && (e.y - CH_Y0) / CH_IH < CH_PER) {
            const int i = sel / CH_PER * CH_PER + (e.y - CH_Y0) / CH_IH;
            if (i < n) { to = c[i].off; break; }
            continue;
        } else continue;
        if (ns == sel) continue;
        if (ns / CH_PER == sel / CH_PER) {                 /* same page: redraw just the two rows */
            const int a = (ns < sel ? ns : sel) % CH_PER, z = (ns > sel ? ns : sel) % CH_PER;
            partial_prepare(20, CH_Y0 + a * CH_IH, SCR_W - 40, (z - a + 1) * CH_IH);
            sel = ns;
            draw_chaps(c, n, sel, cur);
            partial_show();
        } else { sel = ns; draw_chaps(c, n, sel, cur); show_full(); }
    }
    free(c);
    return to;
}

/* ---- bookmark list: tap a row to go there, the X to delete it. Returns an offset, or -1. ---- */
#define BL_Y0  120
#define BL_IH  100
#define BL_PER 10
static void draw_bmks(const long *b, int n, int page)
{
    draw_header("Bookmarks");
    if (!n) {
        font_text_c(&font_body, SCR_W / 2, 400, "No bookmarks in this book yet.", 3);
        font_text_c(&font_small, SCR_W / 2, 460, "\"Add bookmark here\" in the reader menu adds one.", 2);
    }
    for (int i = page * BL_PER; i < n && i < (page + 1) * BL_PER; i++) {
        const int y = BL_Y0 + (i % BL_PER) * BL_IH;
        char t[24], sn[80];
        snprintf(t, sizeof(t), "%d%%", rd_pct(b[i]));
        rd_snippet(b[i], sn, sizeof(sn));
        font_text(&font_title, 34, y + 62, t, 3, 0);
        font_text(&font_small, 150, y + 58, sn, 3, SCR_W - 150 - 110);
        fb_frame(SCR_W - 96, y + 18, 66, 66, 2, L_BLACK);
        font_text_c(&font_body, SCR_W - 63, y + 63, "X", 3);
        fb_rect(30, y + BL_IH - 2, SCR_W - 60, 1, L_LIGHT);
    }
    char f[64];
    if (n > BL_PER) snprintf(f, sizeof(f), "Page %d of %d    POWER: back", page + 1, (n + BL_PER - 1) / BL_PER);
    else strlcpy(f, "Tap one to go there, X to delete    POWER: back", sizeof(f));
    draw_footer(f);
}
static long rd_bookmarks(const char *name)
{
    long b[BMK_MAX];
    int n = bmk_list(name, b, BMK_MAX), page = 0;
    draw_bmks(b, n, page);
    show_full();
    while (s_fatal == ESP_OK) {
        const event_t e = wait_event(-1);
        if (e.type == EV_HOME || e.type == EV_SELECT) return -1;
        const int np = n ? (n + BL_PER - 1) / BL_PER : 1;
        if (e.type == EV_NEXT || e.type == EV_SWIPE_L || e.type == EV_DOWN) { if (np > 1) { page = (page + 1) % np; draw_bmks(b, n, page); show_full(); } continue; }
        if (e.type == EV_PREV || e.type == EV_SWIPE_R || e.type == EV_UP) { if (np > 1) { page = (page + np - 1) % np; draw_bmks(b, n, page); show_full(); } continue; }
        if (e.type != EV_TAP || e.y < BL_Y0) continue;
        const int i = page * BL_PER + (e.y - BL_Y0) / BL_IH;
        if ((e.y - BL_Y0) / BL_IH >= BL_PER || i >= n) continue;
        if (e.x < SCR_W - 120) return b[i];
        bmk_edit(name, b[i], false);
        n = bmk_list(name, b, BMK_MAX);
        if (page * BL_PER >= n && page > 0) page--;
        if (pu_begin_all(0, 0, SCR_W, SCR_H)) { draw_bmks(b, n, page); show_partial_now(); }
        else { draw_bmks(b, n, page); show_full(); }
    }
    return -1;
}

/* ---- reader menu ---- */
enum { RM_BACK, RM_CHAPTERS, RM_SEARCH, RM_DICT, RM_SIZE, RM_MARGINS, RM_ORIENT, RM_GOTO, RM_BMK_ADD, RM_BMKS, RM_LIGHT, RM_LIBRARY, RM_N };
#define RM_Y0 120
#define RM_IH 82
static void draw_rmenu(const char *name, long off, int sel, const char *note)
{
    char t[BOOK_NAME_MAX];
    book_title(name, t, sizeof(t));
    draw_header(t);
    long b[BMK_MAX];
    const int nb = bmk_list(name, b, BMK_MAX);
    bool here = false;
    for (int i = 0; i < nb; i++) if (b[i] == off) here = true;
    const char *z = cfg_get("read_size", "m"), *m = cfg_get("read_margins", "normal");
    char v[RM_N][64];
    snprintf(v[RM_BACK], 64, "Back to the book (%d%%)", rd_pct(off));
    snprintf(v[RM_SIZE], 64, "Text size: %s", !strcmp(z, "s") ? "Small" : !strcmp(z, "l") ? "Large" : !strcmp(z, "xl") ? "Extra large" : "Medium");
    snprintf(v[RM_MARGINS], 64, "Margins: %s", !strcmp(m, "narrow") ? "Narrow" : !strcmp(m, "wide") ? "Wide" : "Normal");
    const int ro = rd_orient();
    snprintf(v[RM_ORIENT], 64, "Page: %s", rd_auto() ? "turns with the device" : ro == 1 ? "landscape, keys left" : ro == 2 ? "landscape, keys right" : "portrait");
    snprintf(v[RM_GOTO], 64, "Go to...");
    snprintf(v[RM_CHAPTERS], 64, "Chapters");
    snprintf(v[RM_SEARCH], 64, "Search this book");
    snprintf(v[RM_DICT], 64, "Dictionary");
    snprintf(v[RM_BMK_ADD], 64, here ? "Remove the bookmark on this page" : "Add bookmark here");
    snprintf(v[RM_BMKS], 64, "Bookmarks (%d)", nb);
    if (s_fl_bright > 0) snprintf(v[RM_LIGHT], 64, "Front light: %d%%", s_fl_bright); else snprintf(v[RM_LIGHT], 64, "Front light: off");
    snprintf(v[RM_LIBRARY], 64, "Close the book");
    for (int i = 0; i < RM_N; i++) {
        const int y = RM_Y0 + i * RM_IH;
        if (i == sel) { fb_rect(22, y + 6, SCR_W - 44, RM_IH - 12, L_LIGHT); fb_frame(22, y + 6, SCR_W - 44, RM_IH - 12, 3, L_BLACK); }
        font_text(&font_title, 50, y + 57, v[i], 3, SCR_W - 100);
    }
    if (note) font_text_c(&font_body, SCR_W / 2, RM_Y0 + RM_N * RM_IH + 42, note, 3);
    draw_footer("VOL+ / VOL-: move    POWER or tap: choose    HOME: close");
}
/* Returns the new offset (or the same one), or -1 to close the book. */
static long rd_menu(const char *name, long off)
{
    int sel = 0;
    const char *note = NULL;
    bool full = true;
    for (;;) {
        if (full) { draw_rmenu(name, off, sel, note); show_full(); full = false; }
        const event_t e = wait_event(-1);
        if (s_fatal != ESP_OK) return -1;
        int act = -1, to = sel;
        if (e.type == EV_HOME) return -1;
        if (e.type == EV_UP || e.type == EV_PREV) to = (sel + RM_N - 1) % RM_N;
        else if (e.type == EV_DOWN || e.type == EV_NEXT) to = (sel + 1) % RM_N;
        else if (e.type == EV_SELECT) act = sel;
        else if (e.type == EV_TAP && e.y >= RM_Y0 && (e.y - RM_Y0) / RM_IH < RM_N) act = (e.y - RM_Y0) / RM_IH;
        if (act < 0) {
            if (to == sel) continue;
            sel = to;
            partial_prepare(0, RM_Y0, SCR_W, RM_N * RM_IH);
            draw_rmenu(name, off, sel, note);
            partial_show();
            continue;
        }
        sel = act;
        note = NULL;
        switch (act) {
        case RM_BACK: return off;
        case RM_LIBRARY: return -1;
        case RM_SIZE: case RM_MARGINS: case RM_ORIENT: {
            static const char *const zs[] = { "s", "m", "l", "xl" }, *const ms[] = { "narrow", "normal", "wide" },
                              *const os[] = { "portrait", "left", "right", "auto" };
            const char *const *list = act == RM_SIZE ? zs : act == RM_MARGINS ? ms : os;
            const int n = act == RM_MARGINS ? 3 : 4;
            const char *key = act == RM_SIZE ? "read_size" : act == RM_MARGINS ? "read_margins" : "read_orient";
            const char *cur = cfg_get(key, act == RM_SIZE ? "m" : act == RM_MARGINS ? "normal" : "portrait");
            int k = 0;
            for (int i = 0; i < n; i++) if (!strcmp(cur, list[i])) k = i;
            cfg_set(key, list[(k + 1) % n]);
            cfg_save();
            rd_style();
            s_nhist = 0;                                    /* the old page starts no longer apply */
            break;
        }
        case RM_CHAPTERS: {
            const long to_off = rd_chapters(off);
            if (to_off >= 0) { s_nhist = 0; return rd_align(to_off); }
            full = true;
            continue;
        }
        case RM_SEARCH: {
            const long at = rd_search(off);
            if (at >= 0) {
                s_nhist = 0;
                s_rot = rd_orient();                       /* page starts depend on the page's shape */
                rd_style();
                const long p = sr_page(at);
                s_rot = 0;
                rd_style();
                return p;
            }
            full = true;
            continue;
        }
        case RM_DICT: dict_ask(); full = true; continue;
        case RM_GOTO: {
            const int p = rd_goto(rd_pct(off));
            if (p >= 0) { s_nhist = 0; return p >= 100 ? rd_prev(s_bsize) : rd_align((long)((int64_t)s_bsize * p / 100)); }
            full = true;
            continue;
        }
        case RM_BMK_ADD: {
            long b[BMK_MAX];
            const int nb = bmk_list(name, b, BMK_MAX);
            bool here = false;
            for (int i = 0; i < nb; i++) if (b[i] == off) here = true;
            if (!here && nb >= BMK_MAX) note = "Bookmark list is full (40)";
            else { bmk_edit(name, off, !here); note = here ? "Bookmark removed" : "Bookmark added"; }
            break;
        }
        case RM_BMKS: {
            const long to_off = rd_bookmarks(name);
            if (to_off >= 0) { s_nhist = 0; return to_off; }
            full = true;
            continue;
        }
        case RM_LIGHT: app_light(); full = true; continue;
        }
        partial_prepare(0, RM_Y0, SCR_W, SCR_H - 60 - RM_Y0);
        draw_rmenu(name, off, sel, note);
        partial_show();
    }
}

/* Waits for input with a page showing. With the page set to turn with the device, checks once a second which way
 * up it is; *turned = the page is now laid out the other way and has to be drawn again. Once idle long enough to
 * sleep, it waits for input as usual (so sleep and auto power-off still happen) and checks at the next press. */
static int s_cand = -1, s_seen;                            /* a new way up must be seen twice */
static event_t rd_wait(bool hold, bool *turned)
{
    const bool autor = rd_auto();
    accel_on(autor);
    *turned = false;
    const int64_t idle = esp_timer_get_time() - s_last_input_us;
    const bool poll = autor && (s_sleep_after_s <= 0 || idle < (int64_t)(s_sleep_after_s - 2) * 1000000);
    const event_t e = hold ? wait_event_hold(poll ? 1000 : -1) : wait_event(poll ? 1000 : -1);
    const int o = autor ? accel_orient() : -1;
    if (o < 0 || o == s_rot) { s_cand = -1; s_seen = 0; return e; }
    s_seen = o == s_cand ? s_seen + 1 : 1;
    s_cand = o;
    if (s_seen >= 2 || e.type != EV_TIMER) {               /* settled, or a key pressed the new way up */
        s_auto_rot = s_rot = o;
        rd_style();
        s_nhist = 0;                                       /* page starts differ in the new shape */
        s_cand = -1; s_seen = 0;
        *turned = true;
    }
    return e;
}
static void app_read(const char *name)
{
    char path[300];
    if (is_epub(name)) { if (!epub_prepare(name, path, sizeof(path))) return; }
    else snprintf(path, sizeof(path), "%s/%s", BOOKS_DIR, name);
    s_toc[0] = 0;
    char fmt[300] = "";
    if (is_epub(name)) { epub_side_path(path, ".toc", s_toc, sizeof(s_toc)); epub_side_path(path, ".fmt", fmt, sizeof(fmt)); }
    s_bf = fopen(path, "rb");
    if (!s_bf) return;
    fseek(s_bf, 0, SEEK_END);
    s_bsize = ftell(s_bf);
    s_rbuf = malloc(RD_BUF);
    if (!s_rbuf) { fclose(s_bf); return; }
    s_fn = 0;
    s_ff = fmt[0] ? fopen(fmt, "rb") : NULL;               /* without it the book is plain, as a .txt is */
    if (s_ff) { fseek(s_ff, 0, SEEK_END); s_fn = ftell(s_ff) / 4; s_fm = malloc(FM_MAX * 4); }
    s_rot = rd_orient();                                   /* the page may be landscape; menus stay portrait */
    rd_style();
    s_nbm = bmk_list(name, s_bm, 40);
    long off = progress_get(name), next;
    if (off < 0 || off >= s_bsize) off = 0;
    s_nhist = 0;
    const int full_every = cfg_int("full_every", 8);
    int turns = 0;
    rd_draw(name, off, &next);
    show_full();
    progress_set(name, off, next >= s_bsize);              /* now the book read last: its cover is the sleep screen */
    ESP_LOGI(TAG, "reader: %s, %ld bytes, from %ld", name, s_bsize, off);
    s_cand = -1; s_seen = 0;
    while (s_fatal == ESP_OK) {
        bool turned;
        const event_t e = rd_wait(true, &turned);
        if (turned) {                                      /* a press that came with it was aimed at the old layout */
            rd_draw(name, off, &next);
            show_full();
            turns = 0;
            continue;
        }
        if (e.type == EV_TIMER) continue;
        if (e.type == EV_HOLD) {                           /* a word's meaning, in a box over the page */
            char w[DC_WORD * 2];
            long a, b;
            if (!rd_word_at(off, e.x, e.y, w, sizeof(w), &a, &b)) continue;
            const long ma = s_mark_a, mb = s_mark_b;
            s_mark_a = a; s_mark_b = b;
            rd_draw(name, off, &next);
            dict_box(w, e.y);
            if (pu_begin_all(0, 0, VW, VH)) show_partial_now(); else show_full();
            while (rd_wait(false, &turned).type == EV_TIMER) {       /* any press closes it */
                if (!turned) continue;
                /* the page the other way up holds more or less text: go on to the one with the word */
                for (long nx; (nx = rd_layout(off, false)) <= a && nx < s_bsize; ) off = nx;
                rd_draw(name, off, &next);
                dict_box(w, s_mark_y);
                show_full();
                turns = 0;
            }
            s_mark_a = ma; s_mark_b = mb;
            rd_draw(name, off, &next);
            turns += 2;
            if (s_partials_since_full >= full_every + 2) show_full();
            else if (pu_begin_all(0, 0, VW, VH)) show_partial_now();
            else show_full();
            continue;
        }
        int dir = 0;
        switch (e.type) {
        case EV_DOWN: case EV_NEXT: case EV_SWIPE_L: dir = 1; break;
        case EV_UP: case EV_PREV: case EV_SWIPE_R: dir = -1; break;
        case EV_TAP: dir = e.y < RD_MENU_Y ? 2 : e.x < VW / 3 ? -1 : 1; break;
        case EV_SELECT: dir = 2; break;
        case EV_HOME: goto out;
        default: break;
        }
        if (!dir) continue;
        if (dir == 2) {                                    /* the menu */
            s_rot = 0;
            rd_style();
            const long to = rd_menu(name, off);
            s_rot = rd_orient();
            rd_style();
            if (to < 0) goto out;
            off = to;
            s_nbm = bmk_list(name, s_bm, 40);
            rd_draw(name, off, &next);
            progress_set(name, off, next >= s_bsize);
            show_full();
            turns = 0;
            continue;
        }
        long to;
        if (dir > 0) {
            if (next >= s_bsize) continue;                 /* last page */
            if (s_nhist == RD_HIST) { memmove(s_hist, s_hist + 1, sizeof(long) * (RD_HIST - 1)); s_nhist--; }
            s_hist[s_nhist++] = off;
            to = next;
        } else {
            if (off == 0) continue;
            to = rd_prev(off);
        }
        off = to;
        s_mark_a = s_mark_b = -1;
        rd_draw(name, off, &next);
        if (++turns % full_every == 0) show_full();
        else if (pu_begin_all(0, 0, VW, VH)) show_partial_now();
        else show_full();
        progress_set(name, off, next >= s_bsize);
    }
out:
    s_rot = 0;
    s_mark_a = s_mark_b = -1;
    accel_on(false);
    progress_set(name, off, next >= s_bsize);
    free(s_rbuf); s_rbuf = NULL;
    if (s_ff) fclose(s_ff);
    s_ff = NULL;
    free(s_fm); s_fm = NULL;
    fclose(s_bf); s_bf = NULL;
}

/* ---- library ---- */
static int books_scan(void) { const int n = books_scan_az(); if (n > 0) books_by_recent(); return n; }
#define LIB_Y0   120
#define LIB_IH   96
#define LIB_PER  10
static void lib_item(int i, bool sel)
{
    const int y = LIB_Y0 + (i % LIB_PER) * LIB_IH;
    if (sel) { fb_rect(20, y + 6, SCR_W - 40, LIB_IH - 12, L_LIGHT); fb_frame(20, y + 6, SCR_W - 40, LIB_IH - 12, 3, L_BLACK); }
    char t[BOOK_NAME_MAX];
    book_title(s_books[i], t, sizeof(t));
    const int p = s_bpct[i];
    int right = SCR_W - 44;
    if (p != PCT_NEW) {
        char v[16];
        if (p == PCT_DONE) strlcpy(v, "Finished", sizeof(v)); else snprintf(v, sizeof(v), "%d%%", p);
        font_text_r(&font_small, right, y + 58, v, 2);
        right -= font_width(&font_small, v) + 20;
        fb_rect(44, y + 72, SCR_W - 88, 2, L_LIGHT);       /* how far, under the title */
        fb_rect(44, y + 71, (SCR_W - 88) * (p > 100 ? 100 : p) / 100, 4, L_DARK);
    }
    font_text(&font_body, 44, y + 60, t, 3, right - 44);
}
static void lib_draw(int sel)
{
    draw_header("Books");
    if (s_nbooks <= 0) {
        int y = 300;
        font_text_c(&font_body, SCR_W / 2, y, s_nbooks < 0 ? "No SD card found" : "No books yet", 3); y += 70;
        if (s_nbooks == 0) {
            font_text_c(&font_small, SCR_W / 2, y, "Copy .txt or .epub files into the \"books\" folder", 2); y += 40;
            font_text_c(&font_small, SCR_W / 2, y, "on the SD card, then open Books again.", 2);
        }
        draw_footer("POWER: back");
        return;
    }
    const int page = sel / LIB_PER;
    for (int i = page * LIB_PER; i < s_nbooks && i < (page + 1) * LIB_PER; i++) lib_item(i, i == sel);
    char f[48];
    snprintf(f, sizeof(f), "Page %d of %d", page + 1, (s_nbooks + LIB_PER - 1) / LIB_PER);
    draw_footer(f);
}
static void app_books(void)
{
    books_scan();
    if (s_fatal != ESP_OK) return;
    int sel = 0;
    lib_draw(sel);
    show_full();
    while (s_fatal == ESP_OK) {
        const event_t e = wait_event(-1);
        if (e.type == EV_HOME || (s_nbooks <= 0 && e.type != EV_NONE)) return;
        int open = -1, to = sel;
        switch (e.type) {
        case EV_UP: to = (sel + s_nbooks - 1) % s_nbooks; break;
        case EV_DOWN: to = (sel + 1) % s_nbooks; break;
        case EV_NEXT: case EV_SWIPE_L: { const int np = (s_nbooks + LIB_PER - 1) / LIB_PER; to = (sel / LIB_PER + 1) % np * LIB_PER; break; }
        case EV_PREV: case EV_SWIPE_R: to = sel >= LIB_PER ? (sel / LIB_PER - 1) * LIB_PER : 0; break;
        case EV_SELECT: open = sel; break;
        case EV_TAP: {
            const int k = (e.y - LIB_Y0) / LIB_IH, i = sel / LIB_PER * LIB_PER + k;
            if (e.y >= LIB_Y0 && k < LIB_PER && i < s_nbooks) open = i;
            break;
        }
        default: break;
        }
        if (open >= 0) {
            char nm[BOOK_NAME_MAX], last[BOOK_NAME_MAX];
            long off = 0; bool done = false;
            strlcpy(nm, s_books[open], sizeof(nm));
            app_read(nm);
            if (s_fatal != ESP_OK) return;
            sel = open;
            if (progress_last(last, sizeof(last), &off, &done) && !strcmp(last, nm)) {   /* it was opened: now at the top */
                s_bpct[open] = (int8_t)book_pct(nm, off, done);
                book_front(open);
                sel = 0;
            }
            lib_draw(sel);
            show_full();
            continue;
        }
        if (to == sel) continue;
        if (to / LIB_PER == sel / LIB_PER) {               /* same page: partial update of the two rows */
            const int a = to % LIB_PER < sel % LIB_PER ? to % LIB_PER : sel % LIB_PER;
            const int b = to % LIB_PER > sel % LIB_PER ? to % LIB_PER : sel % LIB_PER;
            partial_prepare(20, LIB_Y0 + a * LIB_IH, SCR_W - 40, (b - a + 1) * LIB_IH);
            sel = to;
            lib_draw(sel);
            partial_show();
        } else {
            sel = to;
            lib_draw(sel);
            show_full();
        }
    }
}
