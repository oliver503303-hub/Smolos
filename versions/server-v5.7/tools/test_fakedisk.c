// SmolOS — tests of tools/fakedisk.c, the disk in memory for host tests of
// the kernel's disk code (v5.6 Phase 6), and what fat32.c asks of the disk
// today.
//
//   gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude -Isrc/kernel
//       tools/test_fakedisk.c tools/fakedisk.c -o build/test_fakedisk
//   build/test_fakedisk
//
// 1. The fake disk itself: reads, writes and flushes land and are logged
//    as ata.c sends them; the trace hash; a power cut at any command, with
//    a torn write; errors at a command, at a sector and at random.
// 2. fat32.c (the kernel's, unchanged) over it: the commands one 32 KiB
//    append and one 32 KiB read take with 512 B, 1 KiB and 4 KiB clusters
//    (the cost model in docs/SERVER_V56_PLAN.md, Phase 6).
// 3. A power cut at every command of a small fat32 workload (each write of
//    more than one sector also torn): the volume still mounts, every call
//    that had returned before the cut reads back whole, and the call under
//    way shows its old state or its new one. (The full check of the FAT
//    after a cut is Phase 6 step 2's test.)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <setjmp.h>
#include "fakedisk.h"

#include "../src/kernel/fat32.c"

void rtc_read(rtc_time_t *t) { memset(t, 0, sizeof(*t)); t->year = 2026; t->month = 9; t->day = 24; t->hour = 12; }
void kprintf(const char *fmt, ...) { (void)fmt; }
int ksnprintf(char *out, size_t cap, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(out, cap, fmt, ap);
    va_end(ap);
    return n < 0 ? 0 : (n >= (int)cap ? (int)cap - 1 : n);
}

static int g_pass, g_fail;
#define CHECK(cond, ...) do { if (cond) g_pass++; else { g_fail++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static jmp_buf g_jump;
static void cut_jump(void) { longjmp(g_jump, 1); }
static long g_hooked;
static void hook(long n, const fd_cmd_t *c) { (void)n; (void)c; g_hooked++; }

static void fill(uint8_t *b, size_t n, unsigned seed) { for (size_t i = 0; i < n; i++) b[i] = (uint8_t)(i * 7 + seed * 13 + 1); }

