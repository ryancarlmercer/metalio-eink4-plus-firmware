/*
 * Finding text in a book, and words in the dictionary. Plain C with no ESP-IDF in it, so it can be tested on a
 * computer; needs utf8_next() (gfx.inc) before it.
 *
 * Search ignores case, accents on Latin letters, the kind of quote or dash, and how words are spaced or broken
 * over lines.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#define TF_MAX 96
typedef struct {
    uint16_t q[TF_MAX], ring[TF_MAX];
    long at[TF_MAX];                                       /* text offset of each character in ring */
    int qn, n;                                             /* length of the query; characters in ring */
    int head;                                              /* where the next one goes */
    bool space;                                            /* the last one was a space: runs of them count once */
} tf_t;

/* a character as it is compared: 0 to 2 values */
static int tf_fold(uint32_t c, uint16_t out[2])
{
    static const char latin[] =                            /* U+00C0..U+00FF; '*' = two letters, below */
        "aaaaaa*ceeeeiiiidnooooo\xD7" "ouuuuyt*aaaaaa*ceeeeiiiidnooooo\xF7" "ouuuuyty";
    out[0] = out[1] = 0;
    if (c == '\n' || c == '\r' || c == '\t' || c == 0xA0 || (c >= 0x2000 && c <= 0x200A)) c = ' ';
    if (c == 0xAD || c == 0x200B || c == 0xFEFF || c == 0) return 0;     /* soft hyphen, zero width */
    if (c >= 'A' && c <= 'Z') c += 32;
    else if (c == 0x2018 || c == 0x2019 || c == 0x201B || c == 0x2032 || c == '`') c = '\'';
    else if (c == 0x201C || c == 0x201D || c == 0x201E || c == 0xAB || c == 0xBB) c = '"';
    else if (c >= 0x2010 && c <= 0x2015) c = '-';
    else if (c == 0xC6 || c == 0xE6) { out[0] = 'a'; out[1] = 'e'; return 2; }
    else if (c == 0xDF) { out[0] = out[1] = 's'; return 2; }
    else if (c == 0x152 || c == 0x153) { out[0] = 'o'; out[1] = 'e'; return 2; }
    else if (c >= 0xC0 && c <= 0xFF && latin[c - 0xC0] != '*') c = (uint8_t)latin[c - 0xC0];
    out[0] = (uint16_t)c;
    return 1;
}
static bool tf_start(tf_t *t, const char *query)           /* false if there is nothing to look for */
{
    memset(t, 0, sizeof(*t));
    bool sp = true;
    while (*query && t->qn < TF_MAX - 1) {
        uint16_t f[2];
        const int k = tf_fold(utf8_next(&query), f);
        for (int i = 0; i < k; i++) {
            if (f[i] == ' ' && sp) continue;
            sp = f[i] == ' ';
            t->q[t->qn++] = f[i];
        }
    }
    while (t->qn && t->q[t->qn - 1] == ' ') t->qn--;
    return t->qn > 0;
}
/* the next character of the text, at offset off; returns the offset where a match starts, or -1 */
static long tf_feed(tf_t *t, uint32_t c, long off)
{
    uint16_t f[2];
    const int k = tf_fold(c, f);
    long hit = -1;
    for (int i = 0; i < k; i++) {
        if (f[i] == ' ' && t->space) continue;
        t->space = f[i] == ' ';
        t->ring[t->head] = f[i]; t->at[t->head] = off;
        t->head = (t->head + 1) % t->qn;
        if (t->n < t->qn) t->n++;
        if (t->n < t->qn || f[i] != t->q[t->qn - 1]) continue;
        int j = 0;
        while (j < t->qn && t->ring[(t->head + j) % t->qn] == t->q[j]) j++;
        if (j == t->qn) { hit = t->at[t->head]; t->n = 0; }              /* matches don't overlap */
    }
    return hit;
}

