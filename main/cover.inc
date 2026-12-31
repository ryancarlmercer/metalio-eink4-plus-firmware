/* Book covers for the sleep screen: a JPEG or PNG file -> a dithered 4-level picture that fits the screen.
 *
 * Done once, when an EPUB is converted, and saved next to the text as <name>.<size>.cov:
 *   "COV2", width and height (16-bit LE), then rows of 2-bit levels (0 white .. 3 black), first pixel in bits 0-1.
 *
 * There is no room for a whole picture in RAM, so everything streams by rows:
 * - JPEG: only the brightness (first component) is decoded. Each 8x8 block is turned straight into NxN pixels
 *   (N = 1..16) by an N-point inverse DCT of its low frequencies, N being the smallest that gives enough width.
 *   Progressive files spread each block over several scans. The "first" scans are written to a temporary file
 *   and added up at the end; the refinement scans (the last bit or two of precision) are skipped, because
 *   reading them needs every block's history in RAM and 4 grey levels don't show the difference.
 * - PNG: inflated through tinfl, unfiltered row by row, transparency on white. Not interlaced ones.
 * - then an exact area-average resize into a temporary file of grey rows, which also counts the brightnesses.
 * - from that: a contrast stretch for covers that use little of the range (cloth bindings, faded scans), and
 *   Floyd-Steinberg dithering. ("COV1" files were made before the stretch.)
 */
#include <math.h>
#include "miniz.h"

#define COV_W 684                            /* the largest picture: full width, room for two lines below it */
#define COV_H 1050
static int s_cv_w = COV_W, s_cv_h = COV_H;   /* the box a picture is fitted into; changed for pictures inside books */
static bool s_cv_fill;                       /* fill the box instead, if that cuts off less than a third of the picture */
static void cv_fit(int sw, int sh, int *w, int *h)
{
    int dw = s_cv_w, dh = (int)((int64_t)sh * s_cv_w / sw);
    const bool tall = dh > s_cv_h;
    const int fw = (int)((int64_t)sw * s_cv_h / sh);
    if (s_cv_fill && (tall ? dh * 2 <= s_cv_h * 3 : fw * 2 <= s_cv_w * 3)) { if (!tall) { dw = fw; dh = s_cv_h; } }
    else if (tall) { dw = fw; dh = s_cv_h; }
    *w = dw; *h = dh;
}
static const int s_cov_lum[4] = { 255, 176, 92, 0 };     /* brightness taken for the 4 levels */

/* ---- resize and dither ---- */
typedef struct {
    FILE *o;
    int sw, sh, dw, dh;                      /* source and result size */
    int sy, need, outn;                      /* source rows taken; part of the result row still to fill; rows written */
    uint32_t *acc;                           /* dw */
    uint8_t *h, *line;                       /* dw: the source row at the result's width; a result row */
    uint32_t hist[256];
    bool err;
} cv_out_t;

static void cv_out_free(cv_out_t *c) { free(c->acc); free(c->h); free(c->line); memset(c, 0, sizeof(*c)); }
static const char *cv_out_begin(cv_out_t *c, FILE *o, int sw, int sh)
{
    memset(c, 0, sizeof(*c));
    if (sw < 8 || sh < 8) return "the picture is too small";
    c->o = o; c->sw = sw; c->sh = sh;
    cv_fit(sw, sh, &c->dw, &c->dh);
    if (c->dw < 8 || c->dh < 8) return "the picture is too long and thin";
    c->need = sh;
    c->acc = calloc(c->dw, sizeof(uint32_t));
    c->h = malloc(c->dw);
    c->line = malloc(c->dw);
    if (!c->acc || !c->h || !c->line) return "not enough memory";
    const uint8_t hd[8] = { 'C', 'O', 'V', '2', c->dw & 255, c->dw >> 8, c->dh & 255, c->dh >> 8 };
    if (fwrite(hd, 1, 8, o) != 8) c->err = true;
    return NULL;
}
static void cv_emit(cv_out_t *c)             /* one finished result row in acc */
{
    for (int x = 0; x < c->dw; x++) {
        const uint8_t v = (uint8_t)(c->acc[x] / (uint32_t)c->sh);
        c->line[x] = v; c->hist[v]++;
        c->acc[x] = 0;
    }
    if (fwrite(c->line, 1, c->dw, c->o) != (size_t)c->dw) c->err = true;
    if (++c->outn == c->dh && fwrite(c->hist, 1, sizeof(c->hist), c->o) != sizeof(c->hist)) c->err = true;
}
static void cv_row(cv_out_t *c, const uint8_t *src)      /* the next source row, sw grey bytes (255 = white) */
{
    if (c->sy++ >= c->sh) return;
    /* across: each result pixel is the average of the sw/dw source pixels it covers, parts included */
    int sx = 0, left = c->dw;
    for (int x = 0; x < c->dw; x++) {
        uint32_t a = 0;
        int need = c->sw;
        while (need) {
            const int t = left < need ? left : need;
            a += (uint32_t)src[sx] * t;
            need -= t; left -= t;
            if (!left) { left = c->dw; if (sx < c->sw - 1) sx++; }
        }
        c->h[x] = (uint8_t)(a / (uint32_t)c->sw);
    }
    /* down: the same, one row at a time */
    for (int rem = c->dh; rem; ) {
        const int t = rem < c->need ? rem : c->need;
        for (int x = 0; x < c->dw; x++) c->acc[x] += (uint32_t)c->h[x] * t;
        rem -= t; c->need -= t;
        if (!c->need) { cv_emit(c); c->need = c->sh; }
    }
}