// ---------------------------------------------------------------- 1. the fake disk
static void test_disk(void) {
    uint8_t a[4 * 512], b[4 * 512], c[4 * 512];
    fd_init(64);
    CHECK(ata_present() && ata_total_sectors() == 64, "a new disk of 64 sectors");
    fill(a, sizeof(a), 1);
    CHECK(ata_write_sectors(10, 2, a) == 2, "a write of 2 sectors gives 2");
    CHECK(fd_count() == 2, "a write is two commands (got %ld)", fd_count());
    const fd_cmd_t *w = fd_cmd(0), *f = fd_cmd(1);
    CHECK(w && w->kind == FD_WRITE && w->lba == 10 && w->count == 2 && w->result == 2 && w->done == 2, "the write is logged");
    CHECK(fd_data(w) && !memcmp(fd_data(w), a, 1024), "with its data");
    CHECK(f && f->kind == FD_FLUSH && f->result == 0, "then a flush");
    CHECK(!memcmp(fd_media() + 10 * 512, a, 1024), "the data is on the disk");
    memset(b, 0, sizeof(b));
    CHECK(ata_read_sectors(10, 2, b) == 2 && !memcmp(a, b, 1024), "it reads back");
    CHECK(fd_count() == 3 && fd_cmd(2)->kind == FD_READ, "a read is one command");
    CHECK(ata_read_sectors(63, 2, b) == -1 && ata_write_sectors(64, 1, a) == -1 && ata_read_sectors(0, 0, b) == -1 &&
          ata_read_sectors(0, 256, b) == -1, "out of range or a bad count: refused");
    CHECK(fd_count() == 3, "a refused call sends no command");
    CHECK(ata_write_sectors_noflush(20, 1, a) == 1 && fd_cmd(3)->kind == FD_WRITE && fd_count() == 4, "a write alone");
    CHECK(ata_flush() == 0 && fd_cmd(4)->kind == FD_FLUSH, "a flush alone");
    CHECK(fd_count_kind(FD_WRITE) == 2 && fd_count_kind(FD_FLUSH) == 2 && fd_count_kind(FD_READ) == 1 && fd_sectors_kind(FD_WRITE) == 3,
          "counts by kind");

    // the trace: writes and flushes only, in order
    fd_init(64);
    ata_write_sectors(1, 1, a); ata_read_sectors(1, 1, b); ata_write_sectors(2, 1, a);
    uint64_t h1 = fd_trace_hash();
    fd_init(64);
    ata_write_sectors(1, 1, a); ata_write_sectors(2, 1, a);
    CHECK(fd_trace_hash() == h1, "reads do not change the trace");
    fd_init(64);
    ata_write_sectors(1, 1, a); a[5] ^= 1; ata_write_sectors(2, 1, a); a[5] ^= 1;
    CHECK(fd_trace_hash() != h1, "other data, another trace");
    fd_init(64);
    ata_write_sectors(2, 1, a); ata_write_sectors(1, 1, a);
    CHECK(fd_trace_hash() != h1, "another order, another trace");

    // a power cut, a 4-sector write torn after its first sector
    fd_init(64);
    fill(b, sizeof(b), 2); fill(c, sizeof(c), 3);
    ata_write_sectors(30, 4, b);                        // commands 0, 1
    g_hooked = 0;
    fd_on_command(hook);
    fd_cut_at(2, 1, cut_jump);
    volatile int back = 0;
    if (!setjmp(g_jump)) { ata_write_sectors(30, 4, c); back = 1; }
    fd_on_command(0);
    CHECK(!back && fd_cut_done(), "the cut jumped out of the write");
    CHECK(!memcmp(fd_media() + 30 * 512, c, 512) && !memcmp(fd_media() + 31 * 512, b + 512, 3 * 512), "only the first sector landed");
    CHECK(fd_cmd(2)->result == -1 && fd_cmd(2)->done == 1 && g_hooked == 1, "the torn write is logged");
    CHECK(ata_write_sectors(40, 1, c) == -1 && ata_read_sectors(30, 1, a) == -1, "no power: every later command fails");
    uint8_t zero[512] = { 0 };
    CHECK(!memcmp(fd_media() + 40 * 512, zero, 512), "and changes nothing");
    // without a function to call: the cut command and all later ones fail
    fd_init(64);
    fd_cut_at(0, 0, 0);
    CHECK(ata_write_sectors(5, 2, b) == -1 && !memcmp(fd_media() + 5 * 512, zero, 512) && fd_count() == 1, "a cut at the first command");
    fd_cut_off();
    CHECK(ata_write_sectors(5, 2, b) == 2, "power back (fd_cut_off)");

    // errors
    fd_init(64);
    fd_fail_at(0, 2);
    CHECK(ata_write_sectors(8, 4, c) == -1 && fd_count() == 1, "a failed write: -1, and no flush after it");
    CHECK(!memcmp(fd_media() + 8 * 512, c, 1024) && !memcmp(fd_media() + 10 * 512, zero, 512), "its first 2 sectors landed");
    CHECK(fd_failures() == 1 && ata_write_sectors(8, 4, c) == 4, "one failure; the disk goes on");
    fd_fail_off();
    CHECK(fd_fail_lba(12) == 0, "a bad sector");
    memset(a, 0xEE, sizeof(a));
    CHECK(ata_read_sectors(10, 4, a) == -1 && !memcmp(a, c + 1024, 1024) && a[1024] == 0xEE, "a read over it fails there");
    CHECK(ata_read_sectors(13, 2, a) == 2 && ata_read_sectors(8, 4, a) == 4, "reads beside it work");
    fd_fail_off();
    fd_init(4096);
    fd_fail_random(1 << FD_WRITE, 10, 42);
    int failed = 0;
    for (uint32_t i = 0; i < 2000; i++) if (ata_write_sectors(i, 1, a) < 0) failed++;
    CHECK(failed > 100 && failed < 320 && fd_failures() == failed, "random write errors, about 1 in 10 (%d of 2000)", failed);
    fd_init(4096);
    fd_fail_random(1 << FD_WRITE, 10, 42);
    int again = 0;
    for (uint32_t i = 0; i < 2000; i++) if (ata_write_sectors(i, 1, a) < 0) again++;
    CHECK(again == failed, "the same seed, the same errors");
    fd_free();
}

// ---------------------------------------------------------------- 2. what fat32.c asks of the disk
#define PART 64                                         // the volume's first sector
typedef struct { int ok; long writes, flushes, wsectors, reads, rsectors; } cost_t;

