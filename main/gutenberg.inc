/*
 * Get books: Project Gutenberg (popular, newest, random, categories, search) and your own OPDS catalogue
 * (a Calibre content server, for example), over Wi-Fi. A book's EPUB is downloaded to /books and opened.
 *
 * Every list is an OPDS feed (Atom XML). Gutenberg's:
 *   https://www.gutenberg.org/ebooks/search.opds/?sort_order=downloads | release_date | random
 *   https://www.gutenberg.org/ebooks/search.opds/?query=WORDS
 *   https://www.gutenberg.org/ebooks/bookshelf/NUMBER.opds?sort_order=downloads     (categories)
 * 25 entries a page; the feed's <link rel="next"> gives the next page. A Gutenberg book entry has
 * <id>.../ebooks/NUMBER.opds</id>, <title> and <content> (the author); its EPUB (no images) is
 * https://www.gutenberg.org/cache/epub/NUMBER/pgNUMBER.epub. In other catalogues a book is an entry with an
 * acquisition link of type application/epub+zip, the author is <author><name>, and an entry with only an
 * Atom link is a folder (Calibre's "By author" and so on; also Gutenberg's "Authors" search results).
 * Feeds are parsed as they arrive, so they are never held in memory. (gutendex.com did not answer in 40 s;
 * Standard Ebooks' OPDS feed needs a paid login.)
 *
 * Wi-Fi needs the framebuffer's RAM, so every fetch runs with the framebuffer given back and the panel showing
 * a "Fetching..." screen; the list is drawn after the radio is off again.
 */
#define GB_PER_FEED  30
#define GB_TITLE     120
#define GB_AUTHOR    64
#define GB_HREF      240
#define GB_ROWS      8
#define GB_Y0        200
#define GB_IH        106
#define GB_BTN_Y     1060
#define GB_URL       "https://www.gutenberg.org"
#define GB_BACK_MAX  12

typedef struct { int id; bool folder; char title[GB_TITLE], author[GB_AUTHOR], href[GB_HREF]; } gb_book_t;
static gb_book_t *s_gb;                                 /* the entries of the current feed page */
static int s_gb_n;
static char s_gb_next[GB_HREF];                         /* the feed's next page, resolved, or "" */
static const char *s_gb_base;                           /* URL of the feed being parsed, for relative links */

static bool s_gb_feed;                                  /* it was a feed, not some web page */
static int s_gb_skip;                                   /* its entries with no EPUB */

/* ---- URLs ---- */
/* the user's catalogue as typed: "192.168.1.20:8080", with or without http://, is Calibre's web page; its catalogue is /opds */
static void gb_mine(const char *a, char *out, size_t n)
{
    const char *host = strstr(a, "://");
    host = host ? host + 3 : a;
    const char *path = strchr(host, '/');
    const bool bare = !path || !path[1];
    snprintf(out, n, "%s%.*s%s", host == a ? "http://" : "", (int)(bare && path ? path - a : (long)strlen(a)), a, bare ? "/opds" : "");
}
static void gb_resolve(const char *base, const char *href, char *out, size_t n)
{
    if (!strncmp(href, "http://", 7) || !strncmp(href, "https://", 8)) { strlcpy(out, href, n); return; }
    const char *host = strstr(base, "://");
    host = host ? host + 3 : base;
    const char *path = strchr(host, '/');
    if (href[0] == '/') { snprintf(out, n, "%.*s%s", (int)(path ? path - base : (long)strlen(base)), base, href); return; }
    if (!path) { snprintf(out, n, "%s/%s", base, href); return; }   /* base is just a host */
    const char *q = strchr(base, '?');                     /* relative: against the base's folder */
    const char *sl = q ? q : base + strlen(base);
    while (sl > path && sl[-1] != '/') sl--;
    snprintf(out, n, "%.*s%s", (int)(sl - base), base, href);
}

