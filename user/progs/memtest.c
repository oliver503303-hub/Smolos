// memtest — memory tests and timings, without a window (v5.6 Phase 6).
// The Server Edition's tests (tools/test_srv.py, part mem) and
// tools/bench_srv.py run it; each mode says in the log what it found.
// Written before Phase 6 changes anything: a mode that is about a later
// step (pages on first use, read-only code, memory given back) measures
// how things are today.
//   run memtest hog N [S]      N MiB filled with a pattern and checked,
//                              over and over for S seconds (default: once)
//   run memtest hold N [S]     N MiB taken and touched, held S seconds
//                              (default 10), freed, then S seconds more
//   run memtest touch N        N MiB: a word written in every page, then
//                              all of them checked; the time a page takes
//   run memtest stack [K]      about K KiB of the stack used (default 250,
//                              the stack is 256 KiB) and checked
//   run memtest pastbrk        a write past the end of the heap: the kernel
//                              must end the program
//   run memtest bss            a 1 MiB array in .bss: all zero, then
//                              filled and checked
//   run memtest writetext      a write into its own code
//   run memtest readtext       read() from a file into its own code (the
//                              same bytes), then a file call
//   run memtest std            system calls with the direction flag set
//                              (DF=1): read, write, stat, stats
//   run memtest pagebench [N]  what a page costs: the heap moved by N
//                              pages (default 1024), the pages touched in
//                              order and again out of order, given back
//                              (the best of five rounds)
//   memtest tlb                (started by `cpu selftest`) a page read over
//                              and over while the kernel moves it
// Exit code 0: all right; 1: something wrong (said in the log); 2: out
// of memory or a bad argument.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include "smolos.h"
#include "syscall.h"

#define PAGE 4096
// the start of every page hog fills: a host that looks for it in a disk
// image (the swap file of a later step) finds a page stored in the clear
static const char MARKER[16] = "SMOLMEMTESTPAGE!";

static inline uint64_t rdtsc(void) {
    uint32_t lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}
static uint64_t pat(uint64_t seed, uint64_t i) { return (i + 1) * 0x9E3779B97F4A7C15ull ^ seed; }

// ---------------------------------------------------------------- the TSC's rate
// measured against the kernel's clock (10 ms ticks) from the start of the
// program: at least a second, so the answer is within about 1%
static uint64_t g_cal_tsc;
static unsigned long g_cal_ms;
static uint64_t cycles_per_ms(void) {
    unsigned long ms = smol_ticks_ms() - g_cal_ms;
    if (ms < 1000) { sys_sleep((uint32_t)(1000 - ms + 20)); ms = smol_ticks_ms() - g_cal_ms; }
    uint64_t c = (rdtsc() - g_cal_tsc) / ms;
    return c ? c : 1;
}
// cycles -> nanoseconds
static uint64_t ns_of(uint64_t cycles, uint64_t cpm) { return cycles / cpm * 1000000 + cycles % cpm * 1000000 / cpm; }

