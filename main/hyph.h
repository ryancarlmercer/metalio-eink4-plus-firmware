/*
 * Splitting English words at the end of a line, with TeX's patterns (hyph_en.c, made by tools/mkhyph.py).
 * Plain C with no ESP-IDF in it, so it can be tested on a computer.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

extern const uint16_t hyph_en_n, hyph_en_at[];
extern const uint8_t hyph_en[];
extern const char *const hyph_en_words[];                  /* exceptions, already split: "ta-ble" */

#define HY_MAX   40                                        /* longest word that is split */
#define HY_LEFT  2                                         /* letters that stay together at its start and end */
#define HY_RIGHT 3

/* the first entry in lo..hi whose letter at depth is at least c; entries there share their first depth letters */
static inline int hy_bound(int lo, int hi, int depth, int c)
{
    while (lo < hi) {
        const int m = (lo + hi) / 2;
        const uint8_t *e = hyph_en + hyph_en_at[m];
        if ((e[0] > depth ? e[1 + depth] : 0) < c) lo = m + 1; else hi = m;
    }
    return lo;
}
/* w: n letters a-z. Sets at[i] where the word may be split before its letter i; false if it can't be. */
static inline bool hyph_word(const char *w, int n, bool *at)
{
    memset(at, 0, (size_t)(n > 0 ? n : 0) * sizeof(*at));
    if (n < HY_LEFT + HY_RIGHT || n > HY_MAX) return false;
    bool any = false;
    for (const char *const *x = hyph_en_words; *x; x++) {
        int i = 0;
        const char *p = *x;
        while (*p && (*p == '-' || (i < n && *p == w[i]))) { if (*p != '-') i++; p++; }
        if (*p || i != n) continue;
        i = 0;
        for (p = *x; *p; p++) if (*p == '-') at[i] = any = true; else i++;
        return any;
    }
    char t[HY_MAX + 2];
    uint8_t v[HY_MAX + 3] = { 0 };
    t[0] = '.'; memcpy(t + 1, w, (size_t)n); t[n + 1] = '.';
    for (int s = 0; s < n + 2; s++) {
        int lo = 0, hi = hyph_en_n;
        for (int d = 0; s + d < n + 2 && lo < hi; d++) {
            const int c = (uint8_t)t[s + d];
            lo = hy_bound(lo, hi, d, c);
            hi = hy_bound(lo, hi, d, c + 1);
            if (lo >= hi) break;
            const uint8_t *e = hyph_en + hyph_en_at[lo];
            if (e[0] != d + 1) continue;                   /* only longer ones */
            const uint8_t *q = e + 1 + e[0];
            for (int k = 0; k < q[0]; k++) { const int p = s + (q[1 + k] >> 4), x = q[1 + k] & 15; if (v[p] < x) v[p] = (uint8_t)x; }
        }
    }
    for (int i = HY_LEFT; i <= n - HY_RIGHT; i++) if (v[i + 1] & 1) at[i] = any = true;
    return any;
}
