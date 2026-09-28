// SmolOS — host test of the kernel's memset, memcpy, memmove and page_zero
// (src/kernel/string.c; v5.6 Phase 6: 8 bytes at a time with rep stosq /
// rep movsq from 64 bytes on, single bytes before and after).
//
//   gcc -O2 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-tree-loop-distribute-patterns
//       -Iinclude -Isrc/kernel tools/test_string.c -o build/test_string
//   build/test_string
//
// Every size from 0 to 9000 bytes at every alignment of the destination
// and of the source (0-7 bytes past an 8-byte boundary): the bytes asked
// for are right, the return value is the destination, the source did not
// change, and not one byte around the destination changed (64 guard bytes
// on each side). memmove also with the two ranges overlapping, both ways:
// every distance up to 72 bytes for the sizes up to 600, and distances
// around 8, 32, 64, 128 and 4096 for sizes up to 9000; there the whole
// area around both ranges is compared with the host's memmove. page_zero
// on a page between two others. ASan and UBSan watch the C parts; the rep
// instructions (inline asm, which ASan does not see) are checked by the
// guard bytes and the comparisons.
//
// Not part of the kernel build.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

// the kernel's functions under other names (the host's C library keeps its own)
#define memset    k_memset
#define memcpy    k_memcpy
#define memmove   k_memmove
#define memcmp    k_memcmp
#define strlen    k_strlen
#define strcmp    k_strcmp
#define strncmp   k_strncmp
#define strcpy    k_strcpy
#define strncpy   k_strncpy
#define strchr    k_strchr
#define strtok_r  k_strtok_r
#define page_zero k_page_zero
#include "../src/kernel/string.c"
#undef memset
#undef memcpy
#undef memmove
#undef memcmp
#undef strlen
#undef strcmp
#undef strncmp
#undef strcpy
#undef strncpy
#undef strchr
#undef strtok_r
#undef page_zero

#define G      64                   // guard bytes on each side
#define MAXN   9000
#define GUARD  0xEE                 // never in the source pattern
#define SHIFTS 4100                 // the largest overlap distance, and some

static long checks, fails;
static uint8_t guard_ref[G];

// aligned memory (aligned_alloc wants a size that is a multiple of the alignment)
static uint8_t *amalloc(size_t align, size_t n) {
    uint8_t *p = aligned_alloc(align, (n + align - 1) / align * align);
    if (!p) { printf("test_string: out of memory\n"); exit(2); }
    return p;
}

static void fail(const char *what, size_t n, long a, long b, const char *why) {
    if (fails++ < 25) printf("FAIL %s: n=%zu, %ld, %ld: %s\n", what, n, a, b, why);
}

// the index of the first byte of p[0..n) that is not b (n if none)
static size_t first_not(const uint8_t *p, size_t n, uint8_t b) {
    for (size_t i = 0; i < n; i++) if (p[i] != b) return i;
    return n;
}

static int guards_ok(const uint8_t *d, size_t n) {
    return !memcmp(d - G, guard_ref, G) && !memcmp(d + n, guard_ref, G);
}

// a byte for position i (a hash of it), never GUARD
static uint8_t pat(size_t i) {
    uint32_t h = (uint32_t)i * 2654435761u;
    return (uint8_t)((h >> 24) % 0xE0);
}

// ---------------------------------------------------------------- memset
static void test_memset(void) {
    uint8_t *buf = amalloc(64, G + 8 + MAXN + G + 64);
    for (size_t n = 0; n <= MAXN; n++) {
        for (int a = 0; a < 8; a++) {
            uint8_t *d = buf + G + a;
            memset(d - G, GUARD, n + 2 * G);
            uint8_t v = (uint8_t)(1 + (n * 7 + (size_t)a) % 200);       // never GUARD
            int arg = n % 3 == 0 ? (int)v - 256 : n % 3 == 1 ? (int)v + 0x300 : (int)v;   // only the low byte counts
            void *r = k_memset(d, arg, n);
            checks++;
            if (r != d) fail("memset", n, a, v, "did not return the destination");
            else if (first_not(d, n, v) != n) fail("memset", n, a, v, "a byte inside is wrong");
            else if (!guards_ok(d, n)) fail("memset", n, a, v, "a byte around it changed");
        }
    }
    free(buf);
}

