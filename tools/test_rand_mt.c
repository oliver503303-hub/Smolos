// Host test of the kernel's random numbers (src/kernel/rand.c) used from
// many cores at once (v5.6 Phase 4: the network's core takes TCP sequence
// numbers and IP ids while core 0 makes password salts). Eight threads
// play eight cores and draw 32-byte blocks with rand_bytes (now and then a
// long one, which re-keys the generator several times, and some extra
// input with rand_add); two more play the interrupts of cores 0 and 1 and
// feed rand_add_irq, which forces a re-stir from the pool every 64 of
// them. Checked: no two draws are the same (the same keystream handed out
// twice is what two cores in the generator at once would do), the
// interrupt count is exact, each core's interrupts went into that core's
// own ring, and ThreadSanitizer sees no data race.
//
// Built with -DNO_LOCK, the generator's lock is taken out (the negative
// control): ThreadSanitizer must then report a data race.
//
//   gcc -O1 -g -fsanitize=thread -pthread -DSMOL_HOST_TEST -Iinclude -Isrc/kernel
//       -Ilib/crypto/compat -Ilib/crypto/openssh -Ilib/crypto/smol tools/test_rand_mt.c
//       lib/crypto/openssh/openbsd-compat/sha2.c lib/crypto/smol/util.c -o build/test_rand_mt
//   build/test_rand_mt
//   (the same with -DNO_LOCK, -o build/test_rand_mt_nolock: must print
//   "ThreadSanitizer: data race")
//
// Not part of the kernel build.
#define _GNU_SOURCE
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// ---- what rand.c needs from the kernel ----
#define SMOLOS_IO_H                                     // no port I/O on the host
static inline uint8_t inb(uint16_t port) { (void)port; return 0; }
static inline void outb(uint16_t port, uint8_t v) { (void)port; (void)v; }
uint64_t pit_ticks(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 100 + (uint64_t)ts.tv_nsec / 10000000;
}
static long g_log_lines;                                // (atomic)
void kprintf(const char *fmt, ...) { (void)fmt; __atomic_fetch_add(&g_log_lines, 1, __ATOMIC_RELAXED); }
int cpu_has_rdrand(void) { return 0; }                  // entropy comes from the interrupts only

// ---- the spinlock (src/kernel/spinlock.h) on the host ----
static __thread int t_core;                             // the "core" this thread plays
static void spin_report(const char *what, const char *name, int cpu, const char *where, uint64_t since) {
    (void)since;
    fprintf(stderr, "FAIL spinlock %s: %s (core %d, taken at %s)\n", name, what, cpu, where ? where : "?");
    exit(1);
}
#define SPINLOCK_HOST
#define SPIN_CPU() t_core
#define SPIN_NOW() pit_ticks()
#define SPIN_HZ    100u
static void host_yield(void) { sched_yield(); }
#define SPIN_RELAX() host_yield()       // more threads than host CPUs: let the lock's holder run
#include "../src/kernel/spinlock.h"

#ifdef NO_LOCK
// the negative control: rand.c's lock does nothing. ThreadSanitizer stops
// at its first report.
#undef spin_lock_irqsave
#define spin_lock_irqsave(l)         ((void)(l), (uint64_t)0)
#define spin_unlock_irqrestore(l, f) ((void)(l), (void)(f))
const char *__tsan_default_options(void);
const char *__tsan_default_options(void) { return "halt_on_error=1"; }
#endif

#define sched_yield kernel_sched_yield     // kernel.h declares the kernel's own
#include "../src/kernel/rand.c"
#undef sched_yield

void rtc_read(rtc_time_t *out) { memset(out, 0, sizeof(*out)); }

// ---- the test ----
#define CORES    8
#define DRAWS    125000                                 // 32-byte blocks per core: 10^6 in all
#define FEEDERS  2
#define IRQS     60000                                  // interrupts per feeder

static uint64_t *g_keys;                                // the first 8 bytes of every draw
static long      g_bad;                                 // (atomic)
static uint32_t  g_want_events;                         // (atomic) non-timer interrupts fed

static void bad(const char *what) {
    if (__atomic_fetch_add(&g_bad, 1, __ATOMIC_RELAXED) < 10) fprintf(stderr, "  core %d: %s\n", t_core, what);
}

