// SmolOS — serial debug output (COM1, 38400-8N1).
//
// The wait-for-THRE loops in serial_putc are bounded. Some hypervisors
// (observed on Proxmox VE 9 + QEMU when no serial backend is attached
// to the VM) leave the COM1 line-status register reading 0x00, so the
// THRE bit never sets and an unbounded `while (!tx_ready())` would
// freeze the kernel before tcon_init ever clears the screen — the
// "stuck at 'entering long mode'" symptom. We give the UART a generous
// budget and then drop the byte if it still isn't ready; serial is a
// best-effort debug channel, not a correctness boundary.

#include "kernel.h"
#include "io.h"

#define COM1            0x3F8
#define TX_POLL_BUDGET  100000

void serial_init(void) {
    outb(COM1 + 1, 0x00);    // disable interrupts
    outb(COM1 + 3, 0x80);    // enable DLAB
    outb(COM1 + 0, 0x03);    // divisor low (38400)
    outb(COM1 + 1, 0x00);    // divisor high
    outb(COM1 + 3, 0x03);    // 8N1
    outb(COM1 + 2, 0xC7);    // FIFO, clear, 14 byte threshold
    outb(COM1 + 4, 0x0B);    // IRQs enabled, RTS/DSR set
}

static int tx_ready(void) {
    return inb(COM1 + 5) & 0x20;
}

static int tx_wait(void) {
    for (int i = 0; i < TX_POLL_BUDGET; i++) {
        if (tx_ready()) return 1;
    }
    return 0;
}

#ifndef PIHOLE_BUILD
extern void klog_putc(char c);              // v5.5: klog.c keeps the log in memory too
static volatile int g_quiet;                // v5.5: the serial console is in use (srv_serial.c)

// v5.5: while someone uses the serial console the log stays in memory
// only (the "log" command, Log Center), so it does not run through what
// they type
void serial_quiet(int on) { g_quiet = on; }
// the serial console's own output: straight to the port, not in the log
void serial_raw(const char *s, int n) {
    for (int i = 0; i < n; i++) if (tx_wait()) outb(COM1, (uint8_t)s[i]);
}
// a program's text (SYS_WRITE): the port only, as it goes to the log itself (klog_prog)
void serial_port_putc(char c) {
    if (g_quiet) return;
    if (c == '\n') {
        if (tx_wait()) outb(COM1, '\r');
    }
    if (tx_wait()) outb(COM1, (uint8_t)c);
}
// one received byte, -1 when there is none, -2 when no UART answers
int serial_rx(void) {
    uint8_t lsr = inb(COM1 + 5);
    if (lsr == 0xFF) return -2;
    if (!(lsr & 1)) return -1;
    return inb(COM1);
}
#endif

#ifndef SERVER_BUILD
static void port_putc(char c) {
    if (c == '\n') {
        if (tx_wait()) outb(COM1, '\r');
    }
    if (tx_wait()) outb(COM1, (uint8_t)c);
}
#endif

// v5.6: the port is written one piece at a time, so what two cores print
// at once does not mix within a line. Interrupts stay on while a core
// writes (the port can be slow: see tx_wait); an interrupt or a task
// switch on that core may print in between, as in v5.5. Another core
// waits a while, then writes anyway (the writer may have been ended).
static volatile int g_port_core = -1;
static int port_take(void) {
    int me = cpu_id();
    if (__atomic_load_n(&g_port_core, __ATOMIC_RELAXED) == me) return 0;   // this core already writes
    for (int i = 0; i < 2000000; i++) {
        int free_ = -1;
        if (__atomic_compare_exchange_n(&g_port_core, &free_, me, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 1;
        __asm__ __volatile__("pause");
    }
    __atomic_store_n(&g_port_core, me, __ATOMIC_RELAXED);                    // stuck: take it over
    return 1;
}
static void port_give(int took) {
    if (took) __atomic_store_n(&g_port_core, -1, __ATOMIC_RELEASE);
}

#ifndef PIHOLE_BUILD
extern void klog_write(const char *s, int n);
#endif

#ifdef SERVER_BUILD
// v5.6 Phase 7 (interrupts off): one byte out. A port that is not ready
// is waited for with interrupts as the caller had them (a missing port
// may keep it waiting: see tx_wait).
static void port_out(uint8_t c, uint64_t fl) {
    if (!tx_ready()) {
        irq_restore(fl);
        int ok = tx_wait();
        (void)irq_save_cli();
        if (!ok) return;
    }
    outb(COM1, c);
}
#endif

// v5.6: a piece of kprintf text: into the kernel log in one go, then out
// of the port
void serial_write(const char *s, int n) {
#ifndef PIHOLE_BUILD
    klog_write(s, n);
    if (g_quiet) return;
#endif
    int took = port_take();
#ifdef SERVER_BUILD
    // Phase 7: with interrupts off while the port takes each byte at once
    // (as a VM's does), so no task switch on this core puts another task's
    // text inside the piece (two log lines mixed on the serial port:
    // "listening on po[swap] off: ... rt 80"). A few hundred bytes to an
    // emulated port take well under a millisecond.
    uint64_t fl = irq_save_cli();
    for (int i = 0; i < n; i++) {
        if (s[i] == '\n') port_out('\r', fl);
        port_out((uint8_t)s[i], fl);
    }
    irq_restore(fl);
#else
    for (int i = 0; i < n; i++) port_putc(s[i]);
#endif
    port_give(took);
}

#ifdef SERVER_BUILD
// v5.6 Phase 7: a program's text (SYS_WRITE) out of the port in one piece
// too, the log has it already (klog_prog). Every program's system call
// runs on core 0, and a task switch there mixed two programs' lines
// ("listening on port 4[ssh43"). '\r' is left out, '\n' goes as "\r\n".
void serial_port_write(const char *s, int n) {
    if (g_quiet) return;
    int took = port_take();
    uint64_t fl = irq_save_cli();
    for (int i = 0; i < n; i++) {
        if (s[i] == '\r') continue;
        if (s[i] == '\n') port_out('\r', fl);
        port_out((uint8_t)s[i], fl);
    }
    irq_restore(fl);
    port_give(took);
}
#endif

void serial_putc(char c) {
    serial_write(&c, 1);
}

void serial_puts(const char *s) {
    while (*s) serial_putc(*s++);
}
