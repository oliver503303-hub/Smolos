// SmolOS — kernel panic with rich register dump.
//
// Output paths, in order:
//   1. Direct serial (no kprintf, no gfx, no heap). If everything else
//      is on fire we still get the panic line on COM1.
//   2. kprintf (which also routes to serial, but with the full format
//      machinery — useful when only kprintf is broken).
//   3. The screen, in either VESA mode (gfx_*) or text-mode fallback
//      (tcon_*). Both render the same dump using their own primitives.
//
// Dump contents (P7 spec):
//   - panic message + file:line
//   - RAX..R15, RIP, RFLAGS
//   - CR0/CR2/CR3/CR4
//   - CS / SS
//   - exception error code (if from a CPU exception)
//   - stack backtrace via RBP walk; if RBP looks bogus, fall back to
//     printing the top 16 qwords of RSP and flagging the ones that
//     look like code addresses (>= 0x100000 and < 0x40000000).
//   - 16 bytes at RIP (when RIP looks mapped)
//   - "system halted - press Ctrl+Alt+Del to reboot"
//
// After rendering we spin-poll the keyboard data port directly for the
// Ctrl+Alt+Del scancode sequence and call power_reboot() on detection.
// We don't re-enable IRQs because panic could be running on a corrupt
// IDT; bypassing the IRQ infra is safer.

#include "kernel.h"
#include "io.h"

#define PANIC_COM1 0x3F8

// ----------------------------------------------------------------------
// Direct serial — used before kprintf, in case kprintf itself faulted.
// ----------------------------------------------------------------------
static void panic_serial_putc(char c) {
    if (c == '\n') {
        for (int i = 0; i < 100000; i++)
            if (inb(PANIC_COM1 + 5) & 0x20) break;
        outb(PANIC_COM1, '\r');
    }
    for (int i = 0; i < 100000; i++)
        if (inb(PANIC_COM1 + 5) & 0x20) break;
    outb(PANIC_COM1, (uint8_t)c);
}

static void panic_serial_str(const char *s) {
    if (!s) s = "(null)";
    while (*s) panic_serial_putc(*s++);
}

// v5.6: one line straight to the serial port, past the kernel log (whose
// lock may be what is stuck): a spinlock held too long (spinlock.c)
void panic_note(const char *line) {
    panic_serial_str(line);
    panic_serial_putc('\n');
}

// v5.6: set when a panic starts (its core + 1). The first core to panic
// reports; the other cores are stopped (srv_smp.c sends them an NMI, and
// isr.c halts a core whose NMI finds a panic under way); a panic inside
// the report only says so. From then on the kernel log is written
// without its lock (klog.c): the panic may have come from inside it.
volatile int g_panicking;

// ----------------------------------------------------------------------
// CR register accessors (cr2 is in io.h; the others aren't).
// ----------------------------------------------------------------------
static inline uint64_t read_cr0(void) {
    uint64_t v; __asm__ __volatile__("mov %%cr0, %0" : "=r"(v)); return v;
}
static inline uint64_t read_cr4(void) {
    uint64_t v; __asm__ __volatile__("mov %%cr4, %0" : "=r"(v)); return v;
}
static inline uint16_t read_cs(void) {
    uint16_t v; __asm__ __volatile__("mov %%cs, %0" : "=r"(v)); return v;
}
static inline uint16_t read_ss(void) {
    uint16_t v; __asm__ __volatile__("mov %%ss, %0" : "=r"(v)); return v;
}

// ----------------------------------------------------------------------
// Render targets — gfx (when graphics framebuffer is up), tcon (when
// the BIOS handed us VGA text), serial (always). g_panic_y is the
// current text row used by the on-screen renderer.
// ----------------------------------------------------------------------
static int g_panic_y;
#define PANIC_LINE_H 12
#define PANIC_LEFT   16

static void screen_clear(void) {
    if (boot_text_only()) {
        tcon_clear();
        return;
    }
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!W || !H) return;
    // Classic blue screen: solid blue, white text.
    gfx_fill(0, 0, W, H, COL_XP_BSOD);
    g_panic_y = 24;
}

