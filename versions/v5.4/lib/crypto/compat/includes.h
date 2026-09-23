/*
 * SmolOS stand-in for OpenSSH's "includes.h" (config.h + defines.h +
 * openbsd-compat.h). The files in lib/crypto/openssh are copied
 * unchanged from openssh-9.9p2; this header supplies what they expect
 * from the portable build system, for a freestanding x86-64 target.
 */
#ifndef SMOL_CRYPTO_INCLUDES_H
#define SMOL_CRYPTO_INCLUDES_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define HAVE_STDINT_H 1

#ifndef LITTLE_ENDIAN
#define LITTLE_ENDIAN 1234
#define BIG_ENDIAN    4321
#endif
#ifndef BYTE_ORDER
#define BYTE_ORDER LITTLE_ENDIAN
#endif

/* OpenBSD's bounds-checking attribute, unknown to gcc (defines.h does the same) */
#define __bounded__(x, y, z)

/* OpenBSD's weak-alias marker; defines.h turns it into nothing as well */
#ifndef DEF_WEAK
#define DEF_WEAK(x)
#endif

/* lib/crypto/smol/util.c */
void     explicit_bzero(void *p, size_t n);
int      timingsafe_bcmp(const void *a, const void *b, size_t n);
/* user runtime only (user/libc/random.c): cipher-chachapoly.c frees with it */
void     freezero(void *p, size_t n);
/* provided by the kernel (rand.c) or the user runtime (SYS_GETRANDOM) */
void     arc4random_buf(void *buf, size_t n);
uint32_t arc4random(void);

/* openbsd-compat.h pulls these in for everyone (hash.c relies on it) */
#include "openbsd-compat/sha2.h"

#endif