// ---------------------------------------------------------------- hog
static int hog(long mib, long secs) {
    size_t n = (size_t)mib << 20;
    void *raw = malloc(n + PAGE);
    if (!raw) { printf("memtest: hog %ld MiB: out of memory (malloc gave NULL)\n", mib); return 2; }
    uint64_t *p = (uint64_t *)(((uintptr_t)raw + PAGE - 1) & ~(uintptr_t)(PAGE - 1));     // whole pages
    uint64_t seed = sys_rand() | 1, words = n / 8, mark[2];
    memcpy(mark, MARKER, sizeof(mark));
    unsigned long t0 = smol_ticks_ms();
    for (uint64_t i = 0; i < words; i++) p[i] = i % (PAGE / 8) < 2 ? mark[i % (PAGE / 8)] : pat(seed, i);
    printf("memtest: hog %ld MiB: filled in %lu ms\n", mib, smol_ticks_ms() - t0);
    int passes = 0;
    unsigned long said = 0;                         // a line at most every 5 s
    do {
        unsigned long t1 = smol_ticks_ms();
        for (uint64_t i = 0; i < words; i++) {
            uint64_t want = i % (PAGE / 8) < 2 ? mark[i % (PAGE / 8)] : pat(seed, i);
            if (p[i] != want) {
                printf("memtest: hog: WRONG at %p (page %lu, word %lu): %lx, not %lx\n", (void *)&p[i],
                       (unsigned long)(i / (PAGE / 8)), (unsigned long)(i % (PAGE / 8)), (unsigned long)p[i], (unsigned long)want);
                return 1;
            }
        }
        passes++;
        if (passes == 1 || smol_ticks_ms() - said >= 5000) {
            printf("memtest: hog: pass %d right (%lu ms)\n", passes, smol_ticks_ms() - t1);
            said = smol_ticks_ms();
        }
    } while (smol_ticks_ms() - t0 < (unsigned long)secs * 1000);
    printf("memtest: hog %ld MiB: %d pass%s, every page right\n", mib, passes, passes == 1 ? "" : "es");
    free(raw);
    return 0;
}

// ---------------------------------------------------------------- hold
static int hold(long mib, long secs) {
    size_t n = (size_t)mib << 20;
    unsigned char *p = malloc(n);
    if (!p) { printf("memtest: hold %ld MiB: out of memory (malloc gave NULL)\n", mib); return 2; }
    for (size_t i = 0; i < n; i += PAGE) p[i] = (unsigned char)((i / PAGE) | 1);
    for (size_t i = 0; i < n; i += PAGE)
        if (p[i] != (unsigned char)((i / PAGE) | 1)) { printf("memtest: hold: WRONG in page %lu\n", (unsigned long)(i / PAGE)); return 1; }
    printf("memtest: hold: %ld MiB in use (pid %d)\n", mib, getpid());
    sys_sleep((uint32_t)secs * 1000);
    free(p);
    printf("memtest: hold: %ld MiB freed, still running\n", mib);
    sys_sleep((uint32_t)secs * 1000);
    printf("memtest: hold: done\n");
    return 0;
}

// ---------------------------------------------------------------- touch
static int touch(long mib) {
    size_t n = (size_t)mib << 20, pages = n / PAGE;
    uint64_t c0 = rdtsc();
    unsigned char *p = malloc(n);
    if (!p) { printf("memtest: touch %ld MiB: out of memory (malloc gave NULL)\n", mib); return 2; }
    uint64_t c1 = rdtsc(), seed = sys_rand() | 1;
    for (size_t i = 0; i < pages; i++) *(volatile uint64_t *)(p + i * PAGE + (i * 64) % PAGE) = pat(seed, i);
    uint64_t c2 = rdtsc();
    size_t bad = 0;
    for (size_t i = 0; i < pages; i++) if (*(volatile uint64_t *)(p + i * PAGE + (i * 64) % PAGE) != pat(seed, i)) bad++;
    uint64_t c3 = rdtsc(), cpm = cycles_per_ms();
    uint64_t a = ns_of(c1 - c0, cpm) / pages, b = ns_of(c2 - c1, cpm) / pages, c = ns_of(c3 - c2, cpm) / pages;
    printf("memtest: touch %ld MiB: %lu pages; malloc %lu.%lu us a page, first write %lu.%lu us a page, check %lu.%lu us a page; %s\n",
           mib, (unsigned long)pages, (unsigned long)(a / 1000), (unsigned long)(a % 1000 / 100), (unsigned long)(b / 1000),
           (unsigned long)(b % 1000 / 100), (unsigned long)(c / 1000), (unsigned long)(c % 1000 / 100),
           bad ? "some pages WRONG" : "every page right");
    free(p);
    return bad ? 1 : 0;
}

