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

void serial_putc(char c) {
#ifndef PIHOLE_BUILD
    klog_putc(c);
    if (g_quiet) return;
#endif
    if (c == '\n') {
        if (tx_wait()) outb(COM1, '\r');
    }
    if (tx_wait()) outb(COM1, (uint8_t)c);
}

void serial_puts(const char *s) {
    while (*s) serial_putc(*s++);
}