/* ---- streaming OPDS parser ---- */
typedef struct {
    bool in_tag, in_entry, in_author;
    char tag[512]; int tn;                                /* long enough for a link's rel, type and href */
    char text[160]; int xn;
    gb_book_t cur;
    char epub[GB_HREF], nav[GB_HREF];
} gb_parse_t;
static void gb_unescape(char *s)
{
    char *o = s;
    for (const char *p = s; *p; ) {
        if (*p == '&') {
            static const struct { const char *e; char c; } ents[] = { { "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' }, { "&quot;", '"' }, { "&apos;", '\'' }, { "&#39;", '\'' } };
            bool done = false;
            for (size_t k = 0; k < sizeof(ents) / sizeof(ents[0]) && !done; k++)
                if (!strncmp(p, ents[k].e, strlen(ents[k].e))) { *o++ = ents[k].c; p += strlen(ents[k].e); done = true; }
            if (done) continue;
        }
        *o++ = (*p == '\n' || *p == '\r' || *p == '\t') ? ' ' : *p;
        p++;
    }
    *o = 0;
}
static bool gb_attr(const char *tag, const char *key, char *out, size_t n)   /* key="value", unescaped */
{
    char k[24];
    snprintf(k, sizeof(k), " %s=\"", key);
    const char *p = strstr(tag, k);
    if (!p) return false;
    p += strlen(k);
    const char *e = strchr(p, '"');
    if (!e) return false;                                 /* cut off: the tag was too long */
    snprintf(out, n, "%.*s", (int)(e - p), p);
    gb_unescape(out);
    return true;
}
static void gb_link(gb_parse_t *ps, const char *t)
{
    char rel[96] = "", type[96] = "", href[GB_HREF];
    if (!gb_attr(t, "href", href, sizeof(href)) || !strncmp(href, "data:", 5)) return;
    gb_attr(t, "rel", rel, sizeof(rel));
    gb_attr(t, "type", type, sizeof(type));
    if (!ps->in_entry) {
        if (!strcmp(rel, "next")) gb_resolve(s_gb_base, href, s_gb_next, sizeof(s_gb_next));
        return;
    }
    if (strstr(rel, "acquisition") && strstr(type, "epub")) { if (!ps->epub[0]) strlcpy(ps->epub, href, sizeof(ps->epub)); }
    else if (strstr(type, "atom+xml") && !ps->nav[0]) strlcpy(ps->nav, href, sizeof(ps->nav));
}
static void gb_tag(gb_parse_t *ps)
{
    ps->tag[ps->tn] = 0;
    ps->text[ps->xn] = 0;
    const char *t = ps->tag;
    if (!strncmp(t, "feed", 4)) s_gb_feed = true;
    if (!strncmp(t, "entry", 5) && (t[5] == 0 || t[5] == ' ')) {
        ps->in_entry = true; memset(&ps->cur, 0, sizeof(ps->cur)); ps->epub[0] = ps->nav[0] = 0;
    } else if (!strcmp(t, "/entry")) {
        ps->in_entry = false;
        gb_book_t *b = &ps->cur;
        if (b->title[0] && s_gb_n < GB_PER_FEED) {
            if (b->id > 0) b->href[0] = 0;                 /* Gutenberg: the EPUB comes from the number */
            else if (ps->epub[0]) gb_resolve(s_gb_base, ps->epub, b->href, sizeof(b->href));
            else if (ps->nav[0] && !strstr(s_gb_base, "gutenberg.org")) { b->folder = true;   /* Gutenberg's "Authors"/"Subjects" links are 404 */ gb_resolve(s_gb_base, ps->nav, b->href, sizeof(b->href)); }
            else { s_gb_skip++; return; }                  /* nothing to download or open */
            s_gb[s_gb_n++] = *b;
        }
    } else if (ps->in_entry && !strcmp(t, "/id")) {
        const char *m = strstr(ps->text, "gutenberg.org/ebooks/");
        if (m) {
            char *end;
            const long id = strtol(m + 21, &end, 10);
            if (end != m + 21 && !strcmp(end, ".opds")) ps->cur.id = (int)id;
        }
    } else if (ps->in_entry && !strcmp(t, "/title")) {
        gb_unescape(ps->text); strlcpy(ps->cur.title, ps->text, GB_TITLE);
    } else if (ps->in_entry && !strcmp(t, "/content") && ps->cur.id > 0) {      /* Gutenberg puts the author here */
        gb_unescape(ps->text); strlcpy(ps->cur.author, ps->text, GB_AUTHOR);
    } else if (ps->in_entry && !strncmp(t, "author", 6) && (t[6] == 0 || t[6] == ' ')) ps->in_author = true;
    else if (!strcmp(t, "/author")) ps->in_author = false;
    else if (ps->in_author && !strcmp(t, "/name") && !ps->cur.author[0]) {
        gb_unescape(ps->text); strlcpy(ps->cur.author, ps->text, GB_AUTHOR);
    } else if (!strncmp(t, "link ", 5)) gb_link(ps, t);
    ps->xn = 0;
}
static void gb_feed_data(void *ctx, const char *d, int n)
{
    gb_parse_t *ps = ctx;
    for (int i = 0; i < n; i++) {
        const char c = d[i];
        if (ps->in_tag) {
            if (c == '>') { ps->in_tag = false; gb_tag(ps); }
            else if (ps->tn < (int)sizeof(ps->tag) - 1) ps->tag[ps->tn++] = c;
        } else if (c == '<') { ps->in_tag = true; ps->tn = 0; }
        else if (ps->xn < (int)sizeof(ps->text) - 1) ps->text[ps->xn++] = c;
    }
}

