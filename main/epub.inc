/* EPUB books: converted once to plain text, then read by the normal reader.
 *
 * An EPUB is a zip file: META-INF/container.xml names the package (.opf) file, whose manifest lists the
 * chapters (XHTML) and whose spine gives their reading order. The first time a book is opened, each spine
 * chapter is inflated, its HTML is turned into paragraphs of text, and the result is saved as
 * custom/epub/<book name>.<file size>.txt. After that the book opens at once, and progress and bookmarks work
 * the same as for .txt books (they are keyed by the .epub's name and point into the converted text).
 *
 * Next to the text go: .toc (chapter list), .fmt (bold, italics, headings, centring; see "styles" below) and
 * .cov (the cover for the sleep screen, cover.inc). The styles are kept out of the text so that positions and
 * bookmarks made before there were any still fit. A picture is U+FFFC on a line of its own; what is known about each
 * is in .pic, and the ones already seen are in .pix (pics.inc). .lnk has the links inside the book. Books converted
 * before there were pictures (no .lnk) are converted again, and their positions and bookmarks moved to match.
 *
 * This firmware doesn't turn on the chip's PSRAM, so nothing is held whole: chapters are inflated through a 32 KB window
 * with the ROM's tinfl, and the HTML is parsed byte by byte as it comes out.
 */
#include <ctype.h>
#include "miniz.h"

#define EPUB_DIR      CUSTOM_DIR "/epub"
#define EP_POOL       16384                 /* manifest: "id\0path\0" for each (X)HTML item */
#define EP_SPINE_MAX  600
#define EP_PATH_MAX   256

static void draw_message(const char *title, const char *l1, const char *l2);

static bool is_epub(const char *n)
{
    const size_t l = strlen(n);
    return l > 5 && !strcasecmp(n + l - 5, ".epub");
}

/* ---- zip ---- */
typedef struct { uint32_t ofs, csize, usize; uint16_t method; bool found; } ep_loc_t;
typedef struct {
    FILE *f;
    uint32_t cd_ofs, cd_n;
    uint8_t *in;                            /* 4 KB input buffer */
    uint8_t *dict;                          /* 32 KB inflate window */
    tinfl_decompressor *d;
    bool stop;                              /* set by out(): it has seen enough */
} ep_zip_t;
#define EP_IN 4096

static uint16_t rd16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static bool zip_open(ep_zip_t *z, long size)
{
    const long tail = size < EP_IN ? size : EP_IN;
    if (tail < 22 || fseek(z->f, size - tail, SEEK_SET) || fread(z->in, 1, tail, z->f) != (size_t)tail) return false;
    for (long i = tail - 22; i >= 0; i--)
        if (rd32(z->in + i) == 0x06054b50) {
            z->cd_n = rd16(z->in + i + 10);
            z->cd_ofs = rd32(z->in + i + 16);
            return z->cd_ofs < (uint32_t)size;
        }
    return false;
}

/* Calls fn(name, loc, user) for each entry in the central directory. */
typedef void (*zip_each_fn)(const char *name, const ep_loc_t *loc, void *u);
static bool zip_each(ep_zip_t *z, zip_each_fn fn, void *u)
{
    if (fseek(z->f, z->cd_ofs, SEEK_SET)) return false;
    char name[EP_PATH_MAX];
    for (uint32_t i = 0; i < z->cd_n; i++) {
        uint8_t h[46];
        if (fread(h, 1, 46, z->f) != 46 || rd32(h) != 0x02014b50) return false;
        const int nl = rd16(h + 28), skip = rd16(h + 30) + rd16(h + 32);
        ep_loc_t loc = { .ofs = rd32(h + 42), .csize = rd32(h + 20), .usize = rd32(h + 24), .method = rd16(h + 10), .found = true };
        if (nl < (int)sizeof(name)) {
            if (fread(name, 1, nl, z->f) != (size_t)nl) return false;
            name[nl] = 0;
            const long here = ftell(z->f);
            fn(name, &loc, u);
            if (fseek(z->f, here + skip, SEEK_SET)) return false;
        } else if (fseek(z->f, nl + skip, SEEK_CUR)) return false;
    }
    return true;
}

/* Streams one entry's uncompressed bytes to out(). */
typedef void (*zip_out_fn)(const uint8_t *p, size_t n, void *u);
static bool zip_stream(ep_zip_t *z, const ep_loc_t *e, zip_out_fn out, void *u)
{
    uint8_t h[30];
    if (fseek(z->f, e->ofs, SEEK_SET) || fread(h, 1, 30, z->f) != 30 || rd32(h) != 0x04034b50) return false;
    if (fseek(z->f, rd16(h + 26) + rd16(h + 28), SEEK_CUR)) return false;
    z->stop = false;
    uint32_t left = e->csize;
    if (e->method == 0) {                              /* stored */
        while (left) {
            const size_t n = fread(z->in, 1, left < EP_IN ? left : EP_IN, z->f);
            if (!n) return false;
            out(z->in, n, u);
            if (z->stop) return true;
            left -= n;
        }
        return true;
    }
    if (e->method != 8) return false;                  /* only deflate */
    tinfl_init(z->d);
    size_t in_ofs = 0, in_avail = 0, out_ofs = 0;
    for (;;) {
        if (!in_avail && left) {
            in_avail = fread(z->in, 1, left < EP_IN ? left : EP_IN, z->f);
            if (!in_avail) return false;
            left -= in_avail;
            in_ofs = 0;
        }
        size_t in_sz = in_avail, out_sz = TINFL_LZ_DICT_SIZE - out_ofs;
        const tinfl_status st = tinfl_decompress(z->d, z->in + in_ofs, &in_sz, z->dict, z->dict + out_ofs, &out_sz,
                                                 left ? TINFL_FLAG_HAS_MORE_INPUT : 0);
        in_ofs += in_sz; in_avail -= in_sz;
        if (out_sz) out(z->dict + out_ofs, out_sz, u);
        if (z->stop) return true;
        out_ofs = (out_ofs + out_sz) & (TINFL_LZ_DICT_SIZE - 1);
        if (st == TINFL_STATUS_DONE) return true;
        if (st < 0) return false;
        if (st == TINFL_STATUS_NEEDS_MORE_INPUT && !left && !in_avail) return false;
    }
}

/* ---- a streaming XML/HTML tokenizer ---- */
typedef struct xtok xtok_t;
struct xtok {
    int st;                                 /* 0 text, 1 tag, 2 entity, 3 comment */
    char tag[1024]; int tl; char quote;
    char ent[12]; int el;
    char last2[2];
    void (*on_tag)(xtok_t *t, const char *tag);
    void (*on_text)(xtok_t *t, const char *s, int n);
    void *u;
};

static int utf8_put(char *o, uint32_t c)
{
    if (c < 0x80) { o[0] = c; return 1; }
    if (c < 0x800) { o[0] = 0xC0 | c >> 6; o[1] = 0x80 | (c & 0x3F); return 2; }
    if (c < 0x10000) { o[0] = 0xE0 | c >> 12; o[1] = 0x80 | (c >> 6 & 0x3F); o[2] = 0x80 | (c & 0x3F); return 3; }
    o[0] = 0xF0 | c >> 18; o[1] = 0x80 | (c >> 12 & 0x3F); o[2] = 0x80 | (c >> 6 & 0x3F); o[3] = 0x80 | (c & 0x3F); return 4;
}

static const struct { const char *n; uint16_t c; } s_ents[] = {
    {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"nbsp", ' '}, {"ensp", ' '},
    {"emsp", ' '}, {"thinsp", ' '}, {"mdash", 0x2014}, {"ndash", 0x2013}, {"hellip", 0x2026}, {"lsquo", 0x2018},
    {"rsquo", 0x2019}, {"ldquo", 0x201C}, {"rdquo", 0x201D}, {"laquo", 0xAB}, {"raquo", 0xBB}, {"copy", 0xA9},
    {"reg", 0xAE}, {"bull", 0x2022}, {"middot", 0xB7}, {"deg", 0xB0}, {"times", 0xD7}, {"pound", 0xA3},
    {"euro", 0x20AC}, {"sect", 0xA7}, {"para", 0xB6}, {"shy", 0xAD},
};

static void xtok_entity(xtok_t *t)
{
    t->ent[t->el] = 0;
    uint32_t c = 0;
    if (t->ent[0] == '#') c = (t->ent[1] == 'x' || t->ent[1] == 'X') ? strtoul(t->ent + 2, NULL, 16) : strtoul(t->ent + 1, NULL, 10);
    else for (size_t i = 0; i < sizeof(s_ents) / sizeof(s_ents[0]); i++) if (!strcmp(t->ent, s_ents[i].n)) { c = s_ents[i].c; break; }
    if (c == 0xA0) c = ' ';
    if (!c || c == 0xAD) return;                       /* unknown, or a soft hyphen */
    char o[4];
    t->on_text(t, o, utf8_put(o, c));
}

