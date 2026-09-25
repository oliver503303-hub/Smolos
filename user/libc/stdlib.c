// SmolOS libc — <stdlib.h>, <time.h>, <unistd.h>, <assert.h>, errno.
//
// The heap is a first-fit free list with coalescing over the process
// break (SYS_BRK). Every other program runtime (the kernel-compatible
// kmalloc in user/lib) is built on malloc.

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <stdint.h>
#include "syscall.h"

int errno;

// ----------------------------------------------------------------------
// heap
// ----------------------------------------------------------------------
typedef struct blk { size_t size; size_t free; struct blk *next; size_t pad; } blk_t;   // 32 bytes
#define BLK_HDR sizeof(blk_t)
static blk_t *g_head;
static uint64_t g_brk;

#ifdef SERVER_BUILD
// v5.6 Phase 6 (Server Edition): freed memory goes back to the system. A
// free block at the top of the heap of GIVE_TOP or more lowers the break,
// keeping KEEP_TOP; a free block inside the heap of GIVE_MID or more gives
// the whole pages inside it back (SYS_MDISCARD: they read as zeros when
// used again) and is marked (pad = 1) so that is done once. Coalescing and
// handing a block out clear the mark.
#define GIVE_TOP (256 * 1024)
#define KEEP_TOP (128 * 1024)
#define GIVE_MID (256 * 1024)
static int at_brk(const blk_t *t) { return (uint64_t)(uintptr_t)((const uint8_t *)t + BLK_HDR + t->size) == g_brk; }
static void give_pages(blk_t *t) {
    uint64_t lo = ((uint64_t)(uintptr_t)t + BLK_HDR + 4095) & ~4095ULL;
    uint64_t hi = ((uint64_t)(uintptr_t)t + BLK_HDR + t->size) & ~4095ULL;
    if (hi > lo && sys_mdiscard(lo, hi - lo) >= 0) t->pad = 1;
}
static void lower_break(blk_t *last) {
    uint64_t start = (uint64_t)(uintptr_t)last + BLK_HDR;
    uint64_t keep_end = (start + KEEP_TOP + 4095) & ~4095ULL;
    if (keep_end >= g_brk) return;
    uint64_t nb = sys_brk(keep_end);
    if (nb != keep_end) return;
    g_brk = nb;
    last->size = keep_end - start;
}
#endif

static blk_t *heap_grow(size_t need) {
    if (!g_brk) g_brk = sys_brk(0);
    size_t chunk = need + BLK_HDR;
    if (chunk < 64 * 1024) chunk = 64 * 1024;
    chunk = (chunk + 4095) & ~(size_t)4095;
    uint64_t old = g_brk;
    uint64_t nb = sys_brk(old + chunk);
    if (nb < old + chunk) return 0;
    g_brk = nb;
    blk_t *b = (blk_t *)(uintptr_t)old;
    b->size = chunk - BLK_HDR; b->free = 1; b->next = 0; b->pad = 0;
    if (!g_head) g_head = b;
    else {
        blk_t *t = g_head;
        while (t->next) t = t->next;
        // Adjacent to the previous last block and both free? merge.
        t->next = b;
        if (t->free && (uint8_t *)t + BLK_HDR + t->size == (uint8_t *)b) {
            t->size += BLK_HDR + b->size; t->next = 0; t->pad = 0; b = t;
        }
    }
    return b;
}