static void *drawer(void *arg) {
    t_core = (int)(long)arg;
    uint64_t *keys = g_keys + (size_t)t_core * DRAWS;
    uint8_t b[32], big[1500];
    for (int i = 0; i < DRAWS; i++) {
        rand_bytes(b, sizeof(b));
        memcpy(&keys[i], b, 8);
        if (i % 1000 == 999) {                          // extra input from task context
            uint64_t x = ((uint64_t)t_core << 32) | (uint32_t)i;
            rand_add(&x, sizeof(x));
        }
        if (i % 5000 == 4999) rand_bytes(big, sizeof(big));   // longer than the 1 KiB keystream buffer
        if (i % 20000 == 0) (void)rand_entropy_ready();       // read while the interrupts count
        if (spin_held_here() != 0) bad("a call left a lock held");
    }
    return 0;
}

static void *feeder(void *arg) {
    t_core = (int)(long)arg;                            // cores 0 and 1: their own rings
    uint32_t events = 0;
    for (int i = 0; i < IRQS; i++) {
        uint32_t irq = i % 4 == 0 ? 0 : 11;             // the timer (0) does not count
        rand_add_irq(irq);
        if (irq) events++;
        if (i % 64 == 0) sched_yield();                 // interrupts come and go
    }
    __atomic_fetch_add(&g_want_events, events, __ATOMIC_RELAXED);
    return 0;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static int passed, failed;
static void check(int cond, const char *what) {
    if (cond) { passed++; printf("  ok   %s\n", what); }
    else { failed++; printf("  FAIL %s\n", what); }
}

int main(void) {
#ifdef NO_LOCK
    printf("== NEGATIVE CONTROL: the generator's lock taken out; ThreadSanitizer must report a data race\n");
#endif
    printf("== random numbers from %d cores at once, interrupts on %d (ThreadSanitizer)\n", CORES, FEEDERS);
    g_keys = malloc((size_t)CORES * DRAWS * sizeof(uint64_t));
    if (!g_keys) { printf("FAIL no memory\n"); return 1; }
    rand_init();
    check(!rand_entropy_ready(), "no entropy claimed before any interrupt (no RDRAND here)");
    pthread_t d[CORES], f[FEEDERS];
    for (long i = 0; i < FEEDERS; i++) pthread_create(&f[i], 0, feeder, (void *)i);
    for (long i = 0; i < CORES; i++) pthread_create(&d[i], 0, drawer, (void *)i);
    for (int i = 0; i < CORES; i++) pthread_join(d[i], 0);
    for (int i = 0; i < FEEDERS; i++) pthread_join(f[i], 0);

    size_t n = (size_t)CORES * DRAWS;
    qsort(g_keys, n, sizeof(uint64_t), cmp_u64);
    size_t dup = 0;
    for (size_t i = 1; i < n; i++) if (g_keys[i] == g_keys[i - 1]) dup++;
    char b[200];
    snprintf(b, sizeof(b), "%zu draws of 32 bytes by %d cores, no two the same (%zu repeats)", n, CORES, dup);
    check(dup == 0 && g_bad == 0, b);
    snprintf(b, sizeof(b), "every non-timer interrupt counted, from both cores (%u of %u)",
             rand_irq_events(), g_want_events);
    check(rand_irq_events() == g_want_events && g_want_events == FEEDERS * (IRQS - IRQS / 4), b);
    int rings_ok = 1;
    for (int c = 0; c < SMP_MAX; c++) {
        uint32_t want = c < FEEDERS ? IRQS : 0;
        if (__atomic_load_n(&g_ri[c], __ATOMIC_RELAXED) != want) rings_ok = 0;
    }
    check(rings_ok, "each core's interrupts went into its own ring, and only there");
    check(rand_entropy_ready(), "entropy ready after 64 interrupts");
    check(g_rand_lock.cpu == -1 && g_rand_lock.next == g_rand_lock.serving, "the generator's lock is free at the end");
    check(spin_held_here() == 0, "the main thread holds no lock");
    printf("test_rand_mt: %d passed, %d failed\n", passed, failed);
    free(g_keys);
    return failed ? 1 : 0;
}
