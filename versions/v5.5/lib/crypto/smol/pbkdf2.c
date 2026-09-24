// PBKDF2-HMAC-SHA256 (RFC 8018 section 5.2) for SmolOS.
//
// Used for the account password record in C:\system\setup.cfg. The
// HMAC inner and outer states are computed once, so each iteration costs
// two SHA-256 compressions. Checked against RFC 7914 section 11 and
// Python's hashlib.pbkdf2_hmac in tools/test_crypto.c.
#include "includes.h"
#include <string.h>
#include "pbkdf2.h"

void pbkdf2_sha256(const void *pw, size_t pwlen, const void *salt, size_t saltlen,
                   uint32_t iterations, uint8_t *out, size_t outlen) {
    uint8_t k[64], pad[64], u[32], t[32], be[4];
    SHA2_CTX ictx, octx, c;
    memset(k, 0, sizeof(k));
    if (pwlen > 64) {
        SHA256Init(&c); SHA256Update(&c, (const uint8_t *)pw, pwlen); SHA256Final(k, &c);
    } else if (pwlen) {
        memcpy(k, pw, pwlen);
    }
    for (int i = 0; i < 64; i++) pad[i] = (uint8_t)(k[i] ^ 0x36);
    SHA256Init(&ictx); SHA256Update(&ictx, pad, 64);
    for (int i = 0; i < 64; i++) pad[i] = (uint8_t)(k[i] ^ 0x5c);
    SHA256Init(&octx); SHA256Update(&octx, pad, 64);
    if (iterations == 0) iterations = 1;
    for (uint32_t blk = 1; outlen > 0; blk++) {
        be[0] = (uint8_t)(blk >> 24); be[1] = (uint8_t)(blk >> 16); be[2] = (uint8_t)(blk >> 8); be[3] = (uint8_t)blk;
        c = ictx; SHA256Update(&c, (const uint8_t *)salt, saltlen); SHA256Update(&c, be, 4); SHA256Final(u, &c);
        c = octx; SHA256Update(&c, u, 32); SHA256Final(u, &c);
        memcpy(t, u, 32);
        for (uint32_t j = 1; j < iterations; j++) {
            c = ictx; SHA256Update(&c, u, 32); SHA256Final(u, &c);
            c = octx; SHA256Update(&c, u, 32); SHA256Final(u, &c);
            for (int i = 0; i < 32; i++) t[i] ^= u[i];
        }
        size_t m = outlen < 32 ? outlen : 32;
        memcpy(out, t, m);
        out += m; outlen -= m;
    }
    explicit_bzero(k, sizeof(k)); explicit_bzero(pad, sizeof(pad));
    explicit_bzero(u, sizeof(u)); explicit_bzero(t, sizeof(t));
    explicit_bzero(&ictx, sizeof(ictx)); explicit_bzero(&octx, sizeof(octx)); explicit_bzero(&c, sizeof(c));
}
