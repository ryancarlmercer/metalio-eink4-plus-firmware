/* The rules of Minesweeper. Plain C with no ESP-IDF in it, so it can be tested on a computer. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define MN_MAX 160
enum { MN_MINE = 0x10, MN_OPEN = 0x20, MN_FLAG = 0x40, MN_HIT = 0x80, MN_COUNT = 0x0F };
enum { MN_NEW, MN_PLAY, MN_WON, MN_LOST };
typedef struct { int w, h, mines, state, flags, left; uint8_t c[MN_MAX]; } mines_t;   /* left: safe squares still closed */

static void mn_new(mines_t *m, int w, int h, int mines)
{
    memset(m, 0, sizeof(*m));
    m->w = w; m->h = h; m->mines = mines; m->left = w * h - mines;
}
static int mn_near(const mines_t *m, int i, int out[8])
{
    const int x = i % m->w, y = i / m->w;
    int n = 0;
    for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++)
        if ((dx || dy) && x + dx >= 0 && x + dx < m->w && y + dy >= 0 && y + dy < m->h) out[n++] = (y + dy) * m->w + x + dx;
    return n;
}
/* mines go down after the first square is chosen, never on it or beside it, so it always opens an area */
static void mn_place(mines_t *m, int first, uint32_t (*rnd)(void))
{
    int nb[8];
    const int n = mn_near(m, first, nb);
    for (int k = 0; k < m->mines; ) {
        const int i = (int)(rnd() % (uint32_t)(m->w * m->h));
        bool bad = i == first || (m->c[i] & MN_MINE);
        for (int j = 0; j < n && !bad; j++) bad = nb[j] == i;
        if (!bad) { m->c[i] |= MN_MINE; k++; }
    }
    for (int i = 0; i < m->w * m->h; i++) {
        const int q = mn_near(m, i, nb);
        int c = 0;
        for (int j = 0; j < q; j++) c += (m->c[nb[j]] & MN_MINE) != 0;
        m->c[i] = (uint8_t)((m->c[i] & ~MN_COUNT) | c);
    }
    m->state = MN_PLAY;
}
static void mn_open(mines_t *m, int first)                 /* opens a square, and all around it while there are no mines near */
{
    uint8_t todo[MN_MAX];
    int n = 0, nb[8];
    if (m->c[first] & (MN_OPEN | MN_FLAG)) return;
    m->c[first] |= MN_OPEN;
    todo[n++] = (uint8_t)first;
    while (n) {
        const int i = todo[--n];
        if (m->c[i] & MN_MINE) { m->c[i] |= MN_HIT; m->state = MN_LOST; continue; }
        m->left--;
        if (m->c[i] & MN_COUNT) continue;
        const int q = mn_near(m, i, nb);
        for (int j = 0; j < q; j++)                        /* each square goes on the list once, so it can't overflow */
            if (!(m->c[nb[j]] & (MN_OPEN | MN_FLAG))) { m->c[nb[j]] |= MN_OPEN; todo[n++] = (uint8_t)nb[j]; }
    }
    if (m->state == MN_PLAY && m->left == 0) m->state = MN_WON;
}
/* A tap: opens a closed square; on an open number with all its flags set, opens the rest around it. */
static bool mn_dig(mines_t *m, int i, uint32_t (*rnd)(void))
{
    if (m->state > MN_PLAY || (m->c[i] & MN_FLAG)) return false;
    if (m->state == MN_NEW) mn_place(m, i, rnd);
    if (!(m->c[i] & MN_OPEN)) { mn_open(m, i); return true; }
    int nb[8], fl = 0;
    const int q = mn_near(m, i, nb), before = m->left;
    for (int j = 0; j < q; j++) fl += (m->c[nb[j]] & MN_FLAG) != 0;
    if (!(m->c[i] & MN_COUNT) || fl != (m->c[i] & MN_COUNT)) return false;
    for (int j = 0; j < q; j++) mn_open(m, nb[j]);
    return m->left != before || m->state == MN_LOST;
}
static bool mn_flag(mines_t *m, int i)
{
    if (m->state > MN_PLAY || (m->c[i] & MN_OPEN)) return false;
    m->c[i] ^= MN_FLAG;
    m->flags += m->c[i] & MN_FLAG ? 1 : -1;
    return true;
}
