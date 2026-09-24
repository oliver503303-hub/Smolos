// SmolOS — exception dispatcher.
//
// v1.2 hardening: a kernel-mode fault used to be unconditionally fatal.
// That made the watchdog the only safety net, which by definition
// can't help if the kernel itself is jammed. We now triage:
//
//   - Page fault from user mode  -> kill the offending user task.
//   - Page fault from kernel mode WHERE CR2 looks like a stack
//     overflow (CR2 just below the running task's stack base, or
//     inside the canary zone at the bottom)  -> log it, kill that
//     kernel task, keep the rest of the kernel alive.
//   - Other recoverable kernel-mode exceptions in a NAMED kernel task
//     (i.e. not on a critical task whose death deadlocks the system)
//     -> kill that task with a clear log line.
//   - Anything else (NMI, #DF, #MC, fault before scheduler comes up)
//     -> panic, same as before.

#include "kernel.h"
#include "io.h"

// isr_frame_t now lives in kernel.h so panic.c can render the saved
// register state from a faulting frame.

static const char *exc_name[] = {
    "Divide-by-zero", "Debug", "NMI", "Breakpoint",
    "Overflow", "Bound range", "Invalid opcode", "Device not available",
    "Double fault", "Coprocessor segment", "Invalid TSS", "Segment not present",
    "Stack-segment", "General protection", "Page fault", "Reserved",
    "x87 FP", "Alignment check", "Machine check", "SIMD FP",
    "Virtualization", "Control protection",
};

extern void syscall_dispatch(isr_frame_t *f);

// Tasks that the kernel literally cannot continue without. Killing one
// of these on a kernel-mode fault is worse than panic — at least panic
// is loud and intentional. So we still panic if the offender is one of
// these.
static int is_critical_task(const char *name) {
    if (!name) return 1;
    if (name[0] == 0)             return 1;
    if (name[0] == 'i' && name[1] == 'd' && name[2] == 'l' && name[3] == 'e' && name[4] == 0) return 1;
    if (name[0] == 'w' && name[1] == 'm' && name[2] == 0)         return 1;   // desktop owner
    if (name[0] == 'p' && name[1] == 'i' && name[2] == 'h' && name[3] == 'o' && name[4] == 'l' && name[5] == 'e' && name[6] == 0) return 1;
    if (name[0] == 'p' && name[1] == 'i' && name[2] == 'w' && name[3] == 'd' && name[4] == 0) return 1;
    return 0;
}

void isr_dispatch(isr_frame_t *f) {
    if (f->vector == 0x80) {
        syscall_dispatch(f);
        return;
    }
#ifdef SERVER_BUILD
    // v5.6: another core panicked and stops this one (panic.c)
    extern volatile int g_panicking;
    if (f->vector == 2 && g_panicking) for (;;) { cli(); hlt(); }
    // v5.6: an inter-core interrupt (srv_smp.c)
    if (f->vector >= 0xF0) {
        extern void smp_ipi(uint64_t vector);
        smp_ipi(f->vector);
        return;
    }
#endif

    const char *name = (f->vector < sizeof(exc_name)/sizeof(exc_name[0]))
                       ? exc_name[f->vector] : "Unknown";

    uint64_t cr2 = (f->vector == 14) ? read_cr2() : 0;

#ifdef SERVER_BUILD
    // v5.6: an NMI, or a fault on another core (they run only the
    // scheduler and the idle loop in this phase: a kernel bug with no task
    // to blame), goes straight to the panic report, before anything is
    // printed: the core may hold the kernel log's lock at that moment (the
    // report writes without it) and would otherwise panic with the wrong
    // reason. The report shows the same registers.
    if (f->vector == 2 || cpu_id() != 0) panic_from_exception(f, __FILE__, __LINE__, name);
#endif

    kprintf("\n[exception] vec=%lu (%s) err=0x%lx\n",
            f->vector, name, f->error);
    kprintf("  RIP=%p  CS=0x%lx  RFLAGS=0x%lx\n",
            (void *)f->rip, f->cs, f->rflags);
    kprintf("  RSP=%p  SS=0x%lx\n", (void *)f->rsp, f->ss);
    kprintf("  RAX=%p  RBX=%p  RCX=%p  RDX=%p\n",
            (void *)f->rax, (void *)f->rbx, (void *)f->rcx, (void *)f->rdx);
    kprintf("  RSI=%p  RDI=%p  RBP=%p\n",
            (void *)f->rsi, (void *)f->rdi, (void *)f->rbp);
    if (f->vector == 14) {
        kprintf("  CR2=%p\n", (void *)cr2);
    }

    int from_user = ((f->cs & 3) == 3);

    // From user mode: the process dies, the system does not. Always
    // recoverable (v4.0: proc_fault_current tears the process down).
    if (from_user) {
        proc_fault_current(name);
    }

    // ---- Kernel-mode triage ----
    // Vectors that are *never* recoverable:
    //   2  NMI               - we don't know what was interrupted
    //   8  #DF               - already on the IST1 stack; halt
    //   18 #MC               - hardware error
    if (f->vector == 2 || f->vector == 8 || f->vector == 18) {
        panic_from_exception(f, __FILE__, __LINE__, name);
    }

    // Page-fault recovery: stack-overflow signature -> kill the task.
    if (f->vector == 14 && task_addr_is_stack_overflow(cr2)) {
        kprintf("[kernel] stack overflow detected — killing offending task\n");
        task_kill_current("kernel stack overflow");
    }

    // Generic kernel-side fault inside a non-critical kernel task: try
    // to keep the system alive by killing the task. If the task is
    // critical (idle / wm / pihole / piwd / pre-scheduler), still panic
    // because the rest of the system can't make progress without it.
    task_t *cur = task_current();
    const char *tname = cur ? task_name(cur) : "<none>";
    // A kernel-mode fault while running a syscall for a process (a
    // pointer that passed validation but still blew up) ends that
    // process, not the kernel.
    if (cur && task_get_proc(cur)) {
        kprintf("[kernel] fault inside a syscall for '%s' — terminating the process\n", tname);
        proc_fault_current(name);
    }
    if (cur && !is_critical_task(tname)) {
        kprintf("[kernel] non-critical task '%s' faulted (%s) — killing it\n",
                tname, name);
        task_kill_current(name);
    }

    panic_from_exception(f, __FILE__, __LINE__, name);
}