static void screen_line(const char *s) {
    if (boot_text_only()) {
        tcon_puts(s);
        tcon_putc('\n');
        return;
    }
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!W || !H) return;
    if (g_panic_y + PANIC_LINE_H > H - 16) return;   // out of screen room
    gfx_text(PANIC_LEFT, g_panic_y, s, COL_WHITE, COL_XP_BSOD, 1);
    g_panic_y += PANIC_LINE_H;
}

// ----------------------------------------------------------------------
// emit: send one line to serial + kprintf + screen. Callers pre-format
// with ksnprintf, so this stays simple and doesn't have to own its own
// va_list forwarding.
// ----------------------------------------------------------------------
static void emit(const char *line) {
    panic_serial_str(line);
    panic_serial_putc('\n');
    kprintf("%s\n", line);
    screen_line(line);
}

// ----------------------------------------------------------------------
// RBP walk. Returns number of frames printed.
// ----------------------------------------------------------------------
static int looks_like_code_addr(uint64_t a) {
    // Kernel image lives at 0x100000 and the identity map covers 4 GiB.
    // Stack and heap addresses are in [PMM_BASE..PMM_LIMIT) (4 MiB..1 GiB),
    // so we treat anything inside the kernel image's typical range as
    // a code candidate. This is heuristic — false positives are fine,
    // they just give the user one extra address to look at.
    return a >= 0x100000ULL && a < 0x40000000ULL;
}

static int addr_is_mapped(uint64_t a) {
    // Stage2 identity-maps the first 4 GiB; that's everything the kernel
    // ever touches. Treat any sub-4-GiB address as readable.
    return a < 0x100000000ULL;
}

static void dump_backtrace(uint64_t rbp_start, uint64_t rsp) {
    emit("backtrace (RBP walk):");
    uint64_t rbp = rbp_start;
    int frames = 0;
    char line[80];
    for (int i = 0; i < 12; i++) {
        if (!addr_is_mapped(rbp) || rbp < 0x100000ULL) break;
        uint64_t saved_rbp = ((uint64_t *)(uintptr_t)rbp)[0];
        uint64_t ret_addr  = ((uint64_t *)(uintptr_t)rbp)[1];
        if (ret_addr == 0) break;
        ksnprintf(line, sizeof(line), "  #%d  rip=%p", i, (void *)ret_addr);
        emit(line);
        frames++;
        if (saved_rbp <= rbp) break;   // stop on cycle / underflow
        rbp = saved_rbp;
    }
    if (frames == 0) {
        emit("backtrace: RBP unwind unavailable; top of RSP:");
        uint64_t *sp = (uint64_t *)(uintptr_t)rsp;
        for (int i = 0; i < 16; i++) {
            if (!addr_is_mapped((uint64_t)(uintptr_t)&sp[i])) break;
            uint64_t v = sp[i];
            const char *tag = looks_like_code_addr(v) ? "  <- code?" : "";
            ksnprintf(line, sizeof(line), "  rsp+%02x  %p%s",
                      i * 8, (void *)v, tag);
            emit(line);
        }
    }
}

static void dump_at_rip(uint64_t rip) {
    if (!addr_is_mapped(rip)) {
        emit("RIP not mapped — skipping byte dump");
        return;
    }
    char line[80];
    const uint8_t *p = (const uint8_t *)(uintptr_t)rip;
    ksnprintf(line, sizeof(line),
              "bytes @ RIP: %02x %02x %02x %02x %02x %02x %02x %02x "
              "%02x %02x %02x %02x %02x %02x %02x %02x",
              p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7],
              p[8], p[9], p[10], p[11], p[12], p[13], p[14], p[15]);
    emit(line);
}