static void xtok_feed(xtok_t *t, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        const char c = (char)p[i];
        switch (t->st) {
        case 0:
            if (c == '<') { t->st = 1; t->tl = 0; t->quote = 0; }
            else if (c == '&') { t->st = 2; t->el = 0; }
            else {                                     /* a run of plain text in one call */
                size_t j = i + 1;
                while (j < n && p[j] != '<' && p[j] != '&') j++;
                t->on_text(t, (const char *)p + i, (int)(j - i));
                i = j - 1;
            }
            break;
        case 1:
            if (t->quote) { if (c == t->quote) t->quote = 0; }
            else if (c == '"' || c == '\'') { if (t->tl && t->tag[0] != '!') t->quote = c; }
            else if (c == '>') { t->tag[t->tl] = 0; t->st = 0; if (t->tag[0] != '!' && t->tag[0] != '?') t->on_tag(t, t->tag); break; }
            if (t->tl < (int)sizeof(t->tag) - 1) t->tag[t->tl++] = c;
            if (t->tl == 3 && !memcmp(t->tag, "!--", 3)) { t->st = 3; t->last2[0] = t->last2[1] = 0; }
            break;
        case 2:
            if (c == ';') { xtok_entity(t); t->st = 0; }
            else if (t->el < (int)sizeof(t->ent) - 1 && (isalnum((unsigned char)c) || c == '#')) t->ent[t->el++] = c;
            else {                                     /* not an entity after all: give back what we took */
                t->on_text(t, "&", 1); t->on_text(t, t->ent, t->el); t->st = 0;
                i--;
            }
            break;
        case 3:
            if (c == '>' && t->last2[0] == '-' && t->last2[1] == '-') t->st = 0;
            t->last2[0] = t->last2[1]; t->last2[1] = c;
            break;
        }
    }
}

/* the tag's name, lower case, without a namespace prefix; returns whether it's a closing tag */
static bool tag_name(const char *tag, char *name, size_t sz)
{
    const bool close = *tag == '/';
    if (close) tag++;
    const char *colon = NULL, *e = tag;
    while (*e && !isspace((unsigned char)*e) && *e != '/') { if (*e == ':') colon = e; e++; }
    if (colon) tag = colon + 1;
    size_t k = 0;
    for (; tag < e && k < sz - 1; tag++) name[k++] = tolower((unsigned char)*tag);
    name[k] = 0;
    return close;
}

/* value of attribute key in a tag, or false */
static bool tag_attr(const char *tag, const char *key, char *out, size_t sz)
{
    const size_t kl = strlen(key);
    for (const char *p = tag; (p = strstr(p, key)); p += kl) {
        if (p == tag || !isspace((unsigned char)p[-1])) continue;
        const char *q = p + kl;
        while (isspace((unsigned char)*q)) q++;
        if (*q != '=') continue;
        q++;
        while (isspace((unsigned char)*q)) q++;
        const char qc = *q;
        if (qc != '"' && qc != '\'') continue;
        q++;
        size_t k = 0;
        while (*q && *q != qc && k < sz - 1) out[k++] = *q++;
        out[k] = 0;
        return true;
    }
    return false;
}

/* ---- paths ---- */
/* dir (ending in '/' or empty) + href, with %XX decoded, #fragment dropped, and ./ ../ resolved */
static void path_join(const char *dir, const char *href, char *out, size_t sz)
{
    char tmp[EP_PATH_MAX * 2];
    size_t k = strlcpy(tmp, dir, sizeof(tmp));
    for (const char *h = href; *h && *h != '#' && k < sizeof(tmp) - 1; h++) {
        if (*h == '%' && isxdigit((unsigned char)h[1]) && isxdigit((unsigned char)h[2])) {
            char hx[3] = { h[1], h[2], 0 };
            tmp[k++] = (char)strtol(hx, NULL, 16); h += 2;
        } else tmp[k++] = *h;
    }
    tmp[k] = 0;
    size_t o = 0;
    for (char *seg = tmp, *next; seg; seg = next) {
        next = strchr(seg, '/');
        if (next) *next++ = 0;
        if (!*seg || !strcmp(seg, ".")) continue;
        if (!strcmp(seg, "..")) {                      /* drop the last segment written */
            while (o > 0 && out[o - 1] != '/') o--;
            if (o > 0) o--;
            continue;
        }
        if (o && o < sz - 1) out[o++] = '/';
        for (; *seg && o < sz - 1; seg++) out[o++] = *seg;
    }
    out[o < sz ? o : sz - 1] = 0;
}

/* ---- styles ----
 * <book>.fmt is a list of 32-bit words in text order: bits 0-23 = offset in the text, bits 24-31 = the style from
 * there on. They come from the tags and from the book's style sheets, of which this much is understood:
 * font-weight, font-style and text-align, for the selectors "tag", ".class", "tag.class" and one of those inside
 * another ("div.poem p"). Anything else in the sheets is skipped. */
enum { ST_B = 1, ST_I = 2, ST_H = 0x0C, ST_CENTER = 0x10, ST_RIGHT = 0x20, ST_QUOTE = 0x40, ST_BR = 0x80 };
#define ST_LEVEL(s)  (((s) & ST_H) >> 2)      /* 0 = text, 1..3 = heading */
#define CSS_MAX      300
#define CSS_FILES    8
#define ST_DEPTH     48
#define ST_CLASSES   3
typedef struct { uint32_t tag, cls, atag, acls; uint8_t set, val; } css_rule_t;    /* hashes, 0 = any; a... = the element around it */
typedef struct { uint32_t tag, cls[ST_CLASSES]; uint8_t before; } st_elem_t;
typedef struct {
    int n, depth;
    char prev; bool comment;
    char sel[256]; int sl;
    char dec[80]; int dl;
    uint8_t set, val;
    css_rule_t r[CSS_MAX];
} css_t;

static uint32_t st_hash(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h ? h : 1;
}
/* one declaration ("text-align: center") -> bits to change and their values */
static void css_decl(const char *d, uint8_t *set, uint8_t *val)
{
    while (isspace((unsigned char)*d)) d++;
    const char *v = strchr(d, ':');
    if (!v) return;
    size_t nl = v - d;
    while (nl && isspace((unsigned char)d[nl - 1])) nl--;
    v++;
    while (isspace((unsigned char)*v)) v++;
    uint8_t s = 0, b = 0;
    if (nl == 11 && !strncasecmp(d, "font-weight", 11)) {
        if (!strncasecmp(v, "bold", 4) || (v[0] >= '6' && v[0] <= '9')) { s = ST_B; b = ST_B; }
        else if (!strncasecmp(v, "normal", 6) || !strncasecmp(v, "light", 5) || (v[0] >= '1' && v[0] <= '5')) s = ST_B;
    } else if (nl == 10 && !strncasecmp(d, "font-style", 10)) {
        if (!strncasecmp(v, "italic", 6) || !strncasecmp(v, "oblique", 7)) { s = ST_I; b = ST_I; }
        else if (!strncasecmp(v, "normal", 6)) s = ST_I;
    } else if (nl == 10 && !strncasecmp(d, "text-align", 10)) {
        if (!strncasecmp(v, "center", 6)) { s = ST_CENTER | ST_RIGHT; b = ST_CENTER; }
        else if (!strncasecmp(v, "right", 5) || !strncasecmp(v, "end", 3)) { s = ST_CENTER | ST_RIGHT; b = ST_RIGHT; }
        else if (!strncasecmp(v, "left", 4) || !strncasecmp(v, "justify", 7) || !strncasecmp(v, "start", 5)) s = ST_CENTER | ST_RIGHT;
    }
    *set |= s;
    *val = (uint8_t)((*val & ~s) | b);
}
static bool css_simple(const char *s, size_t n, uint32_t *tag, uint32_t *cls)      /* "p", ".x" or "p.x" */
{
    char t[16];
    size_t k = 0;
    while (k < n && s[k] != '.') { if (k >= sizeof(t) || !isalnum((unsigned char)s[k])) return false; t[k] = tolower((unsigned char)s[k]); k++; }
    *tag = k ? st_hash(t, k) : 0;
    *cls = 0;
    if (k == n) return n > 0;
    s += k + 1; n -= k + 1;
    if (!n) return false;
    for (size_t i = 0; i < n; i++) if (!isalnum((unsigned char)s[i]) && s[i] != '-' && s[i] != '_' && !(s[i] & 0x80)) return false;
    *cls = st_hash(s, n);
    return true;
}
static void css_commit(css_t *c)
{
    c->sel[c->sl] = 0;
    for (char *s = c->sel, *next; s && c->set; s = next) {
        next = strchr(s, ',');
        if (next) *next++ = 0;
        const char *w[3]; size_t wl[3]; int n = 0;
        for (const char *p = s; *p && n < 3; ) {
            while (isspace((unsigned char)*p)) p++;
            if (!*p) break;
            w[n] = p;
            while (*p && !isspace((unsigned char)*p)) p++;
            wl[n] = p - w[n]; n++;
        }
        if (n < 1 || n > 2 || c->n >= CSS_MAX) continue;
        css_rule_t r = { .set = c->set, .val = c->val };
        if (!css_simple(w[n - 1], wl[n - 1], &r.tag, &r.cls)) continue;
        if (n == 2 && !css_simple(w[0], wl[0], &r.atag, &r.acls)) continue;
        if (n == 2 && r.atag == st_hash("body", 4) && !r.acls) r.atag = 0;       /* everything is inside body */
        c->r[c->n++] = r;
    }
}
static void css_feed(const uint8_t *p, size_t n, void *u)
{
    css_t *c = u;
    for (size_t i = 0; i < n; i++) {
        const char ch = (char)p[i], pv = c->prev;
        c->prev = ch;
        if (c->comment) { if (pv == '*' && ch == '/') { c->comment = false; c->prev = 0; } continue; }
        if (pv == '/' && ch == '*') {
            c->comment = true; c->prev = 0;
            if (!c->depth && c->sl) c->sl--; else if (c->depth && c->dl) c->dl--;     /* take back the '/' */
            continue;
        }
        const bool at = c->sl && c->sel[0] == '@';                     /* @media, @font-face...: skipped whole */
        if (ch == '{') { c->depth++; c->dl = 0; if (c->depth == 1) c->set = c->val = 0; }
        else if (ch == '}' || (ch == ';' && c->depth == 1)) {
            if (c->depth == 1 && !at) { c->dec[c->dl] = 0; css_decl(c->dec, &c->set, &c->val); }
            c->dl = 0;
            if (ch == '}') {
                if (c->depth == 1 && !at) css_commit(c);
                if (c->depth) c->depth--;
                if (!c->depth) c->sl = 0;
            }
        } else if (!c->depth) {
            if (ch == ';') c->sl = 0;                                  /* @import ...; */
            else if (c->sl < (int)sizeof(c->sel) - 1 && (c->sl || !isspace((unsigned char)ch))) c->sel[c->sl++] = ch;
        } else if (c->dl < (int)sizeof(c->dec) - 1) c->dec[c->dl++] = ch;
    }
}
static void css_reset(css_t *c) { c->depth = 0; c->prev = 0; c->comment = false; c->sl = c->dl = 0; }

