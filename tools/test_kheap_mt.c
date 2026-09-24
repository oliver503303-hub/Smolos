// Host test of the kernel heap (src/kernel/kheap.c) used from many cores
// at once (v5.6 Phase 4: the network's core allocates too). Eight
// threads play eight cores. Each takes, fills, checks, resizes and frees
// blocks of random sizes from 1 B to 16 KiB, so 8 KiB blocks (a TCP
// connection's buffers) take the large-block path straight from the page
// allocator; now and then one walks the heap (kheap_check) or reads its
// counters while the others go on. The page allocator is a stub with its
// own lock, "pmm", over one fixed region, as in the kernel.
// Checked: no block is handed to two threads (each thread's pattern stays
// intact until it frees the block), the heap takes frames with its lock
// held and gives a large block's frames back after it (the order
// kheap -> pmm), the counters come out exact, the heap is clean at the
// end, and ThreadSanitizer sees no data race.
//
// Built with -DNO_LOCK, the heap's lock is taken out (the negative
// control): ThreadSanitizer must then report a data race, which shows
// that the clean run above means something.
//
//   gcc -O1 -g -fsanitize=thread -pthread -Isrc/kernel tools/test_kheap_mt.c -o build/test_kheap_mt
//   build/test_kheap_mt
//   gcc -O1 -g -fsanitize=thread -pthread -Isrc/kernel -DNO_LOCK tools/test_kheap_mt.c -o build/test_kheap_mt_nolock
//   build/test_kheap_mt_nolock        (must print "ThreadSanitizer: data race")
//
// Not part of the kernel build.
#define _GNU_SOURCE
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// ---- the spinlock (src/kernel/spinlock.h) on the host ----
static __thread int t_core;                             // the "core" this thread plays
static uint64_t now_ticks(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 100 + (uint64_t)ts.tv_nsec / 10000000;
}
static void spin_report(const char *what, const char *name, int cpu, const char *where, uint64_t since) {
    (void)since;
    fprintf(stderr, "FAIL spinlock %s: %s (core %d, taken at %s)\n", name, what, cpu, where ? where : "?");
    exit(1);
}
#define SPINLOCK_HOST
#define SPIN_CPU() t_core
#define SPIN_NOW() now_ticks()
#define SPIN_HZ    100u
static void host_yield(void) { sched_yield(); }
#define SPIN_RELAX() host_yield()       // more threads than host CPUs: let the lock's holder run
#include "../src/kernel/spinlock.h"

// ---- the page allocator: a bitmap over one region, under its own lock ----
#define PMM_FRAMES 16384                                // 64 MiB
static uint8_t   *g_region;
static uint8_t    g_bm[PMM_FRAMES / 8];                 // 1 = in use
static uint64_t   g_pmm_out;                            // frames handed out
static spinlock_t g_pmm_lock = SPINLOCK_INIT("pmm");
static long       g_order_bad;                          // (atomic) a call with the wrong locks held
static long       g_pmm_bad;                            // (atomic) a frame freed twice or never taken

static int bm_test(uint64_t i) { return (g_bm[i / 8] >> (i % 8)) & 1; }

uint64_t pmm_alloc_contig(uint64_t n) {
#ifndef NO_LOCK
    // the heap asks with its own lock held, and no other
    if (spin_held_here() != 1) __atomic_fetch_add(&g_order_bad, 1, __ATOMIC_RELAXED);
#endif
    uint64_t pa = 0, run = 0;
    spin_lock(&g_pmm_lock);
    for (uint64_t i = 0; i < PMM_FRAMES && n; i++) {
        if (bm_test(i)) { run = 0; continue; }
        if (++run == n) {
            uint64_t first = i + 1 - n;
            for (uint64_t k = first; k <= i; k++) g_bm[k / 8] |= (uint8_t)(1u << (k % 8));
            g_pmm_out += n;
            pa = (uint64_t)(uintptr_t)(g_region + first * 4096);
            break;
        }
    }
    spin_unlock(&g_pmm_lock);
    return pa;
}

void pmm_free_contig(uint64_t pa, uint64_t n) {
#ifndef NO_LOCK
    // a large block's frames go back after the heap's lock is let go
    if (spin_held_here() != 0) __atomic_fetch_add(&g_order_bad, 1, __ATOMIC_RELAXED);
#endif
    uint64_t first = (pa - (uint64_t)(uintptr_t)g_region) / 4096;
    spin_lock(&g_pmm_lock);
    for (uint64_t k = first; k < first + n && k < PMM_FRAMES; k++) {
        if (!bm_test(k)) __atomic_fetch_add(&g_pmm_bad, 1, __ATOMIC_RELAXED);
        g_bm[k / 8] &= (uint8_t)~(1u << (k % 8));
    }
    g_pmm_out -= n;
    spin_unlock(&g_pmm_lock);
}

