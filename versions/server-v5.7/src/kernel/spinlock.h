// SmolOS — spinlocks, where cores meet (v5.6, Server Edition).
//
// A ticket lock: each core takes a number and waits until it is served,
// so waiting cores get the lock in the order they asked (none starves).
// spin_lock_irqsave() also turns interrupts off on this core for as long
// as the lock is held: an interrupt handler on the same core that wants
// the lock would otherwise wait forever for its own core.
//
// Checks (they cost a few instructions): taking a lock this core already
// holds, and releasing one this core does not hold, panic at once; a lock
// held for more than about 5 seconds is reported (once) with who holds
// it and where it was taken.
//
// Most of the kernel still runs on core 0 only (docs/SERVER_V56_PLAN.md,
// "the hop"), where irq_save_cli() is enough; the lock order and what
// runs on which core are in STABILITY.md. tools/test_spinlock.c runs
// this code on the host with real threads under ThreadSanitizer.
//
// v5.6 Phase 4: each core counts the spinlocks it holds
// (spin_held_here()): a task must not move to another core, or wait, with
// one held. The count stays right across a task switch: g_sched, the one
// lock held across a switch, is let go on the core that took it.
#ifndef SMOLOS_SPINLOCK_H
#define SMOLOS_SPINLOCK_H
#include <stdint.h>

#ifndef SPINLOCK_HOST
#include "io.h"
#include "kernel.h"
#define SPIN_CPU()          cpu_id()
#define SPIN_NOW()          pit_ticks()
#define SPIN_HZ             100u
void spin_report(const char *what, const char *name, int cpu, const char *where, uint64_t since);   // srv_smp.c / panic
#endif

typedef struct {
    uint32_t    next;           // the next ticket
    uint32_t    serving;        // the ticket that holds the lock
    int         cpu;            // the holder's core, -1 when free
    const char *name;
    const char *where;          // "file:line" of the holder
    uint64_t    since;          // when it was taken (ticks)
    int         reported;       // a long hold was reported already
} spinlock_t;

#define SPINLOCK_INIT(nm) { 0, 0, -1, (nm), 0, 0, 0 }

#ifndef SPIN_RELAX
#define SPIN_RELAX() __asm__ __volatile__("pause" ::: "memory")
#endif

#define SPIN_STR2(x) #x
#define SPIN_STR(x)  SPIN_STR2(x)
#define SPIN_HERE    __FILE__ ":" SPIN_STR(__LINE__)

// v5.6 Phase 4: the spinlocks each core holds now. Only its own core
// changes a core's count, with interrupts off (a cache line each: every
// core writes its own often).
#ifdef SPINLOCK_HOST
static __thread int t_spin_held;                 // host tests: a thread plays a core
#define SPIN_HELD(me) t_spin_held
#else
typedef struct { int n; int pad[15]; } spin_held_t;
extern spin_held_t g_spin_held[SMP_MAX];         // spinlock.c
#define SPIN_HELD(me) g_spin_held[(me)].n
#endif

static inline void spin_lock_at(spinlock_t *l, const char *where) {
    int me = SPIN_CPU();
    if (__atomic_load_n(&l->cpu, __ATOMIC_RELAXED) == me)
        spin_report("taken twice on the same core", l->name, me, l->where, l->since);
    uint32_t t = __atomic_fetch_add(&l->next, 1, __ATOMIC_RELAXED);
    uint64_t spins = 0;
    while (__atomic_load_n(&l->serving, __ATOMIC_ACQUIRE) != t) {
        SPIN_RELAX();
        if ((++spins & 0xFFFFF) == 0) {
            uint64_t since = __atomic_load_n(&l->since, __ATOMIC_RELAXED);
            if (SPIN_NOW() - since > 5 * SPIN_HZ && !__atomic_exchange_n(&l->reported, 1, __ATOMIC_RELAXED))
                spin_report("held for more than 5 seconds", l->name, __atomic_load_n(&l->cpu, __ATOMIC_RELAXED),
                            __atomic_load_n(&l->where, __ATOMIC_RELAXED), since);
        }
    }
    __atomic_store_n(&l->cpu, me, __ATOMIC_RELAXED);
    __atomic_store_n(&l->where, where, __ATOMIC_RELAXED);
    __atomic_store_n(&l->since, SPIN_NOW(), __ATOMIC_RELAXED);
    SPIN_HELD(me)++;
}

static inline void spin_unlock(spinlock_t *l) {
    int me = SPIN_CPU();
    if (__atomic_load_n(&l->cpu, __ATOMIC_RELAXED) != me)
        spin_report("released by a core that does not hold it", l->name, me, l->where, l->since);
    SPIN_HELD(me)--;
    __atomic_store_n(&l->cpu, -1, __ATOMIC_RELAXED);
    __atomic_store_n(&l->reported, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&l->serving, __atomic_load_n(&l->serving, __ATOMIC_RELAXED) + 1, __ATOMIC_RELEASE);
}

#define spin_lock(l) spin_lock_at((l), SPIN_HERE)

#ifndef SPINLOCK_HOST
// interrupts off on this core while held; returns what to restore
static inline uint64_t spin_lock_irqsave_at(spinlock_t *l, const char *where) {
    uint64_t fl = irq_save_cli();
    spin_lock_at(l, where);
    return fl;
}
static inline void spin_unlock_irqrestore(spinlock_t *l, uint64_t fl) {
    spin_unlock(l);
    irq_restore(fl);
}
#define spin_lock_irqsave(l) spin_lock_irqsave_at((l), SPIN_HERE)
#else
// host tests: no interrupts to turn off
static inline uint64_t spin_lock_irqsave_at(spinlock_t *l, const char *where) { spin_lock_at(l, where); return 0; }
static inline void spin_unlock_irqrestore(spinlock_t *l, uint64_t fl) { (void)fl; spin_unlock(l); }
#define spin_lock_irqsave(l) spin_lock_irqsave_at((l), SPIN_HERE)
#endif

// v5.6 Phase 4: how many spinlocks this core holds. 0 in a task that
// holds none, whichever core it runs on (a task that holds one has
// interrupts off, so it stays where it is).
static inline int spin_held_here(void) {
#ifdef SPINLOCK_HOST
    return t_spin_held;
#else
    uint64_t fl = irq_save_cli();               // no move to another core between the two reads
    int n = g_spin_held[cpu_id()].n;
    irq_restore(fl);
    return n;
#endif
}

// v5.6: counters more than one core adds to
static inline void atomic_add64(volatile uint64_t *p, uint64_t v) { __atomic_fetch_add(p, v, __ATOMIC_RELAXED); }
static inline uint64_t atomic_read64(const volatile uint64_t *p) { return __atomic_load_n(p, __ATOMIC_RELAXED); }

#endif