/* ---- network ---- */
typedef struct { const char *url; int status; const char *why; } gb_fetch_t;
typedef struct { const char *url, *path; FILE *f; long bytes; int status; const char *why; bool fail; } gb_dl_t;
static void gb_dl_data(void *ctx, const char *d, int n)
{
    gb_dl_t *dl = ctx;
    if (dl->fail) return;
    if (fwrite(d, 1, n, dl->f) != (size_t)n) dl->fail = true;
    dl->bytes += n;
}
static void url_enc(const char *s, char *o, size_t n)
{
    size_t k = 0;
    for (; *s && k + 4 < n; s++) {
        const unsigned char c = (unsigned char)*s;
        if (isalnum(c) || c == '-' || c == '_' || c == '.') o[k++] = c;
        else if (c == ' ') o[k++] = '+';
        else k += snprintf(o + k, n - k, "%%%02X", c);
    }
    o[k] = 0;
}
/* fn runs while Wi-Fi is connected; why is set when it can't connect */
static void gb_net(void (*fn)(void *), void *arg, const char **why)
{
    hw_wdt_stop();
    fb_give();
    if (wifi_on(why) == ESP_OK) { *why = NULL; fn(arg); }
    wifi_off();
    if (s_fatal == ESP_OK) s_fatal = fb_take();
    hw_wdt_start(4000);
}
static void gb_do_fetch(void *a)
{
    gb_fetch_t *f = a;
    gb_parse_t *ps = calloc(1, sizeof(*ps));
    if (!ps) { f->status = -1; return; }
    s_gb_n = s_gb_skip = 0; s_gb_feed = false; s_gb_next[0] = 0; s_gb_base = f->url;
    f->status = http_get(f->url, gb_feed_data, ps);
    free(ps);
}
static void gb_do_download(void *a)
{
    gb_dl_t *dl = a;
    dl->f = fopen(dl->path, "wb");
    if (!dl->f) { dl->fail = true; return; }
    dl->status = http_get(dl->url, gb_dl_data, dl);
    if (fclose(dl->f) != 0) dl->fail = true;
}

