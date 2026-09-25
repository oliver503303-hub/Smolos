// SmolOS — what a spinlock reports when it is misused (v5.6). See
// spinlock.h: the lock itself is inline there.
#include "kernel.h"
#include "spinlock.h"

void panic_note(const char *line);                   // panic.c
extern volatile int g_panicking;                     // panic.c

// v5.6 Phase 4: the spinlocks each core holds (spin_held_here())
spin_held_t g_spin_held[SMP_MAX] __attribute__((aligned(64)));

void spin_report(const char *what, const char *name, int cpu, const char *where, uint64_t since) {
    if (g_panicking) return;                         // the panic's report comes first
    char b[200];
    ksnprintf(b, sizeof(b), "[spinlock] '%s' %s (core %d, taken at %s, %lu ticks ago)",
              name ? name : "?", what, cpu, where ? where : "?", (unsigned long)(pit_ticks() - since));
    // held long: said once, straight to the serial port (the kernel log's
    // own lock may be the one held); misuse: a kernel bug, stop here
    if (what[0] == 'h') { panic_note(b); return; }
    panic(b);
}