// the heap's frames all come from the region (the kernel: the low zone)
int pmm_addr_in_range(uint64_t pa) {
    uint64_t lo = (uint64_t)(uintptr_t)g_region;
    return pa >= lo && pa < lo + (uint64_t)PMM_FRAMES * 4096;
}

static long g_log_lines;                                // (atomic)
static int  g_verbose;
void kprintf(const char *fmt, ...) {
    __atomic_fetch_add(&g_log_lines, 1, __ATOMIC_RELAXED);
    if (!g_verbose) return;
    va_list ap; va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}
int ksnprintf(char *out, size_t cap, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(out, cap, fmt, ap);
    va_end(ap);
    return n < 0 ? 0 : (n >= (int)cap ? (int)cap - 1 : n);
}

#ifdef NO_LOCK
// the negative control: kheap.c's lock does nothing. ThreadSanitizer
// stops at its first report (without the lock the heap soon breaks for
// real, and may then loop).
#undef spin_lock_irqsave
#define spin_lock_irqsave(l)         ((void)(l), (uint64_t)0)
#define spin_unlock_irqrestore(l, f) ((void)(l), (void)(f))
const char *__tsan_default_options(void);
const char *__tsan_default_options(void) { return "halt_on_error=1"; }
#endif
#define HOST_TEST 1
#include "../src/kernel/kheap.c"

// ---- the test ----
#define CORES 8
#define OPS   20000                                     // per core
#define SLOTS 48                                        // blocks a core holds at most
#define MAXN  16384

static uint8_t  g_zero[MAXN];
static uint64_t g_nalloc, g_nfree, g_nlarge;           // (atomic) totals the heap must agree with
static long     g_bad;                                  // (atomic) anything wrong seen by a core
static long     g_walk_bad;                             // (atomic) faults found by a walk during the run

typedef struct { uint8_t *p; size_t n; int off; } slot_t;

static size_t pick_size(unsigned *seed) {
    switch (rand_r(seed) % 7) {
        case 0:  return 1 + rand_r(seed) % 64;
        case 1:  return 1 + rand_r(seed) % 512;
        case 2:  return 1 + rand_r(seed) % 4096;
        case 3:  return 8192;                           // a TCP buffer (TCP_BUF): a large block
        case 4:  return 4080 + rand_r(seed) % 20;       // the small/large boundary (4088 + 8-byte trailer)
        case 5:  return 1 + rand_r(seed) % 256;
        default: return 1 + rand_r(seed) % MAXN;
    }
}
static int is_large(size_t n) { return n + 8 > 4096; }

static void bad(const char *what) {
    if (__atomic_fetch_add(&g_bad, 1, __ATOMIC_RELAXED) < 10) fprintf(stderr, "  core %d: %s\n", t_core, what);
}

static void *core(void *arg) {
    t_core = (int)(long)arg;
    unsigned seed = 1000u + (unsigned)t_core * 7919u;
    // this core's pattern: every byte names the core, so another core's
    // writes into a block this one holds show up
    static __thread uint8_t pat[MAXN + 64];
    for (int i = 0; i < MAXN + 64; i++) pat[i] = (uint8_t)(t_core * 31 + i * 7 + 1);
    slot_t s[SLOTS];
    memset(s, 0, sizeof(s));
    uint64_t allocs = 0, frees = 0, large = 0;
    for (int it = 0; it < OPS; it++) {
        int i = rand_r(&seed) % SLOTS;
        int op = rand_r(&seed) % 10;
        if (!s[i].p) {
            size_t n = pick_size(&seed);
            uint8_t *p = kmalloc(n);
            if (!p) { bad("kmalloc returned NULL"); continue; }
            if ((uintptr_t)p & 15) bad("a block is not 16-byte aligned");
            if (memcmp(p, g_zero, n)) bad("a new block is not zero-filled");
            if (ksize(p) != n) bad("ksize is wrong");
            s[i].p = p; s[i].n = n; s[i].off = rand_r(&seed) % 64;
            memcpy(p, pat + s[i].off, n);
            allocs++;
            if (is_large(n)) large++;
        } else if (op < 2) {
            if (memcmp(s[i].p, pat + s[i].off, s[i].n)) bad("another core wrote into a block this one holds");
            size_t n = pick_size(&seed);
            uint8_t *q = krealloc(s[i].p, n);
            if (!q) { bad("krealloc returned NULL"); continue; }
            size_t keep = n < s[i].n ? n : s[i].n;
            if (memcmp(q, pat + s[i].off, keep)) bad("krealloc lost the contents");
            if (n > s[i].n && memcmp(q + s[i].n, g_zero, n - s[i].n)) bad("krealloc's growth is not zero-filled");
            if (q != s[i].p) {                          // moved: a new block, the old one freed
                allocs++; frees++;
                if (is_large(n)) large++;
            }
            s[i].p = q; s[i].n = n;
            memcpy(q, pat + s[i].off, n);
        } else {
            if (memcmp(s[i].p, pat + s[i].off, s[i].n)) bad("another core wrote into a block this one holds");
            kfree(s[i].p);
            s[i].p = 0;
            frees++;
        }
        if (it % 2500 == 1250) {                        // a walk while the other cores go on
            int f = kheap_check(it % 5000 == 1250);
            if (f) __atomic_fetch_add(&g_walk_bad, f, __ATOMIC_RELAXED);
        }
        if (it % 1000 == 500) {
            kheap_stats_t st;
            kheap_get_stats(&st);
            if (st.used_bytes > st.total_bytes) bad("the counters read under the lock do not add up");
        }
        if (spin_held_here() != 0) bad("a call left a lock held");
    }
    for (int i = 0; i < SLOTS; i++)
        if (s[i].p) {
            if (memcmp(s[i].p, pat + s[i].off, s[i].n)) bad("another core wrote into a block this one holds");
            kfree(s[i].p);
            frees++;
        }
    __atomic_fetch_add(&g_nalloc, allocs, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_nfree, frees, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_nlarge, large, __ATOMIC_RELAXED);
    return 0;
}

