// SmolOS — the system log ring (v5.5).
//
// Everything the kernel and the programs print to the serial log
// (kprintf, and a program's stdout through SYS_WRITE) is also kept in a
// 64 KiB ring in memory, one line per message, each line starting with
// the PIT tick count when it began and a tab. SYS_KLOG reads whole lines
// from it (Administrators only: the log names accounts and files); the
// web admin's Log Center shows them and keeps a copy on the disk, the
// Terminal's "log" command prints them.
//
// What a program writes cannot pass for the kernel's own lines: control
// characters but tab show as '?', a line another writer began is ended
// before the next writer's text, a program an account started has
// "[app <name>]" in front of each of its lines, and no line is longer
// than KLOG_LINE bytes (a reader takes whole lines). tools/test_klog.c
// checks all of that on the host.
//
// v5.6: any core may write to it: a spinlock (interrupts off while held)
// guards the ring. After a panic it is written without the lock (the
// panic may have come from inside it), and so is a line from an
// exception that came while this core held the lock (it would wait for
// itself forever): best effort, as before v5.6.
#include "kernel.h"
#include "io.h"
#include "spinlock.h"

#define KLOG_SIZE (64 * 1024)
#define KLOG_LINE 1000                       // a longer line goes on in a new one (readers take whole lines)
static char     g_klog[KLOG_SIZE];
static uint64_t g_klog_head;                 // bytes ever written; the next byte goes to head % size
static int      g_klog_bol = 1;              // the next byte starts a line
static int      g_klog_owner;                // v5.5: who writes the line in progress (0 the kernel, else a pid)
static uint32_t g_klog_col;                  // its length so far
static spinlock_t g_klog_lock = SPINLOCK_INIT("klog");
extern volatile int g_panicking;             // panic.c

// write without the lock: a panic, or this core holds it already (an
// exception inside the locked part)
static int klog_unlocked(void) {
    return g_panicking || __atomic_load_n(&g_klog_lock.cpu, __ATOMIC_RELAXED) == SPIN_CPU();
}

static void klog_put(char c) { g_klog[g_klog_head % KLOG_SIZE] = c; g_klog_head++; }

// One byte (interrupts off). v5.5: a line another writer began is ended
// first, so a program cannot run its text into a kernel line (or leave a
// line open for the kernel's text to end up in); control characters but
// tab are kept out (the "log" command shows the log on a terminal); a
// program an account started has "[app <name>]" in front of each line,
// so its text cannot pass for the kernel's or a service's.
static void klog_byte(int owner, const char *tag, char c) {
    if (c == '\r') return;
    if (((unsigned char)c < 0x20 && c != '\n' && c != '\t') || c == 0x7F) c = '?';
    if (!g_klog_bol && owner != g_klog_owner) { klog_put('\n'); g_klog_bol = 1; }
    if (g_klog_bol) {
        char d[24]; int n = 0;
        uint64_t t = pit_ticks();
        do { d[n++] = (char)('0' + t % 10); t /= 10; } while (t && n < 20);
        while (n) klog_put(d[--n]);
        klog_put('\t');
        if (tag) {
            klog_put('['); klog_put('a'); klog_put('p'); klog_put('p'); klog_put(' ');
            for (int i = 0; tag[i] && i < 14; i++) klog_put(tag[i]);
            klog_put(']'); klog_put(' ');
        }
        g_klog_bol = 0; g_klog_owner = owner; g_klog_col = 0;
    }
    klog_put(c);
    if (c == '\n') g_klog_bol = 1;
    else if (++g_klog_col >= KLOG_LINE) { klog_put('\n'); g_klog_bol = 1; }
}

void klog_putc(char c) {
    if (klog_unlocked()) { klog_byte(0, 0, c); return; }
    uint64_t fl = spin_lock_irqsave(&g_klog_lock);
    klog_byte(0, 0, c);
    spin_unlock_irqrestore(&g_klog_lock, fl);
}

// v5.6: a piece of the kernel's own text (kprintf) in one go: what
// another core writes at the same time goes before or after it
void klog_write(const char *s, int n) {
    if (klog_unlocked()) { for (int i = 0; i < n; i++) klog_byte(0, 0, s[i]); return; }
    uint64_t fl = spin_lock_irqsave(&g_klog_lock);
    for (int i = 0; i < n; i++) klog_byte(0, 0, s[i]);
    spin_unlock_irqrestore(&g_klog_lock, fl);
}

// v5.5: a program's SYS_WRITE (tag: its name when an account started it,
// 0 for the system's own services, whose lines carry their own [name])
void klog_prog(int pid, const char *tag, const char *s, uint64_t n) {
    uint64_t fl = spin_lock_irqsave(&g_klog_lock);
    for (uint64_t i = 0; i < n; i++) klog_byte(pid, tag, s[i]);
    spin_unlock_irqrestore(&g_klog_lock, fl);
}

// Whole lines from *pos on (at most cap bytes); *pos moves past them.
// A position older than the ring starts at the oldest whole line.
int64_t klog_read(uint64_t *pos, char *out, uint64_t cap) {
    if (!cap) return 0;
    uint64_t fl = spin_lock_irqsave(&g_klog_lock);
    uint64_t head = g_klog_head, p = *pos;
    uint64_t oldest = head > KLOG_SIZE ? head - KLOG_SIZE : 0;
    if (p > head) p = head;                               // a position from before a restart
    if (p < oldest) {
        p = oldest;
        while (p < head && g_klog[p % KLOG_SIZE] != '\n') p++;   // skip the cut line
        if (p < head) p++;
    }
    uint64_t n = head - p;
    if (n > cap) n = cap;
    uint64_t whole = 0;
    for (uint64_t i = 0; i < n; i++) {
        char c = g_klog[(p + i) % KLOG_SIZE];
        out[i] = c;
        if (c == '\n') whole = i + 1;
    }
    if (!whole && n == cap) whole = n;                    // a line longer than the reader's buffer: move on anyway
    *pos = p + whole;
    spin_unlock_irqrestore(&g_klog_lock, fl);
    return (int64_t)whole;
}
