/*
 * Flashcards, repeated the way Anki does it: rate a card Again, Hard, Good or Easy, and it comes back after minutes,
 * days or months. Included by app_ui.inc after notes.inc.
 *
 * A deck is a text file in /cards on the SD card, one card a line: front, tab, back. That is what Anki's File > Export >
 * "Notes in Plain Text" writes; its header lines (#separator, #html, #guid/#notetype/#deck/#tags column) are understood, as
 * are quoted fields, simple HTML and cloze deletions. Anki's own files (.apkg) are turned into this by the phone page (anki.js). Further fields are added to the back. .txt, .tsv and .csv.
 *
 * Progress is in custom/cards/<deck file>.srs: a header, then one 16-byte record for each card already seen. A card is known
 * by its GUID column, or else by its front, so a deck can be changed or sent again without losing it. Only the
 * cards seen and the next few new ones are kept in memory, so a deck can be of any length.
 *
 * Scheduling is Anki's classic one (SM-2) with its usual settings: learning steps of 1 and 10 minutes, then 1 day (Easy:
 * 4 days); ease 2.5; Hard x 1.2, Good x ease, Easy x ease x 1.3; a lapse starts again at 1 day. The day begins at 4:00.
 */
#define CD_DIR   SD_MOUNT "/cards"
#define CD_SRS   CUSTOM_DIR "/cards"
#define CD_WORDS "My words.txt"
#define CD_NAME  96
#define CD_FRONT 1200
#define CD_BACK  3000
#define CD_CHUNK 250
#define CD_CHUNKS 12                                       /* 3000 cards seen in a deck, 72 KB */
#define CD_POOL  40
#define CD_AHEAD 1200                                      /* s: with nothing else to do, a card being learned comes early */
#ifndef CD_NOW
#define CD_NOW() ((uint32_t)time(NULL))
#endif

enum { CD_NEW, CD_LEARN, CD_REVIEW, CD_RELEARN, CD_GONE = 0x40, CD_ASIDE = 0x80 };
typedef struct { uint32_t id, due; uint16_t ivl, ease; uint8_t state, step, lapses, reps; } cd_rec_t;   /* due: seconds while learning, else a day */
typedef struct { cd_rec_t r; uint32_t off; } cd_card_t;     /* off: place in the deck file + 1; 0 = not in it any more */
typedef struct { char magic[4]; uint32_t day; uint16_t newd, done, extra, pad; uint32_t total, seen; } cd_hdr_t;   /* newd, done, extra: today's */
typedef struct { char sep; int guid; uint32_t skip; long start; } cd_fmt_t;
typedef struct { uint32_t id; int nf, nb; char f[CD_FRONT + 8], b[CD_BACK + 8]; } cd_text_t;
static struct cd {
    char name[CD_NAME];
    cd_fmt_t fmt;
    cd_hdr_t h;
    cd_card_t *c[CD_CHUNKS];
    int n, npool, fresh;                                   /* cards seen; new ones waiting here; new ones in the whole deck */
    cd_card_t pool[CD_POOL];
    struct { int i; cd_rec_t r; cd_hdr_t h; } undo;        /* i < 0: nothing to undo */
    bool save_failed, full;                                /* full: no room to start another card */
} *s_cd;
static inline cd_card_t *CD_AT(int i) { return &s_cd->c[i / CD_CHUNK][i % CD_CHUNK]; }

/* ---- the schedule ---- */
static uint32_t cd_day(uint32_t now)                       /* days since 1970, local time, a day starting at 4:00 */
{
    const time_t t = (time_t)now - 4 * 3600;
    struct tm m;
    localtime_r(&t, &m);
    const int y = m.tm_year + 1900 - (m.tm_mon < 2), era = y / 400, yoe = y - era * 400;
    const int doy = (153 * (m.tm_mon + 1 + (m.tm_mon > 1 ? -3 : 9)) + 2) / 5 + m.tm_mday - 1;
    return (uint32_t)(era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468);
}
static uint32_t cd_mix(uint32_t a, uint32_t b) { a = (a ^ b) * 2654435761u; a ^= a >> 15; a *= 2246822519u; return a ^ a >> 13; }
static int cd_fuzz(const cd_rec_t *r, int v, int least)    /* spreads cards learned together over a few days */
{
    if (v < 3) return v > least ? v : least;
    const int w = v < 7 ? 1 : v < 30 ? 1 + v / 10 : 2 + v / 20;
    v += (int)(cd_mix(r->id, r->reps) % (uint32_t)(2 * w + 1)) - w;
    v = v > least ? v : least;
    return v > 36500 ? 36500 : v;
}
/* g: 0 Again, 1 Hard, 2 Good, 3 Easy */
static void cd_rate(cd_rec_t *r, int g, uint32_t now)
{
    const uint32_t day = cd_day(now);
    if (r->state == CD_NEW) { r->state = CD_LEARN; r->step = 0; r->ease = 2500; r->ivl = 0; }
    if (r->state == CD_REVIEW) {
        const int late = day > r->due ? (int)(day - r->due) : 0, iv = r->ivl ? r->ivl : 1;
        if (g == 0) {
            r->ease = r->ease > 1500 ? r->ease - 200 : 1300;
            if (r->lapses < 255) r->lapses++;
            r->ivl = 1; r->state = CD_RELEARN; r->step = 0; r->due = now + 600;
        } else {
            const int hard = cd_fuzz(r, (int)(iv * 1.2f), iv + 1);
            const int good = cd_fuzz(r, (int)((iv + late / 2) * (r->ease / 1000.0f)), hard + 1);
            const int easy = cd_fuzz(r, (int)((iv + late) * (r->ease / 1000.0f) * 1.3f), good + 1);
            r->ivl = (uint16_t)(g == 1 ? hard : g == 2 ? good : easy);
            if (g == 1) r->ease = r->ease > 1450 ? r->ease - 150 : 1300;
            if (g == 3) r->ease = r->ease < 9000 ? r->ease + 150 : r->ease;
            r->due = day + r->ivl;
        }
    } else {
        const bool re = r->state == CD_RELEARN;
        if (g == 0) { r->step = 0; r->due = now + (re ? 600 : 60); }
        else if (g == 1) r->due = now + (re ? 900 : r->step ? 600 : 330);
        else if (g == 2 && !re && r->step == 0) { r->step = 1; r->due = now + 600; }
        else {
            r->ivl = re ? (g == 3 ? r->ivl + 1 : r->ivl) : g == 3 ? 4 : 1;
            r->state = CD_REVIEW; r->step = 0; r->due = day + r->ivl;
        }
    }
    if (r->reps < 255) r->reps++;
}
static void cd_when(const cd_rec_t *r, int g, uint32_t now, char *b, size_t n)      /* "10 min", "4 days": what a rating would do */
{
    cd_rec_t t = *r;
    cd_rate(&t, g, now);
    if (t.state != CD_REVIEW) { const int m = (int)((t.due - now + 59) / 60); snprintf(b, n, "%d min", m); }
    else if (t.ivl < 30) snprintf(b, n, t.ivl == 1 ? "1 day" : "%d days", t.ivl);
    else if (t.ivl < 365) snprintf(b, n, "%.1f mo", (double)(t.ivl / 30.4f));
    else snprintf(b, n, "%.1f yr", (double)(t.ivl / 365.25f));
}