// ---------------------------------------------------------------- stack
static uintptr_t g_deepest = SMOL_USER_STACK_TOP;
static int __attribute__((noinline)) stack_use(uintptr_t want, unsigned depth) {
    volatile unsigned char pad[1024];
    for (int i = 0; i < 1024; i += 64) pad[i] = (unsigned char)(depth * 7 + (unsigned)i);
    uintptr_t here = (uintptr_t)pad;
    if (here < g_deepest) g_deepest = here;
    int ok = 1;
    if (SMOL_USER_STACK_TOP - here + 2048 <= want) ok = stack_use(want, depth + 1);
    for (int i = 0; i < 1024; i += 64) if (pad[i] != (unsigned char)(depth * 7 + (unsigned)i)) ok = 0;
    return ok;
}
static int stack(long kib) {
    if (kib < 8) kib = 8;
    if (kib > 250) kib = 250;                       // the stack is 256 KiB, then the guard page
    int ok = stack_use((uintptr_t)kib * 1024, 0);
    printf("memtest: stack: %lu KiB of the stack used, %s\n", (unsigned long)((SMOL_USER_STACK_TOP - g_deepest) / 1024),
           ok ? "every frame right" : "a frame WRONG");
    return ok ? 0 : 1;
}

// ---------------------------------------------------------------- pastbrk
static int pastbrk(void) {
    uint64_t brk = sys_brk(0);
    volatile unsigned char *q = (volatile unsigned char *)(uintptr_t)(((brk + PAGE - 1) & ~(uint64_t)(PAGE - 1)) + 64 * 1024);
    printf("memtest: pastbrk: the heap ends at %p, writing at %p\n", (void *)(uintptr_t)brk, (void *)q);
    fflush(stdout);
    *q = 1;
    printf("memtest: pastbrk: still running after a write past the heap (a bug)\n");
    return 1;
}

// ---------------------------------------------------------------- bss
static unsigned char g_bss[1 << 20];
static int bss(void) {
    size_t nonzero = 0;
    for (size_t i = 0; i < sizeof(g_bss); i++) if (g_bss[i]) nonzero++;
    for (size_t i = 0; i < sizeof(g_bss); i++) g_bss[i] = (unsigned char)(i * 13 + 5);
    size_t bad = 0;
    for (size_t i = 0; i < sizeof(g_bss); i++) if (g_bss[i] != (unsigned char)(i * 13 + 5)) bad++;
    printf("memtest: bss: %lu KiB: %s, %s\n", (unsigned long)(sizeof(g_bss) / 1024),
           nonzero ? "NOT all zero at the start" : "all zero at the start", bad ? "the pattern came back WRONG" : "the pattern came back right");
    return nonzero || bad ? 1 : 0;
}

// ---------------------------------------------------------------- writetext, readtext
static void __attribute__((noinline)) text_target(void) { __asm__ __volatile__("" ::: "memory"); }

static int writetext(void) {
    volatile unsigned char *t = (volatile unsigned char *)(uintptr_t)text_target;
    printf("memtest: writetext: writing into my own code at %p\n", (void *)t);
    fflush(stdout);
    unsigned char v = *t;
    *t = v;                                         // the same byte: the code does not change
    printf("memtest: writetext: the write went through: my code can be written\n");
    return 1;
}

static int readtext(void) {
    const char *f1 = "memtest-text.tmp", *f2 = "memtest-after.tmp";
    unsigned char *t = (unsigned char *)(uintptr_t)text_target, copy[64];
    memcpy(copy, t, sizeof(copy));
    int fd = open(f1, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0 || write(fd, copy, sizeof(copy)) != (ssize_t)sizeof(copy)) { printf("memtest: readtext: cannot write %s\n", f1); return 1; }
    close(fd);
    fd = open(f1, O_RDONLY);
    if (fd < 0) { printf("memtest: readtext: cannot open %s\n", f1); return 1; }
    errno = 0;
    long r = (long)read(fd, t, sizeof(copy));      // into its own code (the same bytes: nothing changes)
    int e = errno;
    close(fd);
    if (r < 0) printf("memtest: readtext: read() into my own code gave -1 (%s)\n", strerror(e));
    else printf("memtest: readtext: read() into my own code gave %ld\n", r);
    // the next file call
    char back[16] = { 0 };
    fd = open(f2, O_WRONLY | O_CREAT | O_TRUNC);
    int ok = fd >= 0 && write(fd, "after readtext", 14) == 14;
    if (fd >= 0) close(fd);
    fd = ok ? open(f2, O_RDONLY) : -1;
    ok = fd >= 0 && read(fd, back, 14) == 14 && !memcmp(back, "after readtext", 14);
    if (fd >= 0) close(fd);
    unlink(f1);
    unlink(f2);
    printf("memtest: readtext: the next file call %s\n", ok ? "works" : "FAILED");
    return ok ? 0 : 1;
}

