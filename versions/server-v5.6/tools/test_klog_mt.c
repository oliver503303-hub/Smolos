// Host test of the kernel log (src/kernel/klog.c) written from many cores
// at once (v5.6). Eight threads play eight cores: each writes numbered
// lines through klog_write (what kprintf does), each in one piece;
// two of them also write as programs
// (klog_prog); a ninth thread reads the ring all the time (klog_read, as
// the Log Center does; it may fall behind the 64 KiB ring and skip
// lines, as a reader can). Checked: every line read is whole and one
// writer's (never two cores' text mixed in a line), each writer's lines
// come in order, and ThreadSanitizer sees no data race.
//
//   gcc -O1 -g -fsanitize=thread -pthread -Iinclude -Isrc/kernel tools/test_klog_mt.c -o build/test_klog_mt
//   build/test_klog_mt
//
// Not part of the kernel build.
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define SMOLOS_IO_H
static inline uint64_t irq_save_cli(void) { return 0; }
static inline void irq_restore(uint64_t flags) { (void)flags; }
uint64_t pit_ticks(void) { return 77; }
static __thread int t_core;
#define SPINLOCK_HOST
#define SPIN_CPU() t_core
#define SPIN_NOW() pit_ticks()
#define SPIN_HZ    100u
#include <sched.h>
static void host_yield(void) { sched_yield(); }
#define SPIN_RELAX() host_yield()       // more threads than host CPUs: let the lock's holder run
static void spin_report(const char *what, const char *name, int cpu, const char *where, uint64_t since) {
    (void)since;
    fprintf(stderr, "FAIL spinlock %s: %s (core %d, taken at %s)\n", name, what, cpu, where ? where : "?");
    exit(1);
}
volatile int g_panicking;

#define sched_yield kernel_sched_yield     // kernel.h declares the kernel's own
#include "../src/kernel/klog.c"
#undef sched_yield

#define CORES  8
#define LINES  4000

static int passed, failed;
static void check(int cond, const char *what) {
    if (cond) { passed++; printf("  ok   %s\n", what); }
    else { failed++; printf("  FAIL %s\n", what); }
}

static volatile int g_writing = CORES;
static long g_bad, g_lines_read, g_order_bad;
static long g_last[CORES];

// one line read: "77\t" then either "core C line N xxxx...\n" (kernel text)
// or "[app progC] prog C line N\n"
static void check_line(const char *l, int len) {
    int c, n, k = 0;
    if (len < 4 || strncmp(l, "77\t", 3)) { g_bad++; return; }
    l += 3; len -= 3;
    char tmp[1100];
    if (len >= (int)sizeof(tmp)) { g_bad++; return; }
    memcpy(tmp, l, (size_t)len); tmp[len] = 0;
    if (sscanf(tmp, "core %d line %d %n", &c, &n, &k) == 2 && k > 0 && c >= 0 && c < CORES) {
        // the filler is the core's letter, as many as the line number says
        int want = 10 + n % 50;
        const char *f = tmp + k;
        int i = 0;
        while (f[i] == 'a' + c) i++;
        if (i != want || f[i] != 0) { g_bad++; return; }
        if (n <= g_last[c]) g_order_bad++;
        g_last[c] = n;
        g_lines_read++;
        return;
    }
    if (sscanf(tmp, "[app prog%d] prog %d line %d%n", &c, &k, &n, &k) >= 3 && k == (int)strlen(tmp)) { g_lines_read++; return; }
    g_bad++;
}

static uint64_t g_pos;
static char g_rbuf[70000];
static void read_some(void) {
    int64_t n = klog_read(&g_pos, g_rbuf, sizeof(g_rbuf));
    int64_t s = 0;
    for (int64_t i = 0; i < n; i++) {
        if (g_rbuf[i] == '\n') { check_line(g_rbuf + s, (int)(i - s)); s = i + 1; }
    }
}

static void *reader(void *arg) {
    (void)arg;
    t_core = CORES;
    while (__atomic_load_n(&g_writing, __ATOMIC_ACQUIRE) > 0) read_some();
    read_some();
    return 0;
}

static void *writer(void *arg) {
    int c = (int)(long)arg;
    t_core = c;
    char line[200];
    for (int n = 1; n <= LINES; n++) {
        int len = snprintf(line, sizeof(line), "core %d line %d ", c, n);
        int fill = 10 + n % 50;
        for (int i = 0; i < fill; i++) line[len++] = (char)('a' + c);
        line[len++] = '\n';
        klog_write(line, len);                             // kprintf writes each line whole
        if (c < 2 && n % 10 == 0) {
            char p[80];
            int pl = snprintf(p, sizeof(p), "prog %d line %d\n", c, n);
            char tag[16]; snprintf(tag, sizeof(tag), "prog%d", c & 7);
            klog_prog(100 + c, tag, p, (uint64_t)pl);
        }
    }
    __atomic_fetch_sub(&g_writing, 1, __ATOMIC_RELEASE);
    return 0;
}

int main(void) {
    printf("== the kernel log from %d cores at once (ThreadSanitizer)\n", CORES);
    for (int i = 0; i < CORES; i++) g_last[i] = 0;
    pthread_t w[CORES], r;
    pthread_create(&r, 0, reader, 0);
    for (long i = 0; i < CORES; i++) pthread_create(&w[i], 0, writer, (void *)i);
    for (int i = 0; i < CORES; i++) pthread_join(w[i], 0);
    pthread_join(r, 0);
    char b[160];
    snprintf(b, sizeof(b), "%ld lines read while %d cores wrote, none mixed or torn (%ld bad)", g_lines_read, CORES, g_bad);
    check(g_bad == 0 && g_lines_read > 0, b);
    check(g_order_bad == 0, "each core's lines came in the order it wrote them");
    check(g_klog_lock.cpu == -1 && g_klog_lock.next == g_klog_lock.serving, "the log's lock is free at the end");
    printf("test_klog_mt: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