/* ---- reading a deck ---- */
static void cd_head(FILE *f, cd_fmt_t *m)                  /* the header, or a guess; leaves f at the first card */
{
    char l[200];
    memset(m, 0, sizeof(*m));
    fseek(f, 0, SEEK_SET);
    if (fread(l, 1, 3, f) == 3 && !memcmp(l, "\xEF\xBB\xBF", 3)) m->start = 3;
    fseek(f, m->start, SEEK_SET);
    while (fgets(l, sizeof(l), f)) {
        const bool whole = strchr(l, '\n') != NULL;
        const long at = m->start;
        if (l[0] == '#') {
            int k = 0;
            l[strcspn(l, "\r\n")] = 0;
            if (!strncmp(l, "#separator:", 11)) {
                const char *s = l + 11;
                m->sep = !strcasecmp(s, "tab") || !strcmp(s, "\\t") ? '\t' : !strcasecmp(s, "comma") ? ',' : !strcasecmp(s, "semicolon") ? ';' :
                         !strcasecmp(s, "pipe") ? '|' : !strcasecmp(s, "colon") ? ':' : !strcasecmp(s, "space") ? ' ' : s[0] ? s[0] : '\t';
            }
            if (sscanf(l, "#guid column:%d", &k) == 1) m->guid = k;
            if (k || sscanf(l, "#notetype column:%d", &k) == 1 || sscanf(l, "#deck column:%d", &k) == 1 || sscanf(l, "#tags column:%d", &k) == 1)
                if (k > 0 && k < 32) m->skip |= 1u << k;
        } else if (l[strspn(l, " \t\r\n")]) {
            if (!m->sep) {                                 /* a tab anywhere in the first card, else a semicolon, else a comma */
                bool semi = false, comma = false;
                fseek(f, at, SEEK_SET);
                for (int c; (c = fgetc(f)) != EOF && c != '\n' && !m->sep; ) { if (c == '\t') m->sep = '\t'; semi |= c == ';'; comma |= c == ','; }
                if (!m->sep) m->sep = semi ? ';' : comma ? ',' : '\t';
            }
            break;
        }
        if (!whole) for (int c; (c = fgetc(f)) != EOF && c != '\n'; ) { }
        m->start = ftell(f);
    }
    fseek(f, m->start, SEEK_SET);
}
/* The next card, from where f is. False at the end. t->id is 0 for a line without a front. */
static bool cd_next(FILE *f, const cd_fmt_t *m, cd_text_t *t)
{
    int col = 1, front = 1, c = 0;
    bool quoted = false, start = true, any = false;
    uint32_t hf = 2166136261u, hg = 2166136261u;
    bool inkf = false, inkg = false;
    t->nf = t->nb = 0; t->id = 0;
    while (front < 31 && (m->skip >> front & 1)) front++;
    while ((c = fgetc(f)) != EOF) {
        any = true;
        if (start && c == '"') { quoted = true; start = false; continue; }
        if (quoted && c == '"') {
            c = fgetc(f);
            if (c != '"') { quoted = false; if (c == EOF) break; }          /* "" is a quote mark in it */
        }
        if (!quoted && c == '\r') continue;
        if (!quoted && c == '\n') break;
        if (!quoted && c == m->sep) { col++; start = true; continue; }
        start = false;
        if (col == m->guid) { hg = (hg ^ (uint8_t)c) * 16777619u; inkg = true; }
        if (col < 32 && (m->skip >> col & 1)) continue;
        if (col == front) {
            if (c > ' ') inkf = true;
            hf = (hf ^ (uint8_t)c) * 16777619u;
            if (t->nf < CD_FRONT) t->f[t->nf++] = (char)c;
        } else {
            static int last;
            if (t->nb == 0) last = col;
            if (col != last && t->nb < CD_BACK) t->b[t->nb++] = '\n';
            last = col;
            if (t->nb < CD_BACK) t->b[t->nb++] = (char)c;
        }
    }
    if (t->nf == CD_FRONT) while (t->nf && ((uint8_t)t->f[t->nf - 1] & 0xC0) == 0x80) t->nf--;      /* cut off: not inside a character */
    if (t->nb == CD_BACK) while (t->nb && ((uint8_t)t->b[t->nb - 1] & 0xC0) == 0x80) t->nb--;
    t->f[t->nf] = t->b[t->nb] = 0;
    if (inkf) { t->id = m->guid && inkg ? hg : hf; if (!t->id) t->id = 1; }
    return any;
}
/* Anki's HTML to plain text. Of a cloze deletion, {{c1::answer::hint}}, the question shows [hint] or [...]. */
static void cd_clean(const char *s, char *out, size_t n, bool question)
{
    size_t o = 0;
    int nl = 0;                                            /* line breaks waiting; blank lines at the ends are dropped */
    bool sp = false, hide = false, cloze = false;
    while (*s && o + 12 < n) {
        char e[8];
        int el = 0;
        if (*s == '<' && (isalpha((unsigned char)s[1]) || s[1] == '/' || s[1] == '!')) {
            const char *z = strchr(s, '>');
            if (z) {
                const char *t = s + 1 + (s[1] == '/');
                char tag[8] = "";
                for (int k = 0; k < 7 && isalnum((unsigned char)t[k]); k++) { tag[k] = (char)tolower((unsigned char)t[k]); tag[k + 1] = 0; }
                s = z + 1;
                if (!strcmp(tag, "style") || !strcmp(tag, "script")) { const char *q = strstr(s, "</"); if (q && t[-1] != '/') s = q; continue; }
                if (!strcmp(tag, "img")) { if (!hide) { strcpy(e, "\x01"); el = 1; } }
                else {
                    if (!strcmp(tag, "br") || !strcmp(tag, "hr")) nl++;
                    else if ((!strcmp(tag, "div") || !strcmp(tag, "p") || !strcmp(tag, "li") || !strcmp(tag, "tr") || (tag[0] == 'h' && isdigit((unsigned char)tag[1]))) && !nl) nl = 1;
                    else if (!strcmp(tag, "td") || !strcmp(tag, "th")) sp = true;
                    continue;
                }
            } else e[el++] = *s++;
        } else if (!strncmp(s, "[sound:", 7) && strchr(s, ']')) { s = strchr(s, ']') + 1; continue; }
        else if (!strncmp(s, "{{c", 3) && isdigit((unsigned char)s[3])) {
            const char *q = s + 3;
            while (isdigit((unsigned char)*q)) q++;
            if (q[0] == ':' && q[1] == ':') {
                s = q + 2; cloze = true;
                if (question) {
                    const char *z = strstr(s, "}}"), *h = strstr(s, "::");
                    hide = true;
                    e[el++] = '[';
                    if (z && h && h < z) { s = h + 2; hide = false; }      /* the hint */
                    else { memcpy(e + el, "...", 3); el += 3; if (z) s = z; }
                }
            } else e[el++] = *s++;
        } else if (cloze && s[0] == '}' && s[1] == '}') { s += 2; cloze = false; hide = false; if (question) e[el++] = ']'; else continue; }
        else if (cloze && !question && s[0] == ':' && s[1] == ':') { const char *z = strstr(s, "}}"); s = z ? z : s + 2; continue; }   /* a hint */
        else if (*s == '&') {
            const char *z = s + 1;
            char k[10];
            while (*z && *z != ';' && z - s < 10) z++;
            uint32_t c = 0;
            if (*z == ';' && z - s > 1) {
                memcpy(k, s + 1, (size_t)(z - s - 1)); k[z - s - 1] = 0;
                if (k[0] == '#') c = k[1] == 'x' || k[1] == 'X' ? strtoul(k + 2, NULL, 16) : strtoul(k + 1, NULL, 10);
                else for (size_t i = 0; i < sizeof(s_ents) / sizeof(s_ents[0]); i++) if (!strcmp(k, s_ents[i].n)) c = s_ents[i].c;
            }
            if (c >= 0x110000) c = 0;
            if (c) { s = z + 1; if (c == 0xAD) continue; if (c == ' ' || c == 0xA0) { sp = true; continue; } el = utf8_put(e, c); }
            else e[el++] = *s++;
        } else if (*s == '\n') { nl++; s++; continue; }
        else if ((uint8_t)*s <= ' ') { sp = true; s++; continue; }
        else if ((uint8_t)s[0] == 0xC2 && (uint8_t)s[1] == 0xA0) { sp = true; s += 2; continue; }
        else e[el++] = *s++;
        if (hide && !(el && e[0] == '[')) continue;
        if (nl && o) { out[o++] = '\n'; if (nl > 1) out[o++] = '\n'; }
        else if (sp && o) out[o++] = ' ';
        nl = 0; sp = false;
        if (el == 1 && e[0] == 1) { memcpy(out + o, "(picture)", 9); o += 9; }
        else { memcpy(out + o, e, (size_t)el); o += (size_t)el; }
    }
    while (o && ((uint8_t)out[o - 1] & 0xC0) == 0x80 && *s) o--;           /* cut off: drop the last character */
    if (*s && o && (uint8_t)out[o - 1] >= 0xC0) o--;
    out[o] = 0;
}

