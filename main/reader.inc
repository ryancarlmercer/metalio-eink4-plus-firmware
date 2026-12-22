/*
 * Books: a library of .txt files in /books on the SD card, and a reader.
 *
 * Text is UTF-8 (or Windows-1252), word-wrapped in Lato. Pages are laid out on the fly from a byte offset, so
 * books of any size work and nothing is pre-processed. The reading position of each book is kept in
 * /custom/progress.txt on the card.
 *
 * Reader keys: VOL- or a tap on the right two thirds / swipe left / the NEXT key = next page; VOL+, a tap on the
 * left third, swipe right or PREV = previous page; POWER or HOME = back to the library.
 */
#define BOOKS_MAX     120
#define BOOK_NAME_MAX 96
#define RD_X0         34
#define RD_X1         (SCR_W - 34)
#define RD_Y0         44
#define RD_Y1         1138                 /* last baseline must fit above this */
#define RD_LINE       44
#define RD_PARA_GAP   10
#define RD_BUF        8192
#define RD_HIST       64

static char (*s_books)[BOOK_NAME_MAX];
static int s_nbooks;

static const char s_welcome[] =
    "Welcome\n\n"
    "This is the reader in the custom firmware for the Metalio E-Ink4 Plus. It shows plain text files (.txt) "
    "from the \"books\" folder on the SD card, in UTF-8 or older Windows encodings, and remembers where you "
    "stopped in each one.\n\n"
    "Turning pages\n\n"
    "Next page: VOL\xE2\x80\x93, a tap on the right two thirds of the screen, a swipe to the left, or the right-hand key "
    "printed below the screen. Previous page: VOL+, a tap on the left third, a swipe to the right, or the middle key "
    "below the screen. POWER or the left-hand key below the screen goes back to the list of books.\n\n"
    "Pages turn with a quick partial update. Every few pages the whole screen refreshes once, with a short black "
    "flash, to clear the faint ghost that e-ink builds up. You can change how often in custom/config.txt "
    "(full_every).\n\n"
    "Adding books\n\n"
    "Copy .txt files into the books folder on the SD card, with a card reader or with stock's USB transfer mode. "
    "Project Gutenberg (gutenberg.org) has tens of thousands of free books as \"Plain Text UTF-8\". Long file names "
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

static int name_cmp(const void *a, const void *b) { return strcasecmp((const char *)a, (const char *)b); }
static bool ends_txt(const char *n)
{
    const size_t l = strlen(n);
    return l > 4 && !strcasecmp(n + l - 4, ".txt") && n[0] != '.';
}
static int books_scan(void)
{
    s_nbooks = 0;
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
    qsort(s_books, s_nbooks, BOOK_NAME_MAX, name_cmp);
    return s_nbooks;
}

/* ---- reading positions: lines "offset<TAB>file name" ---- */
#define PROGRESS_PATH CUSTOM_DIR "/progress.txt"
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
static void progress_set(const char *name, long off)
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
    fprintf(out, "%ld\t%s\n", off, name);
    if (in) fclose(in);
    fclose(out);
    unlink(PROGRESS_PATH);
    rename(PROGRESS_PATH ".tmp", PROGRESS_PATH);
}

/* ---- layout ---- */
static FILE *s_bf;
static long s_bsize;
static char *s_rbuf;

/* Lays out one page starting at byte offset off; draws it if draw is set. Returns the offset of the first
 * byte that didn't fit (== s_bsize at the end of the book). */