void *malloc(size_t n) {
    if (n == 0) n = 16;
    n = (n + 15) & ~(size_t)15;
    blk_t *b = g_head;
    for (;;) {
        for (; b; b = b->next) if (b->free && b->size >= n) break;
        if (b) break;
        b = heap_grow(n);
        if (!b) { errno = ENOMEM; return 0; }
    }
    if (b->size >= n + BLK_HDR + 16) {
        blk_t *rest = (blk_t *)((uint8_t *)b + BLK_HDR + n);
        rest->size = b->size - n - BLK_HDR; rest->free = 1; rest->next = b->next;
        rest->pad = b->pad;                 // (its inside pages are still given back, if they were)
        b->size = n; b->next = rest;
    }
    b->free = 0;
    b->pad = 0;
    return (uint8_t *)b + BLK_HDR;
}
void *calloc(size_t nmemb, size_t size) {
    size_t n = nmemb * size;
    if (size && n / size != nmemb) { errno = ENOMEM; return 0; }
    void *p = malloc(n);
    if (p) memset(p, 0, n);
    return p;
}
void free(void *p) {
    if (!p) return;
    blk_t *b = (blk_t *)((uint8_t *)p - BLK_HDR);
    b->free = 1;
    blk_t *last = 0;
    for (blk_t *t = g_head; t; t = t->next) {
        while (t->free && t->next && t->next->free &&
               (uint8_t *)t + BLK_HDR + t->size == (uint8_t *)t->next) {
            t->size += BLK_HDR + t->next->size;
            t->next = t->next->next;
            t->pad = 0;                     // (a bigger free block: its pages go back again)
        }
#ifdef SERVER_BUILD
        if (t->free && !t->pad && t->size >= GIVE_MID && !(t->next == 0 && at_brk(t))) give_pages(t);
#endif
        last = t;
    }
#ifdef SERVER_BUILD
    if (last && last->free && at_brk(last) && last->size >= GIVE_TOP) lower_break(last);
#else
    (void)last;
#endif
}
void *realloc(void *p, size_t n) {
    if (!p) return malloc(n);
    if (n == 0) { free(p); return 0; }
    blk_t *b = (blk_t *)((uint8_t *)p - BLK_HDR);
    if (b->size >= n) return p;
    void *q = malloc(n);
    if (!q) return 0;
    memcpy(q, p, b->size);
    free(p);
    return q;
}

// ----------------------------------------------------------------------
// exit
// ----------------------------------------------------------------------
static void (*g_atexit[16])(void);
static int g_natexit;
int atexit(void (*fn)(void)) {
    if (g_natexit >= 16) return -1;
    g_atexit[g_natexit++] = fn;
    return 0;
}
void __libc_exit_console(int code);      // start.c: leaves the console visible
void exit(int code) {
    for (int i = g_natexit - 1; i >= 0; i--) g_atexit[i]();
    fflush(stdout);
    __libc_exit_console(code);
    sys_exit(code);
}
void _exit(int code) { sys_exit(code); }
void abort(void) {
    fputs("abort() called\n", stderr);
    sys_exit(134);
}
void __assert_fail(const char *expr, const char *file, int line) {
    fprintf(stderr, "%s:%d: assertion failed: %s\n", file, line, expr);
    abort();
}

// ----------------------------------------------------------------------
// numbers
// ----------------------------------------------------------------------
long long strtoll(const char *s, char **end, int base) {
    const char *p = s;
    while (isspace((unsigned char)*p)) p++;
    int neg = 0;
    if (*p == '+' || *p == '-') { neg = *p == '-'; p++; }
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) { base = 16; p += 2; }
    else if (base == 0 && p[0] == '0') base = 8;
    else if (base == 0) base = 10;
    unsigned long long v = 0; int any = 0;
    for (;; p++) {
        int d;
        if (isdigit((unsigned char)*p)) d = *p - '0';
        else if (isalpha((unsigned char)*p)) d = tolower((unsigned char)*p) - 'a' + 10;
        else break;
        if (d >= base) break;
        v = v * (unsigned)base + (unsigned)d; any = 1;
    }
    if (end) *end = (char *)(any ? p : s);
    return neg ? -(long long)v : (long long)v;
}
long strtol(const char *s, char **end, int base) { return (long)strtoll(s, end, base); }
unsigned long strtoul(const char *s, char **end, int base) { return (unsigned long)strtoll(s, end, base); }
int atoi(const char *s)  { return (int)strtol(s, 0, 10); }
long atol(const char *s) { return strtol(s, 0, 10); }
int abs(int v)   { return v < 0 ? -v : v; }
long labs(long v){ return v < 0 ? -v : v; }
div_t div(int a, int b) { div_t d = { a / b, a % b }; return d; }

static uint64_t g_rand_state;
void srand(unsigned seed) { g_rand_state = seed ? seed : 1; }
int rand(void) {
    if (!g_rand_state) g_rand_state = sys_rand() | 1;
    g_rand_state = g_rand_state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (int)((g_rand_state >> 33) & RAND_MAX);
}