/* ---- progress ---- */
static void cd_srs_path(const char *name, char *p, size_t n) { snprintf(p, n, "%s/%s.srs", CD_SRS, name); }
static bool cd_hdr_ok(const cd_hdr_t *h) { return !memcmp(h->magic, "SRS1", 4); }
static int cd_limit(void) { const int v = cfg_int("cards_new", 20); return v < 0 ? 0 : v > 999 ? 999 : v; }
static int cd_new_left(const cd_hdr_t *h) { const int v = cd_limit() + h->extra - h->newd; return v > 0 ? v : 0; }
/* the header and, with i >= 0, card i's record */
static bool cd_save(int i)
{
    char p[300];
    cd_srs_path(s_cd->name, p, sizeof(p));
    FILE *f = fopen(p, "r+b");
    if (!f) { mkdir(CD_SRS, 0775); f = fopen(p, "w+b"); }
    bool ok = f && fwrite(&s_cd->h, sizeof(s_cd->h), 1, f) == 1;
    if (ok && i >= 0) ok = !fseek(f, (long)(sizeof(cd_hdr_t) + (size_t)i * sizeof(cd_rec_t)), SEEK_SET) && fwrite(&CD_AT(i)->r, sizeof(cd_rec_t), 1, f) == 1;
    if (f && fclose(f) != 0) ok = false;
    if (!ok) { s_cd->save_failed = true; sdlog("flashcards: can't write to the SD card"); }
    return ok;
}
static void cd_close(void)
{
    if (!s_cd) return;
    for (int k = 0; k < CD_CHUNKS; k++) free(s_cd->c[k]);
    free(s_cd);
    s_cd = NULL;
}
static cd_card_t *cd_push(void)
{
    const int k = s_cd->n / CD_CHUNK;
    if (k >= CD_CHUNKS) return NULL;
    if (!s_cd->c[k] && !(s_cd->c[k] = calloc(CD_CHUNK, sizeof(cd_card_t)))) return NULL;
    return CD_AT(s_cd->n++);
}
static int cd_find(uint32_t id, int from)
{
    for (int k = 0, i = from; k < s_cd->n; k++, i++) { if (i >= s_cd->n) i = 0; if (CD_AT(i)->r.id == id) return i; }
    return -1;
}
/* Goes through the deck: where the cards seen are now, and the next new ones. */
static bool cd_scan(void)
{
    char p[300];
    snprintf(p, sizeof(p), "%s/%s", CD_DIR, s_cd->name);
    FILE *f = fopen(p, "rb");
    cd_text_t *t = malloc(sizeof(*t));
    if (!f || !t) { if (f) fclose(f); free(t); return false; }
    int want = cd_new_left(&s_cd->h), at = 0;
    if (want > CD_POOL) want = CD_POOL;
    for (int i = 0; i < s_cd->n; i++) CD_AT(i)->off = 0;
    s_cd->npool = s_cd->fresh = 0;
    s_cd->h.total = 0;
    cd_head(f, &s_cd->fmt);
    for (int k = 0; ; k++) {
        if (k % 32 == 0) hw_wdt_feed();
        const long off = ftell(f);
        if (!cd_next(f, &s_cd->fmt, t)) break;
        if (!t->id) continue;
        s_cd->h.total++;
        const int i = cd_find(t->id, at);
        if (i >= 0) { at = i + 1; if (CD_AT(i)->off) s_cd->h.total--; else CD_AT(i)->off = (uint32_t)off + 1; continue; }    /* the same front twice is one card */
        s_cd->fresh++;
        if (s_cd->npool >= want) continue;
        bool twice = false;
        for (int j = 0; j < s_cd->npool; j++) twice |= s_cd->pool[j].r.id == t->id;
        if (!twice) s_cd->pool[s_cd->npool++] = (cd_card_t){ .r = { .id = t->id }, .off = (uint32_t)off + 1 };
    }
    fclose(f);
    free(t);
    for (int i = 0; i < s_cd->n; i++) {                    /* not in the deck any more, or back in it */
        cd_card_t *c = CD_AT(i);
        const uint8_t st = c->off ? c->r.state & ~CD_GONE : c->r.state | CD_GONE;
        if (st != c->r.state) { c->r.state = st; cd_save(i); }
    }
    return true;
}
static bool cd_open(const char *name)
{
    char p[300];
    cd_close();
    s_cd = calloc(1, sizeof(*s_cd));
    if (!s_cd) return false;
    strlcpy(s_cd->name, name, sizeof(s_cd->name));
    s_cd->undo.i = -1;
    cd_srs_path(name, p, sizeof(p));
    FILE *f = fopen(p, "rb");
    if (f && fread(&s_cd->h, sizeof(cd_hdr_t), 1, f) == 1 && cd_hdr_ok(&s_cd->h)) {
        cd_rec_t r;
        while (fread(&r, sizeof(r), 1, f) == 1) {
            cd_card_t *c = cd_push();
            if (!c) { fclose(f); return false; }           /* no room: starting without them would lose them */
            c->r = r;
        }
    } else { memset(&s_cd->h, 0, sizeof(cd_hdr_t)); memcpy(s_cd->h.magic, "SRS1", 4); }
    if (f) fclose(f);
    const uint32_t day = cd_day(CD_NOW());
    if (s_cd->h.day != day) { s_cd->h.day = day; s_cd->h.newd = s_cd->h.done = s_cd->h.extra = 0; }
    if (!cd_scan()) return false;
    s_cd->h.seen = (uint32_t)s_cd->n;
    return true;
}

