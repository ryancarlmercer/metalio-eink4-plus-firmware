/*
 * GitHub's "latest release" JSON, read as it arrives: the version tag, and the address, size and SHA-256 of one
 * attached file. Nothing but those is kept, so the length of the release notes doesn't matter. Plain C with no
 * ESP-IDF in it, so it can be tested on a computer.
 */
#pragma once
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char name[64], url[240], sha[65]; long size; } rel_file_t;
typedef struct {
    const char *want;                                      /* the attached file's name; set before feeding */
    char tag[32];
    rel_file_t file;                                       /* name is "" until it was found */
    bool done;                                             /* the whole answer arrived */
    /* parser */
    rel_file_t cur;
    int depth, sn, uskip;
    bool in_str, esc, over, assets;
    char key[24], s[256];
} release_t;

static void rel_copy(char *out, size_t n, const char *s)   /* a value that doesn't fit is no use cut short */
{
    const size_t len = strlen(s);
    if (len >= n) { out[0] = 0; return; }
    memcpy(out, s, len + 1);
}
static void rel_value(release_t *r)
{
    if (r->sn && !r->over) {
        r->s[r->sn] = 0;
        if (r->depth == 1 && !strcmp(r->key, "tag_name")) rel_copy(r->tag, sizeof(r->tag), r->s);
        else if (r->assets && r->depth == 3) {
            if (!strcmp(r->key, "name")) rel_copy(r->cur.name, sizeof(r->cur.name), r->s);
            else if (!strcmp(r->key, "browser_download_url")) rel_copy(r->cur.url, sizeof(r->cur.url), r->s);
            else if (!strcmp(r->key, "size")) r->cur.size = strtol(r->s, NULL, 10);
            else if (!strcmp(r->key, "digest") && !strncmp(r->s, "sha256:", 7)) rel_copy(r->cur.sha, sizeof(r->cur.sha), r->s + 7);
        }
    }
    r->sn = 0; r->over = false; r->key[0] = 0;
}
static void rel_put(release_t *r, char c)
{
    if (r->sn < (int)sizeof(r->s) - 1) r->s[r->sn++] = c; else r->over = true;
}
static void rel_feed(release_t *r, const char *d, int n)
{
    for (int i = 0; i < n; i++) {
        const char c = d[i];
        if (r->in_str) {
            if (r->uskip) r->uskip--;                      /* the 4 digits of a \u escape */
            else if (r->esc) { r->esc = false; if (c == 'u') { r->uskip = 4; rel_put(r, '?'); } else rel_put(r, c); }
            else if (c == '\\') r->esc = true;
            else if (c == '"') r->in_str = false;
            else rel_put(r, c);
            continue;
        }
        switch (c) {
        case '"': r->in_str = true; r->sn = 0; r->over = false; break;
        case ':':
            r->s[r->sn] = 0;
            if (r->over) r->key[0] = 0; else rel_copy(r->key, sizeof(r->key), r->s);
            r->sn = 0; r->over = false;
            break;
        case '{': case '[':
            if (r->depth == 1 && c == '[' && !strcmp(r->key, "assets")) r->assets = true;
            r->depth++;
            if (r->assets && r->depth == 3) memset(&r->cur, 0, sizeof(r->cur));
            r->key[0] = 0; r->sn = 0;
            break;
        case '}': case ']':
            rel_value(r);
            if (r->assets && r->depth == 3 && !strcmp(r->cur.name, r->want)) r->file = r->cur;
            if (r->depth > 0 && --r->depth == 1) r->assets = false;
            if (r->depth == 0) r->done = true;
            break;
        case ',': rel_value(r); break;
        case ' ': case '\t': case '\r': case '\n': break;
        default: rel_put(r, c);                            /* a number, true, false, null */
        }
    }
}

/* Is tag newer than the version running? 1 newer, 0 the same, -1 older, 2 can't tell (a build with no version).
 * "v0.4.0-3-g1234567" (git describe: 3 commits after v0.4.0) counts as newer than v0.4.0. */
static int rel_compare(const char *tag, const char *mine)
{
    int a[3], b[3];
    if (sscanf(tag, "v%d.%d.%d", &a[0], &a[1], &a[2]) != 3 || sscanf(mine, "v%d.%d.%d", &b[0], &b[1], &b[2]) != 3) return 2;
    for (int i = 0; i < 3; i++) if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
    return strcmp(tag, mine) == 0 ? 0 : strchr(mine, '-') ? -1 : 2;
}