// ---------------------------------------------------------------- std
// a system call made with the direction flag set (the kernel must clear it
// before it copies anything)
static inline int64_t sys_call5_df(uint64_t n, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4) {
    int64_t ret;
    register uint64_t r10 __asm__("r10") = a3;
    register uint64_t r8  __asm__("r8")  = a4;
    __asm__ __volatile__("std; int $0x80; cld"
                         : "=a"(ret)
                         : "a"(n), "D"(a0), "S"(a1), "d"(a2), "r"(r10), "r"(r8)
                         : "rcx", "r11", "memory", "cc");
    return ret;
}
#define CANARY 0xA5
static struct { unsigned char before[1024]; unsigned char data[4096]; unsigned char after[1024]; } g_io;
static struct { unsigned char before[1024]; smol_stat_t st; unsigned char after[1024]; } g_st;
static struct { unsigned char before[1024]; smol_stats_t s; unsigned char after[1024]; } g_ss;
static unsigned char g_file[4096];

// how many bytes around a buffer changed
static size_t changed(const unsigned char *a, size_t n) { size_t k = 0; for (size_t i = 0; i < n; i++) if (a[i] != CANARY) k++; return k; }

static int std_one(const char *what, int right, size_t around) {
    if (right && !around) printf("memtest: std: %s right\n", what);
    else printf("memtest: std: %s WRONG (%s; %lu bytes around the buffer changed)\n", what,
                right ? "the answer is right" : "the answer is wrong", (unsigned long)around);
    return right && !around;
}

