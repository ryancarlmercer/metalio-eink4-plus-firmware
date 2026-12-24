/*
 * Notes: short texts in /notes on the SD card, one .txt file each, typed here, sent from a phone or copied by
 * USB. The list has the latest first. A note is saved when you leave it, and after 5 seconds without a key.
 */
#define NOTES_DIR SD_MOUNT "/notes"
#define NT_MAX    4000                                     /* bytes in a note that can be changed here */
#define NT_LIST   60
#define NT_NAME   64
#define NT_LINES  600
typedef struct { char name[NT_NAME], title[56]; time_t t; } note_t;

/* a new file's path: "Note 2026-12-24 1530.txt", with (2) and so on if it is taken */
static void note_new_path(char *out, size_t n)
{
    char b[40] = "Note";
    struct stat st;
    mkdir(NOTES_DIR, 0775);
    if (s_time_valid) {
        const time_t now = time(NULL);
        struct tm t;
        localtime_r(&now, &t);
        strftime(b, sizeof(b), "Note %Y-%m-%d %H%M", &t);
    }
    snprintf(out, n, "%s/%s.txt", NOTES_DIR, b);
    for (int i = 2; stat(out, &st) == 0; i++) snprintf(out, n, "%s/%s (%d).txt", NOTES_DIR, b, i);
}
static bool note_write(const char *path, const char *text, size_t len)
{
    char tmp[300];
    snprintf(tmp, sizeof(tmp), "%s/note.tmp", NOTES_DIR);
    FILE *f = fopen(tmp, "wb");
    bool ok = f && fwrite(text, 1, len, f) == len;
    if (f && fclose(f) != 0) ok = false;
    if (!ok) { unlink(tmp); return false; }
    unlink(path);
    return rename(tmp, path) == 0;
}
static int note_cmp(const void *a, const void *b)
{
    const note_t *x = a, *y = b;
    return x->t != y->t ? (x->t < y->t ? 1 : -1) : strcasecmp(y->name, x->name);
}
static int notes_scan(note_t *v)
{
    int n = 0;
    DIR *d = opendir(NOTES_DIR);
    if (!d) return 0;
    struct dirent *e;
    char p[340];
    while ((e = readdir(d))) {
        const size_t l = strlen(e->d_name);
        if (e->d_type == DT_DIR || e->d_name[0] == '.' || l < 5 || l >= NT_NAME || strcasecmp(e->d_name + l - 4, ".txt")) continue;
        struct stat st;
        snprintf(p, sizeof(p), "%s/%s", NOTES_DIR, e->d_name);
        if (stat(p, &st)) continue;
        int k = n;
        if (n == NT_LIST) {                                /* more than fit: keep the latest */
            k = 0;
            for (int i = 1; i < n; i++) if (v[i].t < v[k].t) k = i;
            if (v[k].t >= st.st_mtime) continue;
        } else n++;
        strlcpy(v[k].name, e->d_name, NT_NAME);
        v[k].t = st.st_mtime;
    }
    closedir(d);
    qsort(v, n, sizeof(*v), note_cmp);
    for (int i = 0; i < n; i++) {                          /* the first line with something on it is the title */
        hw_wdt_feed();
        snprintf(p, sizeof(p), "%s/%s", NOTES_DIR, v[i].name);
        FILE *f = fopen(p, "r");
        char b[56];
        v[i].title[0] = 0;
        while (f && !v[i].title[0] && fgets(b, sizeof(b), f)) {
            const char *s = b + (memcmp(b, "\xEF\xBB\xBF", 3) ? 0 : 3);
            s += strspn(s, " \t\r\n");
            strlcpy(v[i].title, s, sizeof(v[i].title));
            v[i].title[strcspn(v[i].title, "\r\n")] = 0;
        }
        if (f) fclose(f);
        if (!v[i].title[0]) strlcpy(v[i].title, "(empty)", sizeof(v[i].title));
    }
    return n;
}

