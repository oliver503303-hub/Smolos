// SmolOS libc — random bytes from the kernel CSPRNG (v5.1).
//
// smol_random() and the BSD arc4random() family read SYS_GETRANDOM,
// which returns ChaCha20 output from src/kernel/rand.c. The vendored
// OpenSSH crypto (lib/crypto) calls arc4random_buf() for its keys.
#include <stddef.h>
#include <stdint.h>
#include "smolos.h"
#include "syscall.h"

void smol_random(void *buf, size_t n) {
    uint8_t *p = (uint8_t *)buf;
    while (n > 0) {
        size_t k = n > 4096 ? 4096 : n;
        int64_t r = sys_getrandom(p, k);
        if (r <= 0) sys_exit(-6);            // never hand out non-random bytes
        p += r; n -= (size_t)r;
    }
}
void arc4random_buf(void *buf, size_t n) { smol_random(buf, n); }
uint32_t arc4random(void) { uint32_t v; smol_random(&v, sizeof(v)); return v; }
uint32_t arc4random_uniform(uint32_t bound) {
    if (bound < 2) return 0;
    uint32_t min = (uint32_t)(-bound) % bound, r;
    do r = arc4random(); while (r < min);
    return r % bound;
}

// OpenBSD freezero(): wipe, then free (the vendored cipher-chachapoly.c uses it).
void explicit_bzero(void *p, size_t n);
void free(void *p);
void freezero(void *p, size_t n) {
    if (!p) return;
    explicit_bzero(p, n);
    free(p);
}