static int std_calls(void) {
    const char *f1 = "memtest-std.tmp", *f2 = "memtest-std2.tmp";
    for (size_t i = 0; i < sizeof(g_file); i++) g_file[i] = (unsigned char)(i * 31 + 7);
    int fd = open(f1, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0 || write(fd, g_file, sizeof(g_file)) != (ssize_t)sizeof(g_file)) { printf("memtest: std: cannot write %s\n", f1); return 1; }
    close(fd);
    int good = 0;
    // read
    memset(&g_io, CANARY, sizeof(g_io));
    fd = open(f1, O_RDONLY);
    int64_t r = fd >= 0 ? sys_call5_df(SYS_PREAD, (uint64_t)fd, (uint64_t)(uintptr_t)g_io.data, sizeof(g_io.data), 0, 0) : -1;
    if (fd >= 0) close(fd);
    good += std_one("read", r == (int64_t)sizeof(g_io.data) && !memcmp(g_io.data, g_file, sizeof(g_file)),
                    changed(g_io.before, sizeof(g_io.before)) + changed(g_io.after, sizeof(g_io.after)));
    // write (read back without the flag)
    fd = open(f2, O_WRONLY | O_CREAT | O_TRUNC);
    r = fd >= 0 ? sys_call5_df(SYS_PWRITE, (uint64_t)fd, (uint64_t)(uintptr_t)g_file, sizeof(g_file), 0, 0) : -1;
    if (fd >= 0) close(fd);
    memset(&g_io, 0, sizeof(g_io));
    fd = open(f2, O_RDONLY);
    int back = fd >= 0 && read(fd, g_io.data, sizeof(g_io.data)) == (ssize_t)sizeof(g_io.data) && !memcmp(g_io.data, g_file, sizeof(g_file));
    if (fd >= 0) close(fd);
    good += std_one("write", r == (int64_t)sizeof(g_file) && back, 0);
    // stat
    memset(&g_st, CANARY, sizeof(g_st));
    r = sys_call5_df(SYS_STAT, (uint64_t)(uintptr_t)f1, (uint64_t)(uintptr_t)&g_st.st, 0, 0, 0);
    good += std_one("stat", r == 0 && g_st.st.size == sizeof(g_file) && !g_st.st.is_dir,
                    changed(g_st.before, sizeof(g_st.before)) + changed(g_st.after, sizeof(g_st.after)));
    // stats (a large struct): compared with the same call made without the flag
    static smol_stats_t plain;
    sys_stats(&plain);
    memset(&g_ss, CANARY, sizeof(g_ss));
    memset(&g_ss.s, 0, sizeof(g_ss.s));
    r = sys_call5_df(SYS_STATS, (uint64_t)(uintptr_t)&g_ss.s, 0, 0, 0, 0);
    good += std_one("stats", r == 0 && g_ss.s.mem_total == plain.mem_total && g_ss.s.cores == plain.cores &&
                    g_ss.s.vol_total == plain.vol_total && !strcmp(g_ss.s.cpu, plain.cpu) && g_ss.s.ticks >= plain.ticks,
                    changed(g_ss.before, sizeof(g_ss.before)) + changed(g_ss.after, sizeof(g_ss.after)));
    unlink(f1);
    unlink(f2);
    printf("memtest: std: %d of 4 system calls right with DF=1\n", good);
    return good == 4 ? 0 : 1;
}

// ---------------------------------------------------------------- pagebench
// Five rounds; the best of them for each part (other tasks that get the
// core meanwhile only add time). Nothing may take heap memory while the
// break is moved here by hand (malloc keeps its own idea of the break):
// no printf until it is back.
#define ROUNDS 5
static int pagebench(long pages) {
    if (pages < 16) pages = 16;
    if (pages > 65536) pages = 65536;
    uint64_t n = (uint64_t)pages, step = n % 7919 ? 7919 : 7907;   // a stride that visits every page once
    uint64_t t[4][ROUNDS];
    printf("memtest: pagebench: %lu pages, the best of %d rounds\n", (unsigned long)n, ROUNDS);
    fflush(stdout);
    for (int round = 0; round < ROUNDS; round++) {
        uint64_t base = sys_brk(0), start = (base + PAGE - 1) & ~(uint64_t)(PAGE - 1), end = start + n * PAGE;
        uint64_t c0 = rdtsc();
        uint64_t got = sys_brk(end);
        uint64_t c1 = rdtsc();
        if (got < end) { sys_brk(base); printf("memtest: pagebench: out of memory for %lu pages\n", (unsigned long)n); return 2; }
        for (uint64_t i = 0; i < n; i++) *(volatile uint64_t *)(uintptr_t)(start + i * PAGE) = i;
        uint64_t c2 = rdtsc();
        uint64_t idx = 0, bad = 0;
        for (uint64_t i = 0; i < n; i++) {
            if (*(volatile uint64_t *)(uintptr_t)(start + idx * PAGE) != idx) bad++;
            *(volatile uint64_t *)(uintptr_t)(start + idx * PAGE + 8) = i;
            idx = (idx + step) % n;
        }
        uint64_t c3 = rdtsc();
        sys_brk(base);
        uint64_t c4 = rdtsc();
        if (bad) { printf("memtest: pagebench: %lu pages WRONG\n", (unsigned long)bad); return 1; }
        t[0][round] = c1 - c0; t[1][round] = c2 - c1; t[2][round] = c3 - c2; t[3][round] = c4 - c3;
    }
    uint64_t cpm = cycles_per_ms(), ns[4];
    for (int k = 0; k < 4; k++) {
        uint64_t best = t[k][0];
        for (int r = 1; r < ROUNDS; r++) if (t[k][r] < best) best = t[k][r];
        ns[k] = ns_of(best, cpm) / n;
    }
    uint64_t all = ns[0] + ns[1] + ns[3];
    printf("memtest: pagebench: %lu pages (%lu KiB): brk %lu.%lu us a page, first touch %lu.%lu us, again out of order %lu.%lu us, "
           "given back %lu.%lu us; %lu.%lu us a page in all\n", (unsigned long)n, (unsigned long)(n * 4),
           (unsigned long)(ns[0] / 1000), (unsigned long)(ns[0] % 1000 / 100), (unsigned long)(ns[1] / 1000), (unsigned long)(ns[1] % 1000 / 100),
           (unsigned long)(ns[2] / 1000), (unsigned long)(ns[2] % 1000 / 100), (unsigned long)(ns[3] / 1000), (unsigned long)(ns[3] % 1000 / 100),
           (unsigned long)(all / 1000), (unsigned long)(all % 1000 / 100));
    return 0;
}