/* What each brightness becomes. The range the picture really uses (its darkest and lightest 1 % left out) is
 * stretched to black..white, at most 3 times: more only brings out grain. A picture that was flat also gets its
 * middle lifted, as large mid-grey areas look darker on the panel than on a computer. One that already uses most
 * of the range is left alone. */
static void cv_curve(const uint32_t *hist, uint8_t *lut, int *lo_out, int *hi_out)
{
    uint32_t total = 0, n = 0;
    int lo = -1, mid = -1, hi = -1;
    for (int i = 0; i < 256; i++) total += hist[i];
    for (int i = 0; i < 256; i++) {
        n += hist[i];
        if (lo < 0 && n > total / 100) lo = i;
        if (mid < 0 && n > total / 2) mid = i;
        if (hi < 0 && n >= total - total / 100) hi = i;
    }
    *lo_out = lo; *hi_out = hi;
    for (int i = 0; i < 256; i++) lut[i] = (uint8_t)i;
#ifndef COV_PLAIN                            /* the PC test compares with the plain picture */
    const int range = hi > lo ? hi - lo : 1;
    if (range >= 210) return;
    const float gain = 255.0f / range > 3 ? 3 : 255.0f / range, span = range * gain;
    float c = (lo + hi) / 2.0f;              /* where the stretched range is centred */
    if (c < span / 2) c = span / 2;
    if (c > 255 - span / 2) c = 255 - span / 2;
    #define CV_LIN(v) (((v) - (lo + hi) / 2.0f) * gain + c)
    float g = 1, m = CV_LIN(mid) / 255;
    const float flat = range >= 160 ? 0 : range <= 80 ? 1 : (160 - range) / 80.0f;
    if (m > 0.02f && m < 0.68f) g = logf(m + (0.68f - m) * flat) / logf(m);
    if (g < 0.6f) g = 0.6f;
    for (int i = 0; i < 256; i++) {
        float v = CV_LIN(i) / 255;
        v = v < 0 ? 0 : v > 1 ? 1 : v;
        lut[i] = (uint8_t)(powf(v, g) * 255 + 0.5f);
    }
    #undef CV_LIN
#endif
}
/* the grey rows in g -> the 4-level picture in o */
static const char *cv_finish(FILE *g, FILE *o)
{
    uint8_t hd[8], lut[256];
    int lo, hi;
    if (fseek(g, 0, SEEK_SET) || fread(hd, 1, 8, g) != 8) return "can't read the SD card";
    const int w = hd[4] | hd[5] << 8, h = hd[6] | hd[7] << 8;
    const size_t lb = (size_t)(w + 3) / 4;
    const char *err = NULL;
    uint32_t *hist = malloc(256 * sizeof(uint32_t));
    uint8_t *in = malloc(w), *line = malloc(lb);
    int16_t *e0 = calloc(w + 2, sizeof(int16_t)), *e1 = calloc(w + 2, sizeof(int16_t));
    if (!hist || !in || !line || !e0 || !e1) { err = "not enough memory"; goto done; }
    if (fseek(g, 8 + (long)w * h, SEEK_SET) || fread(hist, 1, 1024, g) != 1024 || fseek(g, 8, SEEK_SET)) { err = "can't read the SD card"; goto done; }
    cv_curve(hist, lut, &lo, &hi);
    ESP_LOGI(TAG, "cover: brightness %d..%d, 128 becomes %d", lo, hi, lut[128]);
    if (fwrite(hd, 1, 8, o) != 8) err = "can't write to the SD card";
    for (int y = 0; y < h && !err; y++) {
        if (y % 32 == 0) { hw_wdt_feed(); busy_poll(); }
        if (fread(in, 1, w, g) != (size_t)w) { err = "can't read the SD card"; break; }
        int16_t *e = e0 + 1, *n = e1 + 1;
        memset(e1, 0, (w + 2) * sizeof(int16_t));
        memset(line, 0, lb);
        for (int x = 0; x < w; x++) {
            const int v = lut[in[x]] + e[x] / 16;
            int l = 0, best = 1 << 30;
            for (int k = 0; k < 4; k++) { const int d = abs(v - s_cov_lum[k]); if (d < best) { best = d; l = k; } }
            int q = v - s_cov_lum[l];
            q = q > 128 ? 128 : q < -128 ? -128 : q;
            e[x + 1] += q * 7; n[x - 1] += q * 3; n[x] += q * 5; n[x + 1] += q;
            line[x >> 2] |= (uint8_t)(l << (2 * (x & 3)));
        }
        int16_t *t = e0; e0 = e1; e1 = t;
        if (fwrite(line, 1, lb, o) != lb) err = "can't write to the SD card";
    }
done:
    free(hist); free(in); free(line); free(e0); free(e1);
    return err;
}

