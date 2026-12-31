/* For "From your phone": a QR code for a short address, and safe file names. Plain C with no ESP-IDF in it, so it
 * can be tested on a computer. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>

/* ---- QR code, version 2 (25 x 25), error correction L, mask 0: up to 32 bytes ---- */
#define QR_N 25
#define QR_DATA 34
#define QR_ECC  10
static uint8_t qr_mul(uint8_t a, uint8_t b)                /* in GF(256), x^8 + x^4 + x^3 + x^2 + 1 */
{
    uint8_t r = 0;
    for (; b; b >>= 1) { if (b & 1) r ^= a; a = (uint8_t)(a << 1 ^ (a & 0x80 ? 0x1D : 0)); }
    return r;
}
static bool qr_make(const char *s, uint8_t m[QR_N][QR_N])  /* 1 = black */
{
    const int len = (int)strlen(s);
    uint8_t cw[QR_DATA + QR_ECC] = { 0 }, gen[QR_ECC] = { 0 }, fixed[QR_N][QR_N] = { { 0 } };
    if (len > QR_DATA - 2) return false;
    /* byte mode: 4 bits 0100, 8 bits length, the bytes, 4 bits 0000, then padding */
    cw[0] = (uint8_t)(0x40 | len >> 4); cw[1] = (uint8_t)(len << 4);
    for (int i = 0; i < len; i++) { cw[1 + i] |= (uint8_t)((uint8_t)s[i] >> 4); cw[2 + i] = (uint8_t)((uint8_t)s[i] << 4); }
    for (int i = len + 2, k = 0; i < QR_DATA; i++, k++) cw[i] = k & 1 ? 0x11 : 0xEC;
    /* Reed-Solomon: gen = (x - 1)(x - 2)(x - 4)..., highest power left out */
    gen[QR_ECC - 1] = 1;
    uint8_t root = 1;
    for (int i = 0; i < QR_ECC; i++, root = qr_mul(root, 2))
        for (int j = 0; j < QR_ECC; j++) gen[j] = (uint8_t)(qr_mul(gen[j], root) ^ (j + 1 < QR_ECC ? gen[j + 1] : 0));
    uint8_t *ec = cw + QR_DATA;
    for (int i = 0; i < QR_DATA; i++) {
        const uint8_t f = cw[i] ^ ec[0];
        memmove(ec, ec + 1, QR_ECC - 1); ec[QR_ECC - 1] = 0;
        for (int j = 0; j < QR_ECC; j++) ec[j] ^= qr_mul(gen[j], f);
    }
    /* the fixed patterns */
    memset(m, 0, QR_N * QR_N);
    #define QR_SET(r, c, v) do { m[r][c] = (uint8_t)(v); fixed[r][c] = 1; } while (0)
    for (int i = 0; i < QR_N; i++) { QR_SET(6, i, !(i & 1)); QR_SET(i, 6, !(i & 1)); }
    static const int fr[3] = { 0, 0, QR_N - 7 }, fc[3] = { 0, QR_N - 7, 0 };
    for (int k = 0; k < 3; k++)
        for (int r = -1; r <= 7; r++) for (int c = -1; c <= 7; c++) {
            const int y = fr[k] + r, x = fc[k] + c;
            if (y < 0 || y >= QR_N || x < 0 || x >= QR_N) continue;
            const bool in = r >= 0 && r < 7 && c >= 0 && c < 7, ring = r == 0 || r == 6 || c == 0 || c == 6, core = r >= 2 && r <= 4 && c >= 2 && c <= 4;
            QR_SET(y, x, in && (ring || core));
        }
    for (int r = -2; r <= 2; r++) for (int c = -2; c <= 2; c++) QR_SET(18 + r, 18 + c, r == -2 || r == 2 || c == -2 || c == 2 || (!r && !c));
    /* format: level L, mask 0, with its check bits; written twice */
    static const char fmt[] = "111011111000100";
    for (int i = 0; i < 15; i++) {
        const int v = fmt[i] - '0';
        if (i < 6) QR_SET(8, i, v); else if (i < 8) QR_SET(8, i + 1, v); else if (i == 8) QR_SET(7, 8, v); else QR_SET(14 - i, 8, v);
        if (i < 7) QR_SET(QR_N - 1 - i, 8, v); else QR_SET(8, QR_N - 15 + i, v);
    }
    QR_SET(QR_N - 8, 8, 1);
    #undef QR_SET
    /* the data, in two-wide columns going up and down from the right */
    int bit = 0;
    for (int right = QR_N - 1, up = 1; right > 0; right -= 2, up = !up) {
        if (right == 6) right--;
        for (int i = 0; i < QR_N; i++) for (int k = 0; k < 2; k++) {
            const int r = up ? QR_N - 1 - i : i, c = right - k;
            if (fixed[r][c]) continue;
            const int v = bit < (QR_DATA + QR_ECC) * 8 ? cw[bit >> 3] >> (7 - (bit & 7)) & 1 : 0;
            bit++;
            m[r][c] = (uint8_t)(v ^ ((r + c) % 2 == 0));
        }
    }
    return true;
}

/* ---- names ---- */
static void ph_unescape(char *s)                           /* %41 -> A, in place */
{
    char *o = s;
    for (; *s; s++) {
        int v = 0, k = 0;
        if (*s == '%') for (k = 1; k <= 2; k++) {
            const char c = s[k];
            const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0) break;
            v = v * 16 + d;
        }
        if (k == 3) { *o++ = (char)v; s += 2; } else *o++ = *s;
    }
    *o = 0;
}
/* A file name for the books folder, from whatever the phone calls the file: no folders, nothing FAT can't have,
 * at most n - 1 bytes with the extension kept. False if it isn't an .epub or .txt
 * (for the sleep folder: a .jpg). */
static bool ph_file_name(const char *in, char *out, size_t n, bool pic)
{
    for (const char *p = in; *p; p++) if (*p == '/' || *p == '\\') in = p + 1;
    const char *dot = strrchr(in, '.');
    if (!dot || (pic ? strcasecmp(dot, ".jpg") : strcasecmp(dot, ".epub") && strcasecmp(dot, ".txt"))) return false;
    const size_t el = strlen(dot);
    size_t k = 0;
    for (const char *p = in; p < dot && k + el + 1 < n; p++) {
        const unsigned char c = (unsigned char)*p;
        if (c < 32 || c == 127 || strchr(":*?\"<>|", c)) continue;
        if (k == 0 && (c == ' ' || c == '.')) continue;
        out[k++] = (char)c;
    }
    size_t s = k;                                          /* don't end in the middle of a UTF-8 character */
    while (s && ((unsigned char)out[s - 1] & 0xC0) == 0x80) s--;
    if (s) {
        const unsigned char c = (unsigned char)out[s - 1];
        const size_t need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        if (need > 1 && k - (s - 1) < need) k = s - 1;
    }
    while (k && (out[k - 1] == ' ' || out[k - 1] == '.')) k--;
    if (!k) return false;
    memcpy(out + k, dot, el + 1);
    return true;
}
