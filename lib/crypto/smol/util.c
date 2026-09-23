// SmolOS crypto helpers: the two libc extras the OpenSSH sources expect.
#include "includes.h"

// Zero memory in a way the compiler may not remove (the asm barrier makes
// the stores observable).
void explicit_bzero(void *p, size_t n) {
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
    __asm__ __volatile__("" : : "r"(p) : "memory");
}

// Constant-time compare: 0 when equal. Runtime does not depend on where
// the buffers differ (MAC and password-hash checks use it).
int timingsafe_bcmp(const void *a, const void *b, size_t n) {
    const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
    unsigned char d = 0;
    for (size_t i = 0; i < n; i++) d |= (unsigned char)(x[i] ^ y[i]);
    return d != 0;
}
