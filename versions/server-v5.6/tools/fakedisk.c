// SmolOS — a disk in memory for host tests of the kernel's disk code
// (v5.6 Phase 6). What it does is described in tools/fakedisk.h; how the
// tests use it: tools/test_fakedisk.c (and, from Phase 6 step 2 on, the
// power-cut test of fat32.c).
#include "fakedisk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SEC       512
#define MAX_COUNT 255                   // sectors in one command, as ata.c allows
#define MAX_BAD   64
#define FNV_START 0xcbf29ce484222325ull
#define FNV_PRIME 0x100000001b3ull
#define NO_DATA   ((size_t)-1)

static uint8_t  *g_disk;
static uint32_t  g_n;
static int       g_have;

static fd_cmd_t *g_log;
static long      g_logn, g_logcap;
static uint8_t  *g_data;
static size_t    g_datan, g_datacap;
static int       g_keep = 1;
static uint64_t  g_hash = FNV_START;
static long      g_kind_cmds[4], g_kind_secs[4];
static void    (*g_hook)(long n, const fd_cmd_t *c);

static long      g_cut_at = -1;
static uint32_t  g_tear;
static void    (*g_cut_fn)(void);
static int       g_cut_done;

static long      g_fail_at = -1;
static uint32_t  g_fail_done;
static uint32_t  g_bad[MAX_BAD];
static int       g_nbad;
static int       g_rand_kinds;
static uint32_t  g_rand_one_in;
static uint64_t  g_rand = 1;
static long      g_failures;

static void *grow(void *p, size_t bytes) {
    void *q = realloc(p, bytes);
    if (!q) { fprintf(stderr, "fakedisk: out of memory\n"); exit(3); }
    return q;
}
static uint32_t rnd(void) { g_rand ^= g_rand << 13; g_rand ^= g_rand >> 7; g_rand ^= g_rand << 17; return (uint32_t)(g_rand >> 11); }
static void hash(const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    for (size_t i = 0; i < n; i++) { g_hash ^= b[i]; g_hash *= FNV_PRIME; }
}

// ---------------------------------------------------------------- the disk
void fd_init(uint32_t sectors) {
    fd_free();
    g_disk = (uint8_t *)calloc((size_t)sectors ? (size_t)sectors : 1, SEC);
    if (!g_disk) { fprintf(stderr, "fakedisk: no memory for %u sectors\n", sectors); exit(3); }
    g_n = sectors;
    g_have = 1;
}
void fd_load(const void *image, uint32_t sectors) {
    fd_init(sectors);
    memcpy(g_disk, image, (size_t)sectors * SEC);
}
uint8_t *fd_media(void) { return g_disk; }
uint32_t fd_sectors(void) { return g_n; }
void fd_free(void) {
    free(g_disk); g_disk = 0; g_n = 0; g_have = 0;
    fd_log_clear();
    free(g_log); g_log = 0; g_logcap = 0;
    free(g_data); g_data = 0; g_datacap = 0;
    fd_cut_off();
    fd_fail_off();
    g_failures = 0;
}

// ---------------------------------------------------------------- the log
long fd_count(void) { return g_logn; }
const fd_cmd_t *fd_cmd(long n) { return n >= 0 && n < g_logn ? &g_log[n] : 0; }
const uint8_t *fd_data(const fd_cmd_t *c) { return c && c->data != NO_DATA ? g_data + c->data : 0; }
void fd_log_clear(void) {
    g_logn = 0; g_datan = 0; g_hash = FNV_START;
    memset(g_kind_cmds, 0, sizeof(g_kind_cmds)); memset(g_kind_secs, 0, sizeof(g_kind_secs));
}
void fd_keep_data(int on) { g_keep = on; }
uint64_t fd_trace_hash(void) { return g_hash; }
long fd_count_kind(int kind) { return kind >= 1 && kind <= 3 ? g_kind_cmds[kind] : 0; }
long fd_sectors_kind(int kind) { return kind >= 1 && kind <= 3 ? g_kind_secs[kind] : 0; }
void fd_on_command(void (*fn)(long n, const fd_cmd_t *c)) { g_hook = fn; }

static void log_it(fd_cmd_t *c, const void *wdata) {
    if (wdata && g_keep) {
        size_t bytes = (size_t)c->count * SEC;
        if (g_datan + bytes > g_datacap) {
            g_datacap = (g_datan + bytes) * 2 + (1u << 20);
            g_data = (uint8_t *)grow(g_data, g_datacap);
        }
        memcpy(g_data + g_datan, wdata, bytes);
        c->data = g_datan;
        g_datan += bytes;
    }
    if (g_logn == g_logcap) {
        g_logcap = g_logcap ? g_logcap * 2 : 4096;
        g_log = (fd_cmd_t *)grow(g_log, (size_t)g_logcap * sizeof(fd_cmd_t));
    }
    g_log[g_logn++] = *c;
    if (c->kind != FD_READ) {                   // the trace: writes and flushes, in order
        uint32_t h[4] = { (uint32_t)c->kind, c->lba, c->count, (uint32_t)c->result };
        hash(h, sizeof(h));
        if (wdata) hash(wdata, (size_t)c->count * SEC);
    }
    g_kind_cmds[c->kind]++;
    g_kind_secs[c->kind] += c->count;
}

