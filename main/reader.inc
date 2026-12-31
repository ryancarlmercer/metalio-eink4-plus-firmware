/*
 * Books: a library of .txt and .epub files in /books on the SD card and the folders in it, and a reader.
 * A book's name here is its path below /books: "Pride.epub" or "Austen/Pride.epub".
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
 * How the text looks is in config.txt: RD_OPTS below, changed in the reader menu's "Text and page" or in Settings.
 * Bookmarks are kept in /custom/bookmarks.txt as "offset<TAB>file name" lines.
 */
#define BOOKS_MAX     120
#define BOOK_NAME_MAX 144                  /* with its folder */
#define BOOK_T_MAX    96                   /* a title kept for the library */
#define BOOK_A_MAX    48                   /* its author */
#define BOOK_DEPTH    3                    /* folders inside folders that are looked in */
#define RD_TOP        44
static int s_ry0 = RD_TOP;                 /* lower while a sample of the text is shown under a menu */
#define RD_Y0         s_ry0
#define RD_Y1         (VH - 78)            /* last baseline must fit above this */
#define RD_MENU_Y     110                  /* a tap above this opens the reader menu */
/* the text sizes (small to extra large, then one more for headings): line height and faces */
typedef struct { int line; const font_t *r, *b, *i, *bi; } face_t;
static const face_t s_fam[3][5] = {
    { { 36, &font_small,  &font_b24, &font_i24, &font_bi24 }, { 44, &font_body,  &font_b31, &font_i31, &font_bi31 },
      { 54, &font_read_l, &font_b38, &font_i38, &font_bi38 }, { 64, &font_title, &font_b46, &font_i46, &font_bi46 },
      { 76, &font_b56, &font_b56, &font_b56, &font_b56 } },
    { { 36, &font_lt_r24, &font_lt_b24, &font_lt_i24, &font_lt_bi24 }, { 44, &font_lt_r31, &font_lt_b31, &font_lt_i31, &font_lt_bi31 },
      { 54, &font_lt_r38, &font_lt_b38, &font_lt_i38, &font_lt_bi38 }, { 64, &font_lt_r46, &font_lt_b46, &font_lt_i46, &font_lt_bi46 },
      { 76, &font_lt_b56, &font_lt_b56, &font_lt_b56, &font_lt_b56 } },
    { { 36, &font_at_r24, &font_at_b24, &font_at_i24, &font_at_bi24 }, { 44, &font_at_r31, &font_at_b31, &font_at_i31, &font_at_bi31 },
      { 54, &font_at_r38, &font_at_b38, &font_at_i38, &font_at_bi38 }, { 64, &font_at_r46, &font_at_b46, &font_at_i46, &font_at_bi46 },
      { 76, &font_at_b56, &font_at_b56, &font_at_b56, &font_at_b56 } },
};
static const face_t *s_faces = s_fam[0];                /* the chosen typeface */

/* a setting that is one of a few values; settings.inc has the rest of them */
typedef struct {
    const char *key, *label, *def;
    int n;
    const char *const *names, *const *vals;
} opt_t;
#define OPT(k, l, d, a) { k, l, d, (int)(sizeof(a##_names) / sizeof(a##_names[0])), a##_names, a##_vals }
static int opt_index(const opt_t *o)
{
    const char *v = cfg_get(o->key, o->def);
    for (int i = 0; i < o->n; i++) if (!strcmp(v, o->vals[i])) return i;
    return -1;                                               /* a value typed into config.txt by hand */
}
static const char *const s_rfont_names[] = { "Lato", "Literata (book style)", "Atkinson (easy to read)" };
static const char *const s_rfont_vals[] = { "lato", "literata", "atkinson" };
static const char *const s_rsize_names[] = { "Small", "Medium", "Large", "Extra large" };
static const char *const s_rsize_vals[] = { "s", "m", "l", "xl" };
static const char *const s_rspac_names[] = { "Tight", "Normal", "Loose", "Very loose" };
static const char *const s_rspac_vals[] = { "tight", "normal", "loose", "wide" };
static const char *const s_rmarg_names[] = { "Narrow", "Normal", "Wide" };
static const char *const s_rmarg_vals[] = { "narrow", "normal", "wide" };
static const char *const s_ralig_names[] = { "Straight", "Uneven" };
static const char *const s_ralig_vals[] = { "justify", "left" };
static const char *const s_rhyph_names[] = { "Split (English books)", "Kept whole" };
static const char *const s_rhyph_vals[] = { "1", "0" };
static const char *const s_orient_names[] = { "Portrait", "Landscape, keys on the left", "Landscape, keys on the right", "Turns with the device" };
static const char *const s_orient_vals[] = { "portrait", "left", "right", "auto" };
#define RD_OPTS(P) \
    OPT("read_font", P "Font", "lato", s_rfont), \
    OPT("read_size", P "Text size", "m", s_rsize), \
    OPT("read_spacing", P "Line spacing", "normal", s_rspac), \
    OPT("read_margins", P "Margins", "normal", s_rmarg), \
    OPT("read_align", P "Right edge", "justify", s_ralig), \
    OPT("read_hyphen", P "Long words", "1", s_rhyph), \
    OPT("read_orient", P "Page", "portrait", s_orient)
static const opt_t s_ropts[] = { RD_OPTS("") };
#define RO_N ((int)(sizeof(s_ropts) / sizeof(s_ropts[0])))