/* ---- screens ---- */
static void gb_wrap(const font_t *f, int y, int line_h, const char *s, int max_lines)
{
    char line[GB_TITLE + 8];
    const char *p = s;
    for (int ln = 0; *p && ln < max_lines; ln++) {
        while (*p == ' ') p++;
        size_t n = strlen(p), fit = n;
        if (font_width_n(f, p, n) > SCR_W - 100) {
            fit = 0;
            for (size_t k = 1; k <= n; k++) {
                if (p[k] != ' ' && p[k] != 0) continue;
                if (font_width_n(f, p, k) > SCR_W - 100) break;
                fit = k;
            }
            if (!fit) fit = n;                              /* one very long word: let font_text cut it */
        }
        snprintf(line, sizeof(line), "%.*s", (int)fit, p);
        font_text_c(f, SCR_W / 2, y + ln * line_h, line, 3);
        p += fit;
    }
}
static void gb_busy(const char *l1, const char *l2)
{
    draw_message("Get books", l1, l2);
    show_full();
}
static void gb_draw_list(const char *what, int first_no, int page, int sel, bool prev_feed)
{
    draw_header("Get books");
    font_text(&font_body, 30, 150, what, 2, SCR_W - 60);
    for (int r = 0; r < GB_ROWS; r++) {
        const int i = page * GB_ROWS + r;
        if (i >= s_gb_n) break;
        const int y = GB_Y0 + r * GB_IH;
        if (i == sel) { fb_rect(22, y + 4, SCR_W - 44, GB_IH - 8, L_LIGHT); fb_frame(22, y + 4, SCR_W - 44, GB_IH - 8, 3, L_BLACK); }
        const gb_book_t *b = &s_gb[i];
        font_text(&font_body, 44, y + 50, b->title, 3, SCR_W - 88 - (b->folder ? 40 : 0));
        if (b->folder) font_text_r(&font_title, SCR_W - 44, y + 58, ">", 3);
        font_text(&font_small, 46, y + 86, b->folder ? "Open this list" : b->author[0] ? b->author : "Unknown author", 2, SCR_W - 92);
    }
    if (s_gb_n == 0) font_text_c(&font_body, SCR_W / 2, 500, s_gb_skip ? "No EPUB books here" : "Nothing found", 3);
    const int last = page * GB_ROWS + GB_ROWS < s_gb_n ? page * GB_ROWS + GB_ROWS : s_gb_n;
    const bool prev = prev_feed || page > 0, next = last < s_gb_n || s_gb_next[0];
    if (prev) { fb_frame(30, GB_BTN_Y, 200, 70, 3, L_BLACK); font_text_c(&font_body, 130, GB_BTN_Y + 47, "< Back", 3); }
    if (next) { fb_frame(SCR_W - 230, GB_BTN_Y, 200, 70, 3, L_BLACK); font_text_c(&font_body, SCR_W - 130, GB_BTN_Y + 47, "More >", 3); }
    char s[32];
    if (s_gb_n) { snprintf(s, sizeof(s), "%d-%d", first_no + page * GB_ROWS, first_no + last - 1); font_text_c(&font_small, SCR_W / 2, GB_BTN_Y + 45, s, 2); }
    draw_footer("VOL: move   POWER or tap: choose   HOME: back");
}
/* download file name: "Title (pg1342).epub" for Gutenberg, "Title.epub" otherwise; plain ASCII, subtitle dropped */
static void gb_file_name(const gb_book_t *b, char *out, size_t n)
{
    char t[64];
    size_t k = 0;
    for (const char *p = b->title; *p && k < 48; p++) {
        const unsigned char c = (unsigned char)*p;
        if (c == ';' || c == ':' || c == '(') break;
        if (isalnum(c) || c == ' ' || c == '\'' || c == '-' || c == ',' || c == '.' || c == '&') {
            if (c == ' ' && (k == 0 || t[k - 1] == ' ')) continue;
            t[k++] = (char)c;
        }
    }
    while (k && (t[k - 1] == ' ' || t[k - 1] == ',' || t[k - 1] == '.')) k--;
    t[k] = 0;
    if (b->id > 0) snprintf(out, n, "%s (pg%d).epub", k ? t : "Book", b->id);
    else snprintf(out, n, "%s.epub", k ? t : "Book");
}
static void gb_book(const gb_book_t *b)
{
    char name[BOOK_NAME_MAX], path[300], url[GB_HREF];
    gb_file_name(b, name, sizeof(name));
    snprintf(path, sizeof(path), "%s/%s", BOOKS_DIR, name);
    if (b->id > 0) snprintf(url, sizeof(url), GB_URL "/cache/epub/%d/pg%d.epub", b->id, b->id);
    else strlcpy(url, b->href, sizeof(url));
    struct stat st;
    const bool have = stat(path, &st) == 0 && st.st_size > 0;
    const char *note = NULL;
    for (;;) {
        draw_header("Get books");
        gb_wrap(&font_title, 300, 64, b->title, 4);
        gb_wrap(&font_body, 580, 48, b->author[0] ? b->author : "Unknown author", 2);
        char s[64];
        if (b->id > 0) snprintf(s, sizeof(s), "Project Gutenberg #%d", b->id); else strlcpy(s, "From your library", sizeof(s));
        font_text_c(&font_small, SCR_W / 2, 700, s, 2);
        if (note) font_text_c(&font_body, SCR_W / 2, 800, note, 3);
        fb_rect(60, 880, SCR_W - 120, 90, L_LIGHT); fb_frame(60, 880, SCR_W - 120, 90, 3, L_BLACK);
        font_text_c(&font_title, SCR_W / 2, 940, have ? "Read it (on the card)" : "Download and read", 3);
        fb_frame(60, 990, SCR_W - 120, 90, 3, L_BLACK);
        font_text_c(&font_title, SCR_W / 2, 1050, "Back", 3);
        draw_footer("POWER: download and read   HOME: back");
        show_full();
        for (;;) {
            const event_t e = wait_event(-1);
            if (s_fatal != ESP_OK || e.type == EV_HOME || e.type == EV_PREV) return;
            if (e.type == EV_TAP && e.y >= 990 && e.y < 1080) return;
            if (e.type == EV_SELECT || (e.type == EV_TAP && e.y >= 880 && e.y < 970)) break;
        }
        if (stat(path, &st) != 0 || st.st_size == 0) {
            gb_busy("Downloading the book...", "This takes a few seconds");
            char tmp[300];
            snprintf(tmp, sizeof(tmp), "%s/download.part", BOOKS_DIR);
            gb_dl_t dl = { .url = url, .path = tmp };
            const char *why = NULL;
            gb_net(gb_do_download, &dl, &why);
            if (s_fatal != ESP_OK) return;
            sdlog("free books: download %d: status %d, %ld bytes%s", b->id, dl.status, dl.bytes, dl.fail ? ", write failed" : "");
            if (why || dl.fail || dl.status != 200 || dl.bytes < 1000) {
                unlink(tmp);
                note = why ? why : dl.status == 404 ? "This book has no EPUB to download" : dl.status == 401 ? "The library asks for a password"
                     : dl.fail ? "Couldn't write to the SD card" : "Download failed: try again";
                continue;
            }
            unlink(path);
            if (rename(tmp, path) != 0) { unlink(tmp); note = "Couldn't save the book"; continue; }
        }
        free(s_gb);                                        /* the book needs the RAM; the list waits on the card */
        s_gb = NULL;
        app_read(name);
        s_gb = calloc(GB_PER_FEED, sizeof(gb_book_t));
        if (!s_gb) s_fatal = ESP_ERR_NO_MEM;
        return;
    }
}
/* While a book or a folder is open, the list waits on the card (no RAM to spare, and no refetch over Wi-Fi). */
#define GB_SAVE CUSTOM_DIR "/freebooks%d.tmp"
static bool gb_save(int depth, bool load)
{
    char p[64];
    snprintf(p, sizeof(p), GB_SAVE, depth);
    FILE *f = fopen(p, load ? "rb" : "wb");
    if (!f) return false;
    bool ok;
    if (load) ok = fread(&s_gb_n, sizeof(s_gb_n), 1, f) == 1 && s_gb_n >= 0 && s_gb_n <= GB_PER_FEED
                   && fread(s_gb_next, sizeof(s_gb_next), 1, f) == 1 && fread(s_gb, sizeof(gb_book_t), s_gb_n, f) == (size_t)s_gb_n;
    else ok = fwrite(&s_gb_n, sizeof(s_gb_n), 1, f) == 1 && fwrite(s_gb_next, sizeof(s_gb_next), 1, f) == 1
              && fwrite(s_gb, sizeof(gb_book_t), s_gb_n, f) == (size_t)s_gb_n;
    ok = fclose(f) == 0 && ok;
    if (load) unlink(p);
    return ok;
}
/* Browses one feed: its pages (following rel="next"), books and folders. Returns when HOME or Back leaves it. */
static void gb_list(const char *url0, const char *what, int depth)
{
    typedef struct { char url[GB_HREF]; int first; } gb_back_t;
    gb_back_t *back = malloc(GB_BACK_MAX * sizeof(gb_back_t));     /* earlier pages of this feed, for < Back */
    if (!back) return;
    char url[GB_HREF];
    strlcpy(url, url0, sizeof(url));
    int nback = 0, first_no = 1, page = 0, sel = 0;
    bool fetch = true, to_last = false;
    while (s_fatal == ESP_OK) {
        if (fetch) {
            gb_busy("Fetching the list...", "Connecting to Wi-Fi");
            gb_fetch_t f = { .url = url };
            gb_net(gb_do_fetch, &f, &f.why);
            if (s_fatal != ESP_OK) break;
            sdlog("free books: %s: status %d, %d entries%s", url, f.status, s_gb_n, s_gb_next[0] ? ", more" : "");
            if (f.why || f.status != 200) {
                gb_busy(f.why ? f.why : f.status == 401 ? "The library asks for a password" : "The catalogue didn't answer", "Press any key");
                wait_event(-1);
                break;
            }
            if (!s_gb_feed) { gb_busy("There's no book catalogue at this address", "Press any key"); wait_event(-1); break; }
            fetch = false;
            page = to_last && s_gb_n ? (s_gb_n - 1) / GB_ROWS : 0;
            sel = page * GB_ROWS;
            to_last = false;
        }
        gb_draw_list(what, first_no, page, sel, nback > 0);
        show_full();
        for (;;) {
            const event_t e = wait_event(-1);
            if (s_fatal != ESP_OK || e.type == EV_HOME) { free(back); return; }
            const int base = page * GB_ROWS, rows = s_gb_n - base < GB_ROWS ? s_gb_n - base : GB_ROWS;
            int go = 0, open = -1, to = sel;
            switch (e.type) {
            case EV_UP: if (rows > 0) to = base + (sel - base + rows - 1) % rows; break;
            case EV_DOWN: if (rows > 0) to = base + (sel - base + 1) % rows; break;
            case EV_SELECT: if (rows > 0) open = sel; break;
            case EV_NEXT: case EV_SWIPE_L: go = 1; break;
            case EV_PREV: case EV_SWIPE_R: go = -1; break;
            case EV_TAP:
                if (e.y >= GB_BTN_Y && e.y < GB_BTN_Y + 70) go = e.x < SCR_W / 2 ? -1 : 1;
                else if (e.y >= GB_Y0 && (e.y - GB_Y0) / GB_IH < rows) open = base + (e.y - GB_Y0) / GB_IH;
                break;
            default: break;
            }
            if (open >= 0) {
                const gb_book_t b = s_gb[open];
                sel = open;
                const bool saved = gb_save(depth, false);
                if (b.folder) gb_list(b.href, b.title, depth + 1); else gb_book(&b);
                if (s_fatal != ESP_OK) { free(back); return; }
                if (!saved || !gb_save(depth, true)) fetch = true;   /* the list back as it was, or fetched again */
                break;
            }
            if (go > 0) {
                if ((page + 1) * GB_ROWS < s_gb_n) { page++; sel = page * GB_ROWS; break; }
                if (s_gb_next[0]) {
                    if (nback == GB_BACK_MAX) { memmove(&back[0], &back[1], sizeof(back[0]) * (GB_BACK_MAX - 1)); nback--; }
                    strlcpy(back[nback].url, url, GB_HREF);
                    back[nback++].first = first_no;
                    first_no += s_gb_n;
                    strlcpy(url, s_gb_next, sizeof(url));
                    fetch = true;
                    break;
                }
                continue;
            }
            if (go < 0) {
                if (page > 0) { page--; sel = page * GB_ROWS; break; }
                if (nback > 0) { nback--; strlcpy(url, back[nback].url, sizeof(url)); first_no = back[nback].first; fetch = true; to_last = true; break; }
                free(back);
                return;                                    /* Back on the first page leaves the list */
            }
            if (to != sel) {
                const int a = (to < sel ? to : sel) - base, z = (to > sel ? to : sel) - base;
                partial_prepare(20, GB_Y0 + a * GB_IH, SCR_W - 40, (z - a + 1) * GB_IH);
                sel = to;
                gb_draw_list(what, first_no, page, sel, nback > 0);
                partial_show();
            }
        }
    }
    free(back);
}