/* what a book says about itself; full: also the author and language, which older caches lack */
typedef struct { char title[BOOK_NAME_MAX], author[BOOK_A_MAX], lang[12]; bool full; } ep_meta_t;

/* ---- conversion state ---- */
/* ---- pictures: what the zip holds, and how big each is ---- */
#define PIC_MAX   500
#define PIC_CHAR  "\xEF\xBF\xBC"                          /* U+FFFC, in the text where a picture goes */
typedef struct { uint32_t name; ep_loc_t loc; uint16_t w, h; } ep_img_t;      /* name: hash of its path; w = 0: can't be shown */
typedef struct { uint32_t at, zofs, csize, dofs[2]; uint16_t method, w, h, pad; } pic_t;    /* a record of .pic; dofs: in .pix, upright and landscape; 0 = not made yet, 1 = can't be */
/* reads the size from the start of a JPEG or PNG as it is inflated */
typedef struct { ep_zip_t *z; uint32_t pos, skip; int st, m, len, k; uint8_t b[32]; int w, h; } ep_dim_t;
static void ep_dim_feed(const uint8_t *p, size_t n, void *u)
{
    ep_dim_t *d = u;
    for (size_t i = 0; i < n; i++, d->pos++) {
        const uint8_t c = p[i];
        if (d->pos < 2) { d->b[d->pos] = c; continue; }
        if (d->b[0] == 0x89) {                             /* PNG: signature, then IHDR */
            d->b[d->pos] = c;
            if (d->pos < 28) continue;
            if (!memcmp(d->b + 12, "IHDR", 4) && !d->b[28]) { d->w = d->b[18] << 8 | d->b[19]; d->h = d->b[22] << 8 | d->b[23]; }
            d->z->stop = true; return;
        }
        if (d->b[0] != 0xFF || d->b[1] != 0xD8 || d->pos > 400000) { d->z->stop = true; return; }
        if (d->skip) { d->skip--; continue; }
        switch (d->st) {                                   /* JPEG: from marker to marker up to the frame header */
        case 0: if (c == 0xFF) d->st = 1; break;
        case 1:
            if (c == 0xFF) break;
            d->m = c; d->st = c == 0 || c == 1 || (c >= 0xD0 && c <= 0xD8) ? 0 : 2;
            if (c == 0xD9 || c == 0xDA) { d->z->stop = true; return; }
            break;
        case 2: d->len = c << 8; d->st = 3; break;
        case 3:
            d->len |= c;
            if (d->m >= 0xC0 && d->m <= 0xC2) { d->st = 4; d->k = 0; }
            else { d->skip = d->len > 2 ? d->len - 2 : 0; d->st = 0; }
            break;
        case 4:
            d->b[2 + d->k++] = c;
            if (d->k < 6) break;
            if (d->b[2] == 8 && (d->b[7] == 1 || d->b[7] == 3)) { d->h = d->b[3] << 8 | d->b[4]; d->w = d->b[5] << 8 | d->b[6]; }
            d->z->stop = true; return;
        }
    }
}

#define EP_LAB      64                       /* longest chapter label kept */
#define EP_LAB_POOL 8192
typedef struct {
    ep_zip_t z;
    char opf[EP_PATH_MAX], opf_dir[EP_PATH_MAX];
    ep_loc_t container, opf_loc, enc;
    bool drm;
    char *pool; int pool_len;
    uint16_t spine_path[EP_SPINE_MAX];      /* pool offsets of the spine chapters' paths */
    ep_loc_t spine_loc[EP_SPINE_MAX];
    int nspine;
    /* text output */
    FILE *out;
    char *ob; int obn; bool oerr;             /* our own output buffer (see ep_flush) */
    long written;
    int pend_nl; bool pend_space, line_start, c2;
    char skip[12];
    struct { char *t; int len, max; } md[3];   /* the first dc:title, dc:creator and dc:language */
    int md_in;                               /* the one being read, or -1 */
    ep_meta_t meta;
    /* chapter list: labels from the table of contents (NCX or EPUB 3 nav), else each chapter's first heading */
    char ncx[EP_PATH_MAX], nav[EP_PATH_MAX];
    ep_loc_t ncx_loc, nav_loc;
    char *lab; int lab_len;                  /* label pool; lab_off[i] = 1 + offset, 0 = no label */
    uint16_t lab_off[EP_SPINE_MAX];
    char cur[EP_LAB]; int cur_len; bool in_lab, in_toc_nav;
    char href[EP_PATH_MAX];
    int chap; bool in_head;                  /* the chapter being converted; capturing its first h1-h3 */
    int32_t chap_at[EP_SPINE_MAX];           /* text offset where each chapter starts; -1 = it had no text */
    /* styles */
    css_t *css; bool in_css;
    char css_path[CSS_FILES][EP_PATH_MAX]; ep_loc_t css_loc[CSS_FILES]; int ncss;
    st_elem_t st[ST_DEPTH]; int nst, st_over;
    uint8_t cur_st, last_st;                 /* in force now; last written to the .fmt file */
    bool br, tight;                          /* the coming line, or this one, follows a <br>, not a new paragraph */
    FILE *fmt; int nfmt;
    /* cover picture */
    char cover_id[96], cover[EP_PATH_MAX]; ep_loc_t cover_loc; int cover_rank;
    FILE *img; bool img_err;
    /* pictures and links */
    char dir[EP_PATH_MAX];                   /* the chapter's folder */
    ep_img_t *imgs; int nimgs;
    pic_t *pics; int npics;
    FILE *lnk, *anc; int nlnk, nanc;         /* links (from, to, target's hash) and anchors (hash, where) */
    bool lk_open; long lk_a; uint32_t lk_to;
    uint32_t anch[16]; int nanch;            /* anchors waiting for the text they stand before */
    /* where the text would be without the pictures, to move positions saved by an older version */
    long old; int o_nl; bool o_sp;
    struct ep_shift *map; int nmap; long shift;
} ep_t;
typedef struct ep_shift { uint32_t old, shift; } ep_shift_t;
#define EP_MAP_MAX 1500
static ep_shift_t *s_ep_map; static int s_ep_nmap;         /* the last conversion's, for epub_prepare() */
static long ep_moved(long off)
{
    long s = 0;
    for (int i = 0; i < s_ep_nmap && (long)s_ep_map[i].old <= off; i++) s = (long)s_ep_map[i].shift;
    return off + s;
}
static uint32_t ep_target(const char *path, const char *id)        /* a place in the book: "path#id", or the file itself */
{
    char b[EP_PATH_MAX + 100];
    snprintf(b, sizeof(b), "%s#%s", path, id);
    return st_hash(b, strlen(b));
}

