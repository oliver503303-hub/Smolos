// PBKDF2-HMAC-SHA256 (RFC 8018 5.2) over the vendored OpenBSD SHA-256.
#ifndef SMOL_PBKDF2_H
#define SMOL_PBKDF2_H
#include <stddef.h>
#include <stdint.h>
void pbkdf2_sha256(const void *pw, size_t pwlen, const void *salt, size_t saltlen,
                   uint32_t iterations, uint8_t *out, size_t outlen);
#endif
