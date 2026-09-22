// SmolOS — temporary weak stubs that get replaced as real subsystems land.

#include "kernel.h"

__attribute__((weak)) void syscall_dispatch(isr_frame_t *f) {
    (void)f;
    kprintf("[syscall] no handler installed\n");
}

__attribute__((weak)) void sched_tick(void) {
    // pre-scheduler: do nothing
}

__attribute__((weak)) void task_exit(void) {
    panic("task_exit() called before task system is up");
}

#ifdef PIHOLE_BUILD
// shell.c isn't linked into the Pi-hole flavour (it lives in the
// desktop set), but syscall.c still calls shell_print for user-mode
// debug output. Route it to the kernel log instead; the Pi-hole build
// has no shell window to draw to.
void shell_print(const char *s) {
    kprintf("[shell] %s\n", s ? s : "(null)");
}

// v4.0: processes are a desktop feature (proc.c is in DESKTOP_C). The
// headless build has no programs to run, so the few call sites the
// core kernel keeps (isr.c, kernel.c) get no-op answers here.
proc_t     *proc_current(void)                    { return 0; }
int         proc_pid(const proc_t *p)             { (void)p; return 0; }
int         proc_ppid(const proc_t *p)            { (void)p; return 0; }
const char *proc_name(const proc_t *p)            { (void)p; return "?"; }
void        proc_reap(void)                       {}
void        proc_fault_current(const char *what)  { task_kill_current(what); }
int         proc_spawn(const char *exe, const char *arg, int ppid) { (void)exe; (void)arg; (void)ppid; return -1; }
#endif