// ---------------------------------------------------------------- memcpy (and memmove without overlap)
static void test_memcpy(void) {
    size_t cap = G + 8 + MAXN + G + 64;
    uint8_t *src = amalloc(64, cap), *dst = amalloc(64, cap), *keep = amalloc(64, cap);
    for (size_t i = 0; i < cap; i++) src[i] = pat(i);
    memcpy(keep, src, cap);
    for (size_t n = 0; n <= MAXN; n++) {
        for (int da = 0; da < 8; da++) {
            for (int sa = 0; sa < 8; sa++) {
                uint8_t *d = dst + G + da;
                const uint8_t *s = src + G + sa;
                memset(d - G, GUARD, n + 2 * G);
                int mv = (da + sa + (int)n) & 1;                        // half of them through memmove
                void *r = mv ? k_memmove(d, s, n) : k_memcpy(d, s, n);
                const char *what = mv ? "memmove (apart)" : "memcpy";
                checks++;
                if (r != d) fail(what, n, da, sa, "did not return the destination");
                else if (memcmp(d, s, n)) fail(what, n, da, sa, "a byte inside is wrong");
                else if (!guards_ok(d, n)) fail(what, n, da, sa, "a byte around it changed");
            }
        }
        if (memcmp(src, keep, cap)) { fail("memcpy", n, 0, 0, "the source changed"); memcpy(src, keep, cap); }
    }
    free(src);
    free(dst);
    free(keep);
}

// ---------------------------------------------------------------- memmove with overlap
static uint8_t *g_mv, *g_ref, *g_pat;
static size_t g_mvcap;

// src at an address 0-7 past an 8-byte boundary, dst `shift` bytes from it
// (below it when shift < 0): the whole area around both compared with the
// host's memmove
static void one_move(size_t n, long shift, int a) {
    size_t s_off = G + 8 + SHIFTS + (size_t)a;
    size_t d_off = (size_t)((long)s_off + shift);
    size_t lo = (s_off < d_off ? s_off : d_off) - G;
    size_t hi = (s_off > d_off ? s_off : d_off) + n + G;
    memcpy(g_mv + lo, g_pat + lo, hi - lo);
    memcpy(g_ref + lo, g_pat + lo, hi - lo);
    memmove(g_ref + d_off, g_ref + s_off, n);
    void *r = k_memmove(g_mv + d_off, g_mv + s_off, n);
    checks++;
    if (r != g_mv + d_off) fail("memmove (overlapping)", n, shift, a, "did not return the destination");
    else if (memcmp(g_mv + lo, g_ref + lo, hi - lo)) fail("memmove (overlapping)", n, shift, a, "wrong bytes");
}

static void test_memmove(void) {
    g_mvcap = G + 8 + SHIFTS + MAXN + SHIFTS + 8 + G + 64;
    g_mv = amalloc(64, g_mvcap);
    g_ref = amalloc(64, g_mvcap);
    g_pat = amalloc(64, g_mvcap);
    for (size_t i = 0; i < g_mvcap; i++) g_pat[i] = pat(i * 3 + 1);
    // every distance up to 72, both ways, sizes up to 600
    for (size_t n = 0; n <= 600; n++)
        for (long sh = 1; sh <= 72; sh++)
            for (int a = 0; a < 8; a++) { one_move(n, sh, a); one_move(n, -sh, a); }
    // the distances around the word, the block and the page, sizes up to 9000
    static const long far[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65,
                                127, 128, 129, 4095, 4096, 4097 };
    static const size_t big[] = { 1023, 1024, 1025, 4095, 4096, 4097, 8191, 8192, 8193, 9000 };
    for (int pass = 0; pass < 2; pass++) {
        size_t count = pass ? sizeof(big) / sizeof(big[0]) : (MAXN - 601) / 97 + 1;
        for (size_t k = 0; k < count; k++) {
            size_t n = pass ? big[k] : 601 + k * 97;
            for (size_t f = 0; f < sizeof(far) / sizeof(far[0]); f++)
                for (int a = 0; a < 8; a++) { one_move(n, far[f], a); one_move(n, -far[f], a); }
        }
    }
    // the same pointer, and nothing to move
    k_memmove(g_mv + 100, g_mv + 100, 50);
    k_memmove(g_mv + 100, g_mv + 50, 0);
    free(g_mv);
    free(g_ref);
    free(g_pat);
}

// ---------------------------------------------------------------- page_zero
static void test_page_zero(void) {
    uint8_t *b = amalloc(4096, 3 * 4096);
    memset(b, GUARD, 3 * 4096);
    k_page_zero(b + 4096);
    checks++;
    if (first_not(b + 4096, 4096, 0) != 4096) fail("page_zero", 4096, 0, 0, "a byte of the page is not zero");
    else if (first_not(b, 4096, GUARD) != 4096 || first_not(b + 8192, 4096, GUARD) != 4096)
        fail("page_zero", 4096, 0, 0, "a byte of the pages around it changed");
    free(b);
}

int main(void) {
    memset(guard_ref, GUARD, sizeof(guard_ref));
    test_memset();
    long a = checks;
    test_memcpy();
    long b = checks;
    test_memmove();
    long c = checks;
    test_page_zero();
    printf("memset: %ld cases; memcpy and memmove apart: %ld; memmove overlapping: %ld; page_zero: 1\n", a, b - a, c - b);
    printf("test_string: %ld checks, %ld failed\n", checks, fails);
    return fails ? 1 : 0;
}
