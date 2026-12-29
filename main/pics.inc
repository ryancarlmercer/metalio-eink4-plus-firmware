/*
 * Pictures and links on a page. Included by reader.inc, before the page layout.
 *
 * A picture is U+FFFC on a line of its own in a converted book. .pic says where it is in the EPUB and how big it is.
 * The first time a page with it is shown, the picture is decoded (cover.inc), scaled for the page and dithered to
 * the panel's 4 levels, and added to .pix, so the next time it is only read back. A page can be upright or
 * landscape, so there can be two of each.
 */
#define PG_PICS 8
static FILE *s_pf, *s_lf;                              /* the open book's .pic and .lnk, or NULL */
static int s_pn, s_ln;                                 /* records in them */
static char s_pix[300], s_psrc[300];                   /* .pix, and the EPUB */
static uint8_t s_pbad[PIC_MAX / 8 + 1];                /* failed since the book was opened: not tried again now */
static struct { int k, x, y, w, h; } s_pg[PG_PICS];    /* the pictures on the page laid out last */
static int s_npg;
static bool s_pg_new;                                  /* no page drawn yet: the framebuffer may hold anything */

static bool pic_rec(int k, pic_t *p) { return s_pf && !fseek(s_pf, (long)k * (long)sizeof(*p), SEEK_SET) && fread(p, sizeof(*p), 1, s_pf) == 1; }
static int pic_find(long at, pic_t *p)
{
    int lo = 0, hi = s_pn;
    while (lo < hi) {
        const int m = (lo + hi) / 2;
        if (!pic_rec(m, p)) return -1;
        if ((long)p->at == at) return m;
        if ((long)p->at < at) lo = m + 1; else hi = m;
    }
    return -1;
}
/* how big it is on the page: as large as fits, but at most twice its own size */
static void pic_size(const pic_t *p, bool land, int *w, int *h)
{
    int bw = land ? 1120 : 640;
    const int bh = land ? 540 : 980;
    if (bw > 2 * p->w) bw = 2 * p->w;
    int hh = (int)((int64_t)p->h * bw / p->w);
    if (hh > bh) { hh = bh; bw = (int)((int64_t)p->w * bh / p->h); }
    *w = bw < 8 ? 8 : bw; *h = hh < 8 ? 8 : hh;
}
typedef struct { FILE *f; bool err; } pic_out_t;
static void pic_out(const uint8_t *p, size_t n, void *u) { pic_out_t *o = u; hw_wdt_feed(); if (fwrite(p, 1, n, o->f) != n) o->err = true; }
static bool pic_append(uint32_t *ofs)                  /* the finished picture -> the end of .pix */
{
    FILE *a = fopen(EP_TMP("cov"), "rb"), *b = fopen(s_pix, "ab");
    char *t = malloc(4096);
    bool ok = a && b && t;
    if (ok) {
        fseek(b, 0, SEEK_END);
        if (!ftell(b)) ok = fwrite("PIX1", 1, 4, b) == 4;
        *ofs = (uint32_t)ftell(b);
        for (size_t n; ok && (n = fread(t, 1, 4096, a)) > 0; ) ok = fwrite(t, 1, n, b) == n;
    }
    free(t);
    if (a) fclose(a);
    if (b && fclose(b)) ok = false;
    return ok && *ofs >= 4;
}
/* Decodes picture k. Borrows the framebuffer's memory: the caller redraws the whole screen. */
static void pic_make(int k, bool land)
{
    pic_t p;
    const char *err = "not enough memory";
    if (s_fatal != ESP_OK || !pic_rec(k, &p)) return;
    const int64_t t0 = esp_timer_get_time();
    fb_give();
    ep_zip_t z = { 0 };
    pic_out_t o = { 0 };
    z.dict = malloc(TINFL_LZ_DICT_SIZE);
    z.d = malloc(sizeof(tinfl_decompressor));
    z.in = malloc(EP_IN);
    if (z.dict && z.d && z.in) {
        const ep_loc_t loc = { .ofs = p.zofs, .csize = p.csize, .method = p.method, .found = true };
        z.f = fopen(s_psrc, "rb"); o.f = fopen(EP_TMP("img"), "wb");
        err = z.f && o.f && zip_stream(&z, &loc, pic_out, &o) ? NULL : "can't read it from the book";
        if (z.f) fclose(z.f);
        if (o.f && fclose(o.f)) o.err = true;
        if (o.err) err = "can't write to the SD card";
    }
    free(z.in); free(z.d); free(z.dict);
    if (!err) {
        int w, h;
        pic_size(&p, land, &w, &h);
        s_cv_w = w; s_cv_h = h;
        err = cover_make(EP_TMP("img"), EP_TMP("cov"), EP_TMP("dct"), EP_TMP("gry"));
        s_cv_w = COV_W; s_cv_h = COV_H;
    }
    uint32_t at = 0;
    if (!err && !pic_append(&at)) err = "can't write to the SD card";
    unlink(EP_TMP("img")); unlink(EP_TMP("cov"));
    /* a picture that can't be decoded never will be; trouble with memory or the card may pass */
    if (err && strcmp(err, "not enough memory") && !strstr(err, "SD card")) at = 1;
    if (at) {
        p.dofs[land] = at;
        if (fseek(s_pf, (long)k * (long)sizeof(p), SEEK_SET) || fwrite(&p, sizeof(p), 1, s_pf) != 1 || fflush(s_pf)) err = "can't write to the SD card";
    }
    if (err) { s_pbad[k >> 3] |= (uint8_t)(1 << (k & 7)); sdlog("picture %d: %dx%d: %s", k, p.w, p.h, err); }
    s_fatal = fb_take();
    ESP_LOGI(TAG, "picture %d: %dx%d, %lld ms", k, p.w, p.h, (long long)((esp_timer_get_time() - t0) / 1000));
}
static bool pic_missing(int k, bool land)
{
    pic_t p;
    return pic_rec(k, &p) && !p.dofs[land] && !(s_pbad[k >> 3] >> (k & 7) & 1);
}
static void pic_ready(void)                            /* makes the pictures of the page laid out last */
{
    const bool land = s_rot != 0;
    bool told = false;
    const int n = s_npg;
    for (int i = 0; i < n && s_fatal == ESP_OK; i++) {
        if (!pic_missing(s_pg[i].k, land)) continue;
        if (!told) {                                   /* it takes a second or two */
            const int w = 360, h = 90, x = (VW - w) / 2, y = (VH - h) / 2;
            if (s_pg_new) fb_fill(L_WHITE); else partial_prepare(x, y, w, h);
            fb_rect(x, y, w, h, L_WHITE);
            fb_frame(x, y, w, h, 3, L_BLACK);
            font_text_c(&font_small, VW / 2, y + 54, "Preparing a picture...", 3);
            if (s_pg_new) show_full(); else partial_show();
            told = true;
        }
        pic_make(s_pg[i].k, land);
    }
}
static void pic_draw(int k, bool land, int x, int y, int w, int h)
{
    pic_t p;
    uint8_t hd[8], line[(1120 + 3) / 4];
    FILE *f = NULL;
    bool ok = pic_rec(k, &p) && p.dofs[land] > 1 && (f = fopen(s_pix, "rb")) != NULL && !fseek(f, (long)p.dofs[land], SEEK_SET)
              && fread(hd, 1, 8, f) == 8 && !memcmp(hd, "COV", 3);
    const int pw = ok ? hd[4] | hd[5] << 8 : 0, ph = ok ? hd[6] | hd[7] << 8 : 0;
    if (ok && (pw < 1 || pw > w || ph < 1 || ph > h)) ok = false;
    for (int r = 0; ok && r < ph; r++) {
        if (fread(line, 1, (size_t)(pw + 3) / 4, f) != (size_t)(pw + 3) / 4) { ok = false; break; }
        for (int c = 0; c < pw; c++) fb_px(x + (w - pw) / 2 + c, y + r, line[c >> 2] >> (2 * (c & 3)) & 3);
        if (r % 64 == 0) hw_wdt_feed();
    }
    if (f) fclose(f);
    if (ok) return;
    fb_rect(x, y, w, h, L_WHITE);
    fb_frame(x, y, w, h, 2, L_LIGHT);
    if (h > 60 && w > 330) font_text_c(&font_small, x + w / 2, y + h / 2 + 8, "This picture can't be shown.", 2);
}
/* a held picture on the whole screen, turned if it is wider than high. The caller redraws the page. */
static void pic_view(int k)
{
    pic_t p;
    if (!pic_rec(k, &p)) return;
    const bool land = p.w > p.h;
    const int rot = s_rot;
    int w, h;
    s_npg = 1; s_pg[0].k = k;
    s_rot = land ? (rot ? rot : 1) : 0;
    pic_ready();
    if (s_fatal == ESP_OK) {
        pic_size(&p, land, &w, &h);
        fb_fill(L_WHITE);
        pic_draw(k, land, (VW - w) / 2, (VH - h) / 2, w, h);
        show_full();
        wait_event(-1);
    }
    s_rot = rot;
}