static void ep_find_meta(const char *name, const ep_loc_t *loc, void *u)
{
    ep_t *e = u;
    if (!strcmp(name, "META-INF/container.xml")) e->container = *loc;
    if (!strcmp(name, "META-INF/encryption.xml")) e->enc = *loc;  /* fonts alone are fine; checked below */
    if (e->opf[0] && !strcmp(name, e->opf)) e->opf_loc = *loc;
    if (e->ncx[0] && !strcmp(name, e->ncx)) e->ncx_loc = *loc;
    if (e->nav[0] && !strcmp(name, e->nav)) e->nav_loc = *loc;
}
static void ep_find_spine(const char *name, const ep_loc_t *loc, void *u)
{
    ep_t *e = u;
    for (int i = 0; i < e->nspine; i++)
        if (!e->spine_loc[i].found && !strcmp(name, e->pool + e->spine_path[i])) e->spine_loc[i] = *loc;
    if (e->ncx[0] && !strcmp(name, e->ncx)) e->ncx_loc = *loc;
    if (e->nav[0] && !strcmp(name, e->nav)) e->nav_loc = *loc;
    if (e->cover[0] && !strcmp(name, e->cover)) e->cover_loc = *loc;
    for (int i = 0; i < e->ncss; i++) if (!strcmp(name, e->css_path[i])) e->css_loc[i] = *loc;
    const char *dot = strrchr(name, '.');
    if (dot && e->imgs && e->nimgs < PIC_MAX && (!strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg") || !strcasecmp(dot, ".png")))
        e->imgs[e->nimgs++] = (ep_img_t){ .name = st_hash(name, strlen(name)), .loc = *loc };
}

/* collects small files (container.xml, encryption.xml) into t->tag-sized text, via the tokenizer */
static void ep_on_tag_container(xtok_t *t, const char *tag)
{
    ep_t *e = t->u;
    char n[16], v[EP_PATH_MAX];
    if (!tag_name(tag, n, sizeof(n)) && !strcmp(n, "rootfile") && !e->opf[0] && tag_attr(tag, "full-path", v, sizeof(v)))
        path_join("", v, e->opf, sizeof(e->opf));
}
static void ep_on_tag_enc(xtok_t *t, const char *tag)
{
    ep_t *e = t->u;
    char n[20], v[EP_PATH_MAX];
    if (!tag_name(tag, n, sizeof(n)) && !strcmp(n, "cipherreference") && tag_attr(tag, "URI", v, sizeof(v)) && strstr(v, "htm"))
        e->drm = true;
}
static void ep_no_text(xtok_t *t, const char *s, int n) { }
static void ep_feed(const uint8_t *p, size_t n, void *u) { xtok_feed(u, p, n); }

static void ep_on_text_opf(xtok_t *t, const char *s, int n)
{
    ep_t *e = t->u;
    if (e->md_in < 0) return;
    char *o = e->md[e->md_in].t;
    int l = e->md[e->md_in].len;
    for (int i = 0; i < n && l < e->md[e->md_in].max - 1; i++) {
        const char c = s[i] == '\n' || s[i] == '\r' || s[i] == '\t' ? ' ' : s[i];
        if (c == ' ' && (!l || o[l - 1] == ' ')) continue;
        o[l++] = c;
    }
    o[l] = 0;
    e->md[e->md_in].len = l;
}
static void ep_on_tag_opf(xtok_t *t, const char *tag)
{
    ep_t *e = t->u;
    char n[16];
    const bool close = tag_name(tag, n, sizeof(n));
    for (int i = 0; i < 3; i++)
        if (!strcmp(n, i == 0 ? "title" : i == 1 ? "creator" : "language")) { e->md_in = !close && !e->md[i].len ? i : -1; return; }
    if (close) return;
    char id[96], href[EP_PATH_MAX], type[64], path[EP_PATH_MAX];
    if (!strcmp(n, "meta")) {                              /* EPUB 2: <meta name="cover" content="the picture's id"/> */
        if (tag_attr(tag, "name", id, sizeof(id)) && !strcmp(id, "cover")) tag_attr(tag, "content", e->cover_id, sizeof(e->cover_id));
        return;
    }
    if (!strcmp(n, "item")) {
        if (!tag_attr(tag, "id", id, sizeof(id)) || !tag_attr(tag, "href", href, sizeof(href))) return;
        if (!tag_attr(tag, "media-type", type, sizeof(type))) return;
        char props[64];
        if (strstr(type, "ncx")) { path_join(e->opf_dir, href, e->ncx, sizeof(e->ncx)); return; }
        if (!strcmp(type, "text/css")) { if (e->ncss < CSS_FILES) path_join(e->opf_dir, href, e->css_path[e->ncss++], EP_PATH_MAX); return; }
        if (!strcmp(type, "image/jpeg") || !strcmp(type, "image/jpg") || !strcmp(type, "image/png")) {
            const bool prop = tag_attr(tag, "properties", props, sizeof(props)) && strstr(props, "cover-image");
            const int rank = prop ? 3 : e->cover_id[0] && !strcmp(id, e->cover_id) ? 2 : strcasestr(id, "cover") || strcasestr(href, "cover") ? 1 : 0;
            if (rank > e->cover_rank) { e->cover_rank = rank; path_join(e->opf_dir, href, e->cover, sizeof(e->cover)); }
            return;
        }
        if (!strstr(type, "html")) return;
        path_join(e->opf_dir, href, path, sizeof(path));
        if (tag_attr(tag, "properties", props, sizeof(props)) && strstr(props, "nav")) strlcpy(e->nav, path, sizeof(e->nav));
        const int need = strlen(id) + strlen(path) + 2;
        if (e->pool_len + need > EP_POOL) return;
        strcpy(e->pool + e->pool_len, id); e->pool_len += strlen(id) + 1;
        strcpy(e->pool + e->pool_len, path); e->pool_len += strlen(path) + 1;
    } else if (!strcmp(n, "itemref") && e->nspine < EP_SPINE_MAX && tag_attr(tag, "idref", id, sizeof(id))) {
        for (int p = 0; p < e->pool_len; ) {
            const char *pid = e->pool + p, *pp = pid + strlen(pid) + 1;
            if (!strcmp(pid, id)) {
                e->spine_path[e->nspine] = (uint16_t)(pp - e->pool);
                e->spine_loc[e->nspine].found = false;
                e->nspine++;
                break;
            }
            p = (int)(pp - e->pool) + strlen(pp) + 1;
        }
    }
}

/* ---- chapter labels ---- */
static void lab_text(ep_t *e, const char *s, int n)        /* appends to e->cur, whitespace collapsed */
{
    for (int i = 0; i < n && e->cur_len < EP_LAB - 1; i++) {
        const char c = (s[i] == '\n' || s[i] == '\r' || s[i] == '\t') ? ' ' : s[i];
        if (c == ' ' && (!e->cur_len || e->cur[e->cur_len - 1] == ' ')) continue;
        e->cur[e->cur_len++] = c;
    }
    e->cur[e->cur_len] = 0;
}
static void lab_set(ep_t *e, int chap, const char *s)      /* the first label a chapter gets is kept */
{
    while (*s == ' ') s++;
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ') n--;
    if (chap < 0 || chap >= e->nspine || e->lab_off[chap] || !n || !e->lab || e->lab_len + (int)n + 1 > EP_LAB_POOL) return;
    e->lab_off[chap] = (uint16_t)(e->lab_len + 1);
    memcpy(e->lab + e->lab_len, s, n);
    e->lab[e->lab_len + n] = 0;
    e->lab_len += (int)n + 1;
}
static void lab_href(ep_t *e, const char *toc_path, const char *href)   /* label e->cur for the chapter href names */
{
    char dir[EP_PATH_MAX], path[EP_PATH_MAX];
    strlcpy(dir, toc_path, sizeof(dir));
    char *sl = strrchr(dir, '/');
    if (sl) sl[1] = 0; else dir[0] = 0;
    path_join(dir, href, path, sizeof(path));
    for (int i = 0; i < e->nspine; i++)
        if (!strcmp(path, e->pool + e->spine_path[i])) { lab_set(e, i, e->cur); return; }
}
/* NCX: <navPoint><navLabel><text>Label</text></navLabel><content src="ch1.xhtml#x"/> */
static void ep_on_tag_ncx(xtok_t *t, const char *tag)
{
    ep_t *e = t->u;
    char n[16];
    const bool close = tag_name(tag, n, sizeof(n));
    if (!strcmp(n, "navlabel")) { e->in_lab = !close; if (!close) { e->cur_len = 0; e->cur[0] = 0; } return; }
    if (!close && !strcmp(n, "content") && tag_attr(tag, "src", e->href, sizeof(e->href))) lab_href(e, e->ncx, e->href);
}
static void ep_on_text_lab(xtok_t *t, const char *s, int n) { ep_t *e = t->u; if (e->in_lab) lab_text(e, s, n); }
/* EPUB 3 nav: <nav epub:type="toc"> ... <a href="ch1.xhtml">Label</a> */
static void ep_on_tag_nav(xtok_t *t, const char *tag)
{
    ep_t *e = t->u;
    char n[16], v[64];
    const bool close = tag_name(tag, n, sizeof(n));
    if (!strcmp(n, "nav")) { e->in_toc_nav = !close && tag_attr(tag, "epub:type", v, sizeof(v)) && strstr(v, "toc"); return; }
    if (!e->in_toc_nav || strcmp(n, "a")) return;
    if (!close) { e->in_lab = tag_attr(tag, "href", e->href, sizeof(e->href)); e->cur_len = 0; e->cur[0] = 0; }
    else if (e->in_lab) { e->in_lab = false; lab_href(e, e->nav, e->href); }
}

/* text output: whitespace collapsed, paragraphs on their own lines, a blank line around headings */
/* Output is buffered here, not with setvbuf(): picolibc (ESP-IDF 6) wrote past a 4 KB buffer given to
 * setvbuf() and overwrote the variable after it (2026-12-23: book text in the stock-NVS partition copy,
 * which crashed the next flash read). */
#define EP_OB 4096
static void ep_flush(ep_t *e)
{
    if (e->obn && fwrite(e->ob, 1, e->obn, e->out) != (size_t)e->obn) e->oerr = true;
    e->obn = 0;
}
static inline void ep_putc(ep_t *e, char c)
{
    e->ob[e->obn++] = c;
    if (e->obn == EP_OB) ep_flush(e);
}
static void ep_put_as(ep_t *e, const char *s, int n, bool added)     /* added: not in the text of older versions */
{
    if (e->pend_nl || !e->written) { e->tight = e->br; e->br = false; }
    if (e->written) {
        if (e->pend_nl) { for (int i = 0; i < e->pend_nl; i++) ep_putc(e, '\n'); e->written += e->pend_nl; e->line_start = true; }
        else if (e->pend_space && !e->line_start) { ep_putc(e, ' '); e->written++; }
    }
    e->pend_nl = 0; e->pend_space = false;
    if (!added) {
        if (e->old) e->old += e->o_nl ? e->o_nl : e->o_sp ? 1 : 0;
        e->o_nl = 0; e->o_sp = false;
        if (e->written - e->old != e->shift && e->map && e->nmap < EP_MAP_MAX) {
            e->shift = e->written - e->old;
            e->map[e->nmap++] = (ep_shift_t){ (uint32_t)e->old, (uint32_t)e->shift };
        }
        e->old += n;
    }
    for (int i = 0; i < e->nanch; i++) { const uint32_t a[2] = { e->anch[i], (uint32_t)e->written }; if (fwrite(a, 4, 2, e->anc) == 2) e->nanc++; }
    e->nanch = 0;
    if (e->lk_open && e->lk_a < 0) e->lk_a = e->written;
    const uint8_t st = e->cur_st | (e->tight ? ST_BR : 0);
    if (st != e->last_st && e->fmt && e->written < 0x1000000) {
        const uint32_t w = (uint32_t)e->written | (uint32_t)st << 24;
        if (fwrite(&w, 4, 1, e->fmt) != 1) e->oerr = true;
        e->last_st = st; e->nfmt++;
    }
    for (size_t k = 0; k < (size_t)n; k++) ep_putc(e, s[k]);
    e->written += n;
    e->line_start = false;
}
static void ep_put(ep_t *e, const char *s, int n) { ep_put_as(e, s, n, false); }
static void ep_break(ep_t *e, int n)
{
    if (n > e->pend_nl) e->pend_nl = n;
    if (n > e->o_nl) e->o_nl = n;
    e->pend_space = e->o_sp = false; e->br = false;
}
static void ep_space(ep_t *e) { if (!e->pend_nl) e->pend_space = true; if (!e->o_nl) e->o_sp = true; }

/* a picture: a line of its own in the text, if it is one that can be shown and not just an ornament */
static void ep_pic(ep_t *e, const char *src, const char *alt)
{
    char path[EP_PATH_MAX];
    path_join(e->dir, src, path, sizeof(path));
    const uint32_t h = st_hash(path, strlen(path));
    const ep_img_t *m = NULL;
    for (int i = 0; i < e->nimgs && !m; i++) if (e->imgs[i].name == h) m = &e->imgs[i];
    if (isupper((unsigned char)alt[0]) && !alt[1]) { ep_put_as(e, alt, 1, true); return; }      /* a drawn first letter */
    if (!m || m->w < 100 || m->h < 48 || !e->pics || e->npics >= PIC_MAX) return;
    if (e->pend_nl < 1) e->pend_nl = 1;
    e->br = false;
    ep_put_as(e, PIC_CHAR, 3, true);
    e->pics[e->npics++] = (pic_t){ .at = (uint32_t)(e->written - 3), .zofs = m->loc.ofs, .csize = m->loc.csize, .method = m->loc.method, .w = m->w, .h = m->h };
    e->pend_nl = 1; e->pend_space = false;
}
static void ep_anchor(ep_t *e, const char *id)             /* a place links can point to: the next text */
{
    const uint32_t h = ep_target(e->pool + e->spine_path[e->chap], id);
    if (!e->anc) return;
    if (e->nanch < 16) { e->anch[e->nanch++] = h; return; }
    const uint32_t a[2] = { h, (uint32_t)e->written };
    if (fwrite(a, 4, 2, e->anc) == 2) e->nanc++;
}
static void ep_link(ep_t *e, const char *tag, bool close)
{
    if (e->lk_open && e->lk_a >= 0 && e->lnk && e->written > e->lk_a) {
        const uint32_t w[3] = { (uint32_t)e->lk_a, (uint32_t)e->written, e->lk_to };
        if (fwrite(w, 4, 3, e->lnk) == 3) e->nlnk++;
    }
    e->lk_open = false;
    char href[EP_PATH_MAX], path[EP_PATH_MAX];
    if (close || !tag_attr(tag, "href", href, sizeof(href)) || !href[0] || strstr(href, "://") || !strncasecmp(href, "mailto:", 7)) return;
    const char *id = strchr(href, '#');
    if (href[0] == '#') strlcpy(path, e->pool + e->spine_path[e->chap], sizeof(path)); else path_join(e->dir, href, path, sizeof(path));
    e->lk_to = ep_target(path, id ? id + 1 : "");
    e->lk_open = true; e->lk_a = -1;
}

/* the style inside a tag that opens now: what surrounds it, then the tag's own meaning, then the style sheets
 * (classes after plain tags), then its style="" */
static bool st_inside(const ep_t *e, const css_rule_t *r)
{
    if (!r->atag && !r->acls) return true;
    for (int i = 0; i < e->nst; i++) {
        const st_elem_t *s = &e->st[i];
        if (r->atag && r->atag != s->tag) continue;
        if (!r->acls) return true;
        for (int k = 0; k < ST_CLASSES; k++) if (s->cls[k] == r->acls) return true;
    }
    return false;
}
static void st_open(ep_t *e, const char *n, const char *tag, bool block)
{
    if (e->nst >= ST_DEPTH) { e->st_over++; return; }
    st_elem_t el = { .tag = st_hash(n, strlen(n)), .before = e->cur_st };
    char v[160];
    if (tag_attr(tag, "class", v, sizeof(v))) {
        int k = 0;
        for (const char *p = v; *p && k < ST_CLASSES; ) {
            while (isspace((unsigned char)*p)) p++;
            const char *q = p;
            while (*q && !isspace((unsigned char)*q)) q++;
            if (q > p) el.cls[k++] = st_hash(p, q - p);
            p = q;
        }
    }
    uint8_t set = 0, val = 0;
    if (!strcmp(n, "b") || !strcmp(n, "strong") || !strcmp(n, "th")) set = val = ST_B;
    else if (!strcmp(n, "i") || !strcmp(n, "em") || !strcmp(n, "cite") || !strcmp(n, "dfn") || !strcmp(n, "var")) set = val = ST_I;
    else if (!strcmp(n, "center")) { set = ST_CENTER | ST_RIGHT; val = ST_CENTER; }
    for (int pass = 0; pass < 2 && e->css; pass++)
        for (int i = 0; i < e->css->n; i++) {
            const css_rule_t *r = &e->css->r[i];
            if ((r->cls != 0) != (pass == 1) || (r->tag && r->tag != el.tag)) continue;
            if (r->cls && r->cls != el.cls[0] && r->cls != el.cls[1] && r->cls != el.cls[2]) continue;
            if (!st_inside(e, r)) continue;
            set |= r->set; val = (uint8_t)((val & ~r->set) | r->val);
        }
    if (tag_attr(tag, "align", v, sizeof(v))) { char d[40]; snprintf(d, sizeof(d), "text-align:%.20s", v); css_decl(d, &set, &val); }
    if (tag_attr(tag, "style", v, sizeof(v)))
        for (char *d = v, *next; d; d = next) { next = strchr(d, ';'); if (next) *next++ = 0; css_decl(d, &set, &val); }
    if (!block) set &= ~(ST_CENTER | ST_RIGHT);                /* only a block can be aligned */
    uint8_t st = (uint8_t)((e->cur_st & ~set) | (val & set));
    if (!strcmp(n, "blockquote")) st |= ST_QUOTE;
    if (n[0] == 'h' && n[1] >= '1' && n[1] <= '6' && !n[2])    /* headings are always bold here, whatever the book says */
        st = (uint8_t)((st & ~ST_H) | ST_B | (n[1] >= '3' ? 3 : n[1] - '0') << 2);
    e->st[e->nst++] = el;
    e->cur_st = st;
}
static void st_close(ep_t *e, const char *n)
{
    if (e->st_over) { e->st_over--; return; }
    const uint32_t h = st_hash(n, strlen(n));
    for (int i = e->nst - 1; i >= 0; i--)
        if (e->st[i].tag == h) { e->cur_st = e->st[i].before; e->nst = i; return; }      /* closes any left open inside it */
}

static void ep_on_text_html(xtok_t *t, const char *s, int n)
{
    ep_t *e = t->u;
    if (e->in_css) { css_feed((const uint8_t *)s, n, e->css); return; }
    if (e->skip[0]) return;
    if (e->in_head) lab_text(e, s, n);
    for (int i = 0; i < n; i++) {
        const uint8_t c = (uint8_t)s[i];
        if (e->c2) {                                   /* after 0xC2: U+00A0 is a space, U+00AD (soft hyphen) goes */
            e->c2 = false;
            if (c == 0xA0) { ep_space(e); continue; }
            if (c == 0xAD) continue;
            const char two[2] = { (char)0xC2, (char)c };
            ep_put(e, two, 2);
            continue;
        }
        if (c == 0xC2) { e->c2 = true; continue; }
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') { ep_space(e); continue; }
        int j = i + 1;
        while (j < n && s[j] != ' ' && s[j] != '\n' && s[j] != '\r' && s[j] != '\t' && (uint8_t)s[j] != 0xC2) j++;
        ep_put(e, s + i, j - i);
        i = j - 1;
    }
}

static void ep_on_tag_html(xtok_t *t, const char *tag)
{
    ep_t *e = t->u;
    char n[12];
    const bool close = tag_name(tag, n, sizeof(n));
    const size_t tl = strlen(tag);
    const bool selfclose = tl && tag[tl - 1] == '/';
    if (!strcmp(n, "style") && e->css) { e->in_css = !close && !selfclose; if (e->in_css) css_reset(e->css); }   /* in the head: read it, print nothing */
    char v[EP_PATH_MAX];
    if (!strcmp(n, "image") && !strcmp(e->skip, "svg") && (tag_attr(tag, "xlink:href", v, sizeof(v)) || tag_attr(tag, "href", v, sizeof(v)))) ep_pic(e, v, "");
    if (e->skip[0]) { if (close && !strcmp(n, e->skip)) e->skip[0] = 0; return; }
    if (!close && (tag_attr(tag, "id", v, sizeof(v)) || (!strcmp(n, "a") && tag_attr(tag, "name", v, sizeof(v))))) ep_anchor(e, v);
    if (!strcmp(n, "a")) ep_link(e, tag, close || selfclose);
    if (!strcmp(n, "img") && tag_attr(tag, "src", v, sizeof(v))) { char alt[4] = ""; tag_attr(tag, "alt", alt, sizeof(alt)); ep_pic(e, v, alt); }
    static const char *const skip[] = { "head", "script", "style", "svg", "title" };
    if (!close && !selfclose)
        for (size_t i = 0; i < sizeof(skip) / sizeof(skip[0]); i++) if (!strcmp(n, skip[i])) { strlcpy(e->skip, n, sizeof(e->skip)); return; }
    static const char *const block[] = { "p", "div", "br", "li", "dd", "dt", "tr", "blockquote", "section", "article",
                                         "figure", "figcaption", "table", "ul", "ol", "pre", "aside", "header", "footer",
                                         "body", "nav", "dl" };
    static const char *const empty[] = { "br", "hr", "img", "meta", "link", "input", "col", "wbr" };     /* never closed */
    const bool head = n[0] == 'h' && n[1] >= '1' && n[1] <= '6' && !n[2];
    bool blk = false, none = selfclose;
    for (size_t i = 0; i < sizeof(block) / sizeof(block[0]) && !blk; i++) blk = !strcmp(n, block[i]);
    for (size_t i = 0; i < sizeof(empty) / sizeof(empty[0]) && !none; i++) none = !strcmp(n, empty[i]);
    if (close) st_close(e, n);
    else if (!none) st_open(e, n, tag, blk || head || !strcmp(n, "center") || !strcmp(n, "td") || !strcmp(n, "th"));
    if (head) {
        ep_break(e, 2);
        if (n[1] <= '3') {                                 /* a chapter's first heading labels it if the contents didn't */
            if (!close && !e->lab_off[e->chap] && !e->in_head) { e->in_head = true; e->cur_len = 0; e->cur[0] = 0; }
            else if (close && e->in_head) { e->in_head = false; lab_set(e, e->chap, e->cur); }
        }
        return;
    }
    if (!strcmp(n, "hr")) { ep_break(e, 2); return; }
    if (blk) {
        const bool line = !strcmp(n, "br") && !e->pend_nl;     /* a line break inside a paragraph, as in verse */
        ep_break(e, 1);
        e->br = line;
    }
}
/* links and anchors -> .lnk: records of 3 words (first and last byte of the link's text, where it goes), in text order */
typedef struct { uint32_t a, b, h, to; } ep_lk_t;
static int lk_by_h(const void *x, const void *y) { const uint32_t a = ((const ep_lk_t *)x)->h, b = ((const ep_lk_t *)y)->h; return a < b ? -1 : a > b; }
static int lk_by_a(const void *x, const void *y) { const uint32_t a = ((const ep_lk_t *)x)->a, b = ((const ep_lk_t *)y)->a; return a < b ? -1 : a > b; }
#define EP_LNK_MAX 6000
static bool ep_links(const char *lnk, const char *anc, const char *dst, int n)
{
    if (n > EP_LNK_MAX) n = EP_LNK_MAX;
    ep_lk_t *l = n ? malloc((size_t)n * sizeof(*l)) : NULL;
    FILE *f = fopen(lnk, "rb"), *g = fopen(anc, "rb"), *o = fopen(dst, "wb");
    int k = 0, ok = 0;
    uint32_t w[3];
    while (l && f && k < n && fread(w, 4, 3, f) == 3) l[k++] = (ep_lk_t){ w[0], w[1], w[2], UINT32_MAX };
    if (k) qsort(l, k, sizeof(*l), lk_by_h);
    while (k && g && fread(w, 4, 2, g) == 2) {
        int lo = 0, hi = k;
        while (lo < hi) { const int m = (lo + hi) / 2; if (l[m].h < w[0]) lo = m + 1; else hi = m; }
        for (; lo < k && l[lo].h == w[0]; lo++) if (l[lo].to == UINT32_MAX) l[lo].to = w[1];
    }
    if (k) qsort(l, k, sizeof(*l), lk_by_a);
    bool good = o != NULL;
    for (int i = 0; i < k && good; i++) {
        if (l[i].to == UINT32_MAX || (l[i].to >= l[i].a && l[i].to < l[i].b)) continue;
        const uint32_t r[3] = { l[i].a, l[i].b, l[i].to };
        good = fwrite(r, 4, 3, o) == 3; ok++;
    }
    if (f) fclose(f);
    if (g) fclose(g);
    if (o && fclose(o)) good = false;
    free(l);
    ESP_LOGI(TAG, "epub: %d links, %d of them lead somewhere", n, ok);
    return good;
}
static void ep_img_out(const uint8_t *p, size_t n, void *u) { ep_t *e = u; hw_wdt_feed(); busy_poll(); if (fwrite(p, 1, n, e->img) != n) e->img_err = true; }

/* ---- the whole conversion ---- */
/* Converts src to text in dst_tmp; or, with dst_tmp NULL, only reads the book's title, author and language.
 * Needs about 92 KB plus file buffers, more than is left once Books' lists are loaded or Wi-Fi has run, so it
 * borrows the framebuffer's 208 KB: the caller must redraw the whole screen afterwards, and check s_fatal first. */
#define EP_TMP(x) EPUB_DIR "/convert." x
static const char *epub_convert(const char *src, const char *dst_tmp, const char *toc_tmp, ep_meta_t *meta)
{
    bool cover = false;
    const bool only_cover = !dst_tmp && !meta;            /* for the library: just EP_TMP("cov"), s_cv_w x s_cv_h */
    int nlnk = 0;
    static ep_t *e;                                    /* ~17 KB, kept off the task stack */
    static xtok_t *t;
    const char *err = NULL;
    fb_give();
    void *dict = malloc(TINFL_LZ_DICT_SIZE);           /* the biggest blocks first, while the heap has room for them */
    e = calloc(1, sizeof(*e));
    if (e) { e->z.dict = dict; dict = NULL; }
    free(dict);
    t = calloc(1, sizeof(*t));
    if (!e || !t) goto no_mem;
    e->pool = malloc(EP_POOL);
    e->z.d = malloc(sizeof(tinfl_decompressor));
    e->z.in = malloc(EP_IN);
    if (!e->z.in || !e->z.dict || !e->z.d || !e->pool) goto no_mem;
    e->z.f = fopen(src, "rb");
    if (!e->z.f) { err = "can't open the file"; goto done; }
    fseek(e->z.f, 0, SEEK_END);
    if (!zip_open(&e->z, ftell(e->z.f))) { err = "not a zip file"; goto done; }

    /* container.xml -> the package file */
    if (!zip_each(&e->z, ep_find_meta, e) || !e->container.found) { err = "no META-INF/container.xml"; goto done; }
    if (e->enc.found && dst_tmp) {                            /* encryption.xml: protected if any chapter is listed */
        *t = (xtok_t){ .on_tag = ep_on_tag_enc, .on_text = ep_no_text, .u = e };
        zip_stream(&e->z, &e->enc, ep_feed, t);
        if (e->drm) { err = "it is copy-protected (DRM)"; goto done; }
    }
    *t = (xtok_t){ .on_tag = ep_on_tag_container, .on_text = ep_no_text, .u = e };
    if (!zip_stream(&e->z, &e->container, ep_feed, t) || !e->opf[0]) { err = "container.xml names no package"; goto done; }
    const char *slash = strrchr(e->opf, '/');
    if (slash) { memcpy(e->opf_dir, e->opf, slash - e->opf + 1); e->opf_dir[slash - e->opf + 1] = 0; }

    /* the package: manifest and spine */
    zip_each(&e->z, ep_find_meta, e);
    if (!e->opf_loc.found) { err = "the package file is missing"; goto done; }
    *t = (xtok_t){ .on_tag = ep_on_tag_opf, .on_text = ep_on_text_opf, .u = e };
    e->md[0].t = e->meta.title; e->md[0].max = sizeof(e->meta.title);
    e->md[1].t = e->meta.author; e->md[1].max = sizeof(e->meta.author);
    e->md[2].t = e->meta.lang; e->md[2].max = sizeof(e->meta.lang);
    e->md_in = -1;
    if (!zip_stream(&e->z, &e->opf_loc, ep_feed, t)) { err = "can't read the package file"; goto done; }
    for (int i = 0; i < 3; i++) {
        char *s = e->md[i].t;
        int l = e->md[i].len;
        if (l == e->md[i].max - 1) while (l && (s[l - 1] & 0x80)) if ((s[--l] & 0xC0) == 0xC0) break;      /* not half a character */
        while (l && s[l - 1] == ' ') l--;
        s[e->md[i].len = l] = 0;
    }
    if (only_cover) {
        zip_each(&e->z, ep_find_spine, e);
        if (!e->cover_loc.found) err = "it has no cover";
        goto cover;
    }
    if (!dst_tmp) {
        e->meta.full = true;
        *meta = e->meta;
        goto done;
    }
    if (!e->nspine) { err = "no chapters listed"; goto done; }
    e->imgs = calloc(PIC_MAX, sizeof(ep_img_t));           /* without room for these there are just no pictures */
    e->pics = calloc(PIC_MAX, sizeof(pic_t));
    e->map = malloc(EP_MAP_MAX * sizeof(ep_shift_t));
    zip_each(&e->z, ep_find_spine, e);
    for (int i = 0; i < e->nimgs; i++) {
        ep_dim_t d = { .z = &e->z };
        zip_stream(&e->z, &e->imgs[i].loc, ep_dim_feed, &d);
        if (d.w <= 6000 && d.h <= 12000) { e->imgs[i].w = (uint16_t)d.w; e->imgs[i].h = (uint16_t)d.h; }
        hw_wdt_feed();
    }

    /* the table of contents, for the chapter list (a book without one still opens) */
    e->lab = malloc(EP_LAB_POOL);
    if (e->lab && (e->ncx_loc.found || e->nav_loc.found)) {
        const bool ncx = e->ncx_loc.found;
        *t = (xtok_t){ .on_tag = ncx ? ep_on_tag_ncx : ep_on_tag_nav, .on_text = ep_on_text_lab, .u = e };
        zip_stream(&e->z, ncx ? &e->ncx_loc : &e->nav_loc, ep_feed, t);
        e->in_lab = false;
    }

    /* the style sheets (without them, or without room for them, only the tags count) */
    e->css = calloc(1, sizeof(css_t));
    for (int i = 0; e->css && i < e->ncss; i++) {
        css_reset(e->css);
        if (e->css_loc[i].found) zip_stream(&e->z, &e->css_loc[i], css_feed, e->css);
    }

    /* chapters -> text */
    mkdir(EPUB_DIR, 0775);
    if (!(e->fmt = fopen(EP_TMP("fmt"), "wb"))) { err = "can't write to the SD card"; goto done; }
    e->out = fopen(dst_tmp, "w");
    if (!e->out) { err = "can't write to the SD card"; goto done; }
    if (!(e->ob = malloc(EP_OB))) goto no_mem;
    e->lnk = fopen(EP_TMP("lk1"), "wb"); e->anc = fopen(EP_TMP("lk2"), "wb");
    int missing = 0;
    for (int i = 0; i < e->nspine; i++) {
        e->chap_at[i] = -1;
        if (!e->spine_loc[i].found) { missing++; continue; }
        e->chap = i; e->in_head = false;
        const long start = e->written;
        *t = (xtok_t){ .on_tag = ep_on_tag_html, .on_text = ep_on_text_html, .u = e };
        e->skip[0] = 0; e->in_css = false;
        e->nst = e->st_over = 0; e->cur_st = 0; e->br = e->tight = false;
        ep_break(e, 2);                                /* chapters start on a new paragraph, after a gap */
        const char *path = e->pool + e->spine_path[i], *sl = strrchr(path, '/');
        strlcpy(e->dir, path, sl && sl - path + 2 < (int)sizeof(e->dir) ? (size_t)(sl - path) + 2 : 1);
        e->lk_open = false;
        ep_anchor(e, "");
        if (!zip_stream(&e->z, &e->spine_loc[i], ep_feed, t)) missing++;
        e->in_head = false;
        if (e->written > start) e->chap_at[i] = (int32_t)start;
        hw_wdt_feed();
        vTaskDelay(1);
    }
    ep_putc(e, '\n');
    ep_flush(e);
    if (e->lnk) fclose(e->lnk);
    if (e->anc) fclose(e->anc);
    e->lnk = e->anc = NULL;
    if (fclose(e->out) || e->oerr) err = "can't write to the SD card";
    e->out = NULL;
    if (fclose(e->fmt) || e->oerr) err = "can't write to the SD card";
    e->fmt = NULL;
    ESP_LOGI(TAG, "epub: %d style changes (%d style sheets, %d rules)", e->nfmt, e->ncss, e->css ? e->css->n : 0);
    ESP_LOGI(TAG, "epub: %d chapters (%d unreadable), %ld bytes of text", e->nspine, missing, e->written);
    if (!err && e->written < 2) err = "no text found";
    if (!err && toc_tmp) {                             /* "offset<TAB>label" lines; an empty file = no chapter list */
        FILE *tf = fopen(toc_tmp, "w");
        int nt = 0;
        if (!tf) err = "can't write to the SD card";
        for (int i = 0; tf && i < e->nspine; i++)
            if (e->chap_at[i] >= 0 && e->lab_off[i]) { fprintf(tf, "%ld\t%s\n", (long)e->chap_at[i], e->lab + e->lab_off[i] - 1); nt++; }
        if (tf && fclose(tf)) err = "can't write to the SD card";
        ESP_LOGI(TAG, "epub: %d chapters listed (contents: %s)", nt, e->ncx_loc.found ? "NCX" : e->nav_loc.found ? "nav" : "none, headings only");
    }
    if (!err) {
        FILE *pf = fopen(EP_TMP("pic"), "wb");
        if (!pf || (e->npics && fwrite(e->pics, sizeof(pic_t), e->npics, pf) != (size_t)e->npics)) err = "can't write to the SD card";
        if (pf && fclose(pf)) err = "can't write to the SD card";
        ESP_LOGI(TAG, "epub: %d pictures (%d in the file)", e->npics, e->nimgs);
        nlnk = e->nlnk;
        s_ep_map = e->map; s_ep_nmap = e->nmap; e->map = NULL;
    }
    /* the cover: copied out of the zip now, turned into a screen picture below, once this memory is free again */
cover:
    if (!err && e->cover_loc.found && (e->img = fopen(EP_TMP("img"), "wb"))) {
        cover = zip_stream(&e->z, &e->cover_loc, ep_img_out, e);
        if (fclose(e->img) || e->img_err) { cover = false; if (only_cover) err = "can't write to the SD card"; }
        e->img = NULL;
    } else if (!err && only_cover) err = "can't write to the SD card";
    if (!err && only_cover && !cover) err = "its cover can't be read";
    ESP_LOGI(TAG, "epub: cover: %s%s", e->cover[0] ? e->cover : "none listed", e->cover[0] && !cover ? " (can't be read)" : "");
    if (0) {
no_mem:
        err = "not enough memory";
        sdlog("epub: not enough memory: %u KB free, largest block %u KB", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
              (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
    }
done:
    if (e) {
        if (e->out) fclose(e->out);
        if (e->fmt) fclose(e->fmt);
        if (e->lnk) fclose(e->lnk);
        if (e->anc) fclose(e->anc);
        free(e->imgs); free(e->pics); free(e->map);
        if (e->z.f) fclose(e->z.f);
        free(e->z.in); free(e->z.dict); free(e->z.d); free(e->pool); free(e->ob); free(e->lab); free(e->css);
    }
    free(e); free(t);
    if (dst_tmp) {
        if (!err && !ep_links(EP_TMP("lk1"), EP_TMP("lk2"), EP_TMP("lnk"), nlnk)) err = "can't write to the SD card";
        unlink(EP_TMP("lk1")); unlink(EP_TMP("lk2"));
        if (!cover || cover_make(EP_TMP("img"), EP_TMP("cov"), EP_TMP("dct"), EP_TMP("gry"))) unlink(EP_TMP("cov"));
        unlink(EP_TMP("img"));
    }
    if (only_cover) {
        if (!err) err = cover_make(EP_TMP("img"), EP_TMP("cov"), EP_TMP("dct"), EP_TMP("gry"));
        unlink(EP_TMP("img"));
    }
    if (err && dst_tmp) unlink(dst_tmp);
    if (s_fatal == ESP_OK) s_fatal = fb_take();
    ESP_LOGI(TAG, "epub: heap after: %u KB free, largest block %u KB", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
    return err;
}

/* What the EPUB says about itself, cached in custom/epub/titles.txt as "<name>.<size>\t<title>\t<author>\t<language>"
 * lines. Those from before v0.7 end after the title: the rest is looked up when it's needed, and added as a new line. */
#define EP_TITLES EPUB_DIR "/titles.txt"
#define EP_META_LINE (2 * BOOK_NAME_MAX + BOOK_A_MAX + 40)
static void meta_line(char *line, char **key, ep_meta_t *m)
{
    char *f[4] = { line, "", "", "" };
    int n = 1;
    line[strcspn(line, "\r\n")] = 0;
    for (char *p = line; *p && n < 4; p++) if (*p == '\t') { *p = 0; f[n++] = p + 1; }
    *key = f[0];
    strlcpy(m->title, f[1], sizeof(m->title));
    strlcpy(m->author, f[2], sizeof(m->author));
    strlcpy(m->lang, f[3], sizeof(m->lang));
    m->full = n == 4;
}
/* looks in the cache only; false if the book isn't in it. key: the book's in the cache, "" if there is no such book */
static bool epub_meta_known(const char *name, ep_meta_t *m, char *key, size_t key_sz)
{
    char src[sizeof(BOOKS_DIR) + BOOK_NAME_MAX + 2], line[EP_META_LINE], *k;
    struct stat st;
    key[0] = 0;
    memset(m, 0, sizeof(*m));
    snprintf(src, sizeof(src), "%s/%s", BOOKS_DIR, name);
    if (stat(src, &st)) return false;
    snprintf(key, key_sz, "%s.%ld", name, (long)st.st_size);
    const size_t kl = strlen(key);
    bool known = false;
    FILE *f = fopen(EP_TITLES, "r");
    while (f && !m->full && fgets(line, sizeof(line), f))
        if (!strncmp(line, key, kl) && line[kl] == '\t') { meta_line(line, &k, m); known = true; }
    if (f) fclose(f);
    return known;
}
/* the same for the whole library at once: fills the titles and s_authors of the books whose sizes are given */
static void epub_metas(const long *sizes, char (*titles)[BOOK_T_MAX])
{
    char line[EP_META_LINE], *k;
    ep_meta_t m;
    FILE *f = fopen(EP_TITLES, "r");
    while (f && fgets(line, sizeof(line), f)) {
        meta_line(line, &k, &m);
        char *dot = strrchr(k, '.');
        if (!dot || !m.title[0]) continue;
        const long size = atol(dot + 1);
        *dot = 0;
        for (int i = 0; i < s_nbooks; i++) {
            if (sizes[i] != size || strcmp(s_books[i], k)) continue;
            strlcpy(titles[i], m.title, BOOK_T_MAX);
            if (m.full && s_authors) strlcpy(s_authors[i], m.author, BOOK_A_MAX);
            break;
        }
    }
    if (f) fclose(f);
}
/* full: the author and language are wanted too. False if nothing is known about the book; its title may be "". May
 * borrow the framebuffer's memory: the caller redraws the whole screen, and checks s_fatal first. */
static bool epub_meta(const char *name, ep_meta_t *m, bool full)
{
    char src[sizeof(BOOKS_DIR) + BOOK_NAME_MAX + 2], key[BOOK_NAME_MAX + 16];
    const bool known = epub_meta_known(name, m, key, sizeof(key));
    if (known && (m->full || !full)) return true;
    if (!key[0]) return false;
    snprintf(src, sizeof(src), "%s/%s", BOOKS_DIR, name);
    ep_meta_t *n = calloc(1, sizeof(*n));
    const char *err = n ? epub_convert(src, NULL, NULL, n) : "not enough memory";
    ESP_LOGI(TAG, "epub: %s: %s", name, err ? err : n->title);
    if (!err) *m = *n;
    free(n);
    if (err) return known;                                 /* not cached: it may pass, as no memory right after Wi-Fi does */
    mkdir(EPUB_DIR, 0775);
    FILE *f = fopen(EP_TITLES, "a");
    if (f) { fprintf(f, "%s\t%s\t%s\t%s\n", key, m->title, m->author, m->lang); fclose(f); }
    return true;
}

/* a file next to a converted book, <name>.<size>.txt: ext is ".toc", ".fmt" or ".cov" */
static void epub_side_path(const char *txt, const char *ext, char *out, size_t sz)
{
    strlcpy(out, txt, sz);
    char *dot = strrchr(out, '.');
    if (dot && (size_t)(dot - out) + 5 <= sz) strcpy(dot, ext);
}
/* where the text version of books/<name> is, or will be; false if there is no such book */
static bool epub_text_path(const char *name, char *out, size_t sz)
{
    char src[sizeof(BOOKS_DIR) + BOOK_NAME_MAX + 2];
    snprintf(src, sizeof(src), "%s/%s", BOOKS_DIR, name);
    struct stat st;
    if (stat(src, &st)) return false;
    snprintf(out, sz, "%s/%s.%ld.txt", EPUB_DIR, name, (long)st.st_size);
    for (char *p = out + strlen(EPUB_DIR) + 1; *p; p++) if (*p == '/') *p = '_';      /* a book in a folder */
    return true;
}
/* The small cover for the library, .thm next to the converted text (the book need not have been converted). An empty
 * file = the book has none that can be shown, so it isn't tried again. False if it failed for a reason that may
 * pass, such as no memory. Borrows the framebuffer's memory: the caller redraws the whole screen. */
static bool epub_thumb(const char *name, const char *thm, int w, int h)
{
    char src[sizeof(BOOKS_DIR) + BOOK_NAME_MAX + 2];
    snprintf(src, sizeof(src), "%s/%s", BOOKS_DIR, name);
    const int64_t t0 = esp_timer_get_time();
    mkdir(EPUB_DIR, 0775);
    s_cv_w = w; s_cv_h = h;
    const char *err = epub_convert(src, NULL, NULL, NULL);
    s_cv_w = COV_W; s_cv_h = COV_H;
    ESP_LOGI(TAG, "library: small cover in %lld ms: %s", (long long)((esp_timer_get_time() - t0) / 1000), err ? err : "OK");
    if (!err) {
        unlink(thm);
        if (!rename(EP_TMP("cov"), thm)) return true;
        unlink(EP_TMP("cov"));
        return false;
    }
    sdlog("library: a cover: %s", err);
    if (!strcmp(err, "not enough memory") || !strcmp(err, "can't open the file") || !strcmp(err, "can't open its files") || strstr(err, "SD card")) return false;
    FILE *f = fopen(thm, "wb");
    return f && !fclose(f);
}
static void positions_move(const char *name);              /* reader.inc */
/* Makes sure the text version of books/<name> exists; puts its path in out. False (after telling the
 * reader why) if it can't be made. */
static bool epub_prepare(const char *name, char *out, size_t sz)
{
    char src[sizeof(BOOKS_DIR) + BOOK_NAME_MAX + 2];
    snprintf(src, sizeof(src), "%s/%s", BOOKS_DIR, name);
    if (!epub_text_path(name, out, sz)) return false;
    char toc[300], fmt[300], cov[300], pic[300], pix[300], lnk[300];
    epub_side_path(out, ".toc", toc, sizeof(toc));
    epub_side_path(out, ".fmt", fmt, sizeof(fmt));
    epub_side_path(out, ".cov", cov, sizeof(cov));
    epub_side_path(out, ".pic", pic, sizeof(pic));
    epub_side_path(out, ".pix", pix, sizeof(pix));
    epub_side_path(out, ".lnk", lnk, sizeof(lnk));
    struct stat ct;
    /* books converted before v0.3 have no .toc yet, before v0.4 no .fmt or a flat cover, before v0.6 no .lnk or .pic */
    const bool had = !stat(out, &ct) && ct.st_size > 0, had_lnk = !stat(lnk, &ct);
    if (had && had_lnk && !stat(toc, &ct) && !stat(fmt, &ct) && !cover_old(cov)) return true;

    char t[BOOK_NAME_MAX];
    ep_meta_t m;
    if (epub_meta(name, &m, true) && m.title[0]) strlcpy(t, m.title, sizeof(t));
    else { strlcpy(t, name, sizeof(t)); t[strlen(t) - 5] = 0; }
    if (s_fatal != ESP_OK) return false;                   /* no framebuffer to draw in */
    draw_message("Books", "Preparing this book...", "This happens only the first time.");
    font_text_c(&font_small, SCR_W / 2, 600, t, 2);
    show_full();
    char tmp[300], ttmp[300];
    snprintf(tmp, sizeof(tmp), "%s/convert.tmp", EPUB_DIR);
    snprintf(ttmp, sizeof(ttmp), "%s/convert.toc", EPUB_DIR);
    const int64_t t0 = esp_timer_get_time();
    const char *err = epub_convert(src, tmp, ttmp, NULL);
    ESP_LOGI(TAG, "epub: %s converted in %lld ms: %s", name, (esp_timer_get_time() - t0) / 1000, err ? err : "OK");
    unlink(lnk);                                           /* moved in last: with it in place the set is complete */
    unlink(pix);
    if (!err) { unlink(cov); rename(EP_TMP("cov"), cov); }     /* not every book has one */
    if (!err) { unlink(out); if (rename(tmp, out)) err = "can't write to the SD card"; }
    if (!err) { unlink(toc); if (rename(ttmp, toc)) err = "can't write to the SD card"; }
    if (!err) { unlink(fmt); if (rename(EP_TMP("fmt"), fmt)) err = "can't write to the SD card"; }
    if (!err) { unlink(pic); if (rename(EP_TMP("pic"), pic)) err = "can't write to the SD card"; }
    if (!err && had && !had_lnk && s_ep_nmap) positions_move(name);        /* the text has grown by its pictures */
    if (!err && rename(EP_TMP("lnk"), lnk)) err = "can't write to the SD card";
    free(s_ep_map); s_ep_map = NULL; s_ep_nmap = 0;
    if (err) { unlink(tmp); unlink(ttmp); unlink(EP_TMP("fmt")); unlink(EP_TMP("cov")); unlink(EP_TMP("pic")); unlink(EP_TMP("lnk")); }
    if (s_fatal != ESP_OK) return false;
    if (!err) return true;
    char l2[96];
    snprintf(l2, sizeof(l2), "because %s.", err);
    draw_message("Books", "This EPUB can't be opened", l2);
    draw_footer("Press any key");
    show_full();
    while (s_fatal == ESP_OK && wait_event(-1).type == EV_NONE) { }
    return false;
}