/* ---- which card is next ---- */
typedef struct { int fresh, learn, review, aside; uint32_t soon; int tomorrow; } cd_count_t;
static bool cd_full(void) { return s_cd->full || s_cd->n >= CD_CHUNK * CD_CHUNKS; }
static void cd_count(cd_count_t *q)
{
    const uint32_t day = cd_day(CD_NOW());
    memset(q, 0, sizeof(*q));
    int undone = 0;
    for (int i = 0; i < s_cd->n; i++) {
        const cd_rec_t *r = &CD_AT(i)->r;
        if (r->state & CD_GONE) continue;
        if (r->state & CD_ASIDE) { q->aside++; continue; }
        if (r->state == CD_NEW) undone++;
        else if (r->state == CD_REVIEW) { if (r->due <= day) q->review++; else if (r->due == day + 1) q->tomorrow++; }
        else { q->learn++; if (!q->soon || r->due < q->soon) q->soon = r->due; }
    }
    const int left = cd_new_left(&s_cd->h), have = undone + (cd_full() ? 0 : s_cd->fresh);
    q->fresh = have < left ? have : left;
}
/* i >= 0: a card seen before; -2 - k: new card k in the pool; -1: none */
static int cd_pick(void)
{
    const uint32_t now = CD_NOW(), day = cd_day(now);
    int learn = -1, rev = -1, fresh = -1;
    uint32_t rb = 0;
    for (int i = 0; i < s_cd->n; i++) {
        const cd_rec_t *r = &CD_AT(i)->r;
        if (r->state == CD_NEW) { if (fresh < 0) fresh = i; }
        else if (r->state == CD_REVIEW) {
            if (r->due > day) continue;
            const uint32_t b = cd_mix(r->id, day);         /* in no fixed order */
            if (rev < 0 || b < rb) { rev = i; rb = b; }
        } else if ((r->state == CD_LEARN || r->state == CD_RELEARN) && (learn < 0 || r->due < CD_AT(learn)->r.due)) learn = i;
    }
    if (learn >= 0 && CD_AT(learn)->r.due <= now) return learn;
    cd_count_t q;
    cd_count(&q);
    if (!q.fresh) fresh = -1;
    else if (fresh < 0) {
        if (!s_cd->npool && s_cd->fresh && !cd_scan()) return -1;
        if (s_cd->npool) fresh = -2;
    }
    if (rev >= 0 && fresh != -1) {                         /* new cards spread among the reviews */
        const int every = (q.review + q.fresh) / q.fresh;
        return s_cd->h.done % (every < 2 ? 2 : every) == 1 ? fresh : rev;
    }
    if (rev >= 0) return rev;
    if (fresh != -1) return fresh;
    return learn >= 0 && CD_AT(learn)->r.due <= now + CD_AHEAD ? learn : -1;
}
/* a new card gets its record; returns its number, or -1 if there is no room */
static int cd_admit(int i)
{
    if (i != -2) return i;
    cd_card_t *c = cd_push();
    if (!c) { s_cd->full = true; return -1; }
    *c = s_cd->pool[0];
    memmove(s_cd->pool, s_cd->pool + 1, (size_t)(--s_cd->npool) * sizeof(cd_card_t));
    s_cd->fresh--;
    s_cd->h.seen = (uint32_t)s_cd->n;
    return s_cd->n - 1;
}
/* g 0..3: a rating; 4: set aside */
static bool cd_answer(int i, int g)
{
    const cd_hdr_t h = s_cd->h;
    if ((i = cd_admit(i)) < 0) return false;
    cd_card_t *c = CD_AT(i);
    s_cd->undo.i = i; s_cd->undo.r = c->r; s_cd->undo.h = h; s_cd->undo.h.seen = s_cd->h.seen;
    if (g == 4) c->r.state |= CD_ASIDE;
    else {
        if (c->r.state == CD_NEW) s_cd->h.newd++;
        cd_rate(&c->r, g, CD_NOW());
        s_cd->h.done++;
    }
    cd_save(i);
    return true;
}
static int cd_undo(void)                                   /* the card to show again */
{
    const int i = s_cd->undo.i;
    if (i < 0) return -1;
    CD_AT(i)->r = s_cd->undo.r;
    s_cd->h = s_cd->undo.h;
    s_cd->undo.i = -1;
    cd_save(i);
    return i;
}