// ---------------------------------------------------------------- cuts and errors
void fd_cut_at(long n, uint32_t tear, void (*fn)(void)) { g_cut_at = n; g_tear = tear; g_cut_fn = fn; g_cut_done = 0; }
void fd_cut_off(void) { g_cut_at = -1; g_cut_fn = 0; g_cut_done = 0; }
int  fd_cut_done(void) { return g_cut_done; }
void fd_fail_at(long n, uint32_t done) { g_fail_at = n; g_fail_done = done; }
int  fd_fail_lba(uint32_t lba) { if (g_nbad >= MAX_BAD) return -1; g_bad[g_nbad++] = lba; return 0; }
void fd_fail_random(int kinds, uint32_t one_in, uint64_t seed) { g_rand_kinds = kinds; g_rand_one_in = one_in; g_rand = seed ? seed : 1; }
void fd_fail_off(void) { g_fail_at = -1; g_nbad = 0; g_rand_one_in = 0; }
long fd_failures(void) { return g_failures; }

// ---------------------------------------------------------------- a command
// One command reaching the disk (its range already checked, as ata.c
// checks it before it sends anything).
static int command(int kind, uint32_t lba, uint32_t count, void *rbuf, const void *wbuf) {
    long n = g_logn;
    fd_cmd_t c = { kind, lba, count, -1, 0, NO_DATA };
    if (g_cut_done) {                           // no power: nothing moves
        log_it(&c, 0);
        return -1;
    }
    if (n == g_cut_at) {                        // the power goes now
        g_cut_done = 1;
        if (kind == FD_WRITE) {
            c.done = g_tear < count ? g_tear : count;
            memcpy(g_disk + (size_t)lba * SEC, wbuf, (size_t)c.done * SEC);
        }
        log_it(&c, wbuf);
        if (g_hook) g_hook(n, &g_log[n]);
        if (g_cut_fn) g_cut_fn();               // (normally does not come back)
        return -1;
    }
    int fail = 0;
    uint32_t moved = count;
    if (n == g_fail_at) { fail = 1; if (g_fail_done < moved) moved = g_fail_done; }
    if (kind != FD_FLUSH)
        for (int i = 0; i < g_nbad; i++)
            if (g_bad[i] >= lba && g_bad[i] - lba < count) { fail = 1; if (g_bad[i] - lba < moved) moved = g_bad[i] - lba; }
    if (g_rand_one_in && (g_rand_kinds & (1 << kind)) && rnd() % g_rand_one_in == 0) {
        fail = 1;
        uint32_t k = count ? rnd() % count : 0;
        if (k < moved) moved = k;
    }
    if (kind == FD_READ) memcpy(rbuf, g_disk + (size_t)lba * SEC, (size_t)moved * SEC);
    if (kind == FD_WRITE) memcpy(g_disk + (size_t)lba * SEC, wbuf, (size_t)moved * SEC);
    c.done = kind == FD_FLUSH ? 0 : moved;
    c.result = fail ? -1 : kind == FD_FLUSH ? 0 : (int)count;
    if (fail) g_failures++;
    log_it(&c, kind == FD_WRITE ? wbuf : 0);
    if (g_hook) g_hook(n, &g_log[n]);
    return c.result;
}

static int range_ok(uint32_t lba, uint32_t count) {
    return g_have && count >= 1 && count <= MAX_COUNT && (uint64_t)lba + count <= g_n;
}

// ---------------------------------------------------------------- ata.c's interface
int ata_present(void) { return g_have; }
uint32_t ata_total_sectors(void) { return g_n; }
int ata_read_sectors(uint32_t lba, uint32_t count, void *buf) {
    if (!buf || !range_ok(lba, count)) return -1;
    return command(FD_READ, lba, count, buf, 0);
}
int ata_write_sectors(uint32_t lba, uint32_t count, const void *buf) {
    if (!buf || !range_ok(lba, count)) return -1;
    int r = command(FD_WRITE, lba, count, 0, buf);
    if (r < 0) return -1;                       // ata.c flushes only after a write that worked
    return command(FD_FLUSH, 0, 0, 0, 0) < 0 ? -1 : r;
}
int ata_write_sectors_noflush(uint32_t lba, uint32_t count, const void *buf) {
    if (!buf || !range_ok(lba, count)) return -1;
    return command(FD_WRITE, lba, count, 0, buf);
}
int ata_flush(void) {
    if (!g_have) return -1;
    return command(FD_FLUSH, 0, 0, 0, 0);
}