// ---------------------------------------------------------------- tlb
// For `cpu selftest` (the kernel starts it, srv_smp.c): the first of two
// pages is read over and over while the kernel moves it to other frames,
// each old frame filled with poison after the TLB shootdown; the second
// counts the reads (all, of poison, of anything else) for the kernel to
// read. No system call while it reads: one would take the program to
// core 0 and back, and that alone reloads its translations. It ends when
// the page's third word is the stop mark.
#define TLB_MAGIC  0x21424C544C4F4D53ull    // "SMOLTLB!" (srv_smp.c: the same three)
#define TLB_POISON 0xDEADDEADDEADDEADull
#define TLB_STOP   0x504F545354534554ull
static uint64_t g_tlb[2 * PAGE / 8] __attribute__((aligned(PAGE)));
static int tlb(void) {
    volatile uint64_t *w = g_tlb, *n = g_tlb + PAGE / 8;
    char st[48];
    w[0] = TLB_MAGIC;
    snprintf(st, sizeof(st), "tlb ready %lx", (unsigned long)(uintptr_t)w);
    sys_svc_status(st);
    while (w[2] != TLB_STOP) {
        uint64_t v = w[0];
        n[0]++;
        if (v == TLB_POISON) n[1]++;
        else if (v != TLB_MAGIC) n[2]++;
    }
    printf("memtest: tlb: %lu reads, %lu of an old frame (poison), %lu wrong\n", (unsigned long)n[0],
           (unsigned long)n[1], (unsigned long)n[2]);
    return n[1] || n[2] ? 1 : 0;
}

int main(int argc, char **argv) {
    g_cal_tsc = rdtsc();
    g_cal_ms = smol_ticks_ms();
    const char *m = argc > 1 ? argv[1] : "";
    long a = argc > 2 ? atol(argv[2]) : 0, b = argc > 3 ? atol(argv[3]) : 0;
    if (!strcmp(m, "hog") && a > 0) return hog(a, b);
    if (!strcmp(m, "hold") && a > 0) return hold(a, b > 0 ? b : 10);
    if (!strcmp(m, "touch") && a > 0) return touch(a);
    if (!strcmp(m, "stack")) return stack(a > 0 ? a : 250);
    if (!strcmp(m, "pastbrk")) return pastbrk();
    if (!strcmp(m, "bss")) return bss();
    if (!strcmp(m, "writetext")) return writetext();
    if (!strcmp(m, "readtext")) return readtext();
    if (!strcmp(m, "std")) return std_calls();
    if (!strcmp(m, "pagebench")) return pagebench(a > 0 ? a : 1024);
    if (!strcmp(m, "tlb")) return tlb();
    printf("memtest: modes hog N [S], hold N [S], touch N, stack [K], pastbrk, bss, writetext, readtext, std, pagebench [N], tlb\n");
    return 2;
}