/* ---- links ---- */
#define PG_LINKS 80
typedef struct { uint32_t a, b, to; } lnk_t;           /* a record of .lnk */
static lnk_t *s_lk;                                    /* the ones near this page */
static int s_nlk;
static struct { int16_t x0, y0, x1, y1, k; } s_lr[PG_LINKS];       /* where they were drawn; one per line of each */
static int s_nlr;
static void lk_load(long off)
{
    s_nlk = s_nlr = 0;
    if (!s_lf || !s_lk) return;
    int lo = 0, hi = s_ln;
    while (lo < hi) {                                  /* the first that ends after off */
        const int m = (lo + hi) / 2;
        lnk_t l;
        if (fseek(s_lf, (long)m * (long)sizeof(l), SEEK_SET) || fread(&l, sizeof(l), 1, s_lf) != 1) return;
        if ((long)l.b <= off) lo = m + 1; else hi = m;
    }
    if (fseek(s_lf, (long)lo * (long)sizeof(lnk_t), SEEK_SET)) return;
    s_nlk = (int)fread(s_lk, sizeof(lnk_t), PG_LINKS, s_lf);
}
static void lk_mark(int k, int x, int y, int w, int h)     /* one character of link k was drawn here */
{
    if (s_nlr && s_lr[s_nlr - 1].k == k && s_lr[s_nlr - 1].y0 == y) { s_lr[s_nlr - 1].x1 = (int16_t)(x + w); return; }
    if (s_nlr == PG_LINKS) return;
    s_lr[s_nlr].x0 = (int16_t)x; s_lr[s_nlr].x1 = (int16_t)(x + w); s_lr[s_nlr].y0 = (int16_t)y; s_lr[s_nlr].y1 = (int16_t)(y + h);
    s_lr[s_nlr++].k = (int16_t)k;
}
static int lk_hit(int x, int y)                        /* the link under a finger, or just beside it; -1 = none */
{
    int best = -1, bd = 34;
    for (int i = 0; i < s_nlr; i++) {
        const int dx = x < s_lr[i].x0 ? s_lr[i].x0 - x : x > s_lr[i].x1 ? x - s_lr[i].x1 : 0;
        const int dy = y < s_lr[i].y0 ? s_lr[i].y0 - y : y > s_lr[i].y1 ? y - s_lr[i].y1 : 0;
        const int d = dx > dy ? dx : dy;
        if (d < bd) { bd = d; best = s_lr[i].k; }
    }
    return best;
}
static void pics_open(const char *src, const char *txt)
{
    char p[300];
    strlcpy(s_psrc, src, sizeof(s_psrc));
    epub_side_path(txt, ".pix", s_pix, sizeof(s_pix));
    memset(s_pbad, 0, sizeof(s_pbad));
    epub_side_path(txt, ".pic", p, sizeof(p));
    s_pf = fopen(p, "r+b");
    if (s_pf) { fseek(s_pf, 0, SEEK_END); s_pn = (int)(ftell(s_pf) / (long)sizeof(pic_t)); if (s_pn > PIC_MAX) s_pn = PIC_MAX; }
    if (s_pf && !s_pn) { fclose(s_pf); s_pf = NULL; }
    epub_side_path(txt, ".lnk", p, sizeof(p));
    s_lf = fopen(p, "rb");
    if (s_lf) { fseek(s_lf, 0, SEEK_END); s_ln = (int)(ftell(s_lf) / (long)sizeof(lnk_t)); }
    if (s_lf && !s_ln) { fclose(s_lf); s_lf = NULL; }
    if (s_lf) s_lk = malloc(PG_LINKS * sizeof(lnk_t));
}
static void pics_close(void)
{
    if (s_pf) fclose(s_pf);
    if (s_lf) fclose(s_lf);
    s_pf = s_lf = NULL;
    free(s_lk); s_lk = NULL;
    s_pn = s_ln = s_npg = s_nlk = s_nlr = 0;
}
