/*
 * Free books: browse and search Project Gutenberg over Wi-Fi and download a book's EPUB to /books.
 *
 * The lists come from Gutenberg's own OPDS catalogue (Atom XML, 25 books a page, under 60 KB, fast):
 *   popular:  https://www.gutenberg.org/ebooks/search.opds/?sort_order=downloads&start_index=N
 *   search:   https://www.gutenberg.org/ebooks/search.opds/?query=WORDS&start_index=N
 * Each <entry> gives <id>.../ebooks/NUMBER.opds</id>, <title> and <content> (the author). Entries whose id is
 * not a book number (search results start with "Authors" and "Subjects" links) are skipped. The feed is parsed
 * as it arrives, so it is never held in memory. (gutendex.com has a JSON API but did not answer in 40 s.)
 * The book itself is https://www.gutenberg.org/cache/epub/NUMBER/pgNUMBER.epub (no images), streamed to the card.
 *
 * Wi-Fi needs the framebuffer's RAM, so every fetch runs with the framebuffer given back and the panel showing
 * a "Fetching..." screen; the list is drawn after the radio is off again.
 */
#define GB_PER_FEED  25
#define GB_TITLE     120
#define GB_AUTHOR    64
#define GB_ROWS      8
#define GB_Y0        200
#define GB_IH        106
#define GB_BTN_Y     1060
#define GB_URL       "https://www.gutenberg.org"

typedef struct { int id; char title[GB_TITLE], author[GB_AUTHOR]; } gb_book_t;
static gb_book_t *s_gb;                                 /* GB_PER_FEED books of the current feed page */
static int s_gb_n;
static bool s_gb_more;

