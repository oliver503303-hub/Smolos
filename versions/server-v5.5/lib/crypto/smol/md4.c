// MD4 message digest, written from RFC 1320 (section 3) for SmolOS.
// Checked against the RFC's test suite (tools/test_crypto.c).
#include "md4.h"
#include <string.h>

#define ROL(x, s) (((x) << (s)) | ((x) >> (32 - (s))))
#define F(x, y, z) (((x) & (y)) | (~(x) & (z)))
#define G(x, y, z) (((x) & (y)) | ((x) & (z)) | ((y) & (z)))
#define H(x, y, z) ((x) ^ (y) ^ (z))

static void block(uint32_t s[4], const uint8_t *p) {
    uint32_t X[16];
    for (int i = 0; i < 16; i++)
        X[i] = (uint32_t)p[4 * i] | ((uint32_t)p[4 * i + 1] << 8) | ((uint32_t)p[4 * i + 2] << 16) | ((uint32_t)p[4 * i + 3] << 24);
    uint32_t a = s[0], b = s[1], c = s[2], d = s[3];
    static const int s1[4] = {3, 7, 11, 19}, s2[4] = {3, 5, 9, 13}, s3[4] = {3, 9, 11, 15};
    static const int k2[16] = {0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15};
    static const int k3[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
    for (int i = 0; i < 16; i++) {                 // round 1
        uint32_t t = a + F(b, c, d) + X[i];
        t = ROL(t, s1[i & 3]);
        a = d; d = c; c = b; b = t;
    }
    for (int i = 0; i < 16; i++) {                 // round 2
        uint32_t t = a + G(b, c, d) + X[k2[i]] + 0x5A827999u;
        t = ROL(t, s2[i & 3]);
        a = d; d = c; c = b; b = t;
    }
    for (int i = 0; i < 16; i++) {                 // round 3
        uint32_t t = a + H(b, c, d) + X[k3[i]] + 0x6ED9EBA1u;
        t = ROL(t, s3[i & 3]);
        a = d; d = c; c = b; b = t;
    }
    s[0] += a; s[1] += b; s[2] += c; s[3] += d;
}

void md4_init(md4_ctx *c) {
    c->s[0] = 0x67452301u; c->s[1] = 0xefcdab89u; c->s[2] = 0x98badcfeu; c->s[3] = 0x10325476u;
    c->len = 0;
}
void md4_update(md4_ctx *c, const void *data, size_t n) {
    const uint8_t *p = (const uint8_t *)data;
    size_t have = (size_t)(c->len & 63);
    c->len += n;
    if (have) {
        size_t k = 64 - have < n ? 64 - have : n;
        memcpy(c->buf + have, p, k);
        p += k; n -= k; have += k;
        if (have < 64) return;
        block(c->s, c->buf);
    }
    while (n >= 64) { block(c->s, p); p += 64; n -= 64; }
    if (n) memcpy(c->buf, p, n);
}
void md4_final(md4_ctx *c, uint8_t out[16]) {
    uint64_t bits = c->len * 8;
    uint8_t pad[72] = { 0x80 };
    size_t have = (size_t)(c->len & 63);
    size_t padlen = have < 56 ? 56 - have : 120 - have;
    md4_update(c, pad, padlen);
    uint8_t lenb[8];
    for (int i = 0; i < 8; i++) lenb[i] = (uint8_t)(bits >> (8 * i));
    md4_update(c, lenb, 8);
    for (int i = 0; i < 4; i++) {
        out[4 * i] = (uint8_t)c->s[i]; out[4 * i + 1] = (uint8_t)(c->s[i] >> 8);
        out[4 * i + 2] = (uint8_t)(c->s[i] >> 16); out[4 * i + 3] = (uint8_t)(c->s[i] >> 24);
    }
    memset(c, 0, sizeof(*c));
}
void md4(const void *data, size_t n, uint8_t out[16]) { md4_ctx c; md4_init(&c); md4_update(&c, data, n); md4_final(&c, out); }