static int passed, failed;
static void check(int cond, const char *what) {
    if (cond) { passed++; printf("  ok   %s\n", what); }
    else { failed++; printf("  FAIL %s\n", what); }
}

int main(void) {
    g_verbose = getenv("KHEAP_VERBOSE") != 0;
#ifdef NO_LOCK
    printf("== NEGATIVE CONTROL: the heap's lock taken out; ThreadSanitizer must report a data race\n");
#endif
    printf("== the kernel heap from %d cores at once (ThreadSanitizer)\n", CORES);
    g_region = aligned_alloc(4096, (size_t)PMM_FRAMES * 4096);
    if (!g_region) { printf("FAIL no memory for the page allocator's region\n"); return 1; }
    kheap_init();
    pthread_t th[CORES];
    for (long i = 0; i < CORES; i++) pthread_create(&th[i], 0, core, (void *)i);
    for (int i = 0; i < CORES; i++) pthread_join(th[i], 0);

    kheap_stats_t st;
    kheap_get_stats(&st);
    char b[200];
    snprintf(b, sizeof(b), "%lu blocks taken and %lu given back by %d cores (%lu large), nothing wrong seen (%ld)",
             (unsigned long)g_nalloc, (unsigned long)g_nfree, CORES, (unsigned long)g_nlarge, g_bad);
    check(g_bad == 0 && g_nalloc > 0 && g_nalloc == g_nfree, b);
    check(g_nlarge > 1000, "large blocks (8 KiB TCP buffers and more) were among them");
    snprintf(b, sizeof(b), "the heap counted every call: %lu alloc, %lu free",
             (unsigned long)st.alloc_calls, (unsigned long)st.free_calls);
    check(st.alloc_calls == g_nalloc && st.free_calls == g_nfree, b);
    int cls_live = 0;
    for (int c = 0; c < KHEAP_NCLS; c++) if (st.cls[c].live || st.cls[c].live_bytes) cls_live++;
    check(st.live_blocks == 0 && st.live_payload_bytes == 0 && st.used_bytes == 0 && cls_live == 0,
          "nothing live at the end (blocks, bytes, every class)");
    check(st.large_blocks == 0 && st.large_bytes == 0 && st.total_bytes == st.arena_bytes,
          "every large block went back to the page allocator");
    check(g_pmm_out * 4096 == st.arena_bytes && g_pmm_bad == 0,
          "the page allocator holds exactly the arenas (no frame lost or freed twice)");
    check(st.faults == 0 && g_walk_bad == 0 && st.oom_count == 0, "no fault found by any call or walk during the run");
    check(kheap_check(1) == 0, "a deep walk at the end finds the heap clean");
    check(g_order_bad == 0, "frames taken with the heap's lock held, large blocks given back after it");
    check(g_kh_lock.cpu == -1 && g_kh_lock.next == g_kh_lock.serving && g_pmm_lock.cpu == -1,
          "the heap's and the page allocator's locks are free at the end");
    check(spin_held_here() == 0, "the main thread holds no lock");
    printf("test_kheap_mt: %d passed, %d failed\n", passed, failed);
    free(g_region);
    return failed ? 1 : 0;
}
