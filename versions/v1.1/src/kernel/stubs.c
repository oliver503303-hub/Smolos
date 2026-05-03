// SmolOS — temporary weak stubs that get replaced as real subsystems land.

#include "kernel.h"

typedef struct __attribute__((packed)) {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t vector, error;
    uint64_t rip, cs, rflags, rsp, ss;
} isr_frame_t;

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
// desktop set), but syscall.c and usertest.c still call shell_print
// for user-mode debug output. Route it to the kernel log instead;
// the Pi-hole build has no shell window to draw to.
void shell_print(const char *s) {
    kprintf("[shell] %s\n", s ? s : "(null)");
}
#endif