static cost_t costs(uint32_t mib) {
    cost_t k = { 0, 0, 0, 0, 0, 0 };
    uint32_t sectors = mib * 2048;
    fd_init(PART + sectors);
    if (fat_mkfs(PART, sectors, "COST") < 0 || fat_mount(PART, sectors) < 0) return k;
    static uint8_t buf[32768], back[32768];
    fat_ent_t e;
    if (fat_create("/cost.bin", 0, &e) < 0) return k;
    fill(buf, sizeof(buf), 5);
    if (fat_write(&e, 0, buf, sizeof(buf)) != (int64_t)sizeof(buf)) return k;      // the first 32 KiB
    fd_log_clear();
    fill(buf, sizeof(buf), 6);
    if (fat_write(&e, sizeof(buf), buf, sizeof(buf)) != (int64_t)sizeof(buf)) return k;   // one more, appended
    k.writes = fd_count_kind(FD_WRITE); k.flushes = fd_count_kind(FD_FLUSH); k.wsectors = fd_sectors_kind(FD_WRITE);
    fat_unmount();                                      // (a cold cache, as for a file not read lately)
    if (fat_mount(PART, sectors) < 0 || fat_lookup("/cost.bin", &e) < 0) return k;
    fd_log_clear();
    if (fat_read(&e, sizeof(buf), back, sizeof(back)) != (int64_t)sizeof(back)) return k;
    k.reads = fd_count_kind(FD_READ); k.rsectors = fd_sectors_kind(FD_READ);
    k.ok = !memcmp(buf, back, sizeof(buf));
    return k;
}

static void test_costs(void) {
    printf("fat32.c today, one 32 KiB call:\n");
    static const struct { uint32_t mib, cluster; long writes, reads; } v[] = {
        { 16, 512, 385, 64 },                           // the 16 MiB test image
        { 128, 1024, 225, 32 },
        { 300, 4096, 105, 8 },
    };
    for (int i = 0; i < 3; i++) {
        cost_t k = costs(v[i].mib);
        printf("  %3u MiB volume, %4u B clusters: append %ld writes (%ld sectors) and %ld flushes; read %ld commands (%ld sectors)\n",
               v[i].mib, v[i].cluster, k.writes, k.wsectors, k.flushes, k.reads, k.rsectors);
        CHECK(k.ok, "%u MiB: the 32 KiB read back", v[i].mib);
        CHECK(k.writes == v[i].writes && k.flushes == v[i].writes, "%u MiB: an append is %ld flushed writes (got %ld, %ld)",
              v[i].mib, v[i].writes, k.writes, k.flushes);
        // the data runs plus at most a few FAT sectors missing from the cache
        CHECK(k.reads >= v[i].reads && k.reads <= v[i].reads + 4, "%u MiB: a read is about %ld commands (got %ld)", v[i].mib, v[i].reads, k.reads);
    }
    fd_free();
}

// ---------------------------------------------------------------- 3. power cuts
// Two files made and written in pieces; after each call the number of
// commands so far is noted, so after a cut at command n every call that
// had ended by then must be on the disk.
#define NCALLS 7
static long g_after[NCALLS];
static uint8_t g_fa[6000], g_fb[5000];

static int workload(void) {
    fat_ent_t a, b;
    int k = 0;
    if (fat_create("/a.bin", 0, &a) < 0) return -1;
    g_after[k++] = fd_count();
    if (fat_write(&a, 0, g_fa, 3000) != 3000) return -1;
    g_after[k++] = fd_count();
    if (fat_create("/dir", 1, 0) < 0) return -1;
    g_after[k++] = fd_count();
    if (fat_create("/dir/b.bin", 0, &b) < 0) return -1;
    g_after[k++] = fd_count();
    if (fat_write(&b, 0, g_fb, sizeof(g_fb)) != (int64_t)sizeof(g_fb)) return -1;
    g_after[k++] = fd_count();
    if (fat_write(&a, 3000, g_fa + 3000, sizeof(g_fa) - 3000) != (int64_t)(sizeof(g_fa) - 3000)) return -1;
    g_after[k++] = fd_count();
    if (fat_rename("/a.bin", "/dir/a2.bin") < 0) return -1;
    g_after[k++] = fd_count();
    return 0;
}

static int file_is(const char *path, const uint8_t *want, uint32_t n) {
    fat_ent_t e;
    static uint8_t got[8192];
    if (fat_lookup(path, &e) < 0 || e.size != n) return 0;
    return fat_read(&e, 0, got, n) == (int64_t)n && !memcmp(got, want, n);
}

