// SmolOS smbd — byte buffers, UTF-16 and RC4 (v5.1).
#include <stdlib.h>
#include <string.h>
#include "smb.h"

void explicit_bzero(void *p, size_t n);

void buf_free(buf_t *b) {
    if (b->d) { explicit_bzero(b->d, b->cap); free(b->d); }
    b->d = 0; b->n = b->cap = 0; b->bad = 0;
}

uint8_t *buf_room(buf_t *b, size_t k) {
    if (b->bad) return 0;
    if (b->n + k > b->cap) {
        size_t nc = b->cap ? b->cap : 512;
        while (nc < b->n + k) nc *= 2;
        if (nc > 8u * 1024 * 1024) { b->bad = 1; return 0; }
        uint8_t *nd = (uint8_t *)malloc(nc);
        if (!nd) { b->bad = 1; return 0; }
        if (b->d) { memcpy(nd, b->d, b->n); explicit_bzero(b->d, b->cap); free(b->d); }
        b->d = nd; b->cap = nc;
    }
    uint8_t *p = b->d + b->n;
    memset(p, 0, k);
    b->n += k;
    return p;
}
void buf_raw(buf_t *b, const void *p, size_t k) { uint8_t *d = k ? buf_room(b, k) : 0; if (d) memcpy(d, p, k); }
void buf_u8(buf_t *b, uint8_t v) { uint8_t *d = buf_room(b, 1); if (d) d[0] = v; }
void buf_u16(buf_t *b, uint16_t v) { uint8_t *d = buf_room(b, 2); if (d) put16(d, v); }
void buf_u32(buf_t *b, uint32_t v) { uint8_t *d = buf_room(b, 4); if (d) put32(d, v); }
void buf_u64(buf_t *b, uint64_t v) { uint8_t *d = buf_room(b, 8); if (d) put64(d, v); }
void buf_align(buf_t *b, size_t a, size_t base) { size_t r = (b->n - base) % a; if (r) buf_room(b, a - r); }
void buf_utf16(buf_t *b, const char *s) { for (; *s; s++) buf_u16(b, (uint8_t)*s); }
void buf_consume(buf_t *b, size_t k) {
    if (k >= b->n) { b->n = 0; return; }
    memmove(b->d, b->d + k, b->n - k);
    b->n -= k;
}

int utf16_to_ascii(const uint8_t *p, size_t bytes, char *out, size_t cap) {
    if (bytes & 1) return -1;
    size_t n = bytes / 2;
    if (n >= cap) return -1;
    for (size_t i = 0; i < n; i++) {
        uint16_t c = le16(p + 2 * i);
        if (c < 0x20 || c > 0x7E) { out[0] = 0; return -1; }
        out[i] = (char)c;
    }
    out[n] = 0;
    return (int)n;
}

// RC4 (the NTLM key exchange and NTLM MACs still use it; nothing else does).
void rc4(const uint8_t *key, size_t klen, uint8_t *data, size_t n) {
    uint8_t s[256];
    for (int i = 0; i < 256; i++) s[i] = (uint8_t)i;
    for (int i = 0, j = 0; i < 256; i++) {
        j = (j + s[i] + key[i % klen]) & 255;
        uint8_t t = s[i]; s[i] = s[j]; s[j] = t;
    }
    for (size_t k = 0, i = 0, j = 0; k < n; k++) {
        i = (i + 1) & 255;
        j = (j + s[i]) & 255;
        uint8_t t = s[i]; s[i] = s[j]; s[j] = t;
        data[k] ^= s[(s[i] + s[j]) & 255];
    }
    explicit_bzero(s, sizeof(s));
}