// Shell sort: no recursion, no allocation, fine for the sizes a hobby
// program sorts.
void qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *)) {
    uint8_t *b = (uint8_t *)base;
    uint8_t tmp[256];
    if (size > sizeof(tmp) || n < 2) return;
    for (size_t gap = n / 2; gap > 0; gap /= 2) {
        for (size_t i = gap; i < n; i++) {
            memcpy(tmp, b + i * size, size);
            size_t j = i;
            while (j >= gap && cmp(b + (j - gap) * size, tmp) > 0) {
                memcpy(b + j * size, b + (j - gap) * size, size);
                j -= gap;
            }
            memcpy(b + j * size, tmp, size);
        }
    }
}
void *bsearch(const void *key, const void *base, size_t n, size_t size, int (*cmp)(const void *, const void *)) {
    const uint8_t *b = (const uint8_t *)base;
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = cmp(key, b + mid * size);
        if (c == 0) return (void *)(b + mid * size);
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return 0;
}
char *getenv(const char *name) { (void)name; return 0; }
int system(const char *cmd) {
    if (!cmd) return 0;
    // "name args": run a program from the app pack and wait for it.
    char exe[32]; const char *sp = strchr(cmd, ' ');
    size_t n = sp ? (size_t)(sp - cmd) : strlen(cmd);
    if (n >= sizeof(exe)) n = sizeof(exe) - 1;
    memcpy(exe, cmd, n); exe[n] = 0;
    int pid = sys_spawn(exe, sp ? sp + 1 : "");
    if (pid < 0) return -1;
    int st = 0;
    if (sys_wait(pid, &st) < 0) return -1;
    return st;
}

// ----------------------------------------------------------------------
// time / unistd
// ----------------------------------------------------------------------
time_t time(time_t *t) { time_t v = (time_t)sys_rtc_now(); if (t) *t = v; return v; }
clock_t clock(void) { return (clock_t)sys_time(); }
double difftime(time_t a, time_t b) { return (double)(a - b); }
static struct tm g_tm;
struct tm *gmtime(const time_t *t) {
    long secs = (long)*t;
    long days = secs / 86400, rem = secs % 86400;
    if (rem < 0) { rem += 86400; days--; }
    g_tm.tm_hour = (int)(rem / 3600); g_tm.tm_min = (int)(rem % 3600 / 60); g_tm.tm_sec = (int)(rem % 60);
    g_tm.tm_wday = (int)((days + 4) % 7); if (g_tm.tm_wday < 0) g_tm.tm_wday += 7;
    // civil from days (Howard Hinnant's algorithm)
    long z = days + 719468;
    long era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned long doe = (unsigned long)(z - era * 146097);
    unsigned long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long y = (long)yoe + era * 400;
    unsigned long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned long mp = (5 * doy + 2) / 153;
    unsigned long d = doy - (153 * mp + 2) / 5 + 1;
    unsigned long m = mp < 10 ? mp + 3 : mp - 9;
    if (m <= 2) y++;
    g_tm.tm_year = (int)(y - 1900); g_tm.tm_mon = (int)m - 1; g_tm.tm_mday = (int)d;
    static const int cum[12] = {0,31,59,90,120,151,181,212,243,273,304,334};
    int leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    g_tm.tm_yday = cum[g_tm.tm_mon] + g_tm.tm_mday - 1 + (leap && g_tm.tm_mon > 1);
    g_tm.tm_isdst = 0;
    return &g_tm;
}
struct tm *localtime(const time_t *t) { return gmtime(t); }
char *asctime(const struct tm *tm) {
    static char buf[32];
    static const char *wd = "SunMonTueWedThuFriSat", *mo = "JanFebMarAprMayJunJulAugSepOctNovDec";
    snprintf(buf, sizeof(buf), "%.3s %.3s %2d %02d:%02d:%02d %d\n",
             wd + 3 * (tm->tm_wday % 7), mo + 3 * (tm->tm_mon % 12), tm->tm_mday,
             tm->tm_hour, tm->tm_min, tm->tm_sec, tm->tm_year + 1900);
    return buf;
}
char *ctime(const time_t *t) { return asctime(gmtime(t)); }
unsigned sleep(unsigned seconds) { sys_sleep(seconds * 1000); return 0; }
int usleep(unsigned long usec) { sys_sleep((uint32_t)((usec + 999) / 1000)); return 0; }
int getpid(void) { return sys_getpid(); }

// ---- SmolOS extras ----
int smol_spawn(const char *exe, const char *arg) { return sys_spawn(exe, arg); }
int smol_wait(int pid, int *status) { return sys_wait(pid, status); }
unsigned long smol_ticks_ms(void) { return (unsigned long)sys_time() * 10; }