// the disk as it was before the workload: only the sectors the workload
// can reach are put back (the rest of the 65 MiB never changes)
static uint8_t *g_base;
static size_t g_span;
static void restart(long cut, uint32_t tear, uint32_t sectors) {
    memcpy(fd_media(), g_base, g_span);
    fd_cut_off();
    fat_mount(PART, sectors);
    fd_log_clear();
    fd_cut_at(cut, tear, cut_jump);
}

// The power goes at command n (a write lands with only its first `tear`
// sectors). Every call that had returned is on the disk; the call under
// way (its effect is one directory sector, written last) shows either its
// old or its new state. 1 if so; the cut command's kind and count.
static int one_cut(long n, uint32_t tear, uint32_t sectors, int *kind, uint32_t *count) {
    restart(n, tear, sectors);
    memset(g_after, 0x7f, sizeof(g_after));             // (calls not reached: never "ended")
    if (!setjmp(g_jump)) workload();
    *kind = fd_cmd(n) ? fd_cmd(n)->kind : 0;
    *count = fd_cmd(n) ? fd_cmd(n)->count : 0;
    fd_cut_off();
    fat_unmount();
    if (fat_mount(PART, sectors) < 0) { printf("FAIL: cut at %ld: the volume does not mount\n", n); return 0; }
    int k = 0;
    while (k < NCALLS && g_after[k] <= n) k++;          // calls 0..k-1 had returned
    int good = 1;
    if (k >= 2 && k <= 4 && !file_is("/a.bin", g_fa, 3000)) good = 0;
    if (k == 5 && !file_is("/a.bin", g_fa, 3000) && !file_is("/a.bin", g_fa, sizeof(g_fa))) good = 0;
    if (k == 6 && !file_is("/a.bin", g_fa, sizeof(g_fa)) && !file_is("/dir/a2.bin", g_fa, sizeof(g_fa))) good = 0;
    if (k >= 7 && !file_is("/dir/a2.bin", g_fa, sizeof(g_fa))) good = 0;
    if (k >= 3) { fat_ent_t d; if (fat_lookup("/dir", &d) < 0 || !(d.attr & 0x10)) good = 0; }
    if (k >= 5 && !file_is("/dir/b.bin", g_fb, sizeof(g_fb))) good = 0;
    if (!good) printf("FAIL: cut at %ld (%s, %d calls done): a finished call is not on the disk\n", n, tear ? "torn" : "whole", k);
    return good;
}

static void test_cuts(void) {
    uint32_t sectors = 65 * 2048;                       // 1 KiB clusters: data writes of 2 sectors, to tear
    fill(g_fa, sizeof(g_fa), 7); fill(g_fb, sizeof(g_fb), 8);
    fd_init(PART + sectors);
    int ok = fat_mkfs(PART, sectors, "CUTS") == 0 && fat_mount(PART, sectors) == 0;
    CHECK(ok, "a 65 MiB volume (1 KiB clusters)");
    if (!ok) return;
    g_base = malloc((size_t)(PART + sectors) * 512);
    memcpy(g_base, fd_media(), (size_t)(PART + sectors) * 512);
    g_span = (size_t)(PART + sectors) * 512;
    restart(-1, 0, sectors);
    CHECK(workload() == 0, "the workload runs");
    long total = fd_count();
    CHECK(file_is("/dir/a2.bin", g_fa, sizeof(g_fa)) && file_is("/dir/b.bin", g_fb, sizeof(g_fb)), "and leaves its files");
    uint32_t end = 0;                                   // the sectors it reached
    for (long i = 0; i < total; i++) if (fd_cmd(i)->lba + fd_cmd(i)->count > end) end = fd_cmd(i)->lba + fd_cmd(i)->count;
    g_span = ((size_t)end + 64) * 512;
    long cuts = 0, torn = 0, bad = 0;
    for (long n = 0; n < total; n++) {
        int kind = 0;
        uint32_t count = 0;
        bad += !one_cut(n, 0, sectors, &kind, &count);
        cuts++;
        // a write of more than one sector: cut again, torn after its first half
        if (kind == FD_WRITE && count >= 2) {
            bad += !one_cut(n, count / 2, sectors, &kind, &count);
            cuts++;
            torn++;
        }
    }
    printf("power cuts: %ld (%ld of them tearing a write) over the %ld commands of the workload\n", cuts, torn, total);
    CHECK(bad == 0 && cuts >= total && torn > 0, "every cut: the volume mounts, every finished call is whole (%ld bad)", bad);
    free(g_base);
    fd_free();
}

int main(void) {
    test_disk();
    test_costs();
    test_cuts();
    printf("test_fakedisk: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