static int s_rsize = 1;                                 /* index of the text's size */
static int s_rline = 44, s_rgap = 10, s_rx0 = 34, s_rx1 = SCR_W - 34;
static int s_rspace = 100;                              /* line height, percent of normal */
static bool s_rjust = true, s_rhyph = true;             /* straight right edge; long words may be split */
static bool s_english = true;                           /* the open book is, or doesn't say: only English can be split */
#define RD_X0         s_rx0
#define RD_X1         s_rx1
#define RD_LINE       s_rline
#define RD_PARA_GAP   s_rgap
static int rd_lh(int z) { return s_faces[z].line * s_rspace / 100; }
static int rd_opt(int k) { return opt_index(&s_ropts[k]); }
static void rd_style(void)
{
    static const uint8_t sp[] = { 88, 100, 116, 134 };
    const int f = rd_opt(0), z = rd_opt(1), l = rd_opt(2), m = rd_opt(3);
    s_faces = s_fam[f < 0 ? 0 : f];
    s_rsize = z < 0 ? 1 : z;
    s_rspace = sp[l < 0 ? 1 : l];
    s_rline = rd_lh(s_rsize);
    s_rgap = s_rline / 4;
    const int mx = m == 0 ? 18 : m == 2 ? 72 : 34;
    s_rx0 = mx; s_rx1 = VW - mx;
    s_rjust = rd_opt(4) != 1;
    s_rhyph = rd_opt(5) != 1;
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
static char (*s_titles)[BOOK_T_MAX];               /* shown names, same order as s_books */
static char (*s_authors)[BOOK_A_MAX];              /* same order; "?" = not looked up yet */
static int16_t s_added[BOOKS_MAX];                    /* same order; higher = came to the card later */
static char s_rd_name[BOOK_NAME_MAX], s_rd_title[BOOK_NAME_MAX];   /* the book being read */
static int s_nbooks;
static bool s_books_more;                             /* there are more than fit */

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
    "Hold a finger on a word to see its meaning, if the dictionary is on the card, or to highlight the sentence. Tap an underlined link or "
    "footnote number to follow it. Hold a picture to see it on the whole screen. The menu (POWER, or a tap at the top of "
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
#include "hyph.h"
#include "cover.inc"
#include "epub.inc"

static bool ends_txt(const char *n)
{
    const size_t l = strlen(n);
    return n[0] != '.' && ((l > 4 && !strcasecmp(n + l - 4, ".txt")) || is_epub(n));
}
/* the book's name to show: an EPUB's own title, else the file name without .txt or .epub */
static void book_title(const char *name, char *t, size_t sz)
{
    if (!strcmp(s_rd_name, name)) { strlcpy(t, s_rd_title, sz); return; }
    for (int i = 0; s_titles && i < s_nbooks; i++)
        if (!strcmp(s_books[i], name)) { strlcpy(t, s_titles[i], sz); return; }
    const char *sl = strrchr(name, '/');
    strlcpy(t, sl ? sl + 1 : name, sz);
    char *dot = strrchr(t, '.');
    if (dot && (!strcasecmp(dot, ".txt") || !strcasecmp(dot, ".epub"))) *dot = 0;
}
static void books_dir(char *path, size_t sz, int depth)    /* adds the books in this folder and those in it */
{
    DIR *d = opendir(path);
    if (!d) return;
    const size_t l = strlen(path), top = strlen(BOOKS_DIR);
    struct dirent *e;
    while ((e = readdir(d))) {
        const bool dir = e->d_type == DT_DIR;
        if (e->d_name[0] == '.' || (dir ? !depth : !ends_txt(e->d_name))) continue;
        const size_t nl = l - top + strlen(e->d_name);     /* "/name" or "/folder/name", without the first '/' */
        if (nl >= BOOK_NAME_MAX || l + strlen(e->d_name) + 2 > sz) { ESP_LOGW(TAG, "library: name too long, left out: %s", e->d_name); continue; }
        if (!dir && s_nbooks >= BOOKS_MAX) { s_books_more = true; break; }
        path[l] = '/';
        strcpy(path + l + 1, e->d_name);
        if (dir) books_dir(path, sz, depth - 1);
        else strlcpy(s_books[s_nbooks++], path + top + 1, BOOK_NAME_MAX);
        path[l] = 0;
    }
    closedir(d);
}
static void row_swap(char *a, char *b, size_t n) { while (n--) { const char t = *a; *a++ = *b; *b++ = t; } }
static int8_t s_bpct[BOOKS_MAX];                       /* how far each book has been read, same order as s_books */
static void lib_swap(int i, int k)
{
    if (i == k) return;
    row_swap(s_books[i], s_books[k], BOOK_NAME_MAX);
    if (s_titles) row_swap(s_titles[i], s_titles[k], BOOK_T_MAX);
    if (s_authors) row_swap(s_authors[i], s_authors[k], BOOK_A_MAX);
    const int8_t p = s_bpct[i]; s_bpct[i] = s_bpct[k]; s_bpct[k] = p;
    const int16_t a = s_added[i]; s_added[i] = s_added[k]; s_added[k] = a;
}
enum { LS_RECENT, LS_TITLE, LS_AUTHOR, LS_ADDED, LS_N };
static const char *const s_ls_vals[LS_N] = { "recent", "title", "author", "added" };
static const char *lib_author(int i) { return s_authors && strcmp(s_authors[i], "?") ? s_authors[i] : ""; }
static const char *key_title(int i)                    /* a title as it is sorted: without The, A or An */
{
    const char *t = s_titles ? s_titles[i] : s_books[i];
    static const char *const art[] = { "the ", "a ", "an " };
    for (int k = 0; k < 3; k++) { const size_t l = strlen(art[k]); if (!strncasecmp(t, art[k], l) && t[l]) return t + l; }
    return t;
}
static const char *key_author(int i)                   /* by last name: "Wells, H. G." as it is, "H. G. Wells" from Wells on */
{
    const char *a = lib_author(i), *s = strrchr(a, ' ');
    if (strchr(a, ',') || !s) return a;
    if (!strcasecmp(s, " jr.") || !strcasecmp(s, " sr.") || !strcasecmp(s, " ii") || !strcasecmp(s, " iii")) {
        const char *p = s;
        while (p > a && p[-1] != ' ') p--;
        return p;
    }
    return s + 1;
}
static int lib_cmp(int i, int k, int how)
{
    int c = 0;
    if (how == LS_ADDED) c = s_added[k] - s_added[i];
    if (how == LS_AUTHOR) {
        const char *a = key_author(i), *b = key_author(k);
        c = !*a != !*b ? (*a ? -1 : 1) : strcasecmp(a, b);     /* books without one come last */
    }
    if (!c) c = strcasecmp(key_title(i), key_title(k));
    return c ? c : strcasecmp(s_books[i], s_books[k]);
}
static void lib_order(int how)
{
    for (int i = 0; i < s_nbooks; i++) {
        int k = i;
        for (int j = i + 1; j < s_nbooks; j++) if (lib_cmp(j, k, how) < 0) k = j;
        lib_swap(i, k);
    }
}
/* library.txt remembers in which order books came to the card, one name per line: a file's own date is often older,
 * from before it was copied. New ones are added at the end, by date; ones that are gone are dropped. */
#define ADDED_PATH CUSTOM_DIR "/library.txt"
static void books_added(const long *when)
{
    char line[BOOK_NAME_MAX + 8];
    int top = 0, gone = 0, added = 0;
    memset(s_added, 0, sizeof(s_added));
    FILE *f = fopen(ADDED_PATH, "r");
    while (f && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        int i = 0;
        while (i < s_nbooks && strcmp(s_books[i], line)) i++;
        if (i < s_nbooks && !s_added[i]) s_added[i] = (int16_t)++top; else gone++;
    }
    if (f) fclose(f);
    for (;;) {
        int k = -1;
        for (int i = 0; i < s_nbooks; i++) if (!s_added[i] && (k < 0 || when[i] < when[k])) k = i;
        if (k < 0) break;
        s_added[k] = (int16_t)++top; added++;
    }
    if (!added && (!gone || s_books_more)) return;         /* with too many books, one missing here may just not have fitted */
    const bool all = gone && !s_books_more;
    f = fopen(all ? ADDED_PATH ".tmp" : ADDED_PATH, all ? "w" : "a");
    if (!f) return;
    for (int r = all ? 1 : top - added + 1; r <= top; r++)
        for (int i = 0; i < s_nbooks; i++) if (s_added[i] == r) { fprintf(f, "%s\n", s_books[i]); break; }
    if (fclose(f) || !all) return;
    unlink(ADDED_PATH);
    rename(ADDED_PATH ".tmp", ADDED_PATH);
}
static int books_scan_az(void)
{
    s_nbooks = 0; s_books_more = false;
    free(s_titles); s_titles = NULL;               /* book_title() falls back to file names while scanning */
    if (!s_books) s_books = calloc(BOOKS_MAX, BOOK_NAME_MAX);
    if (!s_authors) s_authors = calloc(BOOKS_MAX, BOOK_A_MAX);
    if (!s_books || sd_mount() != ESP_OK) return -1;
    char path[300] = BOOKS_DIR;
    struct stat st;
    if (stat(BOOKS_DIR, &st)) mkdir(BOOKS_DIR, 0775);
    if (stat(BOOKS_DIR, &st)) return -1;
    books_dir(path, sizeof(path), BOOK_DEPTH);
    if (s_nbooks == 0) {                                   /* an empty library gets a short guide to read */
        FILE *f = fopen(BOOKS_DIR "/Welcome.txt", "w");
        if (f) { fputs(s_welcome, f); fclose(f); strlcpy(s_books[s_nbooks++], "Welcome.txt", BOOK_NAME_MAX); }
    }
    memset(s_bpct, -1, sizeof(s_bpct));
    char (*tt)[BOOK_T_MAX] = calloc(BOOKS_MAX, BOOK_T_MAX);
    long *info = calloc(BOOKS_MAX, 2 * sizeof(long));      /* each book's date and size */
    for (int i = 0; info && i < s_nbooks; i++) {
        snprintf(path, sizeof(path), "%s/%s", BOOKS_DIR, s_books[i]);
        if (!stat(path, &st)) { info[i] = (long)st.st_mtime; info[BOOKS_MAX + i] = (long)st.st_size; }
    }
    if (info) books_added(info);
    /* titles (an EPUB's own, else the file name) and authors */
    for (int i = 0; s_authors && i < s_nbooks; i++) strlcpy(s_authors[i], is_epub(s_books[i]) ? "?" : "", BOOK_A_MAX);
    if (tt && info) epub_metas(info + BOOKS_MAX, tt);
    free(info);
    for (int i = 0; tt && i < s_nbooks; i++) {
        ep_meta_t m;
        if (!tt[i][0] && is_epub(s_books[i]) && epub_meta(s_books[i], &m, false)) {
            strlcpy(tt[i], m.title, BOOK_T_MAX);
            if (m.full && s_authors) strlcpy(s_authors[i], m.author, BOOK_A_MAX);
        }
        if (!tt[i][0]) book_title(s_books[i], tt[i], BOOK_T_MAX);
    }
    s_titles = tt;
    lib_order(LS_TITLE);
    return s_nbooks;
}

/* ---- reading positions: lines "offset<TAB>file name", the book read last at the end; "offset+" = read to the end ---- */
#define PROGRESS_PATH CUSTOM_DIR "/progress.txt"
#define PCT_NEW  -1                                       /* never opened */
#define PCT_DONE 101
static void book_front(int i)                           /* moves a book to the top of the library */
{
    char t[BOOK_NAME_MAX];
    if (i <= 0) return;
    memcpy(t, s_books[i], BOOK_NAME_MAX); memmove(s_books[1], s_books[0], (size_t)i * BOOK_NAME_MAX); memcpy(s_books[0], t, BOOK_NAME_MAX);
    if (s_titles) { memcpy(t, s_titles[i], BOOK_T_MAX); memmove(s_titles[1], s_titles[0], (size_t)i * BOOK_T_MAX); memcpy(s_titles[0], t, BOOK_T_MAX); }
    if (s_authors) { memcpy(t, s_authors[i], BOOK_A_MAX); memmove(s_authors[1], s_authors[0], (size_t)i * BOOK_A_MAX); memcpy(s_authors[0], t, BOOK_A_MAX); }
    const int8_t p = s_bpct[i];
    memmove(s_bpct + 1, s_bpct, (size_t)i);
    s_bpct[0] = p;
    const int16_t a = s_added[i];
    memmove(s_added + 1, s_added, (size_t)i * sizeof(s_added[0]));
    s_added[0] = a;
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
/* how far each book has been read; after the alphabetical sort, move puts those that have been opened first, the latest at the top */
static void books_progress(bool move)
{
    memset(s_bpct, PCT_NEW, sizeof(s_bpct));
    FILE *f = fopen(PROGRESS_PATH, "r");
    if (!f) return;
    char line[BOOK_NAME_MAX + 24];
    while (fgets(line, sizeof(line), f)) {
        long off; bool done;
        const char *nm = progress_line(line, &off, &done);
        for (int i = 0; nm && i < s_nbooks; i++)
            if (!strcmp(s_books[i], nm)) { s_bpct[i] = (int8_t)book_pct(nm, off, done); if (move) book_front(i); break; }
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

/* Changes one book's lines in progress.txt or bookmarks.txt where they are: 'x' removes them, 'f' marks it finished,
 * 'u' takes that back, 'm' moves the places after a new conversion (ep_moved). */
static void lines_edit(const char *path, const char *name, char how)
{
    char tmp[64], line[BOOK_NAME_MAX + 24];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *in = fopen(path, "r"), *out = fopen(tmp, "w");
    if (!out) { if (in) fclose(in); return; }
    bool seen = false;
    while (in && fgets(line, sizeof(line), in)) {
        long off; bool done;
        const char *nm = progress_line(line, &off, &done);
        if (!nm) continue;
        if (!strcmp(nm, name)) {
            seen = true;
            if (how == 'x') continue;
            if (how == 'm') off = ep_moved(off); else done = how == 'f';
        }
        fprintf(out, "%ld%s\t%s\n", off, done ? "+" : "", nm);
    }
    if (!seen && how == 'f') fprintf(out, "0+\t%s\n", name);
    if (in) fclose(in);
    if (fclose(out)) { unlink(tmp); return; }
    unlink(path);
    rename(tmp, path);
}
#define BMK_PATH CUSTOM_DIR "/bookmarks.txt"
static void positions_move(const char *name) { lines_edit(PROGRESS_PATH, name, 'm'); lines_edit(BMK_PATH, name, 'm'); }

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
static bool s_mark_fill;                                /* it is being chosen: shaded too */
static int s_mark_y;                                    /* where its first line was drawn */
static int s_hx = -1, s_hy;                             /* set: look for the character at this point instead of drawing */
static long s_hoff;                                    /* its text offset, or -1 */
#define HL_MAX 200
typedef struct { long a, b; } hl_t;
static hl_t s_hl[HL_MAX];                              /* the open book's highlights, in text order (marks.inc) */
static int s_nhl;
static bool hl_at(long p)
{
    if (s_mark_fill && p >= s_mark_a && p < s_mark_b) return true;
    for (int i = 0; i < s_nhl && s_hl[i].a <= p; i++) if (p < s_hl[i].b) return true;
    return false;
}
#include "pics.inc"
#include "stats.inc"

static bool rd_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
/* may a line end before s_rbuf[k]? After a dash between words, which stays on the line. */
static bool rd_dash(int k, int n)
{
    if (k < 3 || k >= n || !(rd_alpha(s_rbuf[k]) || (uint8_t)s_rbuf[k] == 0xC3)) return false;
    if (!memcmp(s_rbuf + k - 3, "\xE2\x80\x94", 3)) return true;
    return s_rbuf[k - 1] == '-' && (rd_alpha(s_rbuf[k - 2]) || (uint8_t)s_rbuf[k - 2] >= 0x80 || s_rbuf[k - 2] == '-');
}
/* Splits the word at s_rbuf[i..j) so that its start and a hyphen fit in room pixels: returns where the rest begins
 * and the width of the start with its hyphen, or 0. Only plain English words, with any punctuation around them. */
static int rd_split(long off, int i, int j, int room, int *width)
{
    char w[HY_MAX];
    bool at[HY_MAX];
    int p = i, n = 0;
    while (p < j && !rd_alpha(s_rbuf[p])) if ((uint8_t)s_rbuf[p] == 0xC3 || (s_rbuf[p] >= '0' && s_rbuf[p] <= '9')) return 0; else p++;
    while (p + n < j && rd_alpha(s_rbuf[p + n])) { if (n == HY_MAX) return 0; w[n] = (char)(s_rbuf[p + n] | 32); n++; }
    if (n > 1 && s_rbuf[p] < 'a' && s_rbuf[p + 1] < 'a') return 0;     /* CAPITALS */
    if (i > 0 && s_rbuf[i - 1] == '-') return 0;           /* half of a word with a hyphen of its own */
    for (int k = p + n; k < j; k++)                        /* don't, naive with its dots, B2B */
        if (rd_alpha(s_rbuf[k]) || s_rbuf[k] == '-' || (uint8_t)s_rbuf[k] == 0xC3 || (s_rbuf[k] >= '0' && s_rbuf[k] <= '9')) return 0;
    if (!hyph_word(w, n, at)) return 0;
    int x = 0, best = 0;
    for (int k = i; k < p + n; ) {
        const font_t *f = rd_font(fm_at(off + k));
        if (k > p && at[k - p]) {
            const int hw = x + font_cp_width(rd_font(fm_at(off + k - 1)), '-');
            if (hw <= room) { best = k; *width = hw; }
        }
        const char *q = s_rbuf + k;
        x += font_cp_width(f, utf8_next(&q));
        k = (int)(q - s_rbuf);
        if (x > room) break;
    }
    return best;
}

/* Lays out one page starting at byte offset off; draws it if draw is set. Returns the offset of the first
 * byte that didn't fit (== s_bsize at the end of the book). Each line is measured first, then drawn, because a
 * centred one needs its width; its style at the first character decides its height, side and margins. A line that
 * isn't its paragraph's last is spread to the right margin by widening its spaces, unless that would leave holes. */
static long rd_layout(long off, bool draw)
{
    s_npg = 0;
    if (draw) lk_load(off);
    if (off >= s_bsize) return s_bsize;
    fseek(s_bf, off, SEEK_SET);
    const int n = (int)fread(s_rbuf, 1, RD_BUF - 1, s_bf);
    s_rbuf[n] = 0;
    const bool at_eof = off + n >= s_bsize;
    fm_load(off);
    int y = RD_Y0, i = 0;                                  /* y: top of the line */
    while (i < n && (rd_eol(s_rbuf[i]) || rd_space(s_rbuf[i]))) i++;   /* page starts on text */
    bool first = true, para_end = false;
    int nl_count = 0, split = 0;                           /* split: lines in a row that ended in a split word */
    for (;;) {
        if (i >= n) return at_eof ? s_bsize : off + (i > 0 ? i : n);
        if ((uint8_t)s_rbuf[i] == 0xEF && !memcmp(s_rbuf + i, PIC_CHAR, 3)) {      /* a picture, in the middle */
            pic_t p;
            const int k = s_ry0 == RD_TOP ? pic_find(off + i, &p) : -1;     /* none in a sample */
            int w = 0, h = 0;
            if (k >= 0) pic_size(&p, s_rot != 0, &w, &h);
            if (!first) y += RD_PARA_GAP;
            if (!first && y + h > RD_Y1 + 14) return off + i;
            if (k >= 0) {
                if (s_npg < PG_PICS) { s_pg[s_npg].k = k; s_pg[s_npg].x = (VW - w) / 2; s_pg[s_npg].y = y; s_pg[s_npg].w = w; s_pg[s_npg++].h = h; }
                if (draw) pic_draw(k, s_rot != 0, (VW - w) / 2, y, w, h);
                y += h + RD_PARA_GAP;
            }
            i += 3;
            para_end = true; nl_count = 0;
            while (i < n && (rd_eol(s_rbuf[i]) || rd_space(s_rbuf[i]))) i++;
            if (i >= n && at_eof) return s_bsize;
            first = false;
            continue;
        }
        /* the line's own look */
        const uint8_t st = fm_at(off + i);
        const font_t *lf = rd_font((uint8_t)(st & ~ST_I));
        const int lh = rd_lh(rd_size(st)), in = st & ST_QUOTE ? s_rline : 0;
        const int maxw = RD_X1 - RD_X0 - 2 * in, space = font_cp_width(rd_font(st & ST_H), ' ');
        if (!first && para_end && !(st & ST_BR)) y += RD_PARA_GAP + (nl_count > 1 ? RD_LINE / 2 : 0);
        if (!first && y + lf->ascent > RD_Y1) return off + i;
        if (!first && para_end && ST_LEVEL(st) && y + 2 * lh + lf->ascent > RD_Y1) return off + i;   /* no heading alone at the bottom */
        /* measure: take words while they fit */
        const int a = i;
        int x = 0, w = 0, z = i;                           /* w, z: width and end of the last word taken */
        int sp = 0, gaps = 0;                              /* spaces so far, and up to the last word taken */
        bool hy = false;                                   /* the line ends in a split word */
        bool cut = false;                                  /* the word runs past the buffer: the next page starts with it */
        para_end = false; nl_count = 0;
        while (i < n) {
            const char c = s_rbuf[i];
            if (c == '\r') { i++; continue; }
            if (c == '\n') { i++; nl_count++; para_end = true; break; }
            if (rd_space(c)) { if (x) { x += space; sp++; } while (i < n && rd_space(s_rbuf[i])) i++; continue; }
            int j = i, ww = 0;
            while (j < n && !rd_space(s_rbuf[j]) && !rd_eol(s_rbuf[j])) {
                const char *p = s_rbuf + j;
                const font_t *f = rd_font(fm_at(off + j));
                ww += font_cp_width(f, utf8_next(&p));
                j = (int)(p - s_rbuf);
                if (rd_dash(j, n)) break;
            }
            if (j >= n && !at_eof) { cut = true; break; }
            if (x + ww > maxw) {
                if (x > 0) {                               /* wrap before this word, or within it if that leaves a lot of space */
                    const int left = maxw - w;
                    int sw = 0, k;
                    if (s_rhyph && s_english && split < (left > gaps * lf->size ? 4 : 2) && !ST_LEVEL(st) && !(st & (ST_CENTER | ST_RIGHT)) &&
                        y + lh + lf->ascent <= RD_Y1 &&    /* a page doesn't end in half a word */
                        (s_rjust ? left > gaps * lf->size / 5 : left > maxw / 8) && (k = rd_split(off, i, j, maxw - x, &sw))) {
                        w = x + sw; gaps = sp; z = i = k;
                        hy = true;
                    }
                    break;
                }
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
            w = x; z = i; gaps = sp;
        }
        split = hy ? split + 1 : 0;
        int fill = 0;                                      /* pixels to spread over the spaces */
        if (s_rjust && gaps && !para_end && !cut && !(i >= n && at_eof) && !ST_LEVEL(st) && !(st & (ST_CENTER | ST_RIGHT))) {
            fill = maxw - w;
            if (fill < 0 || fill > gaps * lf->size * 3 / 2) fill = 0;
        }
        #define RD_GAP(q) (space + (fill ? fill / gaps + ((q) < fill % gaps) : 0))
        if (draw || (s_hx >= 0 && s_hy >= y && s_hy < y + lh)) {
            int xx = RD_X0 + in + (st & ST_CENTER ? (maxw - w) / 2 : st & ST_RIGHT ? maxw - w : 0);
            bool shade = false;
            for (int k = a; draw && k < z && !shade; k++) shade = hl_at(off + k);
            for (int k = a, sx = xx, q = 0; shade && k < z; ) {    /* highlights go under the letters */
                const bool hl = hl_at(off + k);
                const int k0 = k;
                int cw;
                if (s_rbuf[k] == '\r') { k++; continue; }
                if (rd_space(s_rbuf[k])) { cw = k > a ? RD_GAP(q) : 0; q += k > a; while (k < z && rd_space(s_rbuf[k])) k++; }
                else { const char *p = s_rbuf + k; cw = font_cp_width(rd_font(fm_at(off + k)), utf8_next(&p)); k = (int)(p - s_rbuf); }
                if (hl && (k0 == a || !rd_space(s_rbuf[k0]) || hl_at(off + k))) fb_rect(sx, y + 2, cw, lh - 2, L_LIGHT);
                sx += cw;
                if (k >= z && hy && hl) fb_rect(sx, y + 2, font_cp_width(rd_font(fm_at(off + k0)), '-'), lh - 2, L_LIGHT);
            }
            int lk = 0, q = 0;
            for (int k = a; k < z; ) {
                if (s_rbuf[k] == '\r') { k++; continue; }
                if (rd_space(s_rbuf[k])) { if (k > a) { xx += RD_GAP(q); q++; } while (k < z && rd_space(s_rbuf[k])) k++; continue; }
                const char *p = s_rbuf + k;
                const font_t *f = rd_font(fm_at(off + k));
                const uint32_t c = utf8_next(&p);
                const int cw = font_cp_width(f, c);
                if (!draw) { if (s_hx >= xx && s_hx < xx + cw) s_hoff = off + k; }
                else {
                    font_draw_cp(f, xx, y + lf->ascent, c, 3);
                    while (lk < s_nlk && (long)s_lk[lk].b <= off + k) lk++;
                    if (lk < s_nlk && (long)s_lk[lk].a <= off + k) { fb_rect(xx, y + lf->ascent + 6, cw, 2, L_DARK); lk_mark(lk, xx, y, cw, lh); }
                    if (off + k == s_mark_a) s_mark_y = y;
                    if (off + k >= s_mark_a && off + k < s_mark_b) fb_rect(xx, y + lf->ascent + 6, cw, 3, L_BLACK);
                }
                xx += cw;
                k = (int)(p - s_rbuf);
                if (k >= z && hy && draw) font_draw_cp(f, xx, y + lf->ascent, '-', 3);
            }
        }
        #undef RD_GAP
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
static int32_t *s_choff;                                   /* where this book's chapters start */
static int s_nch, s_nback;                                 /* s_nback: links followed that can be gone back from */
static long rd_chap_end(long off)                          /* where the chapter ends; 0 if the book has no list */
{
    for (int i = 0; i < s_nch; i++) if (s_choff[i] > off) return s_choff[i];
    return s_nch ? s_bsize : 0;
}
static void rd_draw(const char *name, long off, long *next)
{
    if (s_pn) { rd_layout(off, false); pic_ready(); if (s_fatal != ESP_OK) return; }
    s_pg_new = false;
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
    font_text_r(&font_small, RD_X1, VH - 16, p, 3);
    int right = RD_X1 - font_width(&font_small, p) - 24;
    const long ce = rd_chap_end(off), left = pct < 100 && cfg_int("read_left", 1) ? rs_left((ce ? ce : s_bsize) - off) : -1;
    if (left >= 30) {
        char l[24], s[48];
        rs_time(left, l, sizeof(l));
        snprintf(s, sizeof(s), "%s left in %s", l, ce ? "chapter" : "book");
        font_text_r(&font_small, right, VH - 16, s, 2);
        right -= font_width(&font_small, s) + 24;
    }
    if (s_nback) {                                         /* after a link: the way back */
        fb_rect(RD_X0 - 6, VH - 62, 176, 60, L_WHITE);
        fb_frame(RD_X0 - 6, VH - 60, 170, 56, 3, L_BLACK);
        font_text_c(&font_small, RD_X0 + 79, VH - 23, "Back", 3);
    } else font_text(&font_small, RD_X0, VH - 16, t, 2, right - RD_X0);
}

/* ---- bookmarks: lines "offset<TAB>file name" ---- */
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
#include "marks.inc"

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
static void draw_bmks(const long *b, int n, int page, bool hl)
{
    draw_header(hl ? "Highlights" : "Bookmarks");
    if (!n) {
        font_text_c(&font_body, SCR_W / 2, 400, hl ? "No highlights in this book yet." : "No bookmarks in this book yet.", 3);
        font_text_c(&font_small, SCR_W / 2, 460, hl ? "Hold a word on the page, then choose Highlight." : "\"Add bookmark here\" in the reader menu adds one.", 2);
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
static int rd_marks_get(const char *name, long *b, bool hl)
{
    if (!hl) return bmk_list(name, b, BMK_MAX);
    for (int i = 0; i < s_nhl; i++) b[i] = s_hl[i].a;
    return s_nhl;
}
static long rd_bookmarks(const char *name, bool hl)
{
    long b[HL_MAX];
    int n = rd_marks_get(name, b, hl), page = 0;
    draw_bmks(b, n, page, hl);
    show_full();
    while (s_fatal == ESP_OK) {
        const event_t e = wait_event(-1);
        if (e.type == EV_HOME || e.type == EV_SELECT) return -1;
        const int np = n ? (n + BL_PER - 1) / BL_PER : 1;
        if (e.type == EV_NEXT || e.type == EV_SWIPE_L || e.type == EV_DOWN) { if (np > 1) { page = (page + 1) % np; draw_bmks(b, n, page, hl); show_full(); } continue; }
        if (e.type == EV_PREV || e.type == EV_SWIPE_R || e.type == EV_UP) { if (np > 1) { page = (page + np - 1) % np; draw_bmks(b, n, page, hl); show_full(); } continue; }
        if (e.type != EV_TAP || e.y < BL_Y0) continue;
        const int i = page * BL_PER + (e.y - BL_Y0) / BL_IH;
        if ((e.y - BL_Y0) / BL_IH >= BL_PER || i >= n) continue;
        if (e.x < SCR_W - 120) return b[i];
        if (hl) hl_del(name, b[i]); else bmk_edit(name, b[i], false);
        n = rd_marks_get(name, b, hl);
        if (page * BL_PER >= n && page > 0) page--;
        if (pu_begin_all(0, 0, SCR_W, SCR_H)) { draw_bmks(b, n, page, hl); show_partial_now(); }
        else { draw_bmks(b, n, page, hl); show_full(); }
    }
    return -1;
}

/* ---- reader menu ---- */
enum { RM_BACK, RM_CHAPTERS, RM_SEARCH, RM_DICT, RM_TEXT, RM_GOTO, RM_BMK_ADD, RM_BMKS, RM_HLS, RM_STATS, RM_LIGHT, RM_LIBRARY, RM_N };
#define RM_Y0 120
#define RM_IH 70
static void draw_rmenu(const char *name, long off, int sel, const char *note)
{
    char t[BOOK_NAME_MAX];
    book_title(name, t, sizeof(t));
    draw_header(t);
    long b[BMK_MAX];
    const int nb = bmk_list(name, b, BMK_MAX);
    bool here = false;
    for (int i = 0; i < nb; i++) if (b[i] == off) here = true;
    char v[RM_N][64];
    snprintf(v[RM_BACK], 64, "Back to the book (%d%%)", rd_pct(off));
    snprintf(v[RM_TEXT], 64, "Text and page...");
    snprintf(v[RM_GOTO], 64, "Go to...");
    snprintf(v[RM_CHAPTERS], 64, "Chapters");
    snprintf(v[RM_SEARCH], 64, "Search this book");
    snprintf(v[RM_DICT], 64, "Dictionary");
    snprintf(v[RM_BMK_ADD], 64, here ? "Remove the bookmark on this page" : "Add bookmark here");
    snprintf(v[RM_BMKS], 64, "Bookmarks (%d)", nb);
    snprintf(v[RM_HLS], 64, "Highlights (%d)", s_nhl);
    snprintf(v[RM_STATS], 64, "Reading stats");
    if (s_fl_bright > 0) snprintf(v[RM_LIGHT], 64, "Front light: %d%%", s_fl_bright); else snprintf(v[RM_LIGHT], 64, "Front light: off");
    snprintf(v[RM_LIBRARY], 64, "Close the book");
    for (int i = 0; i < RM_N; i++) {
        const int y = RM_Y0 + i * RM_IH;
        if (i == sel) { fb_rect(22, y + 3, SCR_W - 44, RM_IH - 6, L_LIGHT); fb_frame(22, y + 3, SCR_W - 44, RM_IH - 6, 3, L_BLACK); }
        font_text(&font_title, 50, y + 50, v[i], 3, SCR_W - 100);
    }
    if (note) font_text_c(&font_body, SCR_W / 2, RM_Y0 + RM_N * RM_IH + 42, note, 3);
    draw_footer("VOL+ / VOL-: move    POWER or tap: choose    HOME: close");
}
/* How the text looks, with the page's own text under it as a sample. True if something was changed. */
#define TM_Y0 106
#define TM_IH 60
#define TM_N  (RO_N + 1)
#define TM_TOP (TM_Y0 + TM_N * TM_IH + 34)                 /* of the sample */
static void draw_text_menu(long off, int sel)
{
    draw_header("Text and page");
    for (int i = 0; i < TM_N; i++) {
        const int y = TM_Y0 + i * TM_IH;
        if (i == sel) { fb_rect(22, y + 2, SCR_W - 44, TM_IH - 4, L_LIGHT); fb_frame(22, y + 2, SCR_W - 44, TM_IH - 4, 3, L_BLACK); }
        if (i == RO_N) { font_text_c(&font_body, SCR_W / 2, y + 41, "Done", 3); break; }
        const int k = opt_index(&s_ropts[i]);
        font_text(&font_small, 44, y + 39, s_ropts[i].label, i == sel ? 3 : 2, 0);
        font_text(&font_body, 220, y + 41, k < 0 ? cfg_get(s_ropts[i].key, "") : s_ropts[i].names[k], 3, SCR_W - 264);
    }
    fb_rect(20, TM_TOP - 22, SCR_W - 40, 3, L_BLACK);
    s_ry0 = TM_TOP;
    rd_layout(off, true);
    s_ry0 = RD_TOP;
    draw_footer("VOL+ / VOL-: move    POWER or tap: change    HOME: done");
}
static bool rd_text_menu(long off)
{
    int sel = 0;
    bool changed = false;
    draw_text_menu(off, sel);
    show_full();
    while (s_fatal == ESP_OK) {
        const event_t e = wait_event(-1);
        int act = -1, to = sel;
        if (e.type == EV_HOME) break;
        if (e.type == EV_UP || e.type == EV_PREV) to = (sel + TM_N - 1) % TM_N;
        else if (e.type == EV_DOWN || e.type == EV_NEXT) to = (sel + 1) % TM_N;
        else if (e.type == EV_SELECT) act = sel;
        else if (e.type == EV_TAP && e.y >= TM_Y0 && (e.y - TM_Y0) / TM_IH < TM_N) act = (e.y - TM_Y0) / TM_IH;
        if (act == RO_N) break;
        if (act < 0) {
            if (to == sel) continue;
            const int a = to < sel ? to : sel, b = to < sel ? sel : to;
            partial_prepare(0, TM_Y0 + a * TM_IH, SCR_W, (b - a + 1) * TM_IH);
            sel = to;
            draw_text_menu(off, sel);
            partial_show();
            continue;
        }
        const opt_t *o = &s_ropts[act];
        cfg_set(o->key, o->vals[(opt_index(o) + 1) % o->n]);
        changed = true;
        sel = act;
        rd_style();
        draw_text_menu(off, sel);
        if (s_partials_since_full < 10 && pu_begin_all(0, TM_Y0, SCR_W, SCR_H - 60 - TM_Y0)) show_partial_now(); else show_full();
    }
    if (changed) cfg_save();
    return changed;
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
        case RM_TEXT: if (rd_text_menu(off)) s_nhist = 0; full = true; continue;      /* the old page starts no longer apply */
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
        case RM_STATS: {
            char t[BOOK_NAME_MAX];
            rs_save(name);
            book_title(name, t, sizeof(t));
            rs_screen(name, t, off, s_bsize, rd_chap_end(off));
            full = true;
            continue;
        }
        case RM_BMKS: case RM_HLS: {
            const long to_off = rd_bookmarks(name, act == RM_HLS);
            if (to_off >= 0) { s_nhist = 0; return act == RM_HLS ? sr_page(to_off) : to_off; }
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
    s_english = true;
    if (is_epub(name)) {
        ep_meta_t m;
        if (epub_meta(name, &m, true)) {
            strlcpy(s_rd_name, name, sizeof(s_rd_name));
            strlcpy(s_rd_title, m.title, sizeof(s_rd_title));
            s_english = !m.lang[0] || !strncasecmp(m.lang, "en", 2) || !strncasecmp(m.lang, "und", 3);
        }
        if (s_fatal != ESP_OK) return;
    }
    s_toc[0] = 0;
    char fmt[300] = "";
    if (is_epub(name)) { epub_side_path(path, ".toc", s_toc, sizeof(s_toc)); epub_side_path(path, ".fmt", fmt, sizeof(fmt)); }
    s_bf = fopen(path, "rb");
    if (!s_bf) { s_rd_name[0] = 0; return; }
    fseek(s_bf, 0, SEEK_END);
    s_bsize = ftell(s_bf);
    s_rbuf = malloc(RD_BUF);
    if (!s_rbuf) { fclose(s_bf); s_rd_name[0] = 0; return; }
    s_fn = 0;
    s_ff = fmt[0] ? fopen(fmt, "rb") : NULL;               /* without it the book is plain, as a .txt is */
    if (s_ff) { fseek(s_ff, 0, SEEK_END); s_fn = ftell(s_ff) / 4; s_fm = malloc(FM_MAX * 4); }
    s_rot = rd_orient();                                   /* the page may be landscape; menus stay portrait */
    rd_style();
    s_nbm = bmk_list(name, s_bm, 40);
    long off = progress_get(name), next;
    if (off < 0 || off >= s_bsize) off = 0;
    bk_clear();
    s_pg_new = true;
    if (is_epub(name)) {
        char src[300];
        snprintf(src, sizeof(src), "%s/%s", BOOKS_DIR, name);
        pics_open(src, path);
        chap_t *c = malloc(CH_MAX * sizeof(chap_t));
        s_choff = malloc(CH_MAX * sizeof(int32_t));
        s_nch = c && s_choff ? ch_load(c, CH_MAX) : 0;
        for (int i = 0; i < s_nch; i++) s_choff[i] = (int32_t)c[i].off;
        free(c);
    }
    hl_load(name);
    rs_load(name);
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
        if (e.type == EV_HOLD) {                           /* a picture on the whole screen, or a word's meaning in a box */
            int pk = -1;
            for (int i = 0; i < s_npg; i++) if (e.x >= s_pg[i].x && e.x < s_pg[i].x + s_pg[i].w && e.y >= s_pg[i].y && e.y < s_pg[i].y + s_pg[i].h) pk = s_pg[i].k;
            if (pk >= 0) {
                pic_view(pk);
                if (s_fatal != ESP_OK) break;
                rd_draw(name, off, &next);
                show_full();
                turns = 0;
                continue;
            }
            char w[DC_WORD * 2];
            long a, b;
            if (!rd_word_at(off, e.x, e.y, w, sizeof(w), &a, &b)) continue;
            const long ma = s_mark_a, mb = s_mark_b;
            s_mark_a = a; s_mark_b = b;
            rd_draw(name, off, &next);
            s_db_more = true;
            dict_box(w, e.y);
            if (pu_begin_all(0, 0, VW, VH)) show_partial_now(); else show_full();
            event_t c;
            while ((c = rd_wait(false, &turned)).type == EV_TIMER || turned) {       /* any press closes it */
                if (!turned) continue;
                /* the page the other way up holds more or less text: go on to the one with the word */
                for (long nx; (nx = rd_layout(off, false)) <= a && nx < s_bsize; ) off = nx;
                rd_draw(name, off, &next);
                dict_box(w, s_mark_y);
                show_full();
                turns = 0;
            }
            s_db_more = false;
            const char *say = NULL;
            if (c.type == EV_TAP && db_hit(c.x, c.y)) {
                if (s_db_card && c.x >= VW / 2) {          /* a flashcard, with the sentence */
                    char st[320];
                    rd_sentence(a, b, st, sizeof(st));
                    say = cd_add_word(w, st);
                } else rd_choose(name, &off, &next, a, b);
            }
            if (s_fatal != ESP_OK) break;
            s_mark_a = ma; s_mark_b = mb;
            rd_draw(name, off, &next);
            if (say) {                                     /* until the page is drawn again */
                fb_rect(0, VH - 72, VW, 72, L_WHITE);
                fb_frame(8, VH - 68, VW - 16, 60, 3, L_BLACK);
                font_text_c(&font_small, VW / 2, VH - 30, say, 3);
            }
            turns += 2;
            if (s_partials_since_full >= full_every + 2) show_full();
            else if (pu_begin_all(0, 0, VW, VH)) show_partial_now();
            else show_full();
            continue;
        }
        long jump = -1;
        const int lk = e.type == EV_TAP ? lk_hit(e.x, e.y) : -1;
        if (s_nback && (e.type == EV_HOME || (e.type == EV_TAP && e.y >= VH - 76 && e.x < VW / 2))) {
            jump = s_back[--s_nback];                      /* back from a link */
            if (!s_nback) bk_clear();
        } else if (lk >= 0) {
            const lnk_t l = s_lk[lk];
            const bool note = lk_note(&l);
            bool go = true;
            if (note && (long)l.to > off) {                /* a note: shown over the page */
                rd_draw(name, off, &next);
                nt_box((long)l.to, e.y);
                rd_show_part();
                event_t c;
                while ((c = wait_event(-1)).type == EV_TIMER || c.type == EV_NONE) { }
                go = c.type == EV_TAP && db_hit(c.x, c.y);
                if (!go) jump = off;
            }
            if (go) {
                if (note && s_nback && (long)l.to < off) { jump = s_back[--s_nback]; if (!s_nback) bk_clear(); }     /* the note's own way back */
                else {
                    if (s_nback == BK_MAX) { memmove(s_back, s_back + 1, sizeof(long) * (BK_MAX - 1)); s_nback--; }
                    if (!s_nback) s_away = note;
                    s_back[s_nback++] = off;
                    s_back_turns = 0;
                    jump = lk_page((long)l.to);
                }
            }
        }
        if (jump >= 0) {
            rs_page(0, 60);
            if (jump != off) s_nhist = 0;
            off = jump;
            s_mark_a = s_mark_b = -1;
            rd_draw(name, off, &next);
            turns += 2;
            if (s_partials_since_full >= full_every + 2) show_full(); else rd_show_part();
            if (!s_away) progress_set(name, off, next >= s_bsize);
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
            rs_page(0, 60);
            const long to = rd_menu(name, off);
            s_rs_t = esp_timer_get_time();
            s_rot = rd_orient();
            rd_style();
            if (to < 0) goto out;
            if (to != off) bk_clear();
            off = to;
            s_nbm = bmk_list(name, s_bm, 40);
            rd_draw(name, off, &next);
            progress_set(name, off, next >= s_bsize);
            show_full();
            turns = 0;
            continue;
        }
        rs_page(dir > 0 && next < s_bsize ? next - off : 0, 180);
        if (s_rs_new.pages >= 5) rs_save(name);
        if (s_nback && ++s_back_turns >= 4) bk_clear();    /* reading on from there */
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
        if (!s_away) progress_set(name, off, next >= s_bsize);
    }
out:
    rs_page(next >= s_bsize ? s_bsize - off : 0, 60);
    rs_save(name);
    s_rot = 0;
    s_mark_a = s_mark_b = -1;
    accel_on(false);
    if (s_away) progress_set(name, s_back[0], false); else progress_set(name, off, next >= s_bsize);
    bk_clear();
    pics_close();
    free(s_choff); s_choff = NULL; s_nch = 0; s_nhl = 0;
    free(s_rbuf); s_rbuf = NULL;
    if (s_ff) fclose(s_ff);
    s_ff = NULL;
    free(s_fm); s_fm = NULL;
    fclose(s_bf); s_bf = NULL;
    s_rd_name[0] = 0;
}

/* ---- library ---- */
/* A page about one book: what can be done with it. Returns 'o' to open it, 'c' if the library changed, else 0. */
enum { BP_OPEN, BP_DONE, BP_OVER, BP_STATS, BP_DEL, BP_N };
#define BP_Y0 480
#define BP_IH 96
static void book_forget(const char *name)                  /* deletes a book and what was made from it */
{
    char p[300], q[300];
    const bool conv = is_epub(name) && epub_text_path(name, p, sizeof(p));
    static const char *const ext[] = { ".toc", ".fmt", ".cov", ".pic", ".pix", ".lnk", ".thm" };
    for (size_t i = 0; conv && i < sizeof(ext) / sizeof(ext[0]); i++) { epub_side_path(p, ext[i], q, sizeof(q)); unlink(q); }
    if (conv) unlink(p);
    snprintf(p, sizeof(p), "%s/%s", BOOKS_DIR, name);
    const bool ok = unlink(p) == 0;
    sdlog("library: a book was deleted%s", ok ? "" : ", but its file couldn't be");
    if (!ok) return;
    lines_edit(PROGRESS_PATH, name, 'x');
    lines_edit(BMK_PATH, name, 'x');
}
static void draw_book(int i, int sel, bool ask)
{
    char s[160], t[40], p[300];
    const char *nm = s_books[i];
    struct stat st;
    draw_header(ask ? "Delete this book?" : "Book");
    int y = 170;
    book_title(nm, s, sizeof(s));
    y += 50 * tx_wrap(&font_b38, 44, y, SCR_W - 88, 50, 2, s, true);
    snprintf(p, sizeof(p), "%s/%s", BOOKS_DIR, nm);
    if (*lib_author(i)) { font_text(&font_body, 44, y, lib_author(i), 3, SCR_W - 88); y += 42; }
    y += 34 * tx_wrap(&font_small, 44, y, SCR_W - 88, 34, 2, nm, true) + 6;
    const long kb = stat(p, &st) ? 0 : (long)((st.st_size + 1023) / 1024);
    if (kb > 1024) snprintf(s, sizeof(s), "%ld.%ld MB", kb / 1024, kb % 1024 * 10 / 1024); else snprintf(s, sizeof(s), "%ld KB", kb);
    const size_t k = strlen(s);
    const int pc = s_bpct[i];
    if (pc == PCT_DONE) strlcpy(s + k, "    Finished", sizeof(s) - k);
    else if (pc == PCT_NEW) strlcpy(s + k, "    Not opened yet", sizeof(s) - k);
    else snprintf(s + k, sizeof(s) - k, "    %d%% read", pc);
    if (s_rs_book.secs) { const size_t j = strlen(s); rs_time(s_rs_book.secs, t, sizeof(t)); snprintf(s + j, sizeof(s) - j, " in %s", t); }
    font_text(&font_small, 44, y, s, 2, SCR_W - 88);
    const char *lab[BP_N] = { pc == PCT_NEW || pc == PCT_DONE ? "Open" : "Go on reading", pc == PCT_DONE ? "Mark as not finished" : "Mark as finished",
                              "Start over", "Reading stats", "Delete..." };
    if (ask) { lab[0] = "Keep it"; lab[1] = "Delete it"; }
    for (int j = 0; j < (ask ? 2 : BP_N); j++) {
        const int y0 = BP_Y0 + j * BP_IH;
        if (j == sel) fb_rect(30, y0 + 6, SCR_W - 60, BP_IH - 12, L_LIGHT);
        fb_frame(30, y0 + 6, SCR_W - 60, BP_IH - 12, j == sel ? 4 : 2, L_BLACK);
        font_text(&font_title, 56, y0 + 63, lab[j], 3, SCR_W - 110);
    }
    if (ask) tx_wrap(&font_small, 44, BP_Y0 + 2 * BP_IH + 60, SCR_W - 88, 36, 4,
                     "The file is removed from the SD card for good, with its bookmarks and your place in it. Your highlights stay in the \"highlights\" folder.", true);
    draw_footer("VOL+ / VOL-: move    POWER or tap: choose    HOME: back");
}
static void book_author(int i)                         /* looks it up in the EPUB, if that wasn't done before */
{
    ep_meta_t m;
    if (!s_authors || strcmp(s_authors[i], "?")) return;
    strlcpy(s_authors[i], epub_meta(s_books[i], &m, true) ? m.author : "", BOOK_A_MAX);
}
static int book_page(int i)
{
    char nm[BOOK_NAME_MAX], t[BOOK_NAME_MAX];
    int sel = 0;
    bool ask = false, full = true, changed = false;
    strlcpy(nm, s_books[i], sizeof(nm));
    rs_load(nm);
    book_author(i);
    if (s_fatal != ESP_OK) return 0;
    for (;;) {
        draw_book(i, sel, ask);
        if (full) show_full(); else partial_show();
        full = true;
        if (s_fatal != ESP_OK) return 0;
        const event_t e = wait_event(-1);
        const int n = ask ? 2 : BP_N;
        int act = -1;
        if (e.type == EV_HOME) { if (!ask) return changed ? 'c' : 0; ask = false; sel = 0; continue; }
        if (e.type == EV_SELECT) act = sel;
        else if (e.type == EV_TAP && e.y >= BP_Y0 && (e.y - BP_Y0) / BP_IH < n) act = (e.y - BP_Y0) / BP_IH;
        else {
            const int d = e.type == EV_UP || e.type == EV_PREV ? n - 1 : e.type == EV_DOWN || e.type == EV_NEXT ? 1 : 0;
            partial_prepare(26, BP_Y0, SCR_W - 52, n * BP_IH);
            sel = (sel + d) % n;
            full = false;
            continue;
        }
        if (ask) {
            if (act == 1) { book_forget(nm); return 'c'; }
            ask = false; sel = 0;
            continue;
        }
        sel = act;
        switch (act) {
        case BP_OPEN: return 'o';
        case BP_DONE: {
            const bool done = s_bpct[i] == PCT_DONE;
            lines_edit(PROGRESS_PATH, nm, done ? 'u' : 'f');
            s_bpct[i] = done ? (int8_t)book_pct(nm, progress_get(nm), false) : PCT_DONE;
            changed = true;
            break;
        }
        case BP_OVER: lines_edit(PROGRESS_PATH, nm, 'x'); s_bpct[i] = PCT_NEW; changed = true; break;
        case BP_STATS: {
            char p[300] = "";
            struct stat st;
            if (is_epub(nm)) epub_text_path(nm, p, sizeof(p)); else snprintf(p, sizeof(p), "%s/%s", BOOKS_DIR, nm);
            const long size = p[0] && !stat(p, &st) ? (long)st.st_size : 0, off = s_bpct[i] == PCT_DONE ? size : progress_get(nm);
            book_title(nm, t, sizeof(t));
            rs_screen(nm, t, off, size, 0);
            break;
        }
        case BP_DEL: ask = true; sel = 0; break;
        }
    }
}

static char s_lib_find[KB_LONG + 1];                   /* only books with these words in their title or author are shown */
static int s_lib_sort;
static bool lib_match(int i)
{
    static tf_t t;
    char q[KB_LONG + 1];
    strlcpy(q, s_lib_find, sizeof(q));
    for (char *w = q; *w; ) {                              /* each word, in any order */
        char *end = w + strcspn(w, " ");
        const bool more = *end;
        *end = 0;
        if (tf_start(&t, w)) {
            bool hit = false;
            for (const char *p = s_titles ? s_titles[i] : s_books[i]; *p && !hit; ) hit = tf_feed(&t, utf8_next(&p), 0) >= 0;
            tf_start(&t, w);
            for (const char *p = lib_author(i); *p && !hit; ) hit = tf_feed(&t, utf8_next(&p), 0) >= 0;
            if (!hit) return false;
        }
        if (!more) break;
        w = end + 1;
    }
    return true;
}
static int books_scan(void)
{
    const int n = books_scan_az();
    if (n <= 0) return n;
    const char *how = cfg_get("lib_sort", "recent");
    s_lib_sort = LS_RECENT;
    for (int i = 0; i < LS_N; i++) if (!strcmp(how, s_ls_vals[i])) s_lib_sort = i;
    if (s_lib_sort == LS_AUTHOR || s_lib_find[0]) {
        bool told = false;
        for (int i = 0; i < s_nbooks; i++) {
            if (s_authors && !strcmp(s_authors[i], "?") && !told) {
                draw_message("Books", "Looking up the authors...", "This happens only the first time.");
                show_full();
                told = true;
            }
            book_author(i);
            if (s_fatal != ESP_OK) return -1;
            hw_wdt_feed();
        }
    }
    if (s_lib_find[0]) {
        int k = 0;
        for (int i = 0; i < s_nbooks; i++) if (lib_match(i)) lib_swap(i, k++);
        s_nbooks = k;
    }
    books_progress(s_lib_sort == LS_RECENT);
    if (s_lib_sort != LS_RECENT) lib_order(s_lib_sort);
    return s_nbooks;
}
/* The library is shown as covers, 3 x 3 on a page, or as a list, 10 on a page (the "library" setting). The small covers
 * are made the first time their page is seen: the page comes up at once with plain ones, and they are filled in row by
 * row while it waits for input. */
static bool s_lib_cov;
#define LIB_Y0   (s_lib_cov ? 106 : 120)
#define LIB_IH   (s_lib_cov ? 350 : 96)
#define LIB_COLS (s_lib_cov ? 3 : 1)
#define LIB_PER  (s_lib_cov ? 9 : 10)
#define LIB_X0   18                        /* of the covers */
#define LIB_CW   216
#define THM_W    188
#define THM_H    262
static uint16_t s_lib_todo;                            /* covers still to be made for this page, one bit each */
static bool s_lib_nomake;                              /* making one failed for now: not again until Books is opened anew */
static int lib_at(int x, int y, int sel)                   /* the book under a finger, or -1 */
{
    const int r = (y - LIB_Y0) / LIB_IH, c = s_lib_cov ? (x < LIB_X0 ? 0 : (x - LIB_X0) / LIB_CW) : 0;
    const int i = sel / LIB_PER * LIB_PER + r * LIB_COLS + (c >= LIB_COLS ? LIB_COLS - 1 : c);
    return y >= LIB_Y0 && r < LIB_PER / LIB_COLS && i < s_nbooks ? i : -1;
}
static bool thm_path(int i, char *p, size_t sz)
{
    char t[300];
    if (!is_epub(s_books[i]) || !epub_text_path(s_books[i], t, sizeof(t))) return false;
    epub_side_path(t, ".thm", p, sz);
    return true;
}
static void lib_cover(int i, bool sel)
{
    const int k = i % LIB_PER, cx = LIB_X0 + k % 3 * LIB_CW, cy = LIB_Y0 + k / 3 * LIB_IH, x = cx + 14, y = cy + 14;
    char t[BOOK_NAME_MAX], p[300];
    fb_rect(cx, cy, LIB_CW, LIB_IH, sel ? L_LIGHT : L_WHITE);
    if (sel) fb_frame(cx, cy + 2, LIB_CW, LIB_IH - 4, 4, L_BLACK);
    book_title(s_books[i], t, sizeof(t));
    int at[4] = { x, y, THM_W, THM_H };
    struct stat st;
    const bool epub = thm_path(i, p, sizeof(p)), made = epub && !stat(p, &st);
    if (epub && !made && !s_lib_nomake) s_lib_todo |= (uint16_t)(1 << k); else s_lib_todo &= (uint16_t)~(1 << k);
    if (made && st.st_size > 8 && cover_put(p, x, y, THM_W, THM_H, false, at)) fb_frame(at[0], at[1], at[2], at[3], 1, L_BLACK);
    else {                                                 /* a plain cover with the title on it */
        at[0] = x; at[1] = y; at[2] = THM_W; at[3] = THM_H;
        fb_rect(x, y, THM_W, THM_H, L_WHITE);
        fb_frame(x, y, THM_W, THM_H, 2, L_BLACK);
        fb_frame(x + 7, y + 7, THM_W - 14, THM_H - 14, 1, L_DARK);
        tx_wrap(&font_b24, x + 18, y + 54, THM_W - 36, 32, 6, t, true);
    }
    const int pc = s_bpct[i];
    if (pc != PCT_NEW) {                                   /* how far, on the cover's lower corner */
        char v[16];
        if (pc == PCT_DONE) strlcpy(v, "Finished", sizeof(v)); else snprintf(v, sizeof(v), "%d%%", pc);
        const int w = font_width(&font_small, v) + 18, bx = at[0] + at[2] > x + w ? at[0] + at[2] - w : x;
        fb_rect(bx, y + THM_H - 36, w, 36, L_WHITE);
        fb_frame(bx, y + THM_H - 36, w, 36, 2, L_BLACK);
        font_text(&font_small, bx + 9, y + THM_H - 10, v, 3, 0);
    }
    if ((s_lib_sort == LS_AUTHOR || s_lib_find[0]) && *lib_author(i)) {
        font_text(&font_small, x, y + THM_H + 28, t, 3, THM_W);
        font_text(&font_small, x, y + THM_H + 56, lib_author(i), 2, THM_W);
    } else tx_wrap(&font_small, x, y + THM_H + 28, THM_W, 28, 2, t, true);
}
static void lib_item(int i, bool sel)
{
    if (s_lib_cov) { lib_cover(i, sel); return; }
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
    if ((s_lib_sort == LS_AUTHOR || s_lib_find[0]) && *lib_author(i)) {
        font_text(&font_body, 44, y + 38, t, 3, right - 44);
        font_text(&font_small, 44, y + 65, lib_author(i), 2, right - 44);
    } else font_text(&font_body, 44, y + 60, t, 3, right - 44);
}
#define LIB_BX 232                         /* the "Find / sort" button in the header */
#define LIB_BW 196
static void lib_draw(int sel)
{
    char h[24];
    snprintf(h, sizeof(h), s_nbooks > 0 && s_lib_find[0] ? "Found %d" : "Books", s_nbooks);
    draw_header(h);
    if (s_nbooks > 0 || s_lib_find[0]) {
        fb_frame(LIB_BX, 20, LIB_BW, 60, 3, L_BLACK);
        font_text_c(&font_small, LIB_BX + LIB_BW / 2, 59, "Find / sort", 3);
    }
    if (!s_nbooks && s_lib_find[0]) {
        char q[KB_LONG + 8];
        snprintf(q, sizeof(q), "\"%s\"", s_lib_find);
        font_text_c(&font_body, SCR_W / 2, 330, "No book has this in its title or author:", 3);
        tx_wrap(&font_title, 44, 420, SCR_W - 88, 56, 2, q, true);
        draw_footer("HOME: all books");
        return;
    }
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
    s_lib_todo = 0;
    for (int i = page * LIB_PER; i < s_nbooks && i < (page + 1) * LIB_PER; i++) lib_item(i, i == sel);
    char f[96];
    if (s_lib_todo) snprintf(f, sizeof(f), "Page %d of %d    Making the covers...", page + 1, (s_nbooks + LIB_PER - 1) / LIB_PER);
    else if (s_lib_find[0]) snprintf(f, sizeof(f), "Page %d of %d for \"%.20s\"    HOME: all books", page + 1, (s_nbooks + LIB_PER - 1) / LIB_PER, s_lib_find);
    else snprintf(f, sizeof(f), "Page %d of %d%s    Hold a book for more", page + 1, (s_nbooks + LIB_PER - 1) / LIB_PER, s_books_more ? " (first 120 books)" : "");
    draw_footer(f);
}
static bool lib_make(int sel)                              /* makes the page's next missing cover; true if its row is complete */
{
    int k = 0;
    while (!(s_lib_todo >> k & 1)) k++;
    const int i = sel / LIB_PER * LIB_PER + k;
    char p[300];
    s_busy = true;
    if (!thm_path(i, p, sizeof(p)) || !epub_thumb(s_books[i], p, THM_W, THM_H)) { s_lib_nomake = true; s_lib_todo = 0; }
    s_busy = false;
    s_lib_todo &= (uint16_t)~(1 << k);
    return !s_lib_todo || !(s_lib_todo >> (k / 3 * 3) & 7);
}
static int gb_menu(const char *const *rows, const char *const *subs, int n, int per, const char *title);     /* gutenberg.inc */
static bool lib_menu(void)                                 /* find and sort; true if the list must be made anew */
{
    static const char *const rows[] = { "Find a book", "Last read first", "By title", "By author", "Newest on the card first", NULL };
    const char *r[8], *s[8] = { "By words in its title or its author's name" };
    int n = 5;
    memcpy(r, rows, 5 * sizeof(r[0]));
    s[1 + s_lib_sort] = "Sorted like this now";
    r[n++] = s_lib_cov ? "Show a list" : "Show covers";
    if (s_lib_find[0]) r[n++] = "Show all books";
    const int k = gb_menu(r, s, n, 10, "Find / sort");
    if (k < 0 || s_fatal != ESP_OK) return false;
    if (k == 0) {
        char q[KB_LONG + 1];
        s_kb_ok = "Find";
        const bool go = edit_text_ex("Find a book", "Part of its title or its author's name.", s_lib_find, q, sizeof(q), true);
        s_kb_ok = "Save";
        if (go) strlcpy(s_lib_find, q, sizeof(s_lib_find));
        return go;
    }
    if (k == 6) { s_lib_find[0] = 0; return true; }
    if (k == 5) { cfg_set("library", s_lib_cov ? "list" : "covers"); s_lib_cov = !s_lib_cov; }
    else cfg_set("lib_sort", s_ls_vals[k - 1]);
    cfg_save();
    return true;
}
static void lib_run(void)
{
    s_lib_cov = strcmp(cfg_get("library", "covers"), "list") != 0;
    s_lib_nomake = false; s_lib_todo = 0;
    books_scan();
    if (s_fatal != ESP_OK) return;
    int sel = 0, row = -1;                                 /* the first row with new covers that aren't on the screen yet */
    lib_draw(sel);
    show_full();
    while (s_fatal == ESP_OK) {
        const event_t e = wait_event_hold(s_lib_todo ? 60 : -1);
        if (e.type == EV_TIMER && s_lib_todo) {
            const int r = s_lib_todo & 7 ? 0 : s_lib_todo & 0x38 ? 1 : 2;
            if (row < 0) row = r;
            if (!lib_make(sel)) continue;                  /* from here to lib_draw() the framebuffer holds nothing */
            if (s_fatal != ESP_OK) return;
            lib_draw(sel);
            const int y0 = LIB_Y0 + row * LIB_IH, y1 = s_lib_todo ? LIB_Y0 + (r + 1) * LIB_IH : SCR_H;
            if (pu_begin_all(0, y0, SCR_W, y1 - y0)) show_partial_now(); else show_full();
            row = -1;
            continue;
        }
        bool stale = row >= 0;                       /* interrupted within a row */
        row = -1;
        const bool all = s_lib_find[0] && (e.type == EV_HOME || (s_nbooks <= 0 && e.type == EV_SELECT)), menu = (s_nbooks > 0 || s_lib_find[0]) && e.type == EV_TAP && e.y < HDR_H && e.x < LIB_BX + LIB_BW + 10;
        if (all || menu) {
            if (all) s_lib_find[0] = 0;
            if (all || lib_menu()) { if (s_fatal == ESP_OK) books_scan(); sel = 0; }
            if (s_fatal != ESP_OK) return;
            lib_draw(sel);
            show_full();
            continue;
        }
        if (s_nbooks <= 0 && s_lib_find[0]) continue;
        if (e.type == EV_HOME || (s_nbooks <= 0 && e.type != EV_NONE)) return;
        int open = -1, to = sel;
        switch (e.type) {
        case EV_UP: to = (sel + s_nbooks - 1) % s_nbooks; break;
        case EV_DOWN: to = (sel + 1) % s_nbooks; break;
        case EV_NEXT: case EV_SWIPE_L: { const int np = (s_nbooks + LIB_PER - 1) / LIB_PER; to = (sel / LIB_PER + 1) % np * LIB_PER; break; }
        case EV_PREV: case EV_SWIPE_R: to = sel >= LIB_PER ? (sel / LIB_PER - 1) * LIB_PER : 0; break;
        case EV_SELECT: open = sel; break;
        case EV_TAP: {
            open = lib_at(e.x, e.y, sel);
            break;
        }
        case EV_HOLD: {
            const int i = lib_at(e.x, e.y, sel);
            if (i < 0) break;
            stale = false;                                 /* it is all redrawn after this */
            const int r = book_page(i);
            if (s_fatal != ESP_OK) return;
            to = sel = i;
            if (r == 'o') { open = i; break; }
            if (r == 'c') { books_scan(); if (s_fatal != ESP_OK) return; to = sel = i < s_nbooks ? i : s_nbooks > 0 ? s_nbooks - 1 : 0; }
            lib_draw(sel);
            show_full();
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
                if (s_lib_sort == LS_RECENT) { book_front(open); sel = 0; }
            }
            lib_draw(sel);
            show_full();
            continue;
        }
        if (to == sel && !stale) continue;
        if (!stale && to / LIB_PER == sel / LIB_PER) {     /* same page: partial update of the two rows, or covers */
            const int a = to < sel ? to % LIB_PER : sel % LIB_PER, b = to < sel ? sel % LIB_PER : to % LIB_PER;
            const int r0 = a / LIB_COLS, r1 = b / LIB_COLS, c0 = r0 == r1 ? a % LIB_COLS : 0, c1 = r0 == r1 ? b % LIB_COLS : LIB_COLS - 1;
            if (s_lib_cov) partial_prepare(LIB_X0 + c0 * LIB_CW, LIB_Y0 + r0 * LIB_IH, (c1 - c0 + 1) * LIB_CW, (r1 - r0 + 1) * LIB_IH);
            else partial_prepare(20, LIB_Y0 + a * LIB_IH, SCR_W - 40, (b - a + 1) * LIB_IH);
            if (s_lib_cov) { lib_item(sel, false); lib_item(to, true); sel = to; }      /* the others needn't be read again */
            else { sel = to; lib_draw(sel); }
            partial_show();
        } else {
            sel = to;
            lib_draw(sel);
            show_full();
        }
    }
}
static void app_books(void) { s_lib_find[0] = 0; lib_run(); }
