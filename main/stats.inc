/*
 * Reading stats: how long and how far each book has been read, time per day, and from the speed the time left.
 * Included by reader.inc. Kept in custom/stats.txt, tab-separated:
 *   day   2026-12-24  seconds  pages
 *   book  seconds  pages  timed-seconds  timed-bytes  file name          ("all" = every book together)
 * Only pages read at a believable pace (4 s to 3 min, one after the other) count towards the speed.
 */
#define STATS_PATH CUSTOM_DIR "/stats.txt"
#define ST_DAYS 14
typedef struct { long secs, pages, tsecs, bytes; } rstat_t;
static rstat_t s_rs_new, s_rs_book, s_rs_all;          /* not saved yet; this book's and all books', without those */
static int64_t s_rs_t;                                 /* when the page came up */

static void rs_add(rstat_t *a, const rstat_t *b) { a->secs += b->secs; a->pages += b->pages; a->tsecs += b->tsecs; a->bytes += b->bytes; }
static bool rs_line(char *line, rstat_t *r, char **name)   /* a "book" line */
{
    int at = 0;
    if (sscanf(line, "book\t%ld\t%ld\t%ld\t%ld\t%n", &r->secs, &r->pages, &r->tsecs, &r->bytes, &at) < 4 || !at) return false;
    line[strcspn(line, "\r\n")] = 0;
    *name = line + at;
    return true;
}
static void rs_load(const char *name)
{
    memset(&s_rs_new, 0, sizeof(s_rs_new)); memset(&s_rs_book, 0, sizeof(s_rs_book)); memset(&s_rs_all, 0, sizeof(s_rs_all));
    s_rs_t = esp_timer_get_time();
    FILE *f = fopen(STATS_PATH, "r");
    if (!f) return;
    char line[BOOK_NAME_MAX + 80], *nm;
    rstat_t r;
    while (fgets(line, sizeof(line), f))
        if (rs_line(line, &r, &nm)) { if (!strcmp(nm, name)) s_rs_book = r; else if (!strcmp(nm, "all")) s_rs_all = r; }
    fclose(f);
}
static void rs_today(char *d, size_t n)
{
    d[0] = 0;
    if (!s_time_valid) return;
    const time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    strftime(d, n, "%Y-%m-%d", &t);
}
static void rs_save(const char *name)
{
    if (!s_rs_new.secs && !s_rs_new.pages) return;
    char line[BOOK_NAME_MAX + 80], day[16], d[16], *nm;
    rstat_t r;
    long ds = 0, dp = 0;
    rs_today(day, sizeof(day));
    FILE *in = fopen(STATS_PATH, "r"), *out = fopen(STATS_PATH ".tmp", "w");
    if (!out) { if (in) fclose(in); return; }
    while (in && fgets(line, sizeof(line), in)) {
        long a, b;
        if (sscanf(line, "day\t%15[0-9-]\t%ld\t%ld", d, &a, &b) == 3) { if (!strcmp(d, day)) { ds = a; dp = b; } else fputs(line, out); }
        else if (rs_line(line, &r, &nm) && strcmp(nm, name) && strcmp(nm, "all"))
            fprintf(out, "book\t%ld\t%ld\t%ld\t%ld\t%s\n", r.secs, r.pages, r.tsecs, r.bytes, nm);
    }
    rs_add(&s_rs_book, &s_rs_new); rs_add(&s_rs_all, &s_rs_new);
    fprintf(out, "book\t%ld\t%ld\t%ld\t%ld\t%s\n", s_rs_book.secs, s_rs_book.pages, s_rs_book.tsecs, s_rs_book.bytes, name);
    fprintf(out, "book\t%ld\t%ld\t%ld\t%ld\tall\n", s_rs_all.secs, s_rs_all.pages, s_rs_all.tsecs, s_rs_all.bytes);
    if (day[0]) fprintf(out, "day\t%s\t%ld\t%ld\n", day, ds + s_rs_new.secs, dp + s_rs_new.pages);
    memset(&s_rs_new, 0, sizeof(s_rs_new));
    if (in) fclose(in);
    if (fclose(out)) { unlink(STATS_PATH ".tmp"); return; }
    unlink(STATS_PATH);
    rename(STATS_PATH ".tmp", STATS_PATH);
}
/* the page is left; bytes = its length when the next one follows, else 0 */
static void rs_page(long bytes, int cap)
{
    const int64_t now = esp_timer_get_time();
    const long dt = (long)((now - s_rs_t) / 1000000);
    s_rs_t = now;
    s_rs_new.secs += dt > cap ? cap : dt;
    if (bytes <= 0) return;
    s_rs_new.pages++;
    if (dt >= 4 && dt <= 180) { s_rs_new.tsecs += dt; s_rs_new.bytes += bytes; }
}
static long rs_left(long bytes)                        /* seconds to read that much, or -1: too little to go by yet */
{
    rstat_t r = s_rs_book;
    rs_add(&r, &s_rs_new);
    if (r.tsecs < 300) { r = s_rs_all; rs_add(&r, &s_rs_new); }
    if (r.tsecs < 300 || r.bytes < 1) return -1;
    return (long)((int64_t)bytes * r.tsecs / r.bytes);
}
static void rs_time(long secs, char *o, size_t n)
{
    const long m = (secs + 59) / 60;
    if (m < 60) snprintf(o, n, "%ld min", m);
    else snprintf(o, n, "%ld h %02ld min", m / 60, m % 60);
}
/* The stats screen; off and size: where you are in the book, chap_end: where its chapter ends (0 = none known) */
static void rs_screen(const char *name, const char *title, long off, long size, long chap_end)
{
    char s[120], t[40], d[16];
    int y = 170;
    long secs[ST_DAYS] = { 0 }, total = 0, most = 1;
    draw_header("Reading stats");
    #define RS_ROW(lab) do { font_text(&font_small, 40, y, lab, 2, 0); font_text_r(&font_body, SCR_W - 40, y, s, 3); y += 52; } while (0)
    font_text(&font_b31, 40, y, title, 3, SCR_W - 80); y += 60;
    rs_time(s_rs_book.secs, s, sizeof(s)); RS_ROW("Time spent in this book");
    snprintf(s, sizeof(s), "%ld", s_rs_book.pages); RS_ROW("Pages read");
    if (s_rs_book.tsecs >= 60 && s_rs_book.pages) { snprintf(s, sizeof(s), "%ld an hour", s_rs_book.pages * 3600 / (s_rs_book.secs ? s_rs_book.secs : 1)); RS_ROW("Pages at your pace"); }
    const long lb = rs_left(size - off), lc = chap_end > off ? rs_left(chap_end - off) : -1;
    if (lc >= 0) { rs_time(lc, t, sizeof(t)); snprintf(s, sizeof(s), "about %s", t); RS_ROW("Left in this chapter"); }
    if (lb >= 0) { rs_time(lb, t, sizeof(t)); snprintf(s, sizeof(s), "about %s", t); RS_ROW("Left in the book"); }
    else { font_text(&font_small, 40, y, "The time left appears after about 5 minutes of reading.", 2, SCR_W - 80); y += 52; }
    y += 30;
    font_text(&font_b31, 40, y, "All books", 3, 0); y += 60;
    rs_time(s_rs_all.secs, s, sizeof(s)); RS_ROW("Time spent reading");
    snprintf(s, sizeof(s), "%ld", s_rs_all.pages); RS_ROW("Pages read");
    /* the last two weeks */
    const time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    tm.tm_hour = 12; tm.tm_min = tm.tm_sec = 0; tm.tm_isdst = -1;
    const time_t noon = mktime(&tm);
    FILE *f = s_time_valid ? fopen(STATS_PATH, "r") : NULL;
    char line[BOOK_NAME_MAX + 80];
    while (f && fgets(line, sizeof(line), f)) {
        long a, b;
        int Y, M, D;
        if (sscanf(line, "day\t%15[0-9-]\t%ld\t%ld", d, &a, &b) != 3 || sscanf(d, "%d-%d-%d", &Y, &M, &D) != 3) continue;
        struct tm q = { .tm_year = Y - 1900, .tm_mon = M - 1, .tm_mday = D, .tm_hour = 12, .tm_isdst = -1 };
        const long ago = (long)((noon - mktime(&q) + 43200) / 86400);
        if (ago < 0 || ago >= ST_DAYS) continue;
        secs[ST_DAYS - 1 - ago] = a; total += a;
    }
    if (f) fclose(f);
    if (total > 0) {
        for (int i = 0; i < ST_DAYS; i++) if (secs[i] > most) most = secs[i];
        const int bw = (SCR_W - 80) / ST_DAYS, y0 = SCR_H - 130, bh = y0 - y - 100;
        rs_time(total / ST_DAYS, t, sizeof(t));
        snprintf(s, sizeof(s), "%s a day", t);
        RS_ROW("Last 14 days, on average");
        for (int i = 0; i < ST_DAYS; i++) {
            const int h = (int)((int64_t)secs[i] * bh / most), x = 40 + i * bw;
            fb_rect(x + 6, y0 - h, bw - 12, h, i == ST_DAYS - 1 ? L_BLACK : L_DARK);
            const time_t dt = noon - (time_t)(ST_DAYS - 1 - i) * 86400;
            struct tm q;
            localtime_r(&dt, &q);
            snprintf(s, sizeof(s), "%d", q.tm_mday);
            font_text_c(&font_small, x + bw / 2, y0 + 32, s, 2);
            if (secs[i] == most) { snprintf(s, sizeof(s), "%ld", (most + 59) / 60); font_text_c(&font_small, x + bw / 2, y0 - h - 10, s, 3); }
        }
        fb_rect(40, y0, bw * ST_DAYS, 2, L_BLACK);
    }
    #undef RS_ROW
    draw_footer("Bars: minutes a day    Any button: back");
    show_full();
    while (s_fatal == ESP_OK && wait_event(-1).type == EV_NONE) { }
}
