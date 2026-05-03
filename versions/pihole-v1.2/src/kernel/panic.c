// SmolOS — kernel panic.
//
// v1.2: panic emits its message to COM1 directly, byte-by-byte, before
// touching kprintf or gfx. If the panic was caused by something inside
// the printf/gfx path (a corrupted buffer, a broken framebuffer mapping,
// a smashed function pointer table) the operator still sees the cause
// on the serial console.

#include "kernel.h"
#include "io.h"

extern void kprintf(const char *, ...);
extern uint32_t gfx_w(void);
extern uint32_t gfx_h(void);
extern void gfx_fill(int, int, int, int, color_t);
extern void gfx_text(int, int, const char *, color_t, color_t, int);

#define PANIC_COM1 0x3F8

static void panic_serial_putc(char c) {
    // Direct, no buffering, no FIFO assumptions. We're about to halt;
    // a slightly-redundant TX wait is the right trade.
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

void panic(const char *msg) {
    cli();
    // 1) Direct serial first — independent of kprintf state.
    panic_serial_str("\n*** KERNEL PANIC: ");
    panic_serial_str(msg ? msg : "(no message)");
    panic_serial_str(" ***\n");

    // 2) Then the rich kprintf path; if it survives we get richer logs.
    kprintf("\n*** KERNEL PANIC: %s ***\n", msg);

    // 3) v1.0: aubergine "purple screen of death" rather than the Win98 BSOD.
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (W && H) {
        gfx_fill(0, 0, W, H, COL_AUBERGINE);
        gfx_fill(0, 0, W, 8, COL_UBUNTU_ORANGE);
        gfx_fill(0, H - 8, W, 8, COL_UBUNTU_ORANGE);
        gfx_text(40, 40, "SmolOS - kernel panic", COL_WHITE, COL_AUBERGINE, 3);
        gfx_text(40, 110, msg, COL_WHITE, COL_AUBERGINE, 2);
        gfx_text(40, H - 60,
            "System halted. Power-cycle to reboot.", COL_COOL_GREY, COL_AUBERGINE, 1);
    }
    for (;;) hlt();
}