/* ---- streaming OPDS parser ---- */
typedef struct {
    bool in_tag, in_entry;
    char tag[96]; int tn;                                 /* start of the tag only; thumbnails make some tags huge */
    char text[160]; int xn;
    gb_book_t cur;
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
static void gb_tag(gb_parse_t *ps)
{
    ps->tag[ps->tn] = 0;
    ps->text[ps->xn] = 0;
    const char *t = ps->tag;
    if (!strncmp(t, "entry", 5) && (t[5] == 0 || t[5] == ' ')) { ps->in_entry = true; memset(&ps->cur, 0, sizeof(ps->cur)); }
    else if (!strcmp(t, "/entry")) {
        ps->in_entry = false;
        if (ps->cur.id > 0 && ps->cur.title[0] && s_gb_n < GB_PER_FEED) s_gb[s_gb_n++] = ps->cur;
    } else if (ps->in_entry && !strcmp(t, "/id")) {
        const char *m = strstr(ps->text, "/ebooks/");
        if (m) {
            char *end;
            const long id = strtol(m + 8, &end, 10);
            if (end != m + 8 && !strcmp(end, ".opds")) ps->cur.id = (int)id;
        }
    } else if (ps->in_entry && !strcmp(t, "/title")) {
        gb_unescape(ps->text); strlcpy(ps->cur.title, ps->text, GB_TITLE);
    } else if (ps->in_entry && !strcmp(t, "/content")) {
        gb_unescape(ps->text); strlcpy(ps->cur.author, ps->text, GB_AUTHOR);
    } else if (!ps->in_entry && !strncmp(t, "link ", 5) && strstr(t, "rel=\"next\"")) s_gb_more = true;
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
typedef struct { const char *query; int start; int status; const char *why; } gb_fetch_t;
typedef struct { int id; const char *path; FILE *f; long bytes; int status; const char *why; bool fail; } gb_dl_t;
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
    char q[160], url[320];
    gb_parse_t *ps = calloc(1, sizeof(*ps));
    if (!ps) { f->status = -1; return; }
    if (f->query && f->query[0]) {
        url_enc(f->query, q, sizeof(q));
        snprintf(url, sizeof(url), GB_URL "/ebooks/search.opds/?query=%s&start_index=%d", q, f->start);
    } else snprintf(url, sizeof(url), GB_URL "/ebooks/search.opds/?sort_order=downloads&start_index=%d", f->start);
    s_gb_n = 0; s_gb_more = false;
    f->status = http_get(url, gb_feed_data, ps);
    free(ps);
}
static void gb_do_download(void *a)
{
    gb_dl_t *dl = a;
    char url[160];
    snprintf(url, sizeof(url), GB_URL "/cache/epub/%d/pg%d.epub", dl->id, dl->id);
    dl->f = fopen(dl->path, "wb");
    if (!dl->f) { dl->fail = true; return; }
    dl->status = http_get(url, gb_dl_data, dl);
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
static void gb_draw_list(const char *what, int start, int page, int sel)
{
    draw_header("Free books");
    char s[160];
    snprintf(s, sizeof(s), "%s", what);
    font_text(&font_body, 30, 150, s, 2, SCR_W - 260);
    fb_frame(SCR_W - 220, 112, 190, 60, 3, L_BLACK);
    font_text_c(&font_body, SCR_W - 125, 152, "Search", 3);
    for (int r = 0; r < GB_ROWS; r++) {
        const int i = page * GB_ROWS + r;
        if (i >= s_gb_n) break;
        const int y = GB_Y0 + r * GB_IH;
        if (i == sel) { fb_rect(22, y + 4, SCR_W - 44, GB_IH - 8, L_LIGHT); fb_frame(22, y + 4, SCR_W - 44, GB_IH - 8, 3, L_BLACK); }
        font_text(&font_body, 44, y + 50, s_gb[i].title, 3, SCR_W - 88);
        font_text(&font_small, 46, y + 86, s_gb[i].author[0] ? s_gb[i].author : "Unknown author", 2, SCR_W - 92);
    }
    if (s_gb_n == 0) font_text_c(&font_body, SCR_W / 2, 500, "No books found", 3);
    const int first = start + page * GB_ROWS, last = start + (page * GB_ROWS + GB_ROWS < s_gb_n ? page * GB_ROWS + GB_ROWS : s_gb_n) - 1;
    const bool prev = start > 1 || page > 0, next = (page + 1) * GB_ROWS < s_gb_n || s_gb_more;
    if (prev) { fb_frame(30, GB_BTN_Y, 200, 70, 3, L_BLACK); font_text_c(&font_body, 130, GB_BTN_Y + 47, "< Back", 3); }
    if (next) { fb_frame(SCR_W - 230, GB_BTN_Y, 200, 70, 3, L_BLACK); font_text_c(&font_body, SCR_W - 130, GB_BTN_Y + 47, "More >", 3); }
    if (s_gb_n) { snprintf(s, sizeof(s), "%d-%d", first, last); font_text_c(&font_small, SCR_W / 2, GB_BTN_Y + 45, s, 2); }
    draw_footer("VOL: move   POWER or tap: choose   HOME: back");
}
static void gb_busy(const char *l1, const char *l2)
{
    draw_message("Free books", l1, l2);
    show_full();
}
/* file name for a download: "Title (pg1342).epub", plain ASCII, subtitle dropped */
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
    snprintf(out, n, "%s (pg%d).epub", k ? t : "Book", b->id);
}
/* Returns true when the book was opened (the caller redraws everything). */
static bool gb_book(const gb_book_t *b)
{
    char name[BOOK_NAME_MAX], path[300];
    gb_file_name(b, name, sizeof(name));
    snprintf(path, sizeof(path), "%s/%s", BOOKS_DIR, name);
    struct stat st;
    const bool have = stat(path, &st) == 0 && st.st_size > 0;
    const char *note = NULL;
    for (;;) {
        draw_header("Free books");
        gb_wrap(&font_title, 300, 64, b->title, 4);
        gb_wrap(&font_body, 580, 48, b->author[0] ? b->author : "Unknown author", 2);
        char s[64];
        snprintf(s, sizeof(s), "Project Gutenberg #%d", b->id);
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
            if (s_fatal != ESP_OK || e.type == EV_HOME || e.type == EV_PREV) return false;
            if (e.type == EV_TAP && e.y >= 990 && e.y < 1080) return false;
            if (e.type == EV_SELECT || (e.type == EV_TAP && e.y >= 880 && e.y < 970)) break;
        }
        if (stat(path, &st) != 0 || st.st_size == 0) {
            gb_busy("Downloading the book...", "This takes a few seconds");
            char tmp[300];
            snprintf(tmp, sizeof(tmp), "%s/download.part", BOOKS_DIR);
            gb_dl_t dl = { .id = b->id, .path = tmp };
            const char *why = NULL;
            gb_net(gb_do_download, &dl, &why);
            if (s_fatal != ESP_OK) return false;
            sdlog("gutenberg: book %d: status %d, %ld bytes%s", b->id, dl.status, dl.bytes, dl.fail ? ", write failed" : "");
            if (why || dl.fail || dl.status != 200 || dl.bytes < 1000) {
                unlink(tmp);
                note = why ? why : dl.status == 404 ? "This book has no EPUB to download" : dl.fail ? "Couldn't write to the SD card" : "Download failed: try again";
                continue;
            }
            unlink(path);
            if (rename(tmp, path) != 0) { unlink(tmp); note = "Couldn't save the book"; continue; }
        }
        app_read(name);
        return true;
    }
}
static void app_gutenberg(void)
{
    if (!s_gb) s_gb = calloc(GB_PER_FEED, sizeof(gb_book_t));
    if (!s_gb || sd_mount() != ESP_OK) { gb_busy("Needs the SD card", NULL); vTaskDelay(pdMS_TO_TICKS(2000)); return; }
    mkdir(BOOKS_DIR, 0775);
    char query[KB_LONG + 1] = "";
    int start = 1, page = 0, sel = 0;
    bool fetch = true, last_page = false;
    char what[KB_LONG + 32];
    while (s_fatal == ESP_OK) {
        if (fetch) {
            gb_busy(query[0] ? "Searching Project Gutenberg..." : "Fetching popular books...", "Connecting to Wi-Fi");
            gb_fetch_t f = { .query = query, .start = start };
            gb_net(gb_do_fetch, &f, &f.why);
            if (s_fatal != ESP_OK) return;
            sdlog("gutenberg: list from %d: status %d, %d books%s", start, f.status, s_gb_n, s_gb_more ? ", more" : "");
            if (f.why || f.status != 200) {
                gb_busy(f.why ? f.why : "Project Gutenberg didn't answer", "Press any key");
                wait_event(-1);
                if (start == 1) return;
                start = 1; query[0] = 0; continue;                  /* back to the first popular page */
            }
            fetch = false;
            page = last_page ? (s_gb_n - 1) / GB_ROWS : 0;
            if (page < 0) page = 0;
            sel = page * GB_ROWS;
            last_page = false;
        }
        if (query[0]) snprintf(what, sizeof(what), "Search: %s", query); else strcpy(what, "Most popular");
        gb_draw_list(what, start, page, sel);
        show_full();
        for (;;) {
            const event_t e = wait_event(-1);
            if (s_fatal != ESP_OK || e.type == EV_HOME) return;
            const int base = page * GB_ROWS, rows = s_gb_n - base < GB_ROWS ? s_gb_n - base : GB_ROWS;
            int go = 0, open = -1, to = sel;
            bool search = false;
            switch (e.type) {
            case EV_UP: if (rows > 0) to = base + (sel - base + rows - 1) % rows; break;
            case EV_DOWN: if (rows > 0) to = base + (sel - base + 1) % rows; break;
            case EV_SELECT: if (rows > 0) open = sel; break;
            case EV_NEXT: case EV_SWIPE_L: go = 1; break;
            case EV_PREV: case EV_SWIPE_R: go = -1; break;
            case EV_TAP:
                if (e.y >= 112 && e.y < 172 && e.x >= SCR_W - 220) search = true;
                else if (e.y >= GB_BTN_Y && e.y < GB_BTN_Y + 70) go = e.x < SCR_W / 2 ? -1 : 1;
                else if (e.y >= GB_Y0 && (e.y - GB_Y0) / GB_IH < rows) open = base + (e.y - GB_Y0) / GB_IH;
                break;
            default: break;
            }
            if (search) {
                char q[KB_LONG + 1];
                if (edit_text_ex("Search Project Gutenberg", "Title or author; empty = most popular", query, q, sizeof(q), true)) {
                    strlcpy(query, q, sizeof(query)); start = 1; fetch = true;
                }
                break;
            }
            if (open >= 0) { const gb_book_t b = s_gb[open]; sel = open; gb_book(&b); break; }
            if (go > 0) {
                if ((page + 1) * GB_ROWS < s_gb_n) { page++; sel = page * GB_ROWS; break; }
                if (s_gb_more) { start += GB_PER_FEED; fetch = true; break; }
                continue;
            }
            if (go < 0) {
                if (page > 0) { page--; sel = page * GB_ROWS; break; }
                if (start > 1) { start -= GB_PER_FEED; if (start < 1) start = 1; fetch = true; last_page = true; break; }
                continue;
            }
            if (to != sel) {
                const int a = (to < sel ? to : sel) - base, z = (to > sel ? to : sel) - base;
                partial_prepare(20, GB_Y0 + a * GB_IH, SCR_W - 40, (z - a + 1) * GB_IH);
                sel = to;
                gb_draw_list(what, start, page, sel);
                partial_show();
            }
        }
    }
}
