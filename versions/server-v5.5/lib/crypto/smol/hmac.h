// HMAC (RFC 2104) over the vendored SHA-256, SHA-512 and MD5.
#ifndef SMOL_HMAC_H
#define SMOL_HMAC_H
#include <stddef.h>
#include <stdint.h>
void sha256(const void *data, size_t n, uint8_t out[32]);
void sha512(const void *data, size_t n, uint8_t out[64]);
void md5(const void *data, size_t n, uint8_t out[16]);
void hmac_sha256(const void *key, size_t klen, const void *msg, size_t n, uint8_t out[32]);
void hmac_md5(const void *key, size_t klen, const void *msg, size_t n, uint8_t out[16]);
// two-part message (MAC over a || b) without copying
void hmac_sha256_2(const void *key, size_t klen, const void *a, size_t na, const void *b, size_t nb, uint8_t out[32]);
void hmac_md5_2(const void *key, size_t klen, const void *a, size_t na, const void *b, size_t nb, uint8_t out[16]);
#endif
