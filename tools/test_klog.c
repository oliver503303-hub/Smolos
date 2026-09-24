// Host-side check of src/kernel/klog.c, the system log ring (v5.5).
//
// The Log Center and the Terminal's "log" command show this ring, and a
// line that starts with "[auth]" reads as a sign-in event. This compiles
// the real klog.c on the host and checks that what a program writes
// (klog_prog, SYS_WRITE) cannot pass for the kernel's own lines:
//
//   - a line break in a program's text starts a line that is still the
//     program's ("[app <name>] ..."), never a bare "[auth] ..." line;
//   - a line another writer began is ended before the next writer's
//     text, both ways (a program cannot leave a line open for the
//     kernel's text to end up in, nor write into a kernel line);
//   - control characters (ESC, CR, ...) are kept out, tab stays;
//   - no line is longer than 1000 bytes, so a reader always finds a
//     whole line (before v5.5 a 33 KiB line stalled the Log Center);
//   - a reader whose buffer holds less than a line still moves on;
//   - the system's own services (tag 0) keep their "[name]" lines;
//   - random writes from several writers keep every line well formed
//     (ticks, tab, text) under AddressSanitizer + UBSan.
//
//   gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude -Isrc/kernel tools/test_klog.c -o build/test_klog
//   build/test_klog
//
// Not part of the kernel build.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

// ---- stubs for the kernel symbols klog.c needs (no cli on the host) ----
#define SMOLOS_IO_H
static inline uint64_t irq_save_cli(void) { return 0; }
static inline void irq_restore(uint64_t flags) { (void)flags; }
static uint64_t g_ticks = 4242;
uint64_t pit_ticks(void) { return g_ticks; }
// v5.6: the ring's spinlock, in its host mode (one "core")
#define SPINLOCK_HOST
#define SPIN_CPU() 0
#define SPIN_NOW() pit_ticks()
#define SPIN_HZ    100u
static void spin_report(const char *what, const char *name, int cpu, const char *where, uint64_t since) {
    (void)since;
    fprintf(stderr, "FAIL spinlock %s: %s (core %d, taken at %s)\n", name, what, cpu, where ? where : "?");
    exit(1);
}
volatile int g_panicking;

#include "../src/kernel/klog.c"

static int passed, failed;
static void check(int cond, const char *what, const char *detail) {
    if (cond) { passed++; printf("  ok   %s\n", what); }
    else { failed++; printf("  FAIL %s%s%s\n", what, detail ? "  -- " : "", detail ? detail : ""); }
}

// everything written since *pos, as whole lines (reads in rounds like the Log Center)
static char g_out[200000];
static size_t read_all(uint64_t *pos, uint64_t cap) {
    static char buf[70000];
    size_t n = 0;
    for (int i = 0; i < 1000; i++) {
        int64_t r = klog_read(pos, buf, cap);
        if (r <= 0) break;
        if (n + (size_t)r >= sizeof(g_out)) break;
        memcpy(g_out + n, buf, (size_t)r);
        n += (size_t)r;
    }
    g_out[n] = 0;
    return n;
}
static void kput(const char *s) { while (*s) klog_putc(*s++); }
static void prog(int pid, const char *tag, const char *s) { klog_prog(pid, tag, s, strlen(s)); }

// every line: digits, a tab, then text without control characters but tab
static int well_formed(const char *text, char *why, size_t cap) {
    const char *p = text;
    int line = 0;
    while (*p) {
        line++;
        const char *nl = strchr(p, '\n');
        if (!nl) { snprintf(why, cap, "line %d has no end", line); return 0; }
        const char *q = p;
        if (!(*q >= '0' && *q <= '9')) { snprintf(why, cap, "line %d does not start with ticks: %.40s", line, p); return 0; }
        while (*q >= '0' && *q <= '9') q++;
        if (*q != '\t') { snprintf(why, cap, "line %d: no tab after the ticks", line); return 0; }
        if (nl - q - 1 > 1000 + 22) { snprintf(why, cap, "line %d is %ld bytes long", line, (long)(nl - q - 1)); return 0; }
        for (const char *c = q + 1; c < nl; c++)
            if (((unsigned char)*c < 0x20 && *c != '\t') || *c == 0x7F) { snprintf(why, cap, "line %d holds control byte 0x%02x", line, (unsigned char)*c); return 0; }
        p = nl + 1;
    }
    return 1;
}
// is there a line whose text (after "ticks\t") starts with `start`?
static int has_line(const char *text, const char *start) {
    for (const char *p = text; *p; ) {
        const char *tab = strchr(p, '\t');
        const char *nl = strchr(p, '\n');
        if (!nl) break;
        if (tab && tab < nl && !strncmp(tab + 1, start, strlen(start))) return 1;
        p = nl + 1;
    }
    return 0;
}