/* ---- dictionary: a text file sorted by its first field, "word<TAB>base,base<TAB>n:meaning|v:meaning" ---- */
#define DC_WORD 48
#define DC_LINE 2048
/* finds word's line and puts what follows the first tab in line (DC_LINE bytes) */
static bool dc_find(FILE *f, const char *word, char *line)
{
    if (fseek(f, 0, SEEK_END)) return false;
    const long size = ftell(f);
    long lo = 0, hi = size;                                /* lo is always the start of a line */
    while (lo < hi) {
        const long mid = lo + (hi - lo) / 2;
        long p = mid;
        if (fseek(f, mid > lo ? mid - 1 : lo, SEEK_SET)) return false;
        if (mid > lo) {                                    /* on to the next line start at or after mid */
            int c;
            p = mid - 1;
            while ((c = fgetc(f)) != EOF) { p++; if (c == '\n') break; }
            if (c == EOF || p >= hi) { hi = mid; continue; }
        }
        if (!fgets(line, DC_LINE, f)) return false;
        const long after = p + (long)strlen(line);
        line[strcspn(line, "\t\r\n")] = 0;
        if (strcmp(line, word) < 0) lo = after; else hi = mid;
    }
    if (lo >= size || fseek(f, lo, SEEK_SET) || !fgets(line, DC_LINE, f)) return false;
    line[strcspn(line, "\r\n")] = 0;
    char *tab = strchr(line, '\t');
    if (!tab) return false;
    *tab = 0;
    if (strcmp(line, word)) return false;
    memmove(line, tab + 1, strlen(tab + 1) + 1);
    return true;
}
/* a word from the page -> how the dictionary spells it: folded letters, no 's, no dashes or quotes at the ends */
static void dc_key(const char *word, char *out)
{
    int n = 0;
    while (*word && n < DC_WORD - 3) {
        uint16_t f[2];
        const int k = tf_fold(utf8_next(&word), f);
        for (int i = 0; i < k; i++) {
            const uint16_t c = f[i];
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || ((c == '\'' || c == '-' || c == ' ' || c == '.') && n)) out[n++] = (char)c;
        }
    }
    while (n && !((out[n - 1] >= 'a' && out[n - 1] <= 'z') || (out[n - 1] >= '0' && out[n - 1] <= '9'))) n--;
    out[n] = 0;
    if (n > 2 && !strcmp(out + n - 2, "'s")) out[n - 2] = 0;
}
/* The k-th guess at the base form of a regular inflection (cities, stopped, making...); false when there are no
 * more. Irregular ones are in the dictionary file. */
static bool dc_stem(const char *w, int k, char *out)
{
    static const struct { const char *end, *put; } r[] = {
        { "ies", "y" }, { "es", "" }, { "s", "" }, { "ied", "y" }, { "ed", "" }, { "ed", "e" }, { "ing", "" }, { "ing", "e" },
        { "ier", "y" }, { "er", "" }, { "er", "e" }, { "iest", "y" }, { "est", "" }, { "est", "e" }, { "ily", "y" }, { "ly", "" }, { "bly", "ble" },
    };
    const int n = (int)strlen(w);
    int m = 0;
    for (int i = 0; i < (int)(sizeof(r) / sizeof(r[0])); i++) {
        const int e = (int)strlen(r[i].end), b = n - e;
        if (b < 2 || strcmp(w + b, r[i].end)) continue;
        if (m++ == k) { memcpy(out, w, (size_t)b); strcpy(out + b, r[i].put); return true; }
        if (!r[i].put[0] && e >= 2 && r[i].end[0] != 'l' && b > 3 && w[b - 1] == w[b - 2] && m++ == k) {   /* stopped -> stop */
            memcpy(out, w, (size_t)b - 1); out[b - 1] = 0; return true;
        }
    }
    return false;
}
/* Looks word up, then its base form, then the parts of a hyphenated one. key gets the form found. */
static bool dc_lookup(FILE *f, const char *word, char *key, char *line)
{
    char w[DC_WORD], s[DC_WORD + 4];
    dc_key(word, w);
    if (!w[0]) return false;
    strcpy(key, w);
    if (dc_find(f, w, line)) return true;
    for (int k = 0; dc_stem(w, k, s); k++) if (dc_find(f, s, line)) { strcpy(key, s); return true; }
    char *h = strrchr(w, '-');
    if (h) {
        char part[DC_WORD];
        strcpy(part, h + 1);
        if (part[0] && dc_lookup(f, part, key, line)) return true;
        *h = 0;
        if (w[0] && dc_lookup(f, w, key, line)) return true;
    }
    return false;
}
