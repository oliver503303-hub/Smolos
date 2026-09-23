// HMAC (RFC 2104) for SmolOS over the OpenSSH/OpenBSD digests.
#include "includes.h"
#include <string.h>
#include "openbsd-compat/md5.h"
#include "hmac.h"

void sha256(const void *data, size_t n, uint8_t out[32]) {
    SHA2_CTX c; SHA256Init(&c); SHA256Update(&c, (const uint8_t *)data, n); SHA256Final(out, &c);
    explicit_bzero(&c, sizeof(c));
}
void sha512(const void *data, size_t n, uint8_t out[64]) {
    SHA2_CTX c; SHA512Init(&c); SHA512Update(&c, (const uint8_t *)data, n); SHA512Final(out, &c);
    explicit_bzero(&c, sizeof(c));
}
void md5(const void *data, size_t n, uint8_t out[16]) {
    MD5_CTX c; MD5Init(&c); MD5Update(&c, (const uint8_t *)data, n); MD5Final(out, &c);
}

void hmac_sha256_2(const void *key, size_t klen, const void *a, size_t na, const void *b, size_t nb, uint8_t out[32]) {
    uint8_t k[64], pad[64], inner[32];
    memset(k, 0, sizeof(k));
    if (klen > 64) sha256(key, klen, k); else memcpy(k, key, klen);
    SHA2_CTX c;
    for (int i = 0; i < 64; i++) pad[i] = (uint8_t)(k[i] ^ 0x36);
    SHA256Init(&c); SHA256Update(&c, pad, 64);
    if (na) SHA256Update(&c, (const uint8_t *)a, na);
    if (nb) SHA256Update(&c, (const uint8_t *)b, nb);
    SHA256Final(inner, &c);
    for (int i = 0; i < 64; i++) pad[i] = (uint8_t)(k[i] ^ 0x5c);
    SHA256Init(&c); SHA256Update(&c, pad, 64); SHA256Update(&c, inner, 32); SHA256Final(out, &c);
    explicit_bzero(k, sizeof(k)); explicit_bzero(pad, sizeof(pad)); explicit_bzero(inner, sizeof(inner)); explicit_bzero(&c, sizeof(c));
}
void hmac_sha256(const void *key, size_t klen, const void *msg, size_t n, uint8_t out[32]) { hmac_sha256_2(key, klen, msg, n, 0, 0, out); }

void hmac_md5_2(const void *key, size_t klen, const void *a, size_t na, const void *b, size_t nb, uint8_t out[16]) {
    uint8_t k[64], pad[64], inner[16];
    memset(k, 0, sizeof(k));
    if (klen > 64) md5(key, klen, k); else memcpy(k, key, klen);
    MD5_CTX c;
    for (int i = 0; i < 64; i++) pad[i] = (uint8_t)(k[i] ^ 0x36);
    MD5Init(&c); MD5Update(&c, pad, 64);
    if (na) MD5Update(&c, (const uint8_t *)a, na);
    if (nb) MD5Update(&c, (const uint8_t *)b, nb);
    MD5Final(inner, &c);
    for (int i = 0; i < 64; i++) pad[i] = (uint8_t)(k[i] ^ 0x5c);
    MD5Init(&c); MD5Update(&c, pad, 64); MD5Update(&c, inner, 16); MD5Final(out, &c);
    explicit_bzero(k, sizeof(k)); explicit_bzero(pad, sizeof(pad)); explicit_bzero(inner, sizeof(inner));
}
void hmac_md5(const void *key, size_t klen, const void *msg, size_t n, uint8_t out[16]) { hmac_md5_2(key, klen, msg, n, 0, 0, out); }
