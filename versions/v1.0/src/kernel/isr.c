// SmolOS — exception dispatcher.

#include "kernel.h"
#include "io.h"

// Layout of what isr_common pushed, in pop order:
typedef struct __attribute__((packed)) {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t vector;
    uint64_t error;
    uint64_t rip;
    uint64_t cs;
    uint64_t rflags;
    uint64_t rsp;
    uint64_t ss;
} isr_frame_t;

static const char *exc_name[] = {
    "Divide-by-zero", "Debug", "NMI", "Breakpoint",
    "Overflow", "Bound range", "Invalid opcode", "Device not available",
    "Double fault", "Coprocessor segment", "Invalid TSS", "Segment not present",
    "Stack-segment", "General protection", "Page fault", "Reserved",
    "x87 FP", "Alignment check", "Machine check", "SIMD FP",
    "Virtualization", "Control protection",
};

extern void syscall_dispatch(isr_frame_t *f);

void isr_dispatch(isr_frame_t *f) {
    if (f->vector == 0x80) {
        syscall_dispatch(f);
        return;
    }

    const char *name = (f->vector < sizeof(exc_name)/sizeof(exc_name[0]))
                       ? exc_name[f->vector] : "Unknown";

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
        kprintf("  CR2=%p\n", (void *)read_cr2());
    }

    // If the fault came from user mode, kill the task. From kernel: panic.
    if ((f->cs & 3) == 3) {
        kprintf("[user] task killed by exception\n");
        extern void task_exit(void);
        task_exit();
    }
    panic(name);
}
