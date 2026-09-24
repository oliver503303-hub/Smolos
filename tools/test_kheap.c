// Host-side stress test for src/kernel/kheap.c.
//
// Builds the kernel heap on the host with a malloc-backed fake PMM and
// runs it under AddressSanitizer + UBSan: random alloc/free/realloc
// with pattern verification, then deliberate misuse (double free,
// overflow, foreign pointer, write after free) to prove each detector
// fires and the allocator keeps working afterwards. Every run ends with
// the heap empty and the per-class leak counters at zero. v5.6: every
// call lets go of the heap's spinlock on every path, takes frames with it
// held (kheap -> pmm) and gives a large block's frames back after it
// (tools/test_kheap_mt.c runs the heap from eight threads).
//
//   gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
//       -Isrc/kernel tools/test_kheap.c -o build/test_kheap
//   build/test_kheap [ops] [seed]
//
// Not part of the kernel build.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>

// ---- the spinlock (src/kernel/spinlock.h) on the host: one core ----
#define SPINLOCK_HOST
#define SPIN_CPU() 0
#define SPIN_NOW() 0
#define SPIN_HZ    100u
static void spin_report(const char *what, const char *name, int cpu, const char *where, uint64_t since) {
    (void)since;
    fprintf(stderr, "FAIL: spinlock '%s' %s (core %d, taken at %s)\n", name, what, cpu, where ? where : "?");
    exit(1);
}
#include "../src/kernel/spinlock.h"

// ---- fake PMM: every contiguous run is one aligned malloc ----
#define FAKE_RUNS 4096
static struct { void *base; uint64_t frames; } g_runs[FAKE_RUNS];
static uint64_t g_pmm_frames_out, g_pmm_peak;
static int g_pmm_fail_next;                   // simulate exhaustion

uint64_t pmm_alloc_contig(uint64_t n) {
    // the heap takes frames with its lock held (the order kheap -> pmm)
    if (spin_held_here() != 1) { fprintf(stderr, "FAIL: pmm_alloc_contig without the heap's lock\n"); exit(1); }
    if (g_pmm_fail_next) { g_pmm_fail_next = 0; return 0; }
    void *p = aligned_alloc(4096, n * 4096);
    if (!p) return 0;
    for (int i = 0; i < FAKE_RUNS; i++)
        if (!g_runs[i].base) {
            g_runs[i].base = p; g_runs[i].frames = n;
            g_pmm_frames_out += n;
            if (g_pmm_frames_out > g_pmm_peak) g_pmm_peak = g_pmm_frames_out;
            return (uint64_t)(uintptr_t)p;
        }
    free(p);
    return 0;
}
void pmm_free_contig(uint64_t pa, uint64_t n) {
    // a large block's frames go back after the heap's lock is let go
    if (spin_held_here() != 0) { fprintf(stderr, "FAIL: pmm_free_contig under the heap's lock\n"); exit(1); }
    for (int i = 0; i < FAKE_RUNS; i++)
        if (g_runs[i].base == (void *)(uintptr_t)pa) {
            if (g_runs[i].frames != n) { fprintf(stderr, "pmm_free_contig: wrong frame count\n"); abort(); }
            free(g_runs[i].base); g_runs[i].base = 0; g_pmm_frames_out -= n;
            return;
        }
    fprintf(stderr, "pmm_free_contig: unknown run %p\n", (void *)(uintptr_t)pa); abort();
}
int pmm_addr_in_range(uint64_t pa) {
    for (int i = 0; i < FAKE_RUNS; i++)
        if (g_runs[i].base && pa >= (uint64_t)(uintptr_t)g_runs[i].base &&
            pa < (uint64_t)(uintptr_t)g_runs[i].base + g_runs[i].frames * 4096) return 1;
    return 0;
}
static int g_quiet = 1;
static long g_log_lines;
void kprintf(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    g_log_lines++;
    if (!g_quiet) vprintf(fmt, ap);
    va_end(ap);
}
int ksnprintf(char *out, size_t cap, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(out, cap, fmt, ap);
    va_end(ap);
    return n < 0 ? 0 : (n >= (int)cap ? (int)cap - 1 : n);
}

#define HOST_TEST 1
#include "../src/kernel/kheap.c"

// every path lets go of the heap's lock
static int lock_free(void) { return spin_held_here() == 0 && g_kh_lock.cpu == -1 && g_kh_lock.next == g_kh_lock.serving; }

// ---- test helpers ----
static void die(const char *m) { fprintf(stderr, "FAIL: %s\n", m); exit(1); }
static void expect(int cond, const char *m) { if (!cond) die(m); }
static void fill(uint8_t *p, size_t n, uint32_t tag) { for (size_t i = 0; i < n; i++) p[i] = (uint8_t)(tag * 31 + i); }
static void verify(const uint8_t *p, size_t n, uint32_t tag) {
    for (size_t i = 0; i < n; i++)
        if (p[i] != (uint8_t)(tag * 31 + i)) { fprintf(stderr, "pattern mismatch at %zu of %zu\n", i, n); die("pattern"); }
}
static size_t rand_size(void) {
    switch (rand() % 8) {
        case 0: return 1 + rand() % 16;
        case 1: return 1 + rand() % 64;
        case 2: return 1 + rand() % 256;
        case 3: return 1 + rand() % 1024;
        case 4: return 1 + rand() % 4096;
        case 5: return 4000 + rand() % 200;          // straddles the small/large boundary
        case 6: return 1 + rand() % 65536;
        default: return 1 + rand() % (600 * 1024);   // Paint-sized
    }
}
static void line_sink(const char *s) { if (!g_quiet) printf("%s\n", s); }