/* ---- JPEG ---- */
typedef struct { uint8_t val[256]; int32_t maxcode[18]; int valptr[17], mincode[17]; uint16_t fast[256]; } jp_huff_t;
typedef struct { uint8_t id, h, v, tq, td, ta; int pred; } jp_comp_t;
#define JP_SCANS 12
typedef struct {
    FILE *f;
    uint8_t in[2048]; int in_n, in_p;
    uint32_t bits; int nbits;
    bool hit;                                /* a marker ended the scan data */
    uint8_t mark;
    uint16_t qt[4][64];                      /* in zigzag order */
    jp_huff_t *ht[2][4];
    jp_comp_t c[4]; int nc;
    int w, h, hmax, vmax, mcux, mcuy, ri;
    bool prog, have_sof;
    int n, k;                                /* pixels per block side; coefficients kept per side */
    int bw, bh, stride;                      /* brightness blocks: used across, down; stored across */
    int16_t *co;                             /* v rows of blocks, k*k coefficients each */
    int16_t *add;
    float basis[16][8];
    uint8_t *px;                             /* n rows of stride*n pixels */
    int eobrun;
    FILE *tmp; int nscan;                    /* progressive: scans of bh rows each */
    cv_out_t out; bool out_open;
} jpg_t;
static const uint8_t s_zz[64] = {            /* zigzag position -> row*8 + column */
    0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,
    35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63 };