/* ---- words from the dictionary ---- */
static void cd_put(FILE *f, const char *s, size_t n)       /* into the deck: no tabs or line breaks, and HTML's signs written out */
{
    for (size_t i = 0; i < n && s[i]; i++) {
        const char c = s[i];
        if (c == '<') fputs("&lt;", f); else if (c == '&') fputs("&amp;", f); else fputc(c == '\t' || c == '\n' || c == '\r' ? ' ' : c, f);
    }
}
/* Makes a card of a word: the word and the sentence it was in, and its meanings. Returns what to tell the reader. */
static const char *cd_add_word(const char *word, const char *sentence)
{
    char key[DC_WORD + 4], p[300];
    char *line = malloc(DC_LINE), *base = malloc(DC_LINE);
    FILE *d = line && base ? fopen(DICT_PATH, "rb") : NULL;
    const char *say = "Couldn't make a card";
    if (d && dc_lookup(d, word, key, line)) {
        char *text = strchr(line, '\t');
        if (text) {
            *text++ = 0;
            if (!*text) {                                  /* an irregular form: the meanings of the word itself */
                line[strcspn(line, ",")] = 0;
                if (dc_find(d, line, base)) { text = strchr(base, '\t'); if (text) text++; }
            }
        }
        snprintf(p, sizeof(p), "%s/%s", CD_DIR, CD_WORDS);
        mkdir(CD_DIR, 0775);
        bool have = false, any = false;
        const size_t kl = strlen(key);
        FILE *f = fopen(p, "rb");
        if (f) {                                           /* the word once only */
            char b[64 + DC_WORD];
            bool start = true;
            any = true;
            while (!have && fgets(b, sizeof(b), f)) {
                if (start) have = !strncmp(b, key, kl) && (b[kl] == '\t' || b[kl] == '<');
                start = strchr(b, '\n') != NULL;
            }
            fclose(f);
        }
        if (have) say = "Already in My words";
        else if (text && *text && (f = fopen(p, "ab"))) {
            if (!any) fputs("#separator:tab\n#html:true\n", f);
            cd_put(f, key, kl);
            if (sentence && *sentence) { fputs("<br><br>", f); cd_put(f, sentence, strlen(sentence)); }
            fputc('\t', f);
            char pos = 0;
            int n = 0, same = 0;                           /* at most 3 meanings as a noun, 3 as a verb... */
            for (char *m = text; m && *m && n < 7; ) {
                char *e = strchr(m, '|');
                const size_t l = e ? (size_t)(e - m) : strlen(m);
                if (l > 2 && m[1] == ':' && (same = m[0] == pos ? same + 1 : 1) <= 3) {
                    if (n) fputs("<br>", f);
                    if (m[0] != pos) { pos = m[0]; fprintf(f, "(%s) ", pos == 'n' ? "noun" : pos == 'v' ? "verb" : pos == 'a' ? "adjective" : pos == 'r' ? "adverb" : "word"); }
                    cd_put(f, m + 2, l - 2);
                    n++;
                }
                m = e ? e + 1 : NULL;
            }
            fputc('\n', f);
            const bool bad = ferror(f);
            say = fclose(f) == 0 && !bad ? "Saved in Flashcards > My words" : "Couldn't write to the SD card";
        }
    }
    if (d) fclose(d);
    free(line); free(base);
    return say;
}

