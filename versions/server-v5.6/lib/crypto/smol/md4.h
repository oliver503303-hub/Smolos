// MD4 (RFC 1320). Only for NTLM, where the protocol fixes it; never use
// it for anything new.
#ifndef SMOL_MD4_H
#define SMOL_MD4_H
#include <stddef.h>
#include <stdint.h>
typedef struct { uint32_t s[4]; uint64_t len; uint8_t buf[64]; } md4_ctx;
void md4_init(md4_ctx *c);
void md4_update(md4_ctx *c, const void *data, size_t n);
void md4_final(md4_ctx *c, uint8_t out[16]);
void md4(const void *data, size_t n, uint8_t out[16]);
#endif