static long rd_layout(long off, bool draw)
{
    if (off >= s_bsize) return s_bsize;
    fseek(s_bf, off, SEEK_SET);
    const int n = (int)fread(s_rbuf, 1, RD_BUF - 1, s_bf);
    s_rbuf[n] = 0;
    const bool at_eof = off + n >= s_bsize;
    const font_t *f = &font_body;
    const int maxw = RD_X1 - RD_X0, space = font_cp_width(f, ' ');
    int y = RD_Y0 + f->ascent;
    int i = 0;
    while (i < n && (s_rbuf[i] == '\n' || s_rbuf[i] == '\r' || s_rbuf[i] == ' ' || s_rbuf[i] == '\t')) i++;   /* page starts on text */
    for (;;) {
        /* one line: take words while they fit */
        int x = 0;
        bool para_end = false;
        int nl_count = 0;
        while (i < n) {
            char c = s_rbuf[i];
            if (c == '\r') { i++; continue; }
            if (c == '\n') { i++; nl_count++; para_end = true; break; }
            if (c == ' ' || c == '\t') { if (x) x += space; i++; while (i < n && (s_rbuf[i] == ' ' || s_rbuf[i] == '\t')) i++; continue; }
            /* a word */
            int j = i, ww = 0;
            while (j < n && s_rbuf[j] != ' ' && s_rbuf[j] != '\t' && s_rbuf[j] != '\n' && s_rbuf[j] != '\r') {
                const char *p = s_rbuf + j;
                ww += font_cp_width(f, utf8_next(&p));
                j = (int)(p - s_rbuf);
            }
            if (j >= n && !at_eof) goto page_full_at_word;     /* the word runs past the buffer: next page starts with it */
            if (x + ww > maxw) {
                if (x > 0) break;                          /* wrap before this word */
                /* a single word wider than the line: break it */
                const char *p = s_rbuf + i;
                while (p < s_rbuf + j) {
                    const char *q = p;
                    const int cw = font_cp_width(f, utf8_next(&q));
                    if (x + cw > maxw && x > 0) break;
                    if (draw) font_draw_cp(f, RD_X0 + x, y, utf8_next(&p), 3); else p = q;
                    x += cw;
                }
                i = (int)(p - s_rbuf);
                break;
            }
            if (draw) {
                const char *p = s_rbuf + i;
                int xx = RD_X0 + x;
                while (p < s_rbuf + j) xx += font_draw_cp(f, xx, y, utf8_next(&p), 3);
            }
            x += ww;
            i = j;
        }
        /* blank lines between paragraphs become a small gap; runs of them collapse */
        while (para_end && i < n && (s_rbuf[i] == '\n' || s_rbuf[i] == '\r')) { if (s_rbuf[i] == '\n') nl_count++; i++; }
        if (i >= n && at_eof) return s_bsize;
        y += RD_LINE + (para_end ? RD_PARA_GAP + (nl_count > 1 ? RD_LINE / 2 : 0) : 0);
        if (y > RD_Y1) return off + i;
        while (!para_end && i < n && (s_rbuf[i] == ' ' || s_rbuf[i] == '\t')) i++;
        continue;
page_full_at_word:
        return off + (i > 0 ? i : n);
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

static void rd_draw(const char *name, long off, long *next)
{
    fb_fill(L_WHITE);
    *next = rd_layout(off, true);
    /* footer: title, progress bar, percentage */
    char t[BOOK_NAME_MAX];
    strlcpy(t, name, sizeof(t));
    t[strlen(t) - 4] = 0;                                  /* drop ".txt" */
    const int pct = s_bsize ? (int)((*next >= s_bsize ? 100 : (int64_t)off * 100 / s_bsize)) : 100;
    char p[16];
    snprintf(p, sizeof(p), "%d%%", pct);
    fb_rect(RD_X0, 1160, RD_X1 - RD_X0, 2, L_LIGHT);
    fb_rect(RD_X0, 1158, (RD_X1 - RD_X0) * pct / 100, 6, L_DARK);
    font_text(&font_small, RD_X0, 1200, t, 2, RD_X1 - RD_X0 - 90);
    font_text_r(&font_small, RD_X1, 1200, p, 3);
}

static void app_read(const char *name)
{
    char path[sizeof(BOOKS_DIR) + BOOK_NAME_MAX + 2];
    snprintf(path, sizeof(path), "%s/%s", BOOKS_DIR, name);
    s_bf = fopen(path, "rb");
    if (!s_bf) return;
    fseek(s_bf, 0, SEEK_END);
    s_bsize = ftell(s_bf);
    s_rbuf = malloc(RD_BUF);
    if (!s_rbuf) { fclose(s_bf); return; }
    long off = progress_get(name), next;
    if (off < 0 || off >= s_bsize) off = 0;
    s_nhist = 0;
    const int full_every = cfg_int("full_every", 8);
    int turns = 0;
    rd_draw(name, off, &next);
    show_full();
    ESP_LOGI(TAG, "reader: %s, %ld bytes, from %ld", name, s_bsize, off);
    while (s_fatal == ESP_OK) {
        const event_t e = wait_event(-1);
        int dir = 0;
        switch (e.type) {
        case EV_DOWN: case EV_NEXT: case EV_SWIPE_L: dir = 1; break;
        case EV_UP: case EV_PREV: case EV_SWIPE_R: dir = -1; break;
        case EV_TAP: dir = e.x < SCR_W / 3 ? -1 : 1; break;
        case EV_SELECT: case EV_HOME: goto out;
        default: break;
        }
        if (!dir) continue;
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
        rd_draw(name, off, &next);
        if (++turns % full_every == 0) show_full();
        else if (pu_begin_all(0, 0, SCR_W, SCR_H)) show_partial_now();
        else show_full();
        progress_set(name, off);
    }
out:
    progress_set(name, off);
    free(s_rbuf); s_rbuf = NULL;
    fclose(s_bf); s_bf = NULL;
}

/* ---- library ---- */
#define LIB_Y0   120
#define LIB_IH   96
#define LIB_PER  10
static void lib_item(int i, bool sel)
{
    const int y = LIB_Y0 + (i % LIB_PER) * LIB_IH;
    if (sel) { fb_rect(20, y + 6, SCR_W - 40, LIB_IH - 12, L_LIGHT); fb_frame(20, y + 6, SCR_W - 40, LIB_IH - 12, 3, L_BLACK); }
    char t[BOOK_NAME_MAX];
    strlcpy(t, s_books[i], sizeof(t));
    t[strlen(t) - 4] = 0;
    font_text(&font_body, 44, y + 60, t, 3, SCR_W - 88);
}
static void lib_draw(int sel)
{
    draw_header("Books");
    if (s_nbooks <= 0) {
        int y = 300;
        font_text_c(&font_body, SCR_W / 2, y, s_nbooks < 0 ? "No SD card found" : "No books yet", 3); y += 70;
        if (s_nbooks == 0) {
            font_text_c(&font_small, SCR_W / 2, y, "Copy .txt files into the \"books\" folder", 2); y += 40;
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
            app_read(s_books[open]);
            sel = open;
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