/* ---- studying ---- */
/* Wraps text with line breaks in width w from the first baseline y, at most max lines. Returns the lines it takes. */
static int cd_wrap(const font_t *f, int x, int y, int w, int lh, int max, const char *s, bool centre, bool draw)
{
    int ln = 0;
    while (*s) {
        size_t i = 0, brk = 0;
        int wd = 0;
        while (s[i] && s[i] != '\n') {
            const char *p = s + i;
            const int g = font_cp_width(f, utf8_next(&p));
            if (wd + g > w && s[i] != ' ') { if (brk) i = brk; else if (!i) i = (size_t)(p - s); break; }      /* a word too long is cut */
            wd += g;
            if (s[i] == ' ') brk = i;
            i = (size_t)(p - s);
        }
        if (draw && ln < max) {
            char b[260];
            const bool more = ln == max - 1 && s[i] && s[i + strspn(s + i, " \n")];
            snprintf(b, sizeof(b), "%.*s%s", (int)(i < 250 ? i : 250), s, more ? "..." : "");
            if (centre) font_text(f, x + (w - font_width(f, b)) / 2, y + ln * lh, b, 3, 0); else font_text(f, x, y + ln * lh, b, 3, w);
        }
        ln++;
        s += i;
        while (*s == ' ') s++;
        if (*s == '\n') s++;
    }
    return ln;
}
/* Text in a box, as large as fits; short text is centred. Returns the height used. */
static int cd_box(int y, int h, const char *s, bool middle, bool draw)
{
    const struct { const font_t *f; int lh; } fs[4] = { { &font_title, 58 }, { &font_read_l, 50 }, { &font_body, 42 }, { &font_small, 34 } };
    const int x = 40, w = SCR_W - 80;
    int k = 0, n = 0;
    for (; k < 4; k++) { n = cd_wrap(fs[k].f, x, 0, w, fs[k].lh, 999, s, false, false); if (n * fs[k].lh <= h && (k || n <= 6)) break; }
    if (k == 4) k = 3;
    const int max = h / fs[k].lh, nl = n < max ? n : max, used = nl * fs[k].lh;
    if (draw) cd_wrap(fs[k].f, x, y + (middle ? (h - used) / 2 : 0) + fs[k].lh * 3 / 4, w, fs[k].lh, max, s, n <= 4, true);
    return used;
}
#define CS_Y0 172                                          /* the card */
#define CS_BY 1040                                         /* the buttons */
#define CS_BH 110
static void cs_button(int x, int y, int w, int h, const char *a, const char *b, bool on)
{
    if (on) fb_rect(x, y, w, h, L_LIGHT);
    fb_frame(x, y, w, h, on ? 5 : 3, L_BLACK);
    if (!b) { font_text_c(&font_body, x + w / 2, y + h / 2 + 11, a, 3); return; }
    font_text_c(&font_body, x + w / 2, y + h / 2 - 4, a, 3);
    font_text_c(&font_small, x + w / 2, y + h / 2 + 34, b, 3);
}
static void cs_title(const char *name, char *t, size_t n) { strlcpy(t, name, n); char *dot = strrchr(t, '.'); if (dot) *dot = 0; }
static void cs_draw(int i, const char *q, const char *a)   /* a: NULL while it is a question */
{
    char s[CD_NAME + 40];
    cs_title(s_cd->name, s, sizeof(s));
    draw_header(s);
    cd_count_t k;
    cd_count(&k);
    snprintf(s, sizeof(s), "New %d   Learning %d   Review %d", k.fresh, k.learn, k.review);
    font_text(&font_small, 28, 138, s, 2, SCR_W - 330);
    if (s_cd->undo.i >= 0) cs_button(SCR_W - 300, 104, 110, 52, "Undo", NULL, false);
    cs_button(SCR_W - 180, 104, 160, 52, "Set aside", NULL, false);
    if (!a) {
        cd_box(CS_Y0, CS_BY - CS_Y0 - 30, q, true, true);
        cs_button(24, CS_BY, SCR_W - 48, CS_BH, "Show the answer", NULL, false);
        draw_footer("POWER, VOL- or a tap: answer    HOME: back");
        return;
    }
    const int room = CS_BY - CS_Y0 - 30;
    const int qh = cd_box(CS_Y0, room * 2 / 5, q, false, false);
    cd_box(CS_Y0, room * 2 / 5, q, false, true);
    const int y = CS_Y0 + qh + 24;
    fb_rect(40, y, SCR_W - 80, 3, L_DARK);
    cd_box(y + 20, CS_BY - y - 40, a, qh < room / 3 && strlen(a) < 120, true);
    static const char *const lab[4] = { "Again", "Hard", "Good", "Easy" };
    const cd_rec_t *r = i == -2 ? &s_cd->pool[0].r : &CD_AT(i)->r;
    const int w = (SCR_W - 48 + 10) / 4;
    for (int g = 0; g < 4; g++) {
        char b[16];
        cd_when(r, g, CD_NOW(), b, sizeof(b));
        cs_button(24 + g * w, CS_BY, w - 10, CS_BH, lab[g], b, g == 2);
    }
    draw_footer("VOL+: Again    VOL- or POWER: Good    HOME: back");
}
static void cs_show(bool full)                             /* the card's part of the screen; now and then all of it */
{
    if (!full && s_partials_since_full < PU_FULL_EVERY && pu_begin_all(0, HDR_H, SCR_W, SCR_H - HDR_H)) show_partial_now(); else show_full();
}
/* Nothing left today. False: back to the decks. */
static bool cs_finish(void)
{
    while (s_fatal == ESP_OK) {
        char s[CD_NAME];
        cd_count_t k;
        cd_count(&k);
        cs_title(s_cd->name, s, sizeof(s));
        draw_header(s);
        font_text_c(&font_title, SCR_W / 2, 330, !s_cd->h.total ? "No cards in this deck" : "Done for today", 3);
        int y = 410;
        if (!s_cd->h.total) { font_text_c(&font_body, SCR_W / 2, y, "It needs one card a line: front, tab, back.", 2); y += 46; }
        if (s_cd->h.done) { snprintf(s, sizeof(s), s_cd->h.done == 1 ? "%d answer today" : "%d answers today", s_cd->h.done); font_text_c(&font_body, SCR_W / 2, y, s, 3); y += 46; }
        if (k.learn) {
            const uint32_t now = CD_NOW();
            const int m = k.soon > now ? (int)((k.soon - now + 59) / 60) : 0;
            snprintf(s, sizeof(s), "Still learning %d: the next in %d min", k.learn, m);
            font_text_c(&font_body, SCR_W / 2, y, s, 2); y += 46;
        }
        if (k.tomorrow) { snprintf(s, sizeof(s), k.tomorrow == 1 ? "%d card to review tomorrow" : "%d cards to review tomorrow", k.tomorrow); font_text_c(&font_body, SCR_W / 2, y, s, 2); y += 46; }
        if (s_cd->save_failed) { font_text_c(&font_body, SCR_W / 2, y, "Some answers couldn't be saved to the card!", 3); y += 46; }
        int undone = 0;
        for (int i = 0; i < s_cd->n; i++) undone += CD_AT(i)->r.state == CD_NEW;
        const int more = s_cd->fresh + undone, b0 = 720, bh = 96;
        const bool room = !cd_full() || undone;
        if (more && room) { snprintf(s, sizeof(s), "Learn %d more new card%s", more < 10 ? more : 10, more == 1 ? "" : "s"); cs_button(60, b0, SCR_W - 120, bh, s, NULL, false); }
        if (more && !room) font_text_c(&font_small, SCR_W / 2, b0 + 40, "There's no room to start more: 3000 cards is the most.", 2);
        if (k.aside) { snprintf(s, sizeof(s), "Bring back %d set aside", k.aside); cs_button(60, b0 + 120, SCR_W - 120, bh, s, NULL, false); }
        if (s_cd->undo.i >= 0) cs_button(60, b0 + 240, SCR_W - 120, bh, "Undo the last answer", NULL, false);
        draw_footer("HOME: back to the decks");
        show_full();
        while (s_fatal == ESP_OK) {
            const event_t e = wait_event(-1);
            if (e.type == EV_HOME || e.type == EV_SELECT) return false;
            if (e.type != EV_TAP) continue;
            if (e.y >= b0 && e.y < b0 + bh && more && room) {
                const int x = s_cd->h.newd + 10 - cd_limit();
                s_cd->h.extra = (uint16_t)(x > 0 ? x : 0);
                cd_scan(); cd_save(-1);
                return true;
            }
            if (e.y >= b0 + 120 && e.y < b0 + 120 + bh && k.aside) {
                for (int i = 0; i < s_cd->n; i++) if (CD_AT(i)->r.state & CD_ASIDE) { hw_wdt_feed(); CD_AT(i)->r.state &= ~CD_ASIDE; cd_save(i); }
                s_cd->undo.i = -1;
                break;
            }
            if (e.y >= b0 + 240 && e.y < b0 + 240 + bh && s_cd->undo.i >= 0) return true;
            if (cd_pick() != -1) return true;               /* one has come due meanwhile */
        }
        if (cd_pick() != -1) return true;
    }
    return false;
}
static void cs_study(const char *name)
{
    if (!cd_open(name)) { cd_close(); draw_message("Flashcards", "Couldn't open this deck", NULL); draw_footer("Any button: back"); show_full(); wait_event(-1); return; }
    cd_save(-1);
    cd_text_t *t = malloc(sizeof(*t));
    char *q = malloc(CD_FRONT + 16), *a = malloc(CD_FRONT + CD_BACK + 32), p[300];
    if (!t || !q || !a) s_fatal = ESP_ERR_NO_MEM;
    snprintf(p, sizeof(p), "%s/%s", CD_DIR, name);
    bool full = true;
    int again = -1;                                        /* undone: show this one */
    while (s_fatal == ESP_OK) {
        const uint32_t day = cd_day(CD_NOW());
        if (day != s_cd->h.day) { s_cd->h.day = day; s_cd->h.newd = s_cd->h.done = s_cd->h.extra = 0; s_cd->undo.i = -1; cd_scan(); }
        const int i = again >= 0 ? again : cd_pick();
        again = -1;
        if (i == -1) {
            const bool un = s_cd->undo.i >= 0;
            if (!cs_finish()) break;
            if (un && s_cd->undo.i >= 0 && cd_pick() == -1) again = cd_undo();
            full = true;
            continue;
        }
        FILE *f = fopen(p, "rb");
        const cd_card_t *c = i == -2 ? &s_cd->pool[0] : CD_AT(i);
        const bool got = f && c->off && !fseek(f, (long)c->off - 1, SEEK_SET) && cd_next(f, &s_cd->fmt, t) && t->id == c->r.id;
        if (f) fclose(f);
        if (!got) { draw_message("Flashcards", "The deck changed, or the card came out.", "Open it again."); draw_footer("Any button: back"); show_full(); wait_event(-1); break; }
        const char *cl = strstr(t->f, "{{c");
        const bool cloze = cl && isdigit((unsigned char)cl[3]);
        cd_clean(t->f, q, CD_FRONT + 16, true);
        size_t n = 0;
        if (cloze) { cd_clean(t->f, a, CD_FRONT + 16, false); n = strlen(a); if (t->nb) a[n++] = '\n'; }
        cd_clean(t->b, a + n, CD_BACK + 16, false);
        bool shown = false, leave = false;
        cs_draw(i, q, NULL);
        cs_show(full);
        full = false;
        while (s_fatal == ESP_OK) {
            const event_t e = wait_event(-1);
            int g = -1;
            if (e.type == EV_HOME) { leave = true; break; }
            if (e.type == EV_PREV || (e.type == EV_TAP && e.y >= HDR_H && e.y < 164 && e.x >= SCR_W - 310 && e.x < SCR_W - 185)) {
                if (s_cd->undo.i < 0) continue;
                again = cd_undo();
                break;
            }
            if (e.type == EV_TAP && e.y >= HDR_H && e.y < 164) { if (e.x < SCR_W - 185) continue; g = 4; }
            else if (!shown) {
                if (e.type != EV_TAP && e.type != EV_SELECT && e.type != EV_DOWN && e.type != EV_NEXT) continue;
                if (e.type == EV_TAP && e.y < HDR_H) continue;
                shown = true;
                cs_draw(i, q, a);
                cs_show(false);
                continue;
            } else if (e.type == EV_UP) g = 0;
            else if (e.type == EV_SELECT || e.type == EV_DOWN || e.type == EV_NEXT) g = 2;
            else if (e.type == EV_TAP && e.y >= CS_BY - 10 && e.y < CS_BY + CS_BH + 10) { g = (e.x - 24) * 4 / (SCR_W - 48); g = g < 0 ? 0 : g > 3 ? 3 : g; }
            if (g < 0) continue;
            if (!cd_answer(i, g)) {                        /* the reviews go on */
                draw_message("Flashcards", "No room for more new cards in this deck.", "The ones you have started go on.");
                draw_footer("Any button: go on");
                show_full();
                wait_event(-1);
                full = true;
            }
            break;
        }
        if (leave) break;
    }
    free(t); free(q); free(a);
    cd_close();
}