int main(int argc, char **argv) {
    long ops = argc > 1 ? atol(argv[1]) : 300000;
    unsigned seed = argc > 2 ? (unsigned)atol(argv[2]) : 1;
    g_quiet = getenv("KHEAP_VERBOSE") == 0;
    srand(seed);
    kheap_init();

    // ---- 1. random alloc / free / realloc with pattern checks ----
    enum { SLOTS = 512 };
    static struct { uint8_t *p; size_t n; uint32_t tag; } slot[SLOTS];
    long allocs = 0, frees = 0, reallocs = 0;
    for (long it = 0; it < ops; it++) {
        int i = rand() % SLOTS;
        int op = rand() % 10;
        if (!slot[i].p) {
            size_t n = rand_size();
            uint8_t *p = (rand() & 1) ? kmalloc(n) : kzalloc(n);
            expect(p != 0, "alloc returned NULL");
            expect(((uintptr_t)p & 15) == 0, "alignment");
            for (size_t k = 0; k < n; k++) if (p[k]) die("not zero-filled");
            expect(ksize(p) == n, "ksize");
            slot[i].p = p; slot[i].n = n; slot[i].tag = (uint32_t)rand();
            fill(p, n, slot[i].tag);
            allocs++;
        } else if (op < 2) {
            verify(slot[i].p, slot[i].n, slot[i].tag);
            size_t n = rand_size();
            uint8_t *q = krealloc(slot[i].p, n);
            expect(q != 0, "realloc NULL");
            verify(q, n < slot[i].n ? n : slot[i].n, slot[i].tag);
            if (n > slot[i].n) for (size_t k = slot[i].n; k < n; k++) if (q[k]) die("realloc growth not zeroed");
            slot[i].p = q; slot[i].n = n; slot[i].tag = (uint32_t)rand();
            fill(q, n, slot[i].tag);
            reallocs++;
        } else {
            verify(slot[i].p, slot[i].n, slot[i].tag);
            kfree(slot[i].p);
            slot[i].p = 0;
            frees++;
        }
        if (it % 20000 == 0) expect(kheap_check(1) == 0, "kheap_check during stress");
        expect(lock_free(), "a call left the heap's lock held");
    }
    for (int i = 0; i < SLOTS; i++) if (slot[i].p) { verify(slot[i].p, slot[i].n, slot[i].tag); kfree(slot[i].p); slot[i].p = 0; frees++; }

    kheap_stats_t st;
    kheap_get_stats(&st);
    expect(st.live_blocks == 0, "live_blocks after drain");
    expect(st.live_payload_bytes == 0, "live_payload_bytes after drain");
    expect(st.large_blocks == 0 && st.large_bytes == 0, "large accounting after drain");
    expect(st.used_bytes == 0, "used_bytes after drain");
    expect(st.total_bytes == st.arena_bytes, "total == arenas after drain (large returned)");
    for (int c = 0; c < KHEAP_NCLS; c++) expect(st.cls[c].live == 0 && st.cls[c].live_bytes == 0, "class leak counter");
    expect(st.faults == 0, "faults during clean stress");
    expect(kheap_check(1) == 0, "kheap_check after drain");
    expect(g_pmm_frames_out * 4096 == st.arena_bytes, "fake PMM frames == arena bytes");
    printf("stress: %ld allocs, %ld frees, %ld reallocs; %lu arenas (%lu KiB), peak %lu KiB, pmm peak %lu KiB\n",
           allocs, frees, reallocs, (unsigned long)st.arenas, (unsigned long)(st.arena_bytes >> 10),
           (unsigned long)(st.peak_used_bytes >> 10), (unsigned long)(g_pmm_peak * 4));

    // ---- 2. Paint-style churn must not grow the heap ----
    {
        uint64_t before = st.total_bytes;
        for (int i = 0; i < 200; i++) {
            void *state = kzalloc(2000);
            void *canvas = kmalloc(576 * 1024);
            expect(state && canvas, "paint churn alloc");
            memset(canvas, 0xFF, 576 * 1024);
            kfree(canvas); kfree(state);
        }
        kheap_get_stats(&st);
        expect(st.total_bytes == before, "paint churn grew the heap");
        expect(st.live_blocks == 0, "paint churn leaked");
        printf("paint churn: 200 open/close, heap held %lu KiB before and after\n", (unsigned long)(before >> 10));
    }

    // ---- 3. every detector fires, and the heap survives ----
    uint64_t faults0 = st.faults;
    {
        // double free
        void *p = kmalloc(100);
        kfree(p);
        kfree(p);
        kheap_get_stats(&st);
        expect(st.faults_double_free == 1, "double free not detected");
        expect(st.live_blocks == 0, "double free changed accounting");

        // foreign pointers
        static uint8_t junk[64] __attribute__((aligned(16)));
        kfree(junk);
        kfree((void *)((uintptr_t)kmalloc(16) + 8));     // misaligned interior pointer (block leaks; fine)
        kheap_get_stats(&st);
        expect(st.faults_bad_ptr == 2, "foreign pointer not detected");

        // small overflow: caught on free, block quarantined
        uint8_t *q = kmalloc(40);
        q[40] = 0x11;
        kfree(q);
        kheap_get_stats(&st);
        expect(st.faults_overflow == 1, "small overflow not detected");
        expect(st.leaked_blocks == 1, "overflowed block not quarantined");
        expect(st.live_blocks == 1, "overflow accounting (only the interior-pointer block is live)");

        // large overflow (into the frame slack): caught, frames returned
        uint64_t held = st.total_bytes;
        uint8_t *L = kmalloc(10000);
        L[10000] = 0x22;
        kfree(L);
        kheap_get_stats(&st);
        expect(st.faults_overflow == 2, "large overflow not detected");
        expect(st.total_bytes == held, "large block not returned after overflow");

        // overflow on a live block found by the walker
        uint8_t *r = kmalloc(100);
        r[103] = 0x33;
        expect(kheap_check(1) == 1, "walker missed live overflow");
        r[103] = 0;            // caller fixes nothing in real life; here restore so free is clean
        kh_hdr_t *rh = (kh_hdr_t *)(r - 32);
        kh_put_trailer(rh);
        kfree(r);

        // write after free: caught by the walker, block re-poisoned
        uint8_t *u = kmalloc(200);
        kfree(u);
        u[50] = 0x44;
        expect(kheap_check(0) == 1, "walker missed write after free");
        expect(kheap_check(1) == 0, "walker did not re-poison");

        // free-list corruption: scribble a freed block's header, then allocate that class
        uint8_t *f1 = kmalloc(300); uint8_t *f2 = kmalloc(300);
        kfree(f1); kfree(f2);                    // list: f2 -> f1
        memset(f2 - 32, 0x5A, 32);               // wreck f2's header
        uint8_t *g = kmalloc(300);               // must not hand out f2
        expect(g != 0 && g != f2 && g != f1, "corrupt free list reused");
        kheap_get_stats(&st);
        expect(st.faults_freelist == 1, "free-list corruption not detected");
        kfree(g);

        // OOM path: allocator returns NULL and keeps going
        g_pmm_fail_next = 1;
        void *big = kmalloc(1 << 20);
        expect(big == 0, "OOM should return NULL");
        big = kmalloc(1 << 20);
        expect(big != 0, "allocator dead after OOM");
        kfree(big);

        // zero / oversize / NULL
        expect(kmalloc(0) == 0, "kmalloc(0)");
        expect(kmalloc((size_t)1 << 40) == 0, "absurd size");
        kfree(0);
        expect(ksize(0) == 0 && ksize(junk) == 0, "ksize on bad input");
        void *rn = krealloc(0, 10); expect(rn != 0, "realloc(NULL) acts as malloc"); kfree(rn);
        void *z = kmalloc(10); expect(krealloc(z, 0) == 0, "realloc(p,0) frees");
    }
    expect(lock_free(), "a fault or out-of-memory path left the heap's lock held");
    kheap_get_stats(&st);
    printf("detectors: %lu faults raised on purpose (bad ptr %lu, double %lu, overflow %lu, list %lu, check %lu)\n",
           (unsigned long)(st.faults - faults0), (unsigned long)st.faults_bad_ptr,
           (unsigned long)st.faults_double_free, (unsigned long)st.faults_overflow,
           (unsigned long)st.faults_freelist, (unsigned long)st.faults_check);

    // ---- 4. still healthy: another short stress on the damaged heap ----
    for (int it = 0; it < 20000; it++) {
        int i = rand() % SLOTS;
        if (!slot[i].p) { size_t n = rand_size(); slot[i].p = kmalloc(n); expect(slot[i].p != 0, "post-fault alloc"); slot[i].n = n; slot[i].tag = (uint32_t)rand(); fill(slot[i].p, n, slot[i].tag); }
        else { verify(slot[i].p, slot[i].n, slot[i].tag); kfree(slot[i].p); slot[i].p = 0; }
    }
    for (int i = 0; i < SLOTS; i++) if (slot[i].p) { verify(slot[i].p, slot[i].n, slot[i].tag); kfree(slot[i].p); slot[i].p = 0; }
    uint64_t f_before = st.faults;
    kheap_get_stats(&st);
    // the one interior-pointer block, the quarantined block and the corrupted list block are expected leftovers
    expect(st.live_blocks == 1, "post-fault stress leaked (expected exactly the interior-pointer block)");
    expect(st.faults == f_before, "post-fault stress raised new faults");
    kheap_dump(line_sink, KHEAP_DUMP_ALL);
    expect(lock_free(), "the heap's lock is free at the end");
    printf("test_kheap: OK (%ld log lines)\n", g_log_lines);
    return 0;
}
