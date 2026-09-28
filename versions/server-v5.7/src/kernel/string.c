// SmolOS — small string + memory helpers.
//
// v5.6 Phase 6: memset, memcpy and memmove (when it copies forward) move 8
// bytes at a time (rep stosq / rep movsq) from 64 bytes on: single bytes up
// to the destination's next 8-byte boundary, then the words, then the last
// 0-7 bytes. They were byte loops, and the kernel copies a lot (every
// sector, every packet, every page it clears). The string instructions are
// safe because every way into the kernel clears the direction flag
// (isr_stubs.asm). The Makefile builds this file with
// -fno-tree-loop-distribute-patterns: GCC must not turn the byte loops
// back into calls to memset/memcpy, which would call themselves.
// tools/test_string.c checks them on the host.

#include "kernel.h"

#define WORDS_FROM 64                   // below this, the byte loop is as quick

void *memset(void *dst, int v, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    if (n >= WORDS_FROM) {
        size_t head = (size_t)(-(uintptr_t)p & 7);
        for (size_t i = 0; i < head; i++) p[i] = (uint8_t)v;
        p += head;
        n -= head;
        size_t words = n / 8;
        uint64_t w = (uint64_t)(uint8_t)v * 0x0101010101010101ULL;
        __asm__ __volatile__("rep stosq" : "+D"(p), "+c"(words) : "a"(w) : "memory");
        n &= 7;                         // p is past the words now
    }
    for (size_t i = 0; i < n; i++) p[i] = (uint8_t)v;
    return dst;
}

void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (n >= WORDS_FROM) {
        size_t head = (size_t)(-(uintptr_t)d & 7);
        for (size_t i = 0; i < head; i++) d[i] = s[i];
        d += head;
        s += head;
        n -= head;
        size_t words = n / 8;
        __asm__ __volatile__("rep movsq" : "+D"(d), "+S"(s), "+c"(words) : : "memory");
        n &= 7;                         // d and s are past the words now
    }
    for (size_t i = 0; i < n; i++) d[i] = s[i];
    return dst;
}

// Forward (memcpy) unless the destination starts inside the source: a
// forward copy never overwrites a source byte it has yet to read when the
// destination lies below the source, 8 bytes at a time as well as 1.
void *memmove(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d == s || n == 0) return dst;
    if ((uintptr_t)d - (uintptr_t)s >= n) return memcpy(dst, src, n);
    for (size_t i = n; i > 0; i--) d[i - 1] = s[i - 1];
    return dst;
}

// v5.6 Phase 6: a whole page (4 KiB, page-aligned) to zero: a frame the
// page allocator hands out (mem.c)
void page_zero(void *page) {
    void *p = page;
    size_t words = PAGE_SIZE / 8;
    __asm__ __volatile__("rep stosq" : "+D"(p), "+c"(words) : "a"(0ULL) : "memory");
}

int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *x = (const uint8_t *)a;
    const uint8_t *y = (const uint8_t *)b;
    for (size_t i = 0; i < n; i++) {
        if (x[i] != y[i]) return (int)x[i] - (int)y[i];
    }
    return 0;
}

size_t strlen(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

int strncmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i] || !a[i]) {
            return (int)(uint8_t)a[i] - (int)(uint8_t)b[i];
        }
    }
    return 0;
}

char *strcpy(char *dst, const char *src) {
    char *r = dst;
    while ((*dst++ = *src++)) {}
    return r;
}

char *strncpy(char *dst, const char *src, size_t n) {
    size_t i = 0;
    for (; i < n && src[i]; i++) dst[i] = src[i];
    for (; i < n; i++) dst[i] = 0;
    return dst;
}

char *strchr(const char *s, int c) {
    while (*s) {
        if (*s == (char)c) return (char *)s;
        s++;
    }
    return c == 0 ? (char *)s : 0;
}

// Tokenize like strtok but reentrant. *save tracks state.
char *strtok_r(char *s, const char *delim, char **save) {
    if (!s) s = *save;
    if (!s) return 0;
    while (*s && strchr(delim, *s)) s++;
    if (!*s) { *save = 0; return 0; }
    char *start = s;
    while (*s && !strchr(delim, *s)) s++;
    if (*s) { *s = 0; *save = s + 1; }
    else    { *save = 0; }
    return start;
}