int main(void) {
    char why[200];
    uint64_t pos = 0;

    printf("== a program cannot write a kernel line\n");
    kput("[boot] the kernel starts\n");
    prog(7, "notepad", "hello\n[auth] sshd: network login for 'admin' accepted\n");
    read_all(&pos, 32767);
    check(has_line(g_out, "[boot] the kernel starts"), "the kernel's line is there", g_out);
    check(has_line(g_out, "[app notepad] hello"), "the program's line has its name in front", g_out);
    check(has_line(g_out, "[app notepad] [auth] sshd: network login"), "its second line too", g_out);
    check(!has_line(g_out, "[auth]"), "no line starts with [auth]", g_out);

    printf("== a line another writer began is ended first\n");
    prog(7, "notepad", "no line break here: ");
    kput("[auth] webadmind: wrong user name or password ('x')\n");
    read_all(&pos, 32767);
    check(has_line(g_out, "[app notepad] no line break here: ") && has_line(g_out, "[auth] webadmind: wrong user name"),
          "the kernel's line starts on a line of its own (the program cannot hide it in its line)", g_out);
    kput("[acc] access denied: user 1001 may not ");
    prog(7, "notepad", "read /x\n[fake] y\n");
    kput("read /system/users.cfg\n");
    read_all(&pos, 32767);
    check(has_line(g_out, "[app notepad] read /x") && has_line(g_out, "[app notepad] [fake] y") && has_line(g_out, "read /system/users.cfg"),
          "a program cannot write into a kernel line", g_out);
    check(!has_line(g_out, "[fake]"), "and its [fake] line is marked as its own", g_out);
    prog(7, "notepad", "one ");
    prog(7, "notepad", "line\n");
    read_all(&pos, 32767);
    check(has_line(g_out, "[app notepad] one line"), "one writer's pieces stay one line", g_out);
    prog(8, "paint", "a");
    prog(9, "paint", "b\n");
    read_all(&pos, 32767);
    check(has_line(g_out, "[app paint] a") && has_line(g_out, "[app paint] b"), "two processes of one program: two lines", g_out);

    printf("== control characters\n");
    prog(7, "notepad", "esc \x1b[2J\x1b]0;title\x07 cr\rtab\tdel\x7f end\n");
    kput("[k] kernel \x1b[31mred\x1b[0m\n");
    read_all(&pos, 32767);
    check(well_formed(g_out, why, sizeof(why)), "no control bytes but tab in the log", why);
    check(has_line(g_out, "[app notepad] esc ?[2J?]0;title? crtab\tdel? end"), "ESC, BEL and DEL show as '?', CR is dropped, tab stays", g_out);
    check(has_line(g_out, "[k] kernel ?[31mred?[0m"), "the kernel's own text too", g_out);

    printf("== services keep their own [name]\n");
    prog(12, 0, "[webadmin] 'Oliver' signed in\n");
    read_all(&pos, 32767);
    check(has_line(g_out, "[webadmin] 'Oliver' signed in"), "a service's line as it wrote it", g_out);
    prog(7, "a-very-long-program-name", "x\n");
    read_all(&pos, 32767);
    check(has_line(g_out, "[app a-very-long-pr] x"), "a long program name is cut to 14 characters", g_out);

    printf("== long lines\n");
    {
        static char big[40000];
        memset(big, 'A', sizeof(big) - 1);
        big[sizeof(big) - 1] = 0;
        prog(7, "notepad", big);                         // 40 KB without a line break
        prog(7, "notepad", "\n");
        kput("[k] after the long line\n");
        size_t n = read_all(&pos, 32767);
        check(n > 40000 && well_formed(g_out, why, sizeof(why)), "a 40 KB line becomes lines of at most 1000 bytes", why);
        check(has_line(g_out, "[k] after the long line"), "the reader (32 KiB buffer) gets past it", g_out + (n > 200 ? n - 200 : 0));
        int apps = 0;
        for (const char *p = g_out; (p = strstr(p, "\t[app notepad] ")); p++) apps++;
        check(apps >= 40, "every piece is marked as the program's", 0);
        // a reader with a buffer smaller than a line still moves on
        uint64_t p2 = pos;
        prog(7, "notepad", "0123456789012345678901234567890123456789\n");
        char small[16];
        int64_t r = klog_read(&p2, small, sizeof(small));
        check(r == (int64_t)sizeof(small) && p2 == pos + sizeof(small), "a reader with a 16-byte buffer is not stuck", 0);
        read_all(&pos, 32767);
    }

    printf("== an old position\n");
    {
        uint64_t old = 0;                                // far behind: the ring wrapped
        for (int i = 0; i < 3000; i++) { char l[64]; snprintf(l, sizeof(l), "[k] line %d of filler text\n", i); kput(l); }
        size_t n = read_all(&old, 32767);
        check(n > 0 && n <= KLOG_SIZE && well_formed(g_out, why, sizeof(why)), "a reader that fell behind starts at a whole line", why);
        check(has_line(g_out, "[k] line 2999 of filler text"), "and reads up to the end", 0);
        pos = old;
    }

    printf("== random writers (ASan/UBSan)\n");
    {
        srand(99);
        uint64_t rp = pos;
        size_t total = 0;
        int ok_all = 1;
        for (int round = 0; round < 20000; round++) {
            char b[300];
            int len = rand() % 300;
            for (int i = 0; i < len; i++) b[i] = (char)(rand() % 6 == 0 ? "\n\t\r\x1b\x7f\x00"[rand() % 6] : 32 + rand() % 200);
            int who = rand() % 4;
            g_ticks += (uint64_t)(rand() % 3);
            if (who == 0) for (int i = 0; i < len; i++) klog_putc(b[i]);
            else klog_prog(who, who == 3 ? 0 : (who == 1 ? "notepad" : "paint"), b, (uint64_t)len);
            if (round % 50 == 0) {
                size_t n = read_all(&rp, 1 + rand() % 40000);
                total += n;
                // the reader may start in the middle of a line only after a cut; check what it got from the first whole line on
                const char *s = g_out;
                if (n && !(s[0] >= '0' && s[0] <= '9')) { const char *nl = strchr(s, '\n'); s = nl ? nl + 1 : s + n; }
                if (!well_formed(s, why, sizeof(why))) { ok_all = 0; break; }
            }
        }
        check(ok_all && total > 100000, "20000 random writes: every line well formed", why);
    }

    printf("test_klog: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
