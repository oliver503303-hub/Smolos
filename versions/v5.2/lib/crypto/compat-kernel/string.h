/* SmolOS kernel build of lib/crypto: the string functions come from src/kernel/string.c. */
#ifndef SMOL_KCRYPTO_STRING_H
#define SMOL_KCRYPTO_STRING_H
#include <stddef.h>
void  *memset(void *dst, int v, size_t n);
void  *memcpy(void *dst, const void *src, size_t n);
void  *memmove(void *dst, const void *src, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
#endif