/* ---- the decks ---- */
#define DL_MAX 60
#define DL_PER 9
#define DL_Y0  116
#define DL_IH  96
#define DL_NY  996                                         /* "New cards a day" */
typedef struct { char name[CD_NAME]; int due, fresh; bool begun; } deck_t;
static int dl_cmp(const void *a, const void *b) { return strcasecmp(((const deck_t *)a)->name, ((const deck_t *)b)->name); }
static bool cd_is_deck(const char *n)
{
    const char *dot = strrchr(n, '.');
    return dot && n[0] != '.' && strlen(n) < CD_NAME && (!strcasecmp(dot, ".txt") || !strcasecmp(dot, ".tsv") || !strcasecmp(dot, ".csv"));
}
static int dl_scan(deck_t *v)
{
    int n = 0;
    mkdir(CD_DIR, 0775);
    DIR *d = opendir(CD_DIR);
    if (!d) return 0;
    for (struct dirent *e; n < DL_MAX && (e = readdir(d)); )
        if (e->d_type != DT_DIR && cd_is_deck(e->d_name)) { memset(&v[n], 0, sizeof(*v)); strlcpy(v[n++].name, e->d_name, CD_NAME); }
    closedir(d);
    qsort(v, (size_t)n, sizeof(*v), dl_cmp);
    const uint32_t now = CD_NOW(), day = cd_day(now);
    for (int i = 0; i < n; i++) {                          /* from the progress alone: the decks may be long */
        char p[300];
        cd_hdr_t h;
        cd_rec_t r;
        int undone = 0;
        hw_wdt_feed();
        cd_srs_path(v[i].name, p, sizeof(p));
        FILE *f = fopen(p, "rb");
        if (!f) continue;
        if (fread(&h, sizeof(h), 1, f) == 1 && cd_hdr_ok(&h)) {
            v[i].begun = true;
            while (fread(&r, sizeof(r), 1, f) == 1) {
                if (r.state == CD_NEW) undone++;
                v[i].due += r.state == CD_REVIEW ? r.due <= day : (r.state == CD_LEARN || r.state == CD_RELEARN) && r.due <= now + CD_AHEAD;
            }
            if (h.day != day) h.newd = h.extra = 0;
            const int left = cd_new_left(&h), have = (h.total > h.seen && h.seen < CD_CHUNK * CD_CHUNKS ? (int)(h.total - h.seen) : 0) + undone;
            v[i].fresh = have < left ? have : left;
        }
        fclose(f);
    }
    return n;
}
static void dl_draw(const deck_t *v, int n, int sel, int sure)
{
    char s[CD_NAME + 40];
    draw_header("Flashcards");
    if (!n) {
        font_text_c(&font_title, SCR_W / 2, 250, "No decks yet", 3);
        cd_wrap(&font_body, 44, 330, SCR_W - 88, 44, 14,
                "Anki decks: download one on your phone (ankiweb.net/shared/decks has many) and send the .apkg file with Get books > From your phone.\n\n"
                "Your own: a text file with one card a line, the front, a tab, then the back. Send it the same way, or copy it to the card's \"cards\" folder.\n\n"
                "Or hold a word while reading and choose \"Make a card\".", false, true);
    }
    const int page = sel / DL_PER;
    for (int i = page * DL_PER; i < n && i < (page + 1) * DL_PER; i++) {
        const int y = DL_Y0 + i % DL_PER * DL_IH;
        if (i == sel) { fb_rect(22, y + 4, SCR_W - 44, DL_IH - 8, L_LIGHT); fb_frame(22, y + 4, SCR_W - 44, DL_IH - 8, 3, L_BLACK); }
        cs_title(v[i].name, s, sizeof(s));
        font_text(&font_body, 44, y + 45, s, 3, SCR_W - 44 - 180);
        if (!v[i].begun) strlcpy(s, "Not started", sizeof(s));
        else if (!v[i].due && !v[i].fresh) strlcpy(s, "Done for today", sizeof(s));
        else snprintf(s, sizeof(s), "%d to review, %d new", v[i].due, v[i].fresh);
        font_text(&font_small, 46, y + 79, s, 2, 0);
        const bool ask = i == sure;
        const int w = ask ? 130 : 62;
        fb_rect(SCR_W - 34 - w, y + 17, w, 62, L_WHITE);
        fb_frame(SCR_W - 34 - w, y + 17, w, 62, ask ? 5 : 2, L_BLACK);
        font_text_c(&font_small, SCR_W - 34 - w / 2, y + 57, ask ? "Delete?" : "X", 3);
    }
    snprintf(s, sizeof(s), "New cards a day, in each deck: %d", cd_limit());
    if (n) cs_button(24, DL_NY, SCR_W - 48, 78, s, NULL, false);
    if (sure >= 0) strlcpy(s, "\"Delete?\" removes the deck and your progress in it", sizeof(s));
    else if (n > DL_PER) snprintf(s, sizeof(s), "Page %d of %d    POWER or tap: study    HOME: back", page + 1, (n + DL_PER - 1) / DL_PER);
    else strlcpy(s, n ? "POWER or tap: study    HOME: back" : "HOME: back", sizeof(s));
    draw_footer(s);
}
static void app_cards(void)
{
    deck_t *v = sd_mount() == ESP_OK ? calloc(DL_MAX, sizeof(*v)) : NULL;
    if (!v || !s_time_valid) {
        draw_message("Flashcards", v ? "The clock isn't set yet" : "Needs the SD card", v ? "Open the Dashboard once: it sets it." : NULL);
        draw_footer("Any button: back");
        show_full();
        wait_event(-1);
        free(v);
        return;
    }
    int n = dl_scan(v), sel = 0, sure = -1;
    dl_draw(v, n, sel, sure);
    show_full();
    while (s_fatal == ESP_OK) {
        const event_t e = wait_event(-1);
        if (e.type == EV_HOME) break;
        if (!n) continue;
        int to = sel, open = -1, ask = -1;
        const int pg = sel / DL_PER, np = (n + DL_PER - 1) / DL_PER;
        bool whole = false;
        if (e.type == EV_UP) to = (sel + n - 1) % n;
        else if (e.type == EV_DOWN) to = (sel + 1) % n;
        else if (e.type == EV_NEXT || e.type == EV_SWIPE_L) to = (pg + 1) % np * DL_PER;
        else if (e.type == EV_PREV || e.type == EV_SWIPE_R) to = (pg + np - 1) % np * DL_PER;
        else if (e.type == EV_SELECT) open = sel;
        else if (e.type == EV_TAP && e.y >= DL_Y0 && e.y < DL_Y0 + DL_PER * DL_IH) {
            const int i = pg * DL_PER + (e.y - DL_Y0) / DL_IH;
            if (i >= n) { if (sure < 0) continue; }
            else if (e.x >= SCR_W - (i == sure ? 170 : 110)) {
                if (i == sure) {
                    char p[300];
                    snprintf(p, sizeof(p), "%s/%s", CD_DIR, v[i].name);
                    if (unlink(p) == 0) { cd_srs_path(v[i].name, p, sizeof(p)); unlink(p); }
                    n = dl_scan(v);
                    to = to < n ? to : n ? n - 1 : 0;
                    whole = true;
                } else { ask = i; to = i; }
            } else if (sure < 0) open = i;
        } else if (e.type == EV_TAP && sure < 0 && e.y >= DL_NY && e.y < DL_NY + 78) {
            static const char *const vals[] = { "5", "10", "15", "20", "30", "50", "100", "0" };
            int k = 0;
            while (k < 8 && atoi(vals[k]) != cd_limit()) k++;
            cfg_set("cards_new", vals[k < 7 ? k + 1 : 0]);
            if (cfg_save() != ESP_OK) sdlog("flashcards: the setting couldn't be saved");
            n = dl_scan(v);
        } else if (sure < 0) continue;
        if (open >= 0 && sure < 0) {
            char name[CD_NAME];
            strlcpy(name, v[open].name, sizeof(name));
            free(v); v = NULL;                             /* the deck needs the room */
            cs_study(name);
            if (s_fatal != ESP_OK) return;
            v = calloc(DL_MAX, sizeof(*v));
            if (!v) { s_fatal = ESP_ERR_NO_MEM; return; }
            n = dl_scan(v);
            sel = open < n ? open : 0;
            dl_draw(v, n, sel, -1);
            show_full();
            continue;
        }
        if (to / DL_PER != pg) whole = true;
        if (!whole) partial_prepare(0, DL_Y0, SCR_W, SCR_H - DL_Y0);
        sel = to; sure = ask;
        dl_draw(v, n, sel, sure);
        if (whole) show_full(); else partial_show();
    }
    free(v);
}