static int jp_byte(jpg_t *j)
{
    if (j->in_p >= j->in_n) { j->in_n = (int)fread(j->in, 1, sizeof(j->in), j->f); j->in_p = 0; if (j->in_n <= 0) { j->in_n = 0; return -1; } }
    return j->in[j->in_p++];
}
static int jp_16(jpg_t *j) { const int a = jp_byte(j), b = jp_byte(j); return a < 0 || b < 0 ? -1 : a << 8 | b; }
static void jp_fill(jpg_t *j)                /* at least 16 bits in the buffer; zeros after the end of the data */
{
    while (j->nbits <= 24) {
        int b = 0;
        if (!j->hit) {
            b = jp_byte(j);
            if (b == 0xFF) {
                int m = jp_byte(j);
                while (m == 0xFF) m = jp_byte(j);
                if (m != 0) { j->hit = true; j->mark = m < 0 ? 0xD9 : (uint8_t)m; b = 0; }
            } else if (b < 0) { j->hit = true; j->mark = 0xD9; b = 0; }
        }
        j->bits |= (uint32_t)b << (24 - j->nbits);
        j->nbits += 8;
    }
}
static inline int jp_get(jpg_t *j, int n)
{
    if (!n) return 0;
    if (j->nbits < n) jp_fill(j);
    const int v = (int)(j->bits >> (32 - n));
    j->bits <<= n; j->nbits -= n;
    return v;
}
static inline int jp_ext(int v, int n) { return n && v < (1 << (n - 1)) ? v - (1 << n) + 1 : v; }
static int jp_sym(jpg_t *j, const jp_huff_t *h)
{
    if (j->nbits < 16) jp_fill(j);
    const uint16_t q = h->fast[j->bits >> 24];
    if (q) { const int l = q >> 8; j->bits <<= l; j->nbits -= l; return q & 255; }
    const int32_t c16 = (int32_t)(j->bits >> 16);
    for (int l = 9; l <= 16; l++) {
        const int32_t c = c16 >> (16 - l);
        if (c <= h->maxcode[l]) { j->bits <<= l; j->nbits -= l; return h->val[(h->valptr[l] + c - h->mincode[l]) & 255]; }
    }
    j->bits <<= 16; j->nbits -= 16;          /* damaged data: carry on */
    return 0;
}
static const char *jp_dht(jpg_t *j, int len)
{
    while (len > 17) {
        const int tc = jp_byte(j);
        if (tc < 0 || (tc >> 4) > 1 || (tc & 15) > 3) return "a bad JPEG table";
        jp_huff_t **ph = &j->ht[tc >> 4][tc & 15];
        if (!*ph && !(*ph = malloc(sizeof(jp_huff_t)))) return "not enough memory";
        jp_huff_t *h = *ph;
        memset(h, 0, sizeof(*h));
        int cnt[17], n = 0;
        for (int i = 1; i <= 16; i++) { cnt[i] = jp_byte(j); if (cnt[i] < 0) return "the JPEG is cut short"; n += cnt[i]; }
        if (n > 256) return "a bad JPEG table";
        for (int i = 0; i < n; i++) h->val[i] = (uint8_t)jp_byte(j);
        int code = 0, k = 0;
        for (int l = 1; l <= 16; l++) {
            h->valptr[l] = k; h->mincode[l] = code;
            for (int i = 0; i < cnt[l]; i++, k++, code++)
                if (l <= 8) for (int f = 0; f < 1 << (8 - l); f++) h->fast[(code << (8 - l) | f) & 255] = (uint16_t)(l << 8 | h->val[k]);
            h->maxcode[l] = cnt[l] ? code - 1 : -1;
            code <<= 1;
        }
        len -= 17 + n;
    }
    return NULL;
}
static const char *jp_sof(jpg_t *j)
{
    if (jp_byte(j) != 8) return "it isn't an 8-bit JPEG";
    j->h = jp_16(j); j->w = jp_16(j); j->nc = jp_byte(j);
    if (j->h < 8 || j->w < 8 || j->h > 12000 || j->w > 12000) return "a bad JPEG size";
    if (j->nc != 1 && j->nc != 3) return "it isn't a colour or grey JPEG";
    for (int i = 0; i < j->nc; i++) {
        jp_comp_t *c = &j->c[i];
        c->id = (uint8_t)jp_byte(j);
        const int hv = jp_byte(j);
        c->h = (hv >> 4) & 15; c->v = hv & 15; c->tq = jp_byte(j) & 3;
        if (c->h < 1 || c->h > 4 || c->v < 1 || c->v > 4) return "a bad JPEG layout";
        if (c->h > j->hmax) j->hmax = c->h;
        if (c->v > j->vmax) j->vmax = c->v;
    }
    j->mcux = (j->w + 8 * j->hmax - 1) / (8 * j->hmax);
    j->mcuy = (j->h + 8 * j->vmax - 1) / (8 * j->vmax);
    const int pw = (j->w * j->c[0].h + j->hmax - 1) / j->hmax, ph = (j->h * j->c[0].v + j->vmax - 1) / j->vmax;
    j->bw = (pw + 7) / 8; j->bh = (ph + 7) / 8; j->stride = j->mcux * j->c[0].h;
    /* the result's width, then the smallest N that reaches it */
    int dw, dh;
    cv_fit(pw, ph, &dw, &dh);
    j->n = 1;
    while (j->n < 16 && pw * j->n / 8 < dw) j->n++;
    j->k = j->n < 8 ? j->n : 8;
    for (int x = 0; x < j->n; x++)
        for (int u = 0; u < j->k; u++)
            j->basis[x][u] = sqrtf((u ? 2.0f : 1.0f) / 8.0f) * cosf((2 * x + 1) * u * 3.14159265f / (2 * j->n));
    const size_t row = (size_t)j->stride * j->k * j->k * sizeof(int16_t);
    j->co = malloc(row * j->c[0].v);
    j->px = malloc((size_t)j->stride * j->n * j->n);
    if (!j->co || !j->px) return "not enough memory";
    j->have_sof = true;
    return NULL;
}
/* the picture's rows from one row of blocks (coefficients not yet multiplied by the table) */
static void jp_recon(jpg_t *j, const int16_t *co)
{
    const int n = j->n, k = j->k, w = j->stride * n;
    float q[8][8];
    memset(q, 0, sizeof(q));
    for (int i = 0; i < 64; i++) { const int r = s_zz[i] >> 3, c = s_zz[i] & 7; if (r < k && c < k) q[r][c] = j->qt[j->c[0].tq][i]; }
    for (int b = 0; b < j->bw; b++, co += k * k) {
        float t[8][16];                      /* rows of coefficients -> pixels across */
        uint8_t used = 0;
        for (int r = 0; r < k; r++) {
            bool any = false;
            for (int c = 0; c < k; c++) if (co[r * k + c]) { any = true; break; }
            if (!any) continue;
            used |= (uint8_t)(1 << r);
            for (int x = 0; x < n; x++) {
                float s = 0;
                for (int c = 0; c < k; c++) if (co[r * k + c]) s += co[r * k + c] * q[r][c] * j->basis[x][c];
                t[r][x] = s;
            }
        }
        for (int y = 0; y < n; y++) {
            uint8_t *o = j->px + (size_t)y * w + b * n;
            for (int x = 0; x < n; x++) {
                float s = 128.5f;
                for (int r = 0; r < k; r++) if (used >> r & 1) s += t[r][x] * j->basis[y][r];
                o[x] = s < 0 ? 0 : s > 255 ? 255 : (uint8_t)s;
            }
        }
    }
    for (int y = 0; y < n; y++) cv_row(&j->out, j->px + (size_t)y * w);
}
static const char *jp_out_begin(jpg_t *j, FILE *o)
{
    const int pw = (j->w * j->c[0].h + j->hmax - 1) / j->hmax, ph = (j->h * j->c[0].v + j->vmax - 1) / j->vmax;
    j->out_open = true;
    return cv_out_begin(&j->out, o, (pw * j->n + 7) / 8, (ph * j->n + 7) / 8);
}
static void jp_restart(jpg_t *j)
{
    j->bits = 0; j->nbits = 0; j->eobrun = 0;
    for (int i = 0; i < j->nc; i++) j->c[i].pred = 0;
    if (!j->hit) {                           /* the marker is still ahead */
        int b;
        while ((b = jp_byte(j)) >= 0) {
            if (b != 0xFF) continue;
            while (b == 0xFF) b = jp_byte(j);
            if (b > 0) { j->mark = (uint8_t)b; break; }
        }
        if (b < 0) j->mark = 0xD9;
    }
    j->hit = !(j->mark >= 0xD0 && j->mark <= 0xD7);       /* anything but a restart marker ends the scan */
}
/* one block of a sequential JPEG, or the DC (ss 0) or AC part of a progressive one's first scans */
static void jp_block(jpg_t *j, jp_comp_t *c, int16_t *co, int ss, int se, int al)
{
    const int k = j->k;
    if (ss == 0) {
        const jp_huff_t *h = j->ht[0][c->td];
        const int s = jp_sym(j, h) & 15;
        c->pred += jp_ext(jp_get(j, s), s);
        if (co) co[0] = (int16_t)(c->pred * (1 << al));
        if (j->prog) return;
        ss = 1;
    }
    if (j->prog && j->eobrun) { j->eobrun--; return; }
    const jp_huff_t *h = j->ht[1][c->ta];
    for (int i = ss; i <= se; i++) {
        const int rs = jp_sym(j, h), r = rs >> 4, s = rs & 15;
        if (!s) {
            if (r == 15) { i += 15; continue; }
            if (j->prog && r) j->eobrun = (1 << r) - 1 + jp_get(j, r);
            break;
        }
        i += r;
        const int v = jp_ext(jp_get(j, s), s);
        if (i > 63) break;
        const int row = s_zz[i] >> 3, col = s_zz[i] & 7;
        if (co && row < k && col < k) co[row * k + col] = (int16_t)(v * (1 << al));
    }
}
/* One scan. Sequential: its rows go straight to the output. *done = the brightness is complete. */
static const char *jp_scan(jpg_t *j, FILE *o, const char *tmp_path, bool *done)
{
    const int ns = jp_byte(j);
    if (ns < 1 || ns > j->nc) return "a bad JPEG scan";
    jp_comp_t *sc[4];
    bool luma = false;
    for (int i = 0; i < ns; i++) {
        const int id = jp_byte(j), t = jp_byte(j);
        sc[i] = NULL;
        for (int k = 0; k < j->nc; k++) if (j->c[k].id == id) sc[i] = &j->c[k];
        if (!sc[i]) return "a bad JPEG scan";
        sc[i]->td = (t >> 4) & 3; sc[i]->ta = t & 3;
        if (sc[i] == &j->c[0]) luma = true;
    }
    const int ss = jp_byte(j), se = jp_byte(j), a = jp_byte(j), ah = a >> 4, al = a & 15;
    j->bits = 0; j->nbits = 0; j->hit = false;
    if (!luma || (j->prog && (ah || j->nscan >= JP_SCANS))) {        /* not needed: on to the next marker */
        int b;
        while ((b = jp_byte(j)) >= 0) {
            if (b != 0xFF) continue;
            while (b == 0xFF) b = jp_byte(j);
            if (b > 0 && !(b >= 0xD0 && b <= 0xD7)) { j->hit = true; j->mark = (uint8_t)b; return NULL; }
        }
        j->hit = true; j->mark = 0xD9;
        return NULL;
    }
    if (ss < 0 || ss > se || se > 63 || (j->prog && !ss && se) || al > 13) return "a bad JPEG scan";
    for (int i = 0; i < ns; i++)
        if ((ss == 0 && !j->ht[0][sc[i]->td]) || ((ss || !j->prog) && !j->ht[1][sc[i]->ta])) return "a JPEG table is missing";
    if (j->prog && !j->tmp && !(j->tmp = fopen(tmp_path, "w+b"))) return "can't write to the SD card";
    if (!j->prog) { const char *e = jp_out_begin(j, o); if (e) return e; }
    j->eobrun = 0;
    for (int i = 0; i < j->nc; i++) j->c[i].pred = 0;
    const int kk = j->k * j->k, v0 = j->c[0].v;
    const size_t row = (size_t)j->stride * kk;
    const bool single = ns == 1;             /* a scan with one component counts blocks, not groups of them */
    const int nx = single ? j->bw : j->mcux, ny = single ? j->bh : j->mcuy, rows = single ? 1 : v0;
    int left = j->ri, brow = 0;
    for (int my = 0; my < ny; my++) {
        memset(j->co, 0, row * rows * sizeof(int16_t));
        for (int mx = 0; mx < nx; mx++) {
            if (j->ri && !left) { jp_restart(j); left = j->ri; }
            left--;
            if (single) { jp_block(j, sc[0], j->co + mx * kk, ss, se, al); continue; }
            for (int i = 0; i < ns; i++)
                for (int y = 0; y < sc[i]->v; y++)
                    for (int x = 0; x < sc[i]->h; x++)
                        jp_block(j, sc[i], sc[i] == &j->c[0] ? j->co + y * row + (mx * sc[i]->h + x) * kk : NULL, ss, se, al);
        }
        for (int y = 0; y < rows && brow < j->bh; y++, brow++) {
            if (!j->prog) jp_recon(j, j->co + y * row);
            else if (fwrite(j->co + y * row, sizeof(int16_t), row, j->tmp) != row) return "can't write to the SD card";
        }
        hw_wdt_feed(); busy_poll();
        if (my % 8 == 7) vTaskDelay(1);
    }
    if (j->prog) j->nscan++;
    else *done = true;
    if (!j->hit) {                           /* find the marker after the scan */
        j->nbits = 0; j->bits = 0;
        int b;
        while ((b = jp_byte(j)) >= 0) {
            if (b != 0xFF) continue;
            while (b == 0xFF) b = jp_byte(j);
            if (b > 0) break;
        }
        j->hit = true; j->mark = b < 0 ? 0xD9 : (uint8_t)b;
    }
    return NULL;
}
static const char *jp_merge(jpg_t *j, FILE *o)            /* progressive: add up the scans, row by row */
{
    if (!j->nscan) return "the JPEG has no picture data";
    const size_t row = (size_t)j->stride * j->k * j->k;
    const char *e = jp_out_begin(j, o);
    if (e) return e;
    if (!(j->add = malloc(row * sizeof(int16_t)))) return "not enough memory";
    if (fflush(j->tmp)) return "can't write to the SD card";
    for (int y = 0; y < j->bh; y++) {
        memset(j->co, 0, row * sizeof(int16_t));
        for (int s = 0; s < j->nscan; s++) {
            if (fseek(j->tmp, (long)(((size_t)s * j->bh + y) * row * sizeof(int16_t)), SEEK_SET) ||
                fread(j->add, sizeof(int16_t), row, j->tmp) != row) return "can't read from the SD card";
            for (size_t i = 0; i < row; i++) j->co[i] += j->add[i];
        }
        jp_recon(j, j->co);
        hw_wdt_feed(); busy_poll();
        if (y % 8 == 7) vTaskDelay(1);
    }
    return NULL;
}
static const char *cover_jpeg(FILE *f, FILE *o, const char *tmp_path, char *info, size_t info_sz)
{
    jpg_t *j = calloc(1, sizeof(*j));
    if (!j) return "not enough memory";
    j->f = f;
    const char *err = NULL;
    bool done = false;
    jp_16(j);                                /* FFD8 */
    while (!err && !done) {
        int m;
        if (j->hit) { m = j->mark; j->hit = false; }
        else {
            m = jp_byte(j);
            if (m < 0) { err = "the JPEG is cut short"; break; }
            if (m != 0xFF) continue;
            while (m == 0xFF) m = jp_byte(j);
        }
        if (m < 0) { err = "the JPEG is cut short"; break; }
        if (m == 0xD9) { if (j->prog) err = jp_merge(j, o); else err = "the JPEG has no picture data"; break; }
        if (m == 0 || m == 1 || (m >= 0xD0 && m <= 0xD8)) continue;
        int len = jp_16(j) - 2;
        if (len < 0) { err = "the JPEG is cut short"; break; }
        if (m == 0xC4) { err = jp_dht(j, len); continue; }
        if (m == 0xDB) {
            while (len > 0 && !err) {
                const int pq = jp_byte(j);
                if (pq < 0 || (pq & 15) > 3) { err = "a bad JPEG table"; break; }
                for (int i = 0; i < 64; i++) j->qt[pq & 15][i] = (uint16_t)(pq >> 4 ? jp_16(j) : jp_byte(j));
                len -= 65 + (pq >> 4 ? 64 : 0);
            }
            continue;
        }
        if (m == 0xC0 || m == 0xC1 || m == 0xC2) { if (j->have_sof) { err = "a bad JPEG"; break; } j->prog = m == 0xC2; err = jp_sof(j); continue; }
        if (m == 0xC3 || (m >= 0xC5 && m <= 0xCF && m != 0xC8 && m != 0xCC)) { err = "an unusual kind of JPEG"; break; }
        if (m == 0xDD) { j->ri = jp_16(j); continue; }
        if (m == 0xDA) { if (!j->have_sof) { err = "a bad JPEG"; break; } err = jp_scan(j, o, tmp_path, &done); continue; }
        while (len-- > 0) if (jp_byte(j) < 0) break;
    }
    snprintf(info, info_sz, "%dx%d %s JPEG, %d pixels per block, %d scans", j->w, j->h, j->prog ? "progressive" : "baseline", j->n, j->prog ? j->nscan : 1);
    if (!err && (j->out.err || j->out.outn != j->out.dh)) err = "can't write to the SD card";
    if (j->tmp) { fclose(j->tmp); unlink(tmp_path); }
    if (j->out_open) cv_out_free(&j->out);
    for (int a = 0; a < 2; a++) for (int b = 0; b < 4; b++) free(j->ht[a][b]);
    free(j->co); free(j->add); free(j->px); free(j);
    return err;
}

