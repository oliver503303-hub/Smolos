// SmolOS Server: SHA-256 in pieces for kernel code that hashes a file
// (Container Manager checks the Alpine files it downloads against pinned
// hashes, srv_vm.c). The OpenSSH sha2.c the kernel already carries.
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "includes.h"

#define KSHA_CTX 256

_Static_assert(sizeof(SHA2_CTX) <= KSHA_CTX, "SHA2_CTX fits the caller's buffer");

void ksha256_init(void *ctx) { SHA256Init((SHA2_CTX *)ctx); }
void ksha256_add(void *ctx, const void *p, size_t n) { SHA256Update((SHA2_CTX *)ctx, (const u_int8_t *)p, n); }
void ksha256_end(void *ctx, uint8_t out[32]) { SHA256Final(out, (SHA2_CTX *)ctx); }