// ----------------------------------------------------------------------
// Direct keyboard polling for Ctrl+Alt+Del. We can't use the kernel kbd
// driver here — it relies on IRQs which are off, and the ring buffer
// may have been corrupted by whatever caused the panic.
// ----------------------------------------------------------------------
static void wait_for_ctrl_alt_del(void) {
    int ctrl = 0, alt = 0;
    int e0 = 0;
    for (;;) {
        // Spin reading scancodes. Status port bit 0 = output buffer full.
        if (!(inb(0x64) & 1)) { __asm__ __volatile__("pause"); continue; }
        uint8_t sc = inb(0x60);
        if (sc == 0xE0) { e0 = 1; continue; }
        int release = (sc & 0x80) != 0;
        uint8_t base = sc & 0x7F;
        if (e0) {
            e0 = 0;
            // Extended Delete is E0 53.
            if (base == 0x53 && !release && ctrl && alt) {
                power_reboot();
            }
            continue;
        }
        if (base == 0x1D)      ctrl = !release;     // either Ctrl
        else if (base == 0x38) alt  = !release;     // either Alt
        else if (base == 0x53 && !release && ctrl && alt) {
            // Numpad Del also works.
            power_reboot();
        }
    }
}

// ----------------------------------------------------------------------
// Common rendering core. Called by both panic_at and panic_from_exception
// after the registers have been collected into a panic_regs view.
// ----------------------------------------------------------------------
typedef struct {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rip;
    uint64_t rflags;
    uint64_t rsp;
    uint16_t cs, ss;
    uint64_t error_code;
    int      from_exception;
    uint64_t vector;
} panic_regs_t;