/* ---- PNG ---- */
typedef struct {
    int w, h, depth, type, bpp, rb;          /* bpp: bytes back to the pixel on the left; rb: bytes per row */
    uint8_t pal[256];
    uint8_t *cur, *prev, *grey;
    int at, y;                               /* bytes of this row so far, with its filter byte first */
    cv_out_t out;
} png_t;
static inline uint8_t grey_rgb(const uint8_t *p) { return (uint8_t)((p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8); }
static void png_row(png_t *p)
{
    uint8_t *c = p->cur + 1;
    const uint8_t *u = p->prev + 1;
    for (int i = 0; i < p->rb; i++) {
        const int a = i >= p->bpp ? c[i - p->bpp] : 0, b = u[i], d = i >= p->bpp ? u[i - p->bpp] : 0;
        int q = 0;
        switch (p->cur[0]) {
        case 1: q = a; break;
        case 2: q = b; break;
        case 3: q = (a + b) / 2; break;
        case 4: { const int e = a + b - d, pa = abs(e - a), pb = abs(e - b), pc = abs(e - d); q = pa <= pb && pa <= pc ? a : pb <= pc ? b : d; break; }
        }
        c[i] = (uint8_t)(c[i] + q);
    }
    const int ch = p->type == 2 ? 3 : p->type == 4 ? 2 : p->type == 6 ? 4 : 1, by = p->depth == 16 ? 2 : 1;
    for (int x = 0; x < p->w; x++) {
        int g, al = 255;
        if (p->depth < 8) {
            const int per = 8 / p->depth, v = c[x / per] >> (8 - p->depth * (x % per + 1)) & ((1 << p->depth) - 1);
            g = p->type == 3 ? p->pal[v] : v * 255 / ((1 << p->depth) - 1);
        } else {
            const uint8_t *s = c + x * ch * by;
            if (p->type == 3) g = p->pal[s[0]];
            else if (p->type == 0 || p->type == 4) { g = s[0]; if (p->type == 4) al = s[by]; }
            else { const uint8_t rgb[3] = { s[0], s[by], s[2 * by] }; g = grey_rgb(rgb); if (p->type == 6) al = s[3 * by]; }
        }
        p->grey[x] = (uint8_t)((g * al + 255 * (255 - al)) / 255);
    }
    cv_row(&p->out, p->grey);
    uint8_t *t = p->cur; p->cur = p->prev; p->prev = t;
    p->at = 0;
    if (++p->y % 32 == 0) { hw_wdt_feed(); busy_poll(); vTaskDelay(1); }
}
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static const char *cover_png(FILE *f, FILE *o, char *info, size_t info_sz)
{
    png_t *p = calloc(1, sizeof(*p));
    uint8_t *in = malloc(2048), *dict = malloc(TINFL_LZ_DICT_SIZE);
    tinfl_decompressor *d = malloc(sizeof(tinfl_decompressor));
    const char *err = NULL;
    if (!p || !in || !dict || !d) { err = "not enough memory"; goto done; }
    uint8_t h[29];
    if (fread(h, 1, 8, f) != 8) { err = "the PNG is cut short"; goto done; }
    tinfl_init(d);
    size_t out_ofs = 0;
    bool end = false;
    while (!err && !end) {
        if (fread(h, 1, 8, f) != 8) { err = "the PNG is cut short"; break; }
        uint32_t len = be32(h);
        const uint32_t type = be32(h + 4);
        if (type == 0x49484452) {                          /* IHDR */
            if (len != 13 || fread(h, 1, 17, f) != 17) { err = "a bad PNG"; break; }
            p->w = (int)be32(h); p->h = (int)be32(h + 4); p->depth = h[8]; p->type = h[9];
            if (p->w < 8 || p->h < 8 || p->w > 6000 || p->h > 12000) { err = "a bad PNG size"; break; }
            if (h[12]) { err = "it is an interlaced PNG"; break; }
            const int ch = p->type == 2 ? 3 : p->type == 4 ? 2 : p->type == 6 ? 4 : 1;
            if ((p->depth != 1 && p->depth != 2 && p->depth != 4 && p->depth != 8 && p->depth != 16) ||
                (p->depth < 8 && ch != 1) || (p->type != 0 && p->type != 2 && p->type != 3 && p->type != 4 && p->type != 6)) { err = "a bad PNG"; break; }
            p->rb = (p->w * ch * p->depth + 7) / 8;
            p->bpp = ch * p->depth >= 8 ? ch * p->depth / 8 : 1;
            p->cur = calloc(1, p->rb + 1); p->prev = calloc(1, p->rb + 1); p->grey = malloc(p->w);
            if (!p->cur || !p->prev || !p->grey) { err = "not enough memory"; break; }
            err = cv_out_begin(&p->out, o, p->w, p->h);
        } else if (type == 0x504C5445) {                   /* PLTE */
            uint8_t rgb[3];
            for (uint32_t i = 0; i < len / 3 && i < 256; i++) { if (fread(rgb, 1, 3, f) != 3) break; p->pal[i] = grey_rgb(rgb); }
            fseek(f, 4, SEEK_CUR);
        } else if (type == 0x49444154 && p->cur) {         /* IDAT: one zlib stream across all of them */
            while (len && !err && !end) {
                const size_t n = fread(in, 1, len < 2048 ? len : 2048, f);
                if (!n) { err = "the PNG is cut short"; break; }
                len -= n;
                size_t at = 0;
                for (;;) {
                    size_t in_sz = n - at, out_sz = TINFL_LZ_DICT_SIZE - out_ofs;
                    const tinfl_status st = tinfl_decompress(d, in + at, &in_sz, dict, dict + out_ofs, &out_sz,
                                                             TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_HAS_MORE_INPUT);
                    at += in_sz;
                    for (size_t i = 0; i < out_sz && p->y < p->h; ) {
                        size_t t = (size_t)(p->rb + 1 - p->at);
                        if (t > out_sz - i) t = out_sz - i;
                        memcpy(p->cur + p->at, dict + out_ofs + i, t);
                        p->at += (int)t; i += t;
                        if (p->at == p->rb + 1) png_row(p);
                    }
                    out_ofs = (out_ofs + out_sz) & (TINFL_LZ_DICT_SIZE - 1);
                    if (st < 0) { err = "damaged PNG data"; break; }
                    if (st == TINFL_STATUS_DONE || p->y >= p->h) { end = true; break; }
                    if (st == TINFL_STATUS_NEEDS_MORE_INPUT) break;
                }
            }
            if (!end) fseek(f, 4, SEEK_CUR);
        } else if (type == 0x49454E44) end = true;         /* IEND */
        else fseek(f, (long)len + 4, SEEK_CUR);
    }
    snprintf(info, info_sz, "%dx%d PNG, type %d, %d bits", p->w, p->h, p->type, p->depth);
    if (!err && p->y < p->h) err = "the PNG is cut short";
    if (!err && (p->out.err || p->out.outn != p->out.dh)) err = "can't write to the SD card";
done:
    if (p) { cv_out_free(&p->out); free(p->cur); free(p->prev); free(p->grey); }
    free(p); free(in); free(dict); free(d);
    return err;
}

/* Turns the picture file img into the screen picture cov. Needs about 110 KB: call it with the framebuffer given
 * back. NULL, or why it can't. */
static const char *cover_make(const char *img, const char *cov, const char *tmp_path, const char *grey_path)
{
    const int64_t t0 = esp_timer_get_time();
    char info[96] = "unknown kind of picture";
    FILE *f = fopen(img, "rb"), *o = fopen(cov, "wb"), *g = fopen(grey_path, "w+b");
    const char *err = NULL;
    uint8_t m[4] = { 0 };
    if (!f || !o || !g || fread(m, 1, 4, f) != 4) err = "can't open its files";
    else {
        fseek(f, 0, SEEK_SET);
        if (m[0] == 0xFF && m[1] == 0xD8) err = cover_jpeg(f, g, tmp_path, info, sizeof(info));
        else if (m[0] == 0x89 && m[1] == 'P') err = cover_png(f, g, info, sizeof(info));
        else err = "it is neither JPEG nor PNG";
        if (!err) err = cv_finish(g, o);
    }
    if (f) fclose(f);
    if (g) { fclose(g); unlink(grey_path); }
    if (o && fclose(o) && !err) err = "can't write to the SD card";
    if (err) unlink(cov);
    ESP_LOGI(TAG, "cover: %s: %s, %lld ms", info, err ? err : "OK", (long long)((esp_timer_get_time() - t0) / 1000));
    return err;
}
static bool cover_old(const char *cov)       /* made before the contrast stretch */
{
    char m[4] = { 0 };
    FILE *f = fopen(cov, "rb");
    if (!f) return false;
    const bool old = fread(m, 1, 4, f) == 4 && m[3] == '1';
    fclose(f);
    return old;
}
/* Draws a .cov picture in the box: centred in it, or at its bottom left. False if there is none that fits. Puts the
 * picture's place in at, if given. */
static bool cover_put(const char *cov, int bx, int by, int bw, int bh, bool centred, int at[4])
{
    FILE *f = fopen(cov, "rb");
    if (!f) return false;
    uint8_t h[8], line[(COV_W + 3) / 4];
    bool ok = fread(h, 1, 8, f) == 8 && !memcmp(h, "COV", 3);
    const int w = h[4] | h[5] << 8, ht = h[6] | h[7] << 8;
    if (w < 1 || w > COV_W || w > bw || ht < 1 || ht > bh) ok = false;
    const int x0 = centred ? bx + (bw - w) / 2 : bx, y0 = centred ? by + (bh - ht) / 2 : by + bh - ht;
    if (at) { at[0] = x0; at[1] = y0; at[2] = w; at[3] = ht; }
    for (int y = 0; ok && y < ht; y++) {
        if (fread(line, 1, (w + 3) / 4, f) != (size_t)(w + 3) / 4) { ok = false; break; }
        for (int x = 0; x < w; x++) fb_px(x0 + x, y0 + y, line[x >> 2] >> (2 * (x & 3)) & 3);
        if (y % 64 == 0) hw_wdt_feed();
    }
    fclose(f);
    return ok;
}
static bool cover_draw(const char *cov, int y1) { return cover_put(cov, 0, 0, SCR_W, y1, true, NULL); }      /* the sleep screen */