/* ---- the first screen: where to look ---- */
static const struct { const char *name; int shelf; } s_shelves[] = {
    { "Adventure", 82 }, { "Biographies", 16 }, { "Children's fiction", 18 }, { "Classical antiquity", 24 },
    { "Crime fiction", 28 }, { "Detective fiction", 30 }, { "Fantasy", 36 }, { "General fiction", 411 },
    { "Gothic fiction", 39 }, { "Harvard Classics", 40 }, { "Historical fiction", 41 }, { "Horror", 42 },
    { "Humor", 44 }, { "Mystery fiction", 51 }, { "Mythology", 52 }, { "Philosophy", 57 }, { "Plays", 59 },
    { "Poetry", 60 }, { "Romantic fiction", 412 }, { "Science", 106 }, { "Science fiction", 68 },
    { "Short stories", 69 }, { "Travel", 75 }, { "Western", 77 },
};
#define GB_NSHELF ((int)(sizeof(s_shelves) / sizeof(s_shelves[0])))
enum { GS_PHONE, GS_POPULAR, GS_NEWEST, GS_RANDOM, GS_SHELVES, GS_SEARCH, GS_MINE, GS_MINE_SET, GS_N };
#define GS_Y0 130
#define GS_IH 104
static void gb_draw_menu(const char *const *rows, const char *const *subs, int n, int sel, const char *title, const char *foot)
{
    draw_header(title);
    for (int i = 0; i < n; i++) {
        const int y = GS_Y0 + i * GS_IH;
        if (i == sel) { fb_rect(22, y + 4, SCR_W - 44, GS_IH - 8, L_LIGHT); fb_frame(22, y + 4, SCR_W - 44, GS_IH - 8, 3, L_BLACK); }
        font_text(&font_title, 50, y + (subs ? 52 : 66), rows[i], 3, SCR_W - 100);
        if (subs && subs[i]) font_text(&font_small, 52, y + 86, subs[i], 2, SCR_W - 100);
    }
    draw_footer(foot);
}
/* a vertical menu; returns the row chosen or -1 */
static int gb_menu(const char *const *rows, const char *const *subs, int n, int per, const char *title)
{
    int sel = 0;
    bool full = true;
    while (s_fatal == ESP_OK) {
        const int page = sel / per, base = page * per, cnt = n - base < per ? n - base : per;
        char foot[64];
        if (n > per) snprintf(foot, sizeof(foot), "Page %d of %d    VOL: move   POWER: choose", page + 1, (n + per - 1) / per);
        else strlcpy(foot, "VOL: move    POWER or tap: choose    HOME: back", sizeof(foot));
        if (full) { gb_draw_menu(rows + base, subs ? subs + base : NULL, cnt, sel - base, title, foot); show_full(); full = false; }
        const event_t e = wait_event(-1);
        if (e.type == EV_HOME) return -1;
        int to = sel;
        if (e.type == EV_UP) to = (sel + n - 1) % n;
        else if (e.type == EV_DOWN) to = (sel + 1) % n;
        else if (e.type == EV_SELECT) return sel;
        else if (e.type == EV_NEXT || e.type == EV_SWIPE_L) to = base + per < n ? base + per : 0;
        else if (e.type == EV_PREV || e.type == EV_SWIPE_R) to = base >= per ? base - per : ((n - 1) / per) * per;
        else if (e.type == EV_TAP && e.y >= GS_Y0 && (e.y - GS_Y0) / GS_IH < cnt) return base + (e.y - GS_Y0) / GS_IH;
        if (to == sel) continue;
        if (to / per != page) { sel = to; full = true; continue; }
        const int a = (to < sel ? to : sel) - base, z = (to > sel ? to : sel) - base;
        partial_prepare(20, GS_Y0 + a * GS_IH, SCR_W - 40, (z - a + 1) * GS_IH);
        sel = to;
        gb_draw_menu(rows + base, subs ? subs + base : NULL, cnt, sel - base, title, foot);
        partial_show();
    }
    return -1;
}
static void app_gutenberg(void)
{
    if (!s_gb) s_gb = calloc(GB_PER_FEED, sizeof(gb_book_t));
    if (!s_gb || sd_mount() != ESP_OK) { gb_busy("Needs the SD card", NULL); vTaskDelay(pdMS_TO_TICKS(2000)); return; }
    mkdir(BOOKS_DIR, 0775);
    static char url[GB_HREF], what[KB_LONG + 32];
    while (s_fatal == ESP_OK) {
        const char *mine = cfg_get("opds_url", "");
        static const char *const rows[GS_N] = { "From your phone", "Most popular", "Newest", "Random", "Categories", "Search", "My library", "My library's address" };
        const char *subs[GS_N] = { "Send books, notes, pictures and flashcards", "Project Gutenberg's most downloaded", "Most recently added to Gutenberg", "A different selection every time",
                                   "Adventure, mystery, science fiction, poetry...", "Find a title or author on Gutenberg",
                                   mine[0] ? "Your own OPDS catalogue (Calibre and others)" : "Set its address first (next row)",
                                   mine[0] ? mine : "For example 192.168.1.20:8080" };
        const int c = gb_menu(rows, subs, GS_N, GS_N, "Get books");
        if (c < 0) return;
        switch (c) {
        case GS_PHONE: free(s_gb); s_gb = NULL; app_phone(); s_gb = calloc(GB_PER_FEED, sizeof(gb_book_t)); if (!s_gb) s_fatal = ESP_ERR_NO_MEM; break;
        case GS_POPULAR: gb_list(GB_URL "/ebooks/search.opds/?sort_order=downloads", "Most popular", 0); break;
        case GS_NEWEST: gb_list(GB_URL "/ebooks/search.opds/?sort_order=release_date", "Newest", 0); break;
        case GS_RANDOM: gb_list(GB_URL "/ebooks/search.opds/?sort_order=random", "Random", 0); break;
        case GS_SHELVES: {
            const char *names[GB_NSHELF];
            for (int i = 0; i < GB_NSHELF; i++) names[i] = s_shelves[i].name;
            const int k = gb_menu(names, NULL, GB_NSHELF, 9, "Categories");
            if (k < 0) break;
            snprintf(url, sizeof(url), GB_URL "/ebooks/bookshelf/%d.opds?sort_order=downloads", s_shelves[k].shelf);
            gb_list(url, s_shelves[k].name, 0);
            break;
        }
        case GS_SEARCH: {
            char q[KB_LONG + 1], qe[160];
            s_kb_ok = "Search";
            const bool go = edit_text_ex("Search Project Gutenberg", "A title or an author", "", q, sizeof(q), true);
            s_kb_ok = "Save";
            if (!go || !q[0]) break;
            url_enc(q, qe, sizeof(qe));
            snprintf(url, sizeof(url), GB_URL "/ebooks/search.opds/?query=%s", qe);
            snprintf(what, sizeof(what), "Search: %s", q);
            gb_list(url, what, 0);
            break;
        }
        case GS_MINE:
            if (!mine[0]) { gb_busy("No library address yet", "Set it in the next row"); vTaskDelay(pdMS_TO_TICKS(2000)); break; }
            gb_mine(mine, url, sizeof(url));
            gb_list(url, "My library", 0);
            break;
        case GS_MINE_SET: {
            char a[KB_LONG + 1];
            if (edit_text_ex("My library's address", "For Calibre, what its server shows, e.g. 192.168.1.20:8080", mine, a, sizeof(a), true)) {
                cfg_set("opds_url", a);
                cfg_save();
            }
            break;
        }
        }
    }
}