static void render_dump(const panic_regs_t *r,
                        const char *file, int line, const char *msg) {
    cli();
    int me = cpu_id() + 1, first = 0;
    if (!__atomic_compare_exchange_n(&g_panicking, &first, me, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
        if (first == me) {
            panic_serial_str("\n*** and a second panic while reporting it: ");
            panic_serial_str(msg ? msg : "(no message)");
            panic_serial_str(" ***\n");
        }
        for (;;) hlt();                 // another core reports (interrupts are off)
    }
#ifdef SERVER_BUILD
    extern void smp_stop_others(void);
    smp_stop_others();
#endif
    panic_serial_str("\n*** KERNEL PANIC: ");
    panic_serial_str(msg ? msg : "(no message)");
    panic_serial_str(" ***\n");
    kprintf("\n*** KERNEL PANIC: %s ***\n", msg);
    screen_clear();

    char b[160];
    ksnprintf(b, sizeof(b), "*** KERNEL PANIC ***  %s", msg ? msg : "(no message)");
    emit(b);
    if (file) {
        ksnprintf(b, sizeof(b), "at %s:%d", file, line);
        emit(b);
    }
    if (r->from_exception) {
        ksnprintf(b, sizeof(b), "exception vector=%lu  error_code=0x%lx",
                  (unsigned long)r->vector, (unsigned long)r->error_code);
        emit(b);
    }
    emit("");

    ksnprintf(b, sizeof(b), "RAX=%p  RBX=%p  RCX=%p",
              (void *)r->rax, (void *)r->rbx, (void *)r->rcx);
    emit(b);
    ksnprintf(b, sizeof(b), "RDX=%p  RSI=%p  RDI=%p",
              (void *)r->rdx, (void *)r->rsi, (void *)r->rdi);
    emit(b);
    ksnprintf(b, sizeof(b), "RBP=%p  RSP=%p  RIP=%p",
              (void *)r->rbp, (void *)r->rsp, (void *)r->rip);
    emit(b);
    ksnprintf(b, sizeof(b), "R8 =%p  R9 =%p  R10=%p",
              (void *)r->r8, (void *)r->r9, (void *)r->r10);
    emit(b);
    ksnprintf(b, sizeof(b), "R11=%p  R12=%p  R13=%p",
              (void *)r->r11, (void *)r->r12, (void *)r->r13);
    emit(b);
    ksnprintf(b, sizeof(b), "R14=%p  R15=%p  RFLAGS=%p",
              (void *)r->r14, (void *)r->r15, (void *)r->rflags);
    emit(b);
    ksnprintf(b, sizeof(b),
              "CS=0x%x  SS=0x%x  CR0=%p  CR2=%p  CR3=%p  CR4=%p",
              r->cs, r->ss,
              (void *)read_cr0(), (void *)read_cr2(),
              (void *)read_cr3(), (void *)read_cr4());
    emit(b);
    emit("");

    dump_at_rip(r->rip);
    emit("");
    dump_backtrace(r->rbp, r->rsp);
    emit("");
    emit("system halted - press Ctrl+Alt+Del to reboot");

    wait_for_ctrl_alt_del();
    for (;;) hlt();
}

// ----------------------------------------------------------------------
// Public entry points.
// ----------------------------------------------------------------------
void panic_from_exception(const isr_frame_t *f, const char *file,
                          int line, const char *msg) {
    panic_regs_t r;
    r.rax = f->rax; r.rbx = f->rbx; r.rcx = f->rcx; r.rdx = f->rdx;
    r.rsi = f->rsi; r.rdi = f->rdi; r.rbp = f->rbp;
    r.r8 = f->r8; r.r9 = f->r9; r.r10 = f->r10; r.r11 = f->r11;
    r.r12 = f->r12; r.r13 = f->r13; r.r14 = f->r14; r.r15 = f->r15;
    r.rip = f->rip; r.rflags = f->rflags; r.rsp = f->rsp;
    r.cs = (uint16_t)f->cs; r.ss = (uint16_t)f->ss;
    r.error_code = f->error;
    r.from_exception = 1;
    r.vector = f->vector;
    render_dump(&r, file, line, msg);
    __builtin_unreachable();
}

void panic_at(const char *file, int line, const char *msg) {
    panic_regs_t r;
    // Capture live regs. We snapshot the GP registers via inline asm;
    // RIP is set to the address of `here` (close enough — points just
    // past the asm block). RFLAGS via pushfq.
    register uint64_t rip;
    __asm__ __volatile__(
        "leaq 1f(%%rip), %0\n\t"
        "1:" : "=r"(rip));
    uint64_t rflags;
    __asm__ __volatile__("pushfq; popq %0" : "=r"(rflags));
    uint64_t rsp_v, rbp_v;
    __asm__ __volatile__("mov %%rsp, %0" : "=r"(rsp_v));
    __asm__ __volatile__("mov %%rbp, %0" : "=r"(rbp_v));
    __asm__ __volatile__("mov %%rax, %0" : "=m"(r.rax));
    __asm__ __volatile__("mov %%rbx, %0" : "=m"(r.rbx));
    __asm__ __volatile__("mov %%rcx, %0" : "=m"(r.rcx));
    __asm__ __volatile__("mov %%rdx, %0" : "=m"(r.rdx));
    __asm__ __volatile__("mov %%rsi, %0" : "=m"(r.rsi));
    __asm__ __volatile__("mov %%rdi, %0" : "=m"(r.rdi));
    __asm__ __volatile__("mov %%r8,  %0" : "=m"(r.r8));
    __asm__ __volatile__("mov %%r9,  %0" : "=m"(r.r9));
    __asm__ __volatile__("mov %%r10, %0" : "=m"(r.r10));
    __asm__ __volatile__("mov %%r11, %0" : "=m"(r.r11));
    __asm__ __volatile__("mov %%r12, %0" : "=m"(r.r12));
    __asm__ __volatile__("mov %%r13, %0" : "=m"(r.r13));
    __asm__ __volatile__("mov %%r14, %0" : "=m"(r.r14));
    __asm__ __volatile__("mov %%r15, %0" : "=m"(r.r15));
    r.rsp = rsp_v;
    r.rbp = rbp_v;
    r.rip = rip;
    r.rflags = rflags;
    r.cs = read_cs();
    r.ss = read_ss();
    r.error_code = 0;
    r.from_exception = 0;
    r.vector = 0;
    render_dump(&r, file, line, msg);
    __builtin_unreachable();
}
