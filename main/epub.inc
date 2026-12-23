/* EPUB books: converted once to plain text, then read by the normal reader.
 *
 * An EPUB is a zip file: META-INF/container.xml names the package (.opf) file, whose manifest lists the
 * chapters (XHTML) and whose spine gives their reading order. The first time a book is opened, each spine
 * chapter is inflated, its HTML is turned into paragraphs of text, and the result is saved as
 * custom/epub/<book name>.<file size>.txt. After that the book opens at once, and progress and bookmarks work
 * the same as for .txt books (they are keyed by the .epub's name and point into the converted text).
 *
 * This firmware runs without PSRAM, so nothing is held whole: chapters are inflated through a 32 KB window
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
    uint32_t left = e->csize;
    if (e->method == 0) {                              /* stored */
        while (left) {
            const size_t n = fread(z->in, 1, left < EP_IN ? left : EP_IN, z->f);
            if (!n) return false;
            out(z->in, n, u);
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
    char tag[512]; int tl; char quote;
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

/* ---- conversion state ---- */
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
    bool in_title; char title[BOOK_NAME_MAX]; int title_len;   /* the first dc:title */
    /* chapter list: labels from the table of contents (NCX or EPUB 3 nav), else each chapter's first heading */
    char ncx[EP_PATH_MAX], nav[EP_PATH_MAX];
    ep_loc_t ncx_loc, nav_loc;
    char *lab; int lab_len;                  /* label pool; lab_off[i] = 1 + offset, 0 = no label */
    uint16_t lab_off[EP_SPINE_MAX];
    char cur[EP_LAB]; int cur_len; bool in_lab, in_toc_nav;
    char href[EP_PATH_MAX];
    int chap; bool in_head;                  /* the chapter being converted; capturing its first h1-h3 */
    int32_t chap_at[EP_SPINE_MAX];           /* text offset where each chapter starts; -1 = it had no text */
} ep_t;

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
    if (!e->in_title) return;
    for (int i = 0; i < n && e->title_len < (int)sizeof(e->title) - 1; i++) {
        const char c = s[i] == '\n' || s[i] == '\r' || s[i] == '\t' ? ' ' : s[i];
        if (c == ' ' && (!e->title_len || e->title[e->title_len - 1] == ' ')) continue;
        e->title[e->title_len++] = c;
    }
    e->title[e->title_len] = 0;
}
static void ep_on_tag_opf(xtok_t *t, const char *tag)
{
    ep_t *e = t->u;
    char n[16];
    const bool close = tag_name(tag, n, sizeof(n));
    if (!strcmp(n, "title")) { e->in_title = !close && !e->title_len; return; }
    if (close) return;
    char id[96], href[EP_PATH_MAX], type[64], path[EP_PATH_MAX];
    if (!strcmp(n, "item")) {
        if (!tag_attr(tag, "id", id, sizeof(id)) || !tag_attr(tag, "href", href, sizeof(href))) return;
        if (!tag_attr(tag, "media-type", type, sizeof(type))) return;
        char props[64];
        if (strstr(type, "ncx")) { path_join(e->opf_dir, href, e->ncx, sizeof(e->ncx)); return; }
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
static void ep_put(ep_t *e, const char *s, int n)
{
    if (e->written) {
        if (e->pend_nl) { for (int i = 0; i < e->pend_nl; i++) ep_putc(e, '\n'); e->written += e->pend_nl; e->line_start = true; }
        else if (e->pend_space && !e->line_start) { ep_putc(e, ' '); e->written++; }
    }
    e->pend_nl = 0; e->pend_space = false;
    for (size_t k = 0; k < (size_t)n; k++) ep_putc(e, s[k]);
    e->written += n;
    e->line_start = false;
}
static void ep_break(ep_t *e, int n) { if (n > e->pend_nl) e->pend_nl = n; e->pend_space = false; }

static void ep_on_text_html(xtok_t *t, const char *s, int n)
{
    ep_t *e = t->u;
    if (e->skip[0]) return;
    if (e->in_head) lab_text(e, s, n);
    for (int i = 0; i < n; i++) {
        const uint8_t c = (uint8_t)s[i];
        if (e->c2) {                                   /* after 0xC2: U+00A0 is a space, U+00AD (soft hyphen) goes */
            e->c2 = false;
            if (c == 0xA0) { if (!e->pend_nl) e->pend_space = true; continue; }
            if (c == 0xAD) continue;
            const char two[2] = { (char)0xC2, (char)c };
            ep_put(e, two, 2);
            continue;
        }
        if (c == 0xC2) { e->c2 = true; continue; }
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') { if (!e->pend_nl) e->pend_space = true; continue; }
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
    if (e->skip[0]) { if (close && !strcmp(n, e->skip)) e->skip[0] = 0; return; }
    static const char *const skip[] = { "head", "script", "style", "svg", "title" };
    if (!close && !selfclose)
        for (size_t i = 0; i < sizeof(skip) / sizeof(skip[0]); i++) if (!strcmp(n, skip[i])) { strlcpy(e->skip, n, sizeof(e->skip)); return; }
    if (n[0] == 'h' && n[1] >= '1' && n[1] <= '6' && !n[2]) {
        ep_break(e, 2);
        if (n[1] <= '3') {                                 /* a chapter's first heading labels it if the contents didn't */
            if (!close && !e->lab_off[e->chap] && !e->in_head) { e->in_head = true; e->cur_len = 0; e->cur[0] = 0; }
            else if (close && e->in_head) { e->in_head = false; lab_set(e, e->chap, e->cur); }
        }
        return;
    }
    if (!strcmp(n, "hr")) { ep_break(e, 2); return; }
    static const char *const block[] = { "p", "div", "br", "li", "dd", "dt", "tr", "blockquote", "section", "article",
                                         "figure", "figcaption", "table", "ul", "ol", "pre", "aside", "header", "footer",
                                         "body", "nav", "dl" };
    for (size_t i = 0; i < sizeof(block) / sizeof(block[0]); i++) if (!strcmp(n, block[i])) { ep_break(e, 1); return; }
}

/* ---- the whole conversion ---- */
/* Converts src to text in dst_tmp; or, with dst_tmp NULL, only reads the book's title into title.
 * Needs about 92 KB plus file buffers, more than is left once Books' lists are loaded or Wi-Fi has run, so it
 * borrows the framebuffer's 208 KB: the caller must redraw the whole screen afterwards, and check s_fatal first. */
static const char *epub_convert(const char *src, const char *dst_tmp, const char *toc_tmp, char *title, size_t title_sz)
{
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
    if (!zip_stream(&e->z, &e->opf_loc, ep_feed, t)) { err = "can't read the package file"; goto done; }
    while (e->title_len && e->title[e->title_len - 1] == ' ') e->title[--e->title_len] = 0;
    if (!dst_tmp) {
        if (!e->title_len) err = "no title";
        else strlcpy(title, e->title, title_sz);
        goto done;
    }
    if (!e->nspine) { err = "no chapters listed"; goto done; }
    zip_each(&e->z, ep_find_spine, e);

    /* the table of contents, for the chapter list (a book without one still opens) */
    e->lab = malloc(EP_LAB_POOL);
    if (e->lab && (e->ncx_loc.found || e->nav_loc.found)) {
        const bool ncx = e->ncx_loc.found;
        *t = (xtok_t){ .on_tag = ncx ? ep_on_tag_ncx : ep_on_tag_nav, .on_text = ep_on_text_lab, .u = e };
        zip_stream(&e->z, ncx ? &e->ncx_loc : &e->nav_loc, ep_feed, t);
        e->in_lab = false;
    }

    /* chapters -> text */
    mkdir(EPUB_DIR, 0775);
    e->out = fopen(dst_tmp, "w");
    if (!e->out) { err = "can't write to the SD card"; goto done; }
    if (!(e->ob = malloc(EP_OB))) goto no_mem;
    int missing = 0;
    for (int i = 0; i < e->nspine; i++) {
        e->chap_at[i] = -1;
        if (!e->spine_loc[i].found) { missing++; continue; }
        e->chap = i; e->in_head = false;
        const long start = e->written;
        *t = (xtok_t){ .on_tag = ep_on_tag_html, .on_text = ep_on_text_html, .u = e };
        e->skip[0] = 0;
        ep_break(e, 2);                                /* chapters start on a new paragraph, after a gap */
        if (!zip_stream(&e->z, &e->spine_loc[i], ep_feed, t)) missing++;
        e->in_head = false;
        if (e->written > start) e->chap_at[i] = (int32_t)start;
        vTaskDelay(1);
    }
    ep_putc(e, '\n');
    ep_flush(e);
    if (fclose(e->out) || e->oerr) err = "can't write to the SD card";
    e->out = NULL;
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
    if (0) {
no_mem:
        err = "not enough memory";
        sdlog("epub: not enough memory: %u KB free, largest block %u KB", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
              (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
    }
done:
    if (e) {
        if (e->out) fclose(e->out);
        if (e->z.f) fclose(e->z.f);
        free(e->z.in); free(e->z.dict); free(e->z.d); free(e->pool); free(e->ob); free(e->lab);
    }
    free(e); free(t);
    if (err && dst_tmp) unlink(dst_tmp);
    if (s_fatal == ESP_OK) s_fatal = fb_take();
    ESP_LOGI(TAG, "epub: heap after: %u KB free, largest block %u KB", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
    return err;
}

/* The title stored in the EPUB, cached in custom/epub/titles.txt as "<name>.<size>\t<title>" lines.
 * Fills t (and returns true) if the book has one. */
#define EP_TITLES EPUB_DIR "/titles.txt"
static bool epub_title(const char *name, char *t, size_t sz)
{
    char src[sizeof(BOOKS_DIR) + BOOK_NAME_MAX + 2], key[BOOK_NAME_MAX + 16], line[BOOK_NAME_MAX * 2 + 24];
    snprintf(src, sizeof(src), "%s/%s", BOOKS_DIR, name);
    struct stat st;
    if (stat(src, &st)) return false;
    snprintf(key, sizeof(key), "%s.%ld", name, (long)st.st_size);
    const size_t kl = strlen(key);
    FILE *f = fopen(EP_TITLES, "r");
    if (f) {
        while (fgets(line, sizeof(line), f))
            if (!strncmp(line, key, kl) && line[kl] == '\t') {
                fclose(f);
                line[strcspn(line, "\r\n")] = 0;
                strlcpy(t, line + kl + 1, sz);
                return t[0] != 0;
            }
        fclose(f);
    }
    char title[BOOK_NAME_MAX] = "";
    const char *err = epub_convert(src, NULL, NULL, title, sizeof(title));
    ESP_LOGI(TAG, "epub title: %s -> %s", name, err ? err : title);
    mkdir(EPUB_DIR, 0775);
    /* empty = none: not looked up again; but a failure such as no memory (right after Wi-Fi) is not cached */
    if ((!err || !strcmp(err, "no title")) && (f = fopen(EP_TITLES, "a"))) { fprintf(f, "%s\t%s\n", key, title); fclose(f); }
    strlcpy(t, title, sz);
    return t[0] != 0;
}

/* the chapter list next to a converted book: <name>.<size>.toc */
static void epub_toc_path(const char *txt, char *toc, size_t sz)
{
    strlcpy(toc, txt, sz);
    char *dot = strrchr(toc, '.');
    if (dot && (size_t)(dot - toc) + 5 <= sz) strcpy(dot, ".toc");
}
/* Makes sure the text version of books/<name> exists; puts its path in out. False (after telling the
 * reader why) if it can't be made. */
static bool epub_prepare(const char *name, char *out, size_t sz)
{
    char src[sizeof(BOOKS_DIR) + BOOK_NAME_MAX + 2];
    snprintf(src, sizeof(src), "%s/%s", BOOKS_DIR, name);
    struct stat st;
    if (stat(src, &st)) return false;
    snprintf(out, sz, "%s/%s.%ld.txt", EPUB_DIR, name, (long)st.st_size);
    char toc[300];
    epub_toc_path(out, toc, sizeof(toc));
    struct stat ct;
    if (!stat(out, &ct) && ct.st_size > 0 && !stat(toc, &ct)) return true;   /* books converted before v0.3 have no .toc yet */

    char t[BOOK_NAME_MAX];
    if (!epub_title(name, t, sizeof(t))) { strlcpy(t, name, sizeof(t)); t[strlen(t) - 5] = 0; }
    if (s_fatal != ESP_OK) return false;                   /* no framebuffer to draw in */
    draw_message("Books", "Preparing this book...", "This happens only the first time.");
    font_text_c(&font_small, SCR_W / 2, 600, t, 2);
    show_full();
    char tmp[300], ttmp[300];
    snprintf(tmp, sizeof(tmp), "%s/convert.tmp", EPUB_DIR);
    snprintf(ttmp, sizeof(ttmp), "%s/convert.toc", EPUB_DIR);
    const int64_t t0 = esp_timer_get_time();
    const char *err = epub_convert(src, tmp, ttmp, NULL, 0);
    ESP_LOGI(TAG, "epub: %s converted in %lld ms: %s", name, (esp_timer_get_time() - t0) / 1000, err ? err : "OK");
    if (!err) { unlink(out); if (rename(tmp, out)) err = "can't write to the SD card"; }
    if (!err) { unlink(toc); if (rename(ttmp, toc)) err = "can't write to the SD card"; }
    if (err) { unlink(tmp); unlink(ttmp); }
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
