// Host test of the kernel's spinlock (src/kernel/spinlock.h, v5.6) with
// real threads: eight "cores" add to shared counters under one lock; the
// totals must come out exact, and ThreadSanitizer must see no data race
// (the lock's acquire/release orders the counters' plain accesses). Also:
// taking a lock twice on one core and releasing one not held are caught,
// and each core counts the locks it holds (v5.6 Phase 4: spin_held_here,
// also with a second lock taken inside the first).
//
//   gcc -O1 -g -fsanitize=thread -pthread tools/test_spinlock.c -o /tmp/ts && /tmp/ts
#define _GNU_SOURCE
#include <pthread.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SPINLOCK_HOST
static __thread int t_core;                             // the "core" this thread plays
static int g_expect_report;                             // a report is what the test wants
static __thread jmp_buf t_jump;
static uint64_t now_ticks(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 100 + (uint64_t)ts.tv_nsec / 10000000;
}
static void spin_report(const char *what, const char *name, int cpu, const char *where, uint64_t since) {
    (void)since;
    if (g_expect_report) longjmp(t_jump, 1);
    fprintf(stderr, "FAIL spinlock %s: %s (core %d, taken at %s)\n", name, what, cpu, where ? where : "?");
    exit(1);
}
#define SPIN_CPU() t_core
#define SPIN_NOW() now_ticks()
#define SPIN_HZ    100u
#include <sched.h>
#define SPIN_RELAX() sched_yield()      // more threads than host CPUs: let the lock's holder run
#include "../src/kernel/spinlock.h"

#define CORES  8
#define ROUNDS 200000

static spinlock_t g_lock = SPINLOCK_INIT("test");
static spinlock_t g_inner = SPINLOCK_INIT("inner");    // taken inside g_lock only
static uint64_t g_a, g_b, g_c;                          // plain: only under the locks
static uint64_t g_order[CORES];
static volatile uint64_t g_atomic;
static volatile uint64_t g_held_bad;                    // (atomic) a wrong spin_held_here()

static void held(int want) { if (spin_held_here() != want) atomic_add64(&g_held_bad, 1); }

static void *core(void *arg) {
    t_core = (int)(long)arg;
    for (int i = 0; i < ROUNDS; i++) {
        held(0);
        spin_lock(&g_lock);
        held(1);
        g_a++;
        g_b += 2;
        if ((g_a & 1023) == 0) g_order[t_core]++;       // who got it (a rough fairness count)
        if ((i & 63) == 0) {                            // now and then a second lock inside the first
            spin_lock(&g_inner);
            held(2);
            g_c++;
            spin_unlock(&g_inner);
            held(1);
        }
        spin_unlock(&g_lock);
        held(0);
        atomic_add64(&g_atomic, 1);
    }
    return 0;
}

int main(void) {
    int passed = 0, failed = 0;
    pthread_t th[CORES];
    for (long i = 0; i < CORES; i++) pthread_create(&th[i], 0, core, (void *)i);
    for (int i = 0; i < CORES; i++) pthread_join(th[i], 0);
    uint64_t want = (uint64_t)CORES * ROUNDS;
#define CHECK(c, what) do { if (c) { passed++; printf("PASS %s\n", what); } else { failed++; printf("FAIL %s\n", what); } } while (0)
    CHECK(g_a == want && g_b == 2 * want, "8 cores x 200000 increments under one lock: exact totals");
    CHECK(g_c == (uint64_t)CORES * ((ROUNDS + 63) / 64), "a second lock inside the first: exact total");
    CHECK(atomic_read64(&g_atomic) == want, "atomic_add64 from 8 cores: exact");
    CHECK(atomic_read64(&g_held_bad) == 0 && spin_held_here() == 0, "each core counts the locks it holds (0, 1, 2, 1, 0)");
    int starved = 0;
    for (int i = 0; i < CORES; i++) if (!g_order[i]) starved++;
    CHECK(starved == 0, "every core got the lock (no one starved)");
    CHECK(g_lock.cpu == -1 && g_lock.next == g_lock.serving, "the lock is free at the end");
    // misuse is caught
    t_core = 3;
    g_expect_report = 1;
    int caught = 0;
    if (setjmp(t_jump) == 0) { spin_lock(&g_lock); spin_lock(&g_lock); } else caught = 1;
    CHECK(caught, "taking a lock twice on one core is reported");
    spinlock_t l2 = SPINLOCK_INIT("other");
    caught = 0;
    if (setjmp(t_jump) == 0) { spin_unlock(&l2); } else caught = 1;
    CHECK(caught, "releasing a lock the core does not hold is reported");
    printf("test_spinlock: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
