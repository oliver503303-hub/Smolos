/* SmolOS: the BSD integer types the OpenSSH sources use (no libc sys/types.h). */
#ifndef SMOL_SYS_TYPES_H
#define SMOL_SYS_TYPES_H
#ifdef SMOL_HOST_TEST
#include_next <sys/types.h>     /* tools/test_crypto.c builds against glibc */
#endif
#include <stddef.h>
#include <stdint.h>
typedef unsigned char      u_char;
typedef unsigned short     u_short;
typedef unsigned int       u_int;
typedef unsigned long      u_long;
typedef uint8_t            u_int8_t;
typedef uint16_t           u_int16_t;
typedef uint32_t           u_int32_t;
typedef uint64_t           u_int64_t;
#ifndef SMOL_HAVE_SSIZE_T
#define SMOL_HAVE_SSIZE_T
typedef long               ssize_t;
#endif
#ifndef SMOL_HOST_TEST
typedef long               off_t;       /* only named by sha2.h's unused File() prototypes */
#endif
#endif