/* ---- the editor ---- */
#define NE_Y0  104                                         /* top of the text */
#define NE_LH  44
#define NE_ROWS 12
#define NE_X0  30
#define NE_W   (SCR_W - 60)
#define NE_KY  648                                         /* the keyboard */
#define NE_KH  86
typedef struct { char *t; int len, cur, top; int16_t *ln; int nln; } ned_t;   /* ln: where each line starts */
static int ne_step(const ned_t *n, int i) { const char *p = n->t + i; utf8_next(&p); const int j = (int)(p - n->t); return j > n->len ? n->len : j; }
static void ne_layout(ned_t *n)
{
    int i = 0, x = 0, brk = -1;
    n->nln = 0;
    n->ln[n->nln++] = 0;
    while (i < n->len && n->nln < NT_LINES) {
        const char *p = n->t + i;
        const uint32_t c = utf8_next(&p);
        const int j = (int)(p - n->t);
        if (c == '\n') { n->ln[n->nln++] = (int16_t)j; i = j; x = 0; brk = -1; continue; }
        const int w = c == '\r' ? 0 : font_cp_width(&font_body, c);
        if (x + w > NE_W && c != ' ') {                    /* spaces may hang over the edge */
            const int at = brk > n->ln[n->nln - 1] ? brk : i;
            if (at > n->ln[n->nln - 1]) { n->ln[n->nln++] = (int16_t)at; i = at; x = 0; brk = -1; continue; }
        }
        x += w;
        i = j;
        if (c == ' ') brk = j;
    }
}
static int ne_line_of(const ned_t *n, int pos) { int l = n->nln - 1; while (l > 0 && n->ln[l] > pos) l--; return l; }
static void ne_scroll(ned_t *n)                            /* keep the cursor's line on the screen */
{
    const int l = ne_line_of(n, n->cur);
    if (l < n->top) n->top = l;
    if (l >= n->top + NE_ROWS) n->top = l - NE_ROWS / 2;    /* by half a page, so it doesn't happen on every line */
    if (n->top >= n->nln) n->top = n->nln - 1;
}
static void ne_draw(const ned_t *n, int layer, const char *title)
{
    draw_header(title);
    const int cl = ne_line_of(n, n->cur);
    for (int r = 0; r < NE_ROWS && n->top + r < n->nln; r++) {
        const int l = n->top + r, end = l + 1 < n->nln ? n->ln[l + 1] : n->len, y = NE_Y0 + r * NE_LH;
        int x = NE_X0;
        for (int i = n->ln[l]; ; ) {
            if (l == cl && i == n->cur) fb_rect(x - 1, y + 6, 3, NE_LH - 8, L_BLACK);
            if (i >= end) break;
            const char *p = n->t + i;
            const uint32_t c = utf8_next(&p);
            if (c != '\n' && c != '\r' && x < NE_X0 + NE_W) x += font_draw_cp(&font_body, x, y + 34, c, 3);
            i = (int)(p - n->t);
        }
    }
    kb_keys(NE_KY, NE_KH, layer, "Enter", "Done");
}
static bool ne_save(const ned_t *n, const char *path)
{
    bool blank = true;
    for (int i = 0; i < n->len && blank; i++) blank = strchr(" \r\n\t", n->t[i]) != NULL;
    if (blank) { unlink(path); return true; }               /* an emptied note goes away */
    return note_write(path, n->t, (size_t)n->len);
}
static void note_edit(const char *path, bool is_new)
{
    ned_t n = { .t = malloc(NT_MAX + 8), .ln = malloc(NT_LINES * sizeof(int16_t)) };
    int16_t *old = malloc(NT_LINES * sizeof(int16_t));
    const char *problem = NULL;
    if (!n.t || !n.ln || !old) problem = "Out of memory";
    else if (!is_new) {
        FILE *f = fopen(path, "rb");
        if (!f) problem = "Couldn't open the note";
        else {
            n.len = (int)fread(n.t, 1, NT_MAX + 1, f);
            fclose(f);
            if (n.len > NT_MAX) problem = "This note is too long to change here";
        }
    }
    if (problem) {
        draw_message("Notes", problem, n.len > NT_MAX ? "Put it in the books folder to read it." : NULL);
        draw_footer("Any button: back");
        show_full();
        wait_event(-1);
        goto out;
    }
    memset(n.t + n.len, 0, 8);
    ne_layout(&n);
    n.cur = n.len;
    ne_scroll(&n);
    int layer = n.len ? 0 : 1, last_top;
    bool dirty = false;
    ne_draw(&n, layer, is_new ? "New note" : "Note");
    show_full();
    while (s_fatal == ESP_OK) {
        const event_t e = wait_event(dirty ? 5000 : -1);
        if (e.type == EV_TIMER) { if (ne_save(&n, path)) dirty = false; else { problem = "Couldn't save the note"; break; } continue; }
        if (e.type == EV_HOME || e.type == EV_SELECT) break;
        const int was = n.cur, onln = n.nln, olen = n.len, ocl = ne_line_of(&n, n.cur);
        memcpy(old, n.ln, (size_t)n.nln * sizeof(int16_t));
        last_top = n.top;
        bool keys = false;
        int r, c, from = was;
        char put = 0;
        if (e.type == EV_UP || e.type == EV_PREV) { if (n.cur) { n.cur--; while (n.cur && (n.t[n.cur] & 0xC0) == 0x80) n.cur--; } }
        else if (e.type == EV_DOWN || e.type == EV_NEXT) { if (n.cur < n.len) n.cur = ne_step(&n, n.cur); }
        else if (e.type == EV_TAP && e.y >= NE_Y0 && e.y < NE_Y0 + NE_ROWS * NE_LH) {      /* put the cursor there */
            int l = n.top + (e.y - NE_Y0) / NE_LH;
            if (l >= n.nln) n.cur = n.len;
            else {
                const int end = l + 1 < n.nln ? n.ln[l + 1] : n.len;
                int i = n.ln[l], x = NE_X0;
                while (i < end) {
                    const char *p = n.t + i;
                    const uint32_t ch = utf8_next(&p);
                    const int w = font_cp_width(&font_body, ch);
                    if (ch == '\n' || e.x < x + w / 2 || (p - n.t >= end && end < n.len)) break;
                    x += w;
                    i = (int)(p - n.t);
                }
                n.cur = i;
            }
        } else if (kb_tap(&e, NE_KY, NE_KH, &r, &c)) {
            if (r < 4) { put = s_kb_rows[layer][r][c]; if (layer == 1) { layer = 0; keys = true; } }
            else if (r == 4 && c < 2) { layer = layer == 1 ? 0 : 1; keys = true; }
            else if (r == 4 && c < 4) { layer = layer == 2 ? 0 : 2; keys = true; }
            else if (r == 4 && c < 7) put = ' ';
            else if (r == 4) {
                if (n.cur) {
                    int k = n.cur - 1;
                    while (k && (n.t[k] & 0xC0) == 0x80) k--;
                    memmove(n.t + k, n.t + n.cur, (size_t)(n.len - n.cur));
                    n.len -= n.cur - k;
                    n.cur = from = k;
                    dirty = true;
                }
            } else if (c < 5) put = '\n';
            else break;
        } else continue;
        if (put && n.len < NT_MAX) {
            memmove(n.t + n.cur + 1, n.t + n.cur, (size_t)(n.len - n.cur));
            n.t[n.cur++] = put;
            n.len++;
            dirty = true;
            if (put == '\n' && layer == 0) { layer = 1; keys = true; }
        }
        memset(n.t + n.len, 0, 8);
        ne_layout(&n);
        ne_scroll(&n);
        if (n.cur == was && n.len == olen && !keys) continue;
        /* the lines that change: from the one before the edit (a word may move back up) to where the old
         * line starts match again */
        const int d = n.len - olen, cl = ne_line_of(&n, n.cur);
        int a = cl < ocl ? cl : ocl, z = cl > ocl ? cl : ocl;
        if (d) {
            const int fl = ne_line_of(&n, from);
            if (fl - 1 < a) a = fl > 0 ? fl - 1 : 0;
            z = n.nln > onln ? n.nln : onln;
            if (n.nln == onln) for (int l = (cl > ocl ? cl : ocl) + 1; l < n.nln; l++) if (n.ln[l] == old[l] + d) { z = l - 1; break; }
        }
        int y0 = NE_Y0 + (a - n.top) * NE_LH, y1 = NE_Y0 + (z - n.top + 1) * NE_LH;
        if (n.top != last_top) { y0 = NE_Y0; y1 = NE_KY; }
        if (y0 < NE_Y0) y0 = NE_Y0;
        if (y1 > NE_KY) y1 = NE_KY;
        if (keys) { if (n.cur == was && n.len == olen) y0 = NE_KY; y1 = SCR_H; }
        /* typing makes many small updates: a full refresh every 40, not every 10, or it would keep flashing */
        const bool part = s_partials_since_full < 40 && (pu_begin(0, y0, SCR_W, y1 - y0) || pu_begin_all(0, y0, SCR_W, y1 - y0));
        ne_draw(&n, layer, is_new ? "New note" : "Note");
        if (part) show_partial_now(); else show_full();
    }
    if (dirty && !ne_save(&n, path)) problem = "Couldn't save the note";
    if (problem && s_fatal == ESP_OK) { draw_message("Notes", problem, "Is the SD card full?"); show_full(); wait_event(10000); }
out:
    free(n.t); free(n.ln); free(old);
}

