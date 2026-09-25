// SmolOS Web Browser — byte buffers and the document arena.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "browser.h"

int buf_put(buf_t *b, const void *data, size_t n) {
    if (n == 0 && b->p) return 0;          // (n == 0 on an empty buffer allocates: p is never NULL after)
    if (b->len + n + 1 < b->len) return -1;
    if (b->len + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap : 256;
        while (nc < b->len + n + 1) {
            if (nc > ((size_t)1 << 40)) return -1;
            nc *= 2;
        }
        uint8_t *np = (uint8_t *)realloc(b->p, nc);
        if (!np) return -1;
        b->p = np; b->cap = nc;
    }
    memcpy(b->p + b->len, data, n);
    b->len += n;
    b->p[b->len] = 0;                       // always NUL-terminated for text users
    return 0;
}
int buf_putc(buf_t *b, int c) { uint8_t ch = (uint8_t)c; return buf_put(b, &ch, 1); }
int buf_puts(buf_t *b, const char *s) { return buf_put(b, s, strlen(s)); }
int buf_printf(buf_t *b, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) return -1;
    if ((size_t)n >= sizeof(tmp)) n = (int)sizeof(tmp) - 1;
    return buf_put(b, tmp, (size_t)n);
}
void buf_free(buf_t *b) { free(b->p); b->p = 0; b->len = b->cap = 0; }

// ---- arena: everything of one document, freed at once ----
#define ARENA_CHUNK (64 * 1024)
void *ar_alloc(arena_t *a, size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (n == 0) n = 16;
    arena_blk_t *b = a->head;
    size_t hdr = (sizeof(arena_blk_t) + 15) & ~(size_t)15;
    if (!b || b->used + n > b->cap) {
        size_t cap = n > ARENA_CHUNK ? n : ARENA_CHUNK;
        b = (arena_blk_t *)malloc(hdr + cap);
        if (!b) return 0;
        b->next = a->head; b->used = 0; b->cap = cap;
        a->head = b;
        a->total += cap;
    }
    void *p = (uint8_t *)b + hdr + b->used;
    b->used += n;
    memset(p, 0, n);
    return p;
}
char *ar_strndup(arena_t *a, const char *s, size_t n) {
    char *p = (char *)ar_alloc(a, n + 1);
    if (!p) return 0;
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}
void ar_free(arena_t *a) {
    arena_blk_t *b = a->head;
    while (b) { arena_blk_t *nx = b->next; free(b); b = nx; }
    a->head = 0; a->total = 0;
}