/* ---- the list ---- */
#define NL_Y0  120
#define NL_IH  96
#define NL_PER 10                                          /* the first row of the first page is "New note" */
static void notes_draw(const note_t *v, int n, int sel, int sure)
{
    draw_header("Notes");
    const int page = sel / NL_PER;
    for (int i = page * NL_PER; i <= n && i < (page + 1) * NL_PER; i++) {
        const int y = NL_Y0 + (i % NL_PER) * NL_IH;
        if (i == sel) { fb_rect(22, y + 4, SCR_W - 44, NL_IH - 8, L_LIGHT); fb_frame(22, y + 4, SCR_W - 44, NL_IH - 8, 3, L_BLACK); }
        if (i == 0) { font_text(&font_title, 44, y + 64, "+ New note", 3, 0); continue; }
        const note_t *o = &v[i - 1];
        font_text(&font_body, 44, y + 46, o->title, 3, SCR_W - 44 - 170);
        char s[40] = "";
        struct tm t;
        localtime_r(&o->t, &t);
        if (t.tm_year > 100) strftime(s, sizeof(s), "%d %b %Y", &t);
        font_text(&font_small, 46, y + 80, s, 2, 0);
        const int w = i == sure ? 130 : 62;
        fb_rect(SCR_W - 34 - w, y + 17, w, 62, i == sure ? L_BLACK : L_WHITE);
        fb_frame(SCR_W - 34 - w, y + 17, w, 62, 2, L_BLACK);
        if (i == sure) fb_rect(SCR_W - 34 - w + 5, y + 22, w - 10, 52, L_WHITE);
        font_text_c(&font_small, SCR_W - 34 - w / 2, y + 57, i == sure ? "Delete?" : "X", 3);
    }
    char f[80];
    if (sure) strlcpy(f, "Tap \"Delete?\" to delete it, anywhere else to keep it", sizeof(f));
    else snprintf(f, sizeof(f), "Page %d of %d    POWER or tap: open    HOME: back", page + 1, n / NL_PER + 1);
    draw_footer(f);
}
static void app_notes(void)
{
    note_t *v = sd_mount() == ESP_OK ? calloc(NT_LIST, sizeof(*v)) : NULL;
    if (!v) { draw_message("Notes", "Needs the SD card", NULL); show_full(); vTaskDelay(pdMS_TO_TICKS(2000)); return; }
    int n = notes_scan(v), sel = 0, sure = 0;
    notes_draw(v, n, sel, 0);
    show_full();
    while (s_fatal == ESP_OK) {
        const event_t e = wait_event(-1);
        if (e.type == EV_HOME) break;
        int open = -1, to = sel, ask = 0;
        const int rows = n + 1, np = n / NL_PER + 1;
        if (e.type == EV_UP) to = (sel + rows - 1) % rows;
        else if (e.type == EV_DOWN) to = (sel + 1) % rows;
        else if (e.type == EV_NEXT || e.type == EV_SWIPE_L) to = (sel / NL_PER + 1) % np * NL_PER;
        else if (e.type == EV_PREV || e.type == EV_SWIPE_R) to = (sel / NL_PER + np - 1) % np * NL_PER;
        else if (e.type == EV_SELECT) open = sel;
        else if (e.type == EV_TAP && e.y >= NL_Y0 && (e.y - NL_Y0) / NL_IH < NL_PER) {
            const int i = sel / NL_PER * NL_PER + (e.y - NL_Y0) / NL_IH;
            if (i > n) { if (!sure) continue; }
            else if (i > 0 && e.x >= SCR_W - (i == sure ? 170 : 110)) {
                if (i == sure) {
                    char p[340];
                    snprintf(p, sizeof(p), "%s/%s", NOTES_DIR, v[i - 1].name);
                    unlink(p);
                    n = notes_scan(v);
                    if (sel > n) sel = to = n;
                } else ask = i;
            } else if (!sure) open = i;
        } else if (!sure) continue;
        if (open >= 0 && !sure) {
            char p[340];
            if (open) snprintf(p, sizeof(p), "%s/%s", NOTES_DIR, v[open - 1].name); else note_new_path(p, sizeof(p));
            free(v); v = NULL;                              /* the editor needs the room */
            note_edit(p, open == 0);
            v = calloc(NT_LIST, sizeof(*v));
            if (!v) { s_fatal = ESP_ERR_NO_MEM; return; }
            n = notes_scan(v);
            sel = open && n ? 1 : 0;
            notes_draw(v, n, sel, 0);
            show_full();
            continue;
        }
        const bool same = to / NL_PER == sel / NL_PER;
        if (same) partial_prepare(0, NL_Y0, SCR_W, SCR_H - NL_Y0);
        sel = to;
        sure = ask;
        notes_draw(v, n, sel, sure);
        if (same) partial_show(); else show_full();
    }
    free(v);
}
