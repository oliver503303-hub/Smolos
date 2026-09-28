// SmolOS — host tests of the exFAT driver (src/kernel/srv_exfat.c), under
// AddressSanitizer and UndefinedBehaviorSanitizer. tools/test_exfat.sh runs
// all of it, and the checks against fsck.exfat and tools/exfat.py.
//
//   gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude -Isrc/kernel
//       tools/test_exfat.c -o build/test_exfat
//   build/test_exfat [--seed N] [--quick] [--fsck] [--tmp DIR] [--verbose] MODE [ARGS]
//
//   unit                the parts: the up-case table, names, times, mkfs at many sizes,
//                       freed clusters not given out before exfat_synced, runs of sectors
//   random [OPS]        random operations checked against a model of the tree, on
//                       volumes made by exfat_mkfs (and by mkfs.exfat with --fsck):
//                       random offsets and sizes, gaps, truncation both ways, renames,
//                       names in several scripts and cases, a full disk; remounts
//                       between phases and exfat_check clean after each; every write
//                       audited: file bytes EXFAT_DATA, everything else EXFAT_META
//   big                 a 64 GiB volume in sparse memory: files past 4 GiB
//   powercut [ROUNDS]   a write-back cache that writes a round's data, then its
//                       metadata, each in any order, cut at random points: the volume
//                       comes back dirty, exfat_check repairs it and then finds it
//                       clean, files synced before are whole, and no file ever holds
//                       another file's bytes (each file's bytes carry its tag)
//   fuzz [ROUNDS]       damaged volumes: never a crash, a memory error or a hang; a
//                       repaired volume checks clean
//   mkimg IMG MIB [LBA] exfat_mkfs into a file, the volume at sector LBA of it
//   seed IMG LBA MANIFEST SEED   the driver writes a tree into IMG; MANIFEST lists it
//   verify IMG LBA MANIFEST      the driver reads the files MANIFEST lists
//   all                 unit, random, big, powercut and fuzz
//
// --fsck: images are also checked with fsck.exfat -n (files in --tmp, default /tmp).
// A MANIFEST has a line "D path" per folder and "F size fnv1a64 path" per file.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

#include "../src/kernel/srv_exfat.c"

#define PMAX 16384                     // a path in the tests (folders nest up to about 16 deep)
static int g_verbose, g_quick, g_fsck;
static const char *g_tmp = "/tmp";
static long g_pass, g_fail;
#define CHECK(cond, ...) do { if (cond) g_pass++; else { g_fail++; printf("FAIL line %d: ", __LINE__); \
    printf(__VA_ARGS__); printf("\n"); fflush(stdout); } } while (0)

// ---------------------------------------------------------------- the kernel's services
// kmalloc: blocks are kept on a list, so the memory of a volume abandoned by
// a power cut or a hang (a longjmp out of the driver) can be given back. New
// blocks are filled with A5h, not zeros: the driver must not count on them.
typedef struct blk { struct blk *prev, *next; size_t n, pad; } blk_t;
static blk_t g_live = { &g_live, &g_live, 0, 0 };
void *kmalloc(size_t n) {
    blk_t *b = (blk_t *)malloc(sizeof(blk_t) + (n ? n : 1));
    if (!b) return 0;
    memset(b + 1, 0xA5, n);
    b->n = n;
    b->next = g_live.next; b->prev = &g_live;
    g_live.next->prev = b; g_live.next = b;
    return b + 1;
}
void kfree(void *p) {
    if (!p) return;
    blk_t *b = (blk_t *)p - 1;
    b->prev->next = b->next; b->next->prev = b->prev;
    free(b);
}
static void kfree_all(void) { while (g_live.next != &g_live) kfree(g_live.next + 1); }
static long live_blocks(void) { long n = 0; for (blk_t *b = g_live.next; b != &g_live; b = b->next) n++; return n; }
void kprintf(const char *fmt, ...) {
    if (!g_verbose) return;
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
}
int ksnprintf(char *out, size_t cap, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(out, cap, fmt, ap);
    va_end(ap);
    return n < 0 ? 0 : (n >= (int)cap ? (int)cap - 1 : n);
}

// the test's own buffers inside a call that a power cut may leave by longjmp
static void *g_tp[8];
static void *talloc(size_t n) {
    for (int i = 0; i < 8; i++) if (!g_tp[i]) return g_tp[i] = malloc(n ? n : 1);
    return malloc(n ? n : 1);
}
static void tfree(void *p) {
    for (int i = 0; i < 8; i++) if (g_tp[i] == p) g_tp[i] = 0;
    free(p);
}
static void tfree_all(void) { for (int i = 0; i < 8; i++) { free(g_tp[i]); g_tp[i] = 0; } }

static uint64_t g_rng = 0x9E3779B97F4A7C15ull;
static uint64_t rnd64(void) { g_rng ^= g_rng >> 12; g_rng ^= g_rng << 25; g_rng ^= g_rng >> 27; return g_rng * 2685821657736338717ull; }
static uint32_t rn(uint32_t n) { return n ? (uint32_t)(rnd64() % n) : 0; }
static uint64_t rn64(uint64_t n) { return n ? rnd64() % n : 0; }

// ---------------------------------------------------------------- the disk in memory
// Sparse: 64 KiB chunks, made when something other than zeros is written.
#define CH_SECS 128u
typedef struct { uint64_t sectors, nch; uint8_t **ch; } media_t;
static void media_init(media_t *m, uint64_t sectors) {
    m->sectors = sectors;
    m->nch = (sectors + CH_SECS - 1) / CH_SECS;
    m->ch = (uint8_t **)calloc(m->nch, sizeof(uint8_t *));
}
static void media_free(media_t *m) {
    for (uint64_t i = 0; m->ch && i < m->nch; i++) free(m->ch[i]);
    free(m->ch);
    m->ch = 0;
}
static int zeros(const uint8_t *p, size_t n) { return !n || (!p[0] && !memcmp(p, p + 1, n - 1)); }
static void media_rd(media_t *m, uint64_t lba, uint32_t n, uint8_t *buf) {
    while (n) {
        uint64_t c = lba / CH_SECS;
        uint32_t o = (uint32_t)(lba % CH_SECS), k = CH_SECS - o;
        if (k > n) k = n;
        if (m->ch[c]) memcpy(buf, m->ch[c] + (size_t)o * 512, (size_t)k * 512);
        else memset(buf, 0, (size_t)k * 512);
        lba += k; n -= k; buf += (size_t)k * 512;
    }
}
static void media_wr(media_t *m, uint64_t lba, uint32_t n, const uint8_t *buf) {
    while (n) {
        uint64_t c = lba / CH_SECS;
        uint32_t o = (uint32_t)(lba % CH_SECS), k = CH_SECS - o;
        if (k > n) k = n;
        if (!m->ch[c] && !zeros(buf, (size_t)k * 512)) m->ch[c] = (uint8_t *)calloc(CH_SECS, 512);
        if (m->ch[c]) memcpy(m->ch[c] + (size_t)o * 512, buf, (size_t)k * 512);
        lba += k; n -= k; buf += (size_t)k * 512;
    }
}
static void media_copy(media_t *dst, const media_t *src) {
    media_init(dst, src->sectors);
    for (uint64_t i = 0; i < src->nch; i++)
        if (src->ch[i]) { dst->ch[i] = (uint8_t *)malloc(CH_SECS * 512); memcpy(dst->ch[i], src->ch[i], CH_SECS * 512); }
}
static int media_same(const media_t *a, const media_t *b) {
    static const uint8_t z[CH_SECS * 512];
    for (uint64_t i = 0; i < a->nch; i++) {
        const uint8_t *x = a->ch[i] ? a->ch[i] : z, *y = b->ch[i] ? b->ch[i] : z;
        if (memcmp(x, y, CH_SECS * 512)) return 0;
    }
    return 1;
}
// sectors [lba, lba+count) of the medium to a file (sparse), or from one
static int media_save(media_t *m, const char *path, uint64_t lba, uint64_t count) {
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd < 0 || ftruncate(fd, (off_t)(count * 512)) < 0) { if (fd >= 0) close(fd); return -1; }
    uint8_t *buf = (uint8_t *)malloc(CH_SECS * 512);
    for (uint64_t s = 0; s < count; s += CH_SECS) {
        uint32_t k = count - s < CH_SECS ? (uint32_t)(count - s) : CH_SECS;
        media_rd(m, lba + s, k, buf);
        if (!zeros(buf, (size_t)k * 512) && pwrite(fd, buf, (size_t)k * 512, (off_t)(s * 512)) != (ssize_t)k * 512) { free(buf); close(fd); return -1; }
    }
    free(buf);
    return close(fd);
}
static int media_load(media_t *m, const char *path) {
    int fd = open(path, O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) < 0) { if (fd >= 0) close(fd); return -1; }
    media_init(m, (uint64_t)st.st_size / 512);
    uint8_t *buf = (uint8_t *)malloc(CH_SECS * 512);
    for (uint64_t s = 0; s < m->sectors; s += CH_SECS) {
        uint32_t k = m->sectors - s < CH_SECS ? (uint32_t)(m->sectors - s) : CH_SECS;
        if (pread(fd, buf, (size_t)k * 512, (off_t)(s * 512)) != (ssize_t)k * 512) { free(buf); close(fd); return -1; }
        media_wr(m, s, k, buf);
    }
    free(buf);
    close(fd);
    return 0;
}

// The device the driver sees: the medium, counters, the partition's bounds
// (an access outside is an error), a budget of sector accesses (fuzz), a log
// of writes (the DATA/META audit), and optionally a write-back cache.
typedef struct { uint64_t lba; uint32_t n; int kind; } wlog_t;
typedef struct { uint64_t lba; int kind; uint8_t d[512]; } pw_t;
typedef struct {
    media_t m;
    uint64_t lo, hi;
    long reads, writes, flushes, data_calls, outside, bad_kind;
    uint64_t rsecs, wsecs, data_secs;
    long budget;
    int logging;
    wlog_t *log; long nlog, caplog;
    // the write-back cache
    int wb, order;              // order: 0 any, 1 as written, 2 by LBA
    pw_t *pw; long npw, cappw;
    long *ph; long phcap;       // LBA -> index + 1
    long commits, cut_at;
    int cut_done;
} tdisk_t;
static tdisk_t g_d;
static sigjmp_buf g_jmp;        // a power cut inside the driver, or a hang
static volatile int g_in_round;

static void budget(tdisk_t *d, uint32_t n) {
    if (d->budget < 0) return;
    d->budget -= n;
    if (d->budget < 0 && g_in_round) siglongjmp(g_jmp, 2);
}
static long ph_slot(tdisk_t *d, uint64_t lba) {
    long i = (long)((lba * 0x9E3779B97F4A7C15ull) >> 20) & (d->phcap - 1);
    while (d->ph[i] && d->pw[d->ph[i] - 1].lba != lba) i = (i + 1) & (d->phcap - 1);
    return i;
}
static void pw_put(tdisk_t *d, uint64_t lba, int kind, const uint8_t *data) {
    if (!d->phcap || (d->npw + 1) * 2 > d->phcap) {
        long nc = d->phcap ? d->phcap * 2 : 4096;
        free(d->ph);
        d->ph = (long *)calloc((size_t)nc, sizeof(long));
        d->phcap = nc;
        for (long i = 0; i < d->npw; i++) d->ph[ph_slot(d, d->pw[i].lba)] = i + 1;
    }
    long s = ph_slot(d, lba);
    if (d->ph[s]) { pw_t *p = &d->pw[d->ph[s] - 1]; p->kind = kind; memcpy(p->d, data, 512); return; }
    if (d->npw == d->cappw) { d->cappw = d->cappw ? d->cappw * 2 : 1024; d->pw = (pw_t *)realloc(d->pw, (size_t)d->cappw * sizeof(pw_t)); }
    pw_t *p = &d->pw[d->npw++];
    p->lba = lba; p->kind = kind; memcpy(p->d, data, 512);
    d->ph[s] = d->npw;
}
static void pw_clear(tdisk_t *d) { d->npw = 0; if (d->ph) memset(d->ph, 0, (size_t)d->phcap * sizeof(long)); }
static int cmp_lba(const void *a, const void *b) {
    uint64_t x = g_d.pw[*(const long *)a].lba, y = g_d.pw[*(const long *)b].lba;
    return x < y ? -1 : x > y;
}
// The cache writes its round out: the data sectors, then the metadata ones,
// each in the order of its mode. At the commit planned for the cut only a
// random number of them reach the medium, and the rest is lost. 1: the power went.
static int wb_commit(tdisk_t *d) {
    d->commits++;
    long n = d->npw, nd = 0, *ord = (long *)malloc((size_t)(n ? n : 1) * sizeof(long));
    for (long i = 0; i < n; i++) if (d->pw[i].kind == EXFAT_DATA) ord[nd++] = i;
    for (long i = 0, j = nd; i < n; i++) if (d->pw[i].kind != EXFAT_DATA) ord[j++] = i;
    for (int part = 0; part < 2; part++) {
        long a = part ? nd : 0, b = part ? n : nd;
        if (d->order == 0) for (long i = b - 1; i > a; i--) { long j = a + (long)rn((uint32_t)(i - a + 1)), t = ord[i]; ord[i] = ord[j]; ord[j] = t; }
        else if (d->order == 2) qsort(ord + a, (size_t)(b - a), sizeof(long), cmp_lba);
    }
    int cut = d->commits == d->cut_at;
    long upto = cut ? (long)rn((uint32_t)n + 1) : n;
    for (long i = 0; i < upto; i++) media_wr(&d->m, d->pw[ord[i]].lba, 1, d->pw[ord[i]].d);
    free(ord);
    pw_clear(d);
    if (cut) d->cut_done = 1;
    return cut;
}
static int d_read(void *dev, uint64_t lba, uint32_t n, void *buf) {
    tdisk_t *d = (tdisk_t *)dev;
    budget(d, n);
    d->reads++; d->rsecs += n;
    if (lba < d->lo || lba + n > d->hi || lba + n > d->m.sectors) { d->outside++; return -1; }
    media_rd(&d->m, lba, n, (uint8_t *)buf);
    if (d->wb && d->npw)
        for (uint32_t k = 0; k < n; k++) {
            long s = ph_slot(d, lba + k);
            if (d->ph[s]) memcpy((uint8_t *)buf + (size_t)k * 512, d->pw[d->ph[s] - 1].d, 512);
        }
    return 0;
}
static int d_write(void *dev, uint64_t lba, uint32_t n, const void *buf, int kind) {
    tdisk_t *d = (tdisk_t *)dev;
    budget(d, n);
    d->writes++; d->wsecs += n;
    if (kind != EXFAT_DATA && kind != EXFAT_META) d->bad_kind++;
    if (kind == EXFAT_DATA) { d->data_calls++; d->data_secs += n; }
    if (lba < d->lo || lba + n > d->hi || lba + n > d->m.sectors) { d->outside++; return -1; }
    if (d->logging) {
        if (d->nlog == d->caplog) { d->caplog = d->caplog ? d->caplog * 2 : 1024; d->log = (wlog_t *)realloc(d->log, (size_t)d->caplog * sizeof(wlog_t)); }
        d->log[d->nlog].lba = lba; d->log[d->nlog].n = n; d->log[d->nlog].kind = kind; d->nlog++;
    }
    if (d->wb) { for (uint32_t k = 0; k < n; k++) pw_put(d, lba + k, kind, (const uint8_t *)buf + (size_t)k * 512); }
    else media_wr(&d->m, lba, n, (const uint8_t *)buf);
    return 0;
}
static int d_flush(void *dev) {
    tdisk_t *d = (tdisk_t *)dev;
    d->flushes++;
    if (d->wb && wb_commit(d)) siglongjmp(g_jmp, 1);    // the power went while the driver waited
    return 0;
}
static uint32_t g_clock = 1758800000u;                 // 2025-09-25, going forward a little at each call
static uint32_t d_now(void) { return g_clock += rn(3); }
static const exfat_io_t g_io = { &g_d, d_read, d_write, d_flush, d_now };

static void disk_new(uint64_t sectors, uint64_t lo, uint64_t hi) {
    media_free(&g_d.m);
    free(g_d.log); free(g_d.pw); free(g_d.ph);
    memset(&g_d, 0, sizeof(g_d));
    media_init(&g_d.m, sectors);
    g_d.lo = lo; g_d.hi = hi;
    g_d.budget = -1;
    g_d.cut_at = -1;
}
static void disk_free(void) { media_free(&g_d.m); free(g_d.log); free(g_d.pw); free(g_d.ph); memset(&g_d, 0, sizeof(g_d)); }

static uint64_t fnv(const uint8_t *p, uint64_t n, uint64_t h) {
    for (uint64_t i = 0; i < n; i++) { h ^= p[i]; h *= 0x100000001B3ull; }
    return h;
}
// fsck.exfat -n on sectors [lba, lba+count) of the disk: 0 clean, else its exit code
static long g_fsck_ok, g_fsck_bad;
static int run_fsck(const char *what, uint64_t lba, uint64_t count) {
    char img[512], cmd[1200];
    snprintf(img, sizeof(img), "%s/test_exfat_fsck.img", g_tmp);
    if (media_save(&g_d.m, img, lba, count) < 0) { printf("fsck: cannot write %s\n", img); return -1; }
    snprintf(cmd, sizeof(cmd), "fsck.exfat -n '%s' > '%s/test_exfat_fsck.log' 2>&1", img, g_tmp);
    int st = system(cmd), rc = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    if (rc == 0) g_fsck_ok++;
    else {
        g_fsck_bad++;
        char keep[600];
        snprintf(keep, sizeof(keep), "%s/test_exfat_fsck_bad_%ld.img", g_tmp, g_fsck_bad);
        rename(img, keep);
        printf("fsck.exfat -n: exit %d on %s (image kept as %s):\n", rc, what, keep);
        snprintf(cmd, sizeof(cmd), "head -20 '%s/test_exfat_fsck.log'", g_tmp);
        if (system(cmd)) {}
    }
    unlink(img);
    return rc;
}

// ---------------------------------------------------------------- the up-case table, by the test's own code
static uint16_t g_up[65536];
static void up_init(void) {
    for (uint32_t i = 0; i < 65536; i++) g_up[i] = (uint16_t)i;
    uint32_t c = 0, n = sizeof(k_upcase) / 2;
    for (uint32_t i = 0; i < n && c < 65536; i++) {
        if (k_upcase[i] == 0xFFFF && i + 1 < n) { c += k_upcase[++i]; continue; }
        g_up[c++] = k_upcase[i];
    }
}
// UTF-8 to UTF-16 (the test's own decoder): units, or -1
static int u16(const char *s, uint16_t *out, int cap) {
    int n = 0;
    const uint8_t *p = (const uint8_t *)s;
    while (*p) {
        uint32_t c; int k;
        if (*p < 0x80) { c = *p; k = 0; }
        else if ((*p & 0xE0) == 0xC0) { c = *p & 0x1F; k = 1; }
        else if ((*p & 0xF0) == 0xE0) { c = *p & 0x0F; k = 2; }
        else if ((*p & 0xF8) == 0xF0) { c = *p & 0x07; k = 3; }
        else return -1;
        for (int i = 1; i <= k; i++) { if ((p[i] & 0xC0) != 0x80) return -1; c = c << 6 | (p[i] & 0x3F); }
        p += k + 1;
        if (c >= 0x10000) { if (n + 2 > cap) return -1; c -= 0x10000; out[n++] = (uint16_t)(0xD800 + (c >> 10)); out[n++] = (uint16_t)(0xDC00 + (c & 0x3FF)); }
        else { if (n + 1 > cap) return -1; out[n++] = (uint16_t)c; }
    }
    return n;
}
static int same_name(const char *a, const char *b) {
    uint16_t x[300], y[300];
    int n = u16(a, x, 300), m = u16(b, y, 300);
    if (n < 0 || n != m) return 0;
    for (int i = 0; i < n; i++) if (g_up[x[i]] != g_up[y[i]]) return 0;
    return 1;
}
static int valid_name(const char *s) {
    uint16_t u[300];
    int n = u16(s, u, 300);
    if (n < 1 || n > 255 || strlen(s) > 255 || !strcmp(s, ".") || !strcmp(s, "..")) return 0;
    for (int i = 0; i < n; i++) if (u[i] < 0x20 || strchr("\"*/:<>?\\|", u[i] < 0x80 ? u[i] : 'a')) return 0;
    return 1;
}

// ---------------------------------------------------------------- the model of the tree
typedef struct node {
    char name[256];
    int is_dir;
    struct node *parent, *kids, *next;
    uint8_t *data;
    uint64_t size, cap;
    uint32_t id, gen;
} node_t;
static node_t *node_new(node_t *parent, const char *name, int is_dir, uint32_t id) {
    node_t *n = (node_t *)calloc(1, sizeof(node_t));
    snprintf(n->name, sizeof(n->name), "%s", name);
    n->is_dir = is_dir;
    n->id = id;
    n->parent = parent;
    if (parent) { n->next = parent->kids; parent->kids = n; }
    return n;
}
static void node_unlink(node_t *n) {
    node_t **pp = &n->parent->kids;
    while (*pp != n) pp = &(*pp)->next;
    *pp = n->next;
    n->next = 0;
}
static void node_free(node_t *n) {
    while (n->kids) { node_t *k = n->kids; n->kids = k->next; node_free(k); }
    free(n->data);
    free(n);
}
static node_t *node_find(node_t *dir, const char *name) {
    for (node_t *k = dir->kids; k; k = k->next) if (same_name(k->name, name)) return k;
    return 0;
}
// dir + "/" + name into out (cap bytes): 0, or -1 if it does not fit
static int join(char *out, size_t cap, const char *dir, const char *name) {
    size_t a = strlen(dir), b = strlen(name), sep = strcmp(dir, "/") != 0;
    if (a + sep + b + 1 > cap) return -1;
    memmove(out, dir, a);
    if (sep) out[a] = '/';
    memcpy(out + a + sep, name, b + 1);
    return 0;
}
static void node_path(const node_t *n, char *out, size_t cap) {
    if (!n->parent) { snprintf(out, cap, "/"); return; }
    node_path(n->parent, out, cap);
    if (join(out, cap, out, n->name) < 0) out[0] = 0;
}
static int depth(const node_t *n) { int d = 0; for (; n->parent; n = n->parent) d++; return d; }
static int node_under(const node_t *n, const node_t *a) { for (; n; n = n->parent) if (n == a) return 1; return 0; }
static void node_write(node_t *n, uint64_t off, const uint8_t *buf, uint64_t len) {
    if (off + len > n->cap) {
        uint64_t nc = (off + len) * 3 / 2 + 64;
        n->data = (uint8_t *)realloc(n->data, nc);
        memset(n->data + n->cap, 0, nc - n->cap);
        n->cap = nc;
    }
    if (off > n->size) memset(n->data + n->size, 0, off - n->size);
    memcpy(n->data + off, buf, len);
    if (off + len > n->size) n->size = off + len;
}
static void node_trunc(node_t *n, uint64_t size) {
    if (size > n->size) {
        if (size > n->cap) { n->data = (uint8_t *)realloc(n->data, size); memset(n->data + n->cap, 0, size - n->cap); n->cap = size; }
        memset(n->data + n->size, 0, size - n->size);
    }
    n->size = size;
}
static node_t *node_clone(const node_t *n, node_t *parent) {
    node_t *c = node_new(parent, n->name, n->is_dir, n->id);
    c->gen = n->gen;
    if (n->size) { c->data = (uint8_t *)malloc(n->size); memcpy(c->data, n->data, n->size); c->size = c->cap = n->size; }
    for (const node_t *k = n->kids; k; k = k->next) node_clone(k, c);
    return c;
}
static node_t *node_at(node_t *root, const char *path) {
    node_t *cur = root;
    char buf[PMAX], *save = 0;
    snprintf(buf, sizeof(buf), "%s", path);
    for (char *t = strtok_r(buf, "/", &save); t && cur; t = strtok_r(0, "/", &save)) cur = cur->is_dir ? node_find(cur, t) : 0;
    return cur;
}
static void nodes(node_t *n, node_t **arr, int *cnt, int cap) {
    if (*cnt < cap) arr[(*cnt)++] = n;
    for (node_t *k = n->kids; k; k = k->next) nodes(k, arr, cnt, cap);
}

// names: several scripts and cases, spaces and dots, long ones, some not allowed
static const char *const k_names[] = {
    "a", "A", "b.txt", "B.TXT", "readme", "ReadMe", "long name with spaces.dat", "data", "DATA", "Data",
    "caf\xc3\xa9", "CAF\xc3\x89", "stra\xc3\x9f" "e", "STRASSE",
    "\xce\xa3\xce\xbf\xcf\x86\xce\xaf\xce\xb1", "\xcf\x83\xce\xbf\xcf\x86\xce\xaf\xce\xb1",
    "\xd0\x96\xd1\x83\xd0\xba", "\xd0\xb6\xd1\x83\xd0\xba", "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e",
    "emoji \xf0\x9f\x98\x80", "EMOJI \xf0\x9f\x98\x80", "dots.in.name.", " leading space", "x", "X",
    "trailing space ", "Mixed.Case.EXT", "mixed.case.ext",
    "bad:name", "bad*", "what?", "a|b", "..", ".", "q\"uote", "back\\slash", "ctl\x01" "x",
};
static void rand_name(char *out, size_t cap) {
    uint32_t k = rn(10);
    if (k < 6) { snprintf(out, cap, "%s", k_names[rn(sizeof(k_names) / sizeof(k_names[0]))]); return; }
    if (k < 8) { int n = 1 + (int)rn(24); for (int i = 0; i < n; i++) out[i] = "abcdefghijKLMNOPqrstuvwxyz0123456789 ._-"[rn(40)]; out[n] = 0; return; }
    if (k == 8) {                       // long: up to 255 units of ASCII
        int n = 200 + (int)rn(56);
        for (int i = 0; i < n; i++) out[i] = (char)('a' + rn(26));
        out[n] = 0;
        return;
    }
    int n = 1 + (int)rn(85), o = 0;     // up to 85 CJK characters: 255 bytes of UTF-8
    for (int i = 0; i < n; i++) { uint32_t c = 0x4E00 + rn(0x5000); out[o++] = (char)(0xE0 | (c >> 12)); out[o++] = (char)(0x80 | ((c >> 6) & 0x3F)); out[o++] = (char)(0x80 | (c & 0x3F)); }
    out[o] = 0;
}
// the same name spelled with other cases (as the up-case table sees it)
static void case_variant(const char *in, char *out, size_t cap) {
    size_t i;
    for (i = 0; in[i] && i + 1 < cap; i++) {
        char c = in[i];
        if (c >= 'a' && c <= 'z' && rn(2)) c = (char)(c - 32);
        else if (c >= 'A' && c <= 'Z' && rn(2)) c = (char)(c + 32);
        out[i] = c;
    }
    out[i] = 0;
}

// ---------------------------------------------------------------- one volume under test
typedef struct {
    exfat_vol_t *v;
    uint64_t lba, sectors;
    node_t *root;
    uint32_t next_id;
    uint32_t *own;              // cluster -> id of the file whose bytes it holds (the DATA/META audit)
    long ops, audits, audit_bad;
    int full_ok;                // a full disk may make calls fail
} tv_t;

static int tv_mount(tv_t *t) {
    int dirty = 0;
    int r = exfat_mount(&g_io, t->lba, t->sectors, &t->v, &dirty);
    CHECK(r == 0, "mount at LBA %lu", (unsigned long)t->lba);
    return r;
}
static void tv_remount(tv_t *t, int clean) {
    if (clean) CHECK(exfat_put_away(t->v) == 0, "put away");
    exfat_unmount(t->v);
    int dirty = 0;
    t->v = 0;
    CHECK(exfat_mount(&g_io, t->lba, t->sectors, &t->v, &dirty) == 0, "mount again");
    if (!t->v) return;
    CHECK(dirty == !clean, "a volume %s put away mounts %s (was_dirty %d)", clean ? "" : "not", clean ? "clean" : "dirty", dirty);
    if (dirty) {
        char rep[512];
        int r = exfat_check(t->v, 1, rep, sizeof(rep));
        CHECK(r == 0, "check after an unclean remount: nothing to repair (%d: %s)", r, rep);
    }
}
static int tv_check(tv_t *t, const char *when) {
    char rep[1024];
    int r = exfat_check(t->v, 0, rep, sizeof(rep));
    CHECK(r == 0, "exfat_check clean %s: %d: %s", when, r, rep);
    return r;
}
// the clusters (index from 2) of a file, from exfat_extents
static int file_clusters(tv_t *t, exfat_ent_t *e, uint32_t **out) {
    static exfat_extent_t ext[65536];
    int n = exfat_extents(t->v, e, ext, 65536);
    if (n < 0) return -1;
    uint64_t total = 0;
    for (int i = 0; i < n; i++) total += ext[i].sectors >> t->v->cshift;
    uint32_t cnt = 0, *a = (uint32_t *)talloc(total * 4);
    for (int i = 0; i < n; i++)
        for (uint64_t s = 0; s < ext[i].sectors; s += 1u << t->v->cshift)
            a[cnt++] = (uint32_t)(((ext[i].lba + s - t->v->heap_lba) >> t->v->cshift) + 2);
    *out = a;
    return (int)cnt;
}
// After a call about file n: its clusters are its own in the map, and every
// write of the call is of the right kind: a file's bytes (DATA) only into
// its clusters, everything else (META) never into a file's.
static void audit(tv_t *t, node_t *n, const char *path, uint32_t *before, int nbefore) {
    exfat_vol_t *v = t->v;
    uint32_t *after = 0;
    int nafter = 0;
    exfat_ent_t e;
    if (!t->own) { g_d.nlog = 0; return; }
    for (int i = 0; i < nbefore; i++) if (t->own[before[i]] == (n ? n->id : 0)) t->own[before[i]] = 0;
    if (n && !n->is_dir && exfat_lookup(v, path, &e) == 0 && (nafter = file_clusters(t, &e, &after)) > 0)
        for (int i = 0; i < nafter; i++) t->own[after[i]] = n->id;
    for (long i = 0; i < g_d.nlog; i++) {
        wlog_t *w = &g_d.log[i];
        for (uint32_t k = 0; k < w->n; k++) {
            uint64_t lba = w->lba + k;
            int in_heap = lba >= v->heap_lba && lba < v->heap_lba + ((uint64_t)v->nclus << v->cshift);
            uint32_t c = in_heap ? (uint32_t)(((lba - v->heap_lba) >> v->cshift) + 2) : 0;
            int ok = w->kind == EXFAT_DATA ? (in_heap && n && t->own[c] == n->id) : (!in_heap || t->own[c] == 0);
            if (!ok && t->audit_bad++ < 5)
                printf("FAIL audit: a %s write to LBA %lu (cluster %u, owner %u) during a call on %s\n", w->kind == EXFAT_DATA ? "DATA" : "META",
                       (unsigned long)lba, c, c ? t->own[c] : 0, path);
            if (!ok) break;
        }
    }
    t->audits++;
    tfree(after);
    g_d.nlog = 0;
}
static int read_all(tv_t *t, exfat_ent_t *e, uint8_t **out) {
    uint8_t *b = (uint8_t *)malloc(e->size ? e->size : 1);
    uint64_t off = 0;
    while (off < e->size) {
        uint32_t k = e->size - off > (1u << 20) ? (1u << 20) : (uint32_t)(e->size - off);
        if (exfat_read(t->v, e, off, b + off, k) != (int64_t)k) { free(b); return -1; }
        off += k;
    }
    *out = b;
    return 0;
}
static void compare_file(tv_t *t, node_t *n, const char *path) {
    exfat_ent_t e;
    uint8_t *b = 0;
    if (exfat_lookup(t->v, path, &e) < 0) { CHECK(0, "lookup %s", path); return; }
    CHECK(e.size == n->size, "size of %s: %lu, the model %lu", path, (unsigned long)e.size, (unsigned long)n->size);
    if (e.size != n->size || read_all(t, &e, &b) < 0) return;
    int same = !memcmp(b, n->data ? n->data : b, n->size);
    CHECK(same, "the bytes of %s", path);
    free(b);
}
// the whole tree against the model: names (exactly, with their case), sizes, bytes
static void compare_tree(tv_t *t, node_t *dir) {
    char path[PMAX];
    node_path(dir, path, sizeof(path));
    int seen = 0, count = 0;
    for (node_t *k = dir->kids; k; k = k->next) count++;
    exfat_dirent_t de;
    for (uint32_t i = 0; exfat_readdir(t->v, path, i, &de) == 0; i++) {
        node_t *k = node_find(dir, de.name);
        if (!k || strcmp(k->name, de.name) || k->is_dir != de.is_dir) { CHECK(0, "listing of %s: '%s' is not in the model", path, de.name); continue; }
        seen++;
        if (!k->is_dir) CHECK(de.size == k->size, "listed size of %s/%s", path, de.name);
    }
    CHECK(seen == count, "listing of %s: %d of %d entries", path, seen, count);
    for (node_t *k = dir->kids; k; k = k->next) {
        char kp[PMAX];
        node_path(k, kp, sizeof(kp));
        if (k->is_dir) compare_tree(t, k);
        else compare_file(t, k, kp);
    }
}

static node_t *pick(node_t *root, int want_dir, int want_file) {
    static node_t *arr[20000];
    int n = 0;
    nodes(root, arr, &n, 20000);
    for (int tries = 0; tries < 50; tries++) {
        node_t *x = arr[rn((uint32_t)n)];
        if ((want_dir && x->is_dir) || (want_file && !x->is_dir)) return x;
    }
    return want_dir ? root : 0;
}
// tagged bytes: a 16-byte block holds the file's id, the write's number and its index
static void pattern(uint8_t *b, uint64_t off, uint32_t len, uint32_t id, uint32_t gen) {
    for (uint32_t i = 0; i < len; i++) {
        uint64_t x = off + i, blk = x / 16;
        uint32_t j = (uint32_t)(x % 16);
        b[i] = j < 4 ? (uint8_t)(id >> (8 * j)) : j < 8 ? (uint8_t)(gen >> (8 * (j - 4))) : (uint8_t)(blk >> (8 * (j - 8)));
    }
}
static uint32_t new_id(tv_t *t) {         // four bytes, none of them zero
    uint32_t n = t->next_id++;
    return (1 + n % 251) | (1 + (n / 251) % 251) << 8 | (1 + (n / 63001) % 251) << 16 | (uint32_t)(1 + rn(250)) << 24;
}

// Renames since the cache's last commit, and the one under way: after a
// power cut a renamed file may be found under its old name or its new one
// (both entries can be on the disk; exfat_check keeps the first it finds).
static char g_last_op[PMAX * 2 + 64];            // the call under way, for the report of a failure
#define MAXREN 512
static struct { char *from, *to; } g_ren[MAXREN];
static int g_nren;
static char *g_if_from, *g_if_to;
static struct { char *path; uint32_t id; } g_made[MAXREN];     // files made since the commit (and maybe gone again)
static int g_nmade;
static void ren_clear(void) {
    for (int i = 0; i < g_nren; i++) { free(g_ren[i].from); free(g_ren[i].to); }
    for (int i = 0; i < g_nmade; i++) free(g_made[i].path);
    g_nren = g_nmade = 0;
    free(g_if_from); free(g_if_to);
    g_if_from = g_if_to = 0;
}
static void made(const char *path, uint32_t id) {
    if (g_d.wb && g_nmade < MAXREN) { g_made[g_nmade].path = strdup(path); g_made[g_nmade].id = id; g_nmade++; }
}
// the rest of path p below folder s (names compared as the volume does), or 0
static const char *under(const char *p, const char *s) {
    for (;;) {
        while (*s == '/') s++;
        while (*p == '/') p++;
        if (!*s) return p;
        size_t sl = strcspn(s, "/"), pl = strcspn(p, "/");
        char x[1024], y[1024];
        if (!pl || sl >= sizeof(x) || pl >= sizeof(y)) return 0;
        memcpy(x, s, sl); x[sl] = 0;
        memcpy(y, p, pl); y[pl] = 0;
        if (!same_name(x, y)) return 0;
        s += sl; p += pl;
    }
}
static void moved(char *out, size_t cap, const char *to, const char *rest) {
    if (*rest) join(out, cap, to, rest);
    else snprintf(out, cap, "%s", to);
}

// One random call, checked against the model.
static void one_op(tv_t *t, int big) {
    exfat_vol_t *v = t->v;
    char path[PMAX], p2[PMAX], name[1024];
    exfat_ent_t e;
    uint32_t *before = 0;
    int nbefore = 0;
    node_t *n = 0;
    uint32_t op = rn(100);
    // a call may fail for room only when the volume is nearly full (freed
    // clusters waiting for a sync count: the driver flushes to use them)
    uint64_t room_left = exfat_free_bytes(v) + ((uint64_t)v->npend << v->cbits);
    int full = t->full_ok || room_left < (big ? (48u << 20) : (6u << 20));
    t->ops++;
    g_d.logging = t->own != 0;
    g_d.nlog = 0;
    if (op < 14) {                              // a new file or folder
        node_t *dir = pick(t->root, 1, 0);
        int is_dir = op < 4;
        if (depth(dir) >= 8) dir = t->root;     // (paths stay under 4 KiB)
        rand_name(name, sizeof(name));
        node_path(dir, p2, sizeof(p2));
        join(path, sizeof(path), p2, name);
        node_t *old = node_find(dir, name);
        snprintf(g_last_op, sizeof(g_last_op), "create %s (folder %d)", path, is_dir);
        int r = exfat_create(v, path, is_dir, &e);
        if (!valid_name(name)) CHECK(r == -1, "create '%s' (not allowed): %d", path, r);
        else if (old) CHECK(r == (old->is_dir == is_dir ? 1 : -1), "create %s over '%s': %d", path, old->name, r);
        else if (r == 0) { n = node_new(dir, name, is_dir, new_id(t)); if (!is_dir) made(path, n->id); CHECK(e.size == (is_dir ? v->cb : 0), "a new entry's size"); }
        else CHECK(full, "create %s: %d", path, r);
        audit(t, n, path, 0, 0);
        return;
    }
    if (op < 44) {                              // a write: anywhere, often past the end (a gap)
        if (!(n = pick(t->root, 0, 1))) return;
        node_path(n, path, sizeof(path));
        if (exfat_lookup(v, path, &e) < 0) { CHECK(0, "lookup %s", path); return; }
        nbefore = file_clusters(t, &e, &before);
        uint64_t off;
        switch (rn(4)) {
            case 0: off = n->size; break;
            case 1: off = rn64(n->size + 1); break;
            case 2: off = n->size + rn(big ? 3u << 20 : 100000); break;
            default: off = rn64((big ? 8ull << 20 : 1ull << 20)); break;
        }
        uint32_t len = rn(10) == 0 ? rn(big ? 4u << 20 : 600000) : rn(20000);
        if (!len) len = 1;
        uint8_t *b = (uint8_t *)talloc(len);
        pattern(b, off, len, n->id, ++n->gen);
        snprintf(g_last_op, sizeof(g_last_op), "write %u at %lu of %s (size %lu)", len, (unsigned long)off, path, (unsigned long)n->size);
        int64_t r = exfat_write(v, &e, off, b, len);
        if (r > 0) node_write(n, off, b, (uint64_t)r);
        CHECK(r == (int64_t)len || (full && r <= (int64_t)len), "write %u at %lu of %s: %ld", len, (unsigned long)off, path, (long)r);
        CHECK(e.size == n->size, "handle size after a write: %lu vs %lu", (unsigned long)e.size, (unsigned long)n->size);
        // read back part of it through the same handle
        if (r > 0) {
            uint32_t k = (uint32_t)r > 70000 ? 70000 : (uint32_t)r;
            uint8_t *c = (uint8_t *)talloc(k);
            CHECK(exfat_read(v, &e, off, c, k) == k && !memcmp(c, b, k), "read back what was written to %s", path);
            tfree(c);
        }
        tfree(b);
        audit(t, n, path, before, nbefore);
        tfree(before);
        return;
    }
    if (op < 58) {                              // a read: anywhere, past the end too
        if (!(n = pick(t->root, 0, 1))) return;
        node_path(n, path, sizeof(path));
        if (exfat_lookup(v, path, &e) < 0) { CHECK(0, "lookup %s", path); return; }
        uint64_t off = rn64(n->size + 5000);
        uint32_t len = 1 + rn(200000);
        uint8_t *b = (uint8_t *)talloc(len);
        int64_t r = exfat_read(v, &e, off, b, len);
        int64_t want = off >= n->size ? 0 : (int64_t)(n->size - off < len ? n->size - off : len);
        CHECK(r == want && (!want || !memcmp(b, n->data + off, (size_t)want)), "read %u at %lu of %s: %ld (want %ld)", len, (unsigned long)off, path, (long)r, (long)want);
        tfree(b);
        audit(t, 0, path, 0, 0);
        return;
    }
    if (op < 66) {                              // truncate, shorter or longer
        if (!(n = pick(t->root, 0, 1))) return;
        node_path(n, path, sizeof(path));
        if (exfat_lookup(v, path, &e) < 0) { CHECK(0, "lookup %s", path); return; }
        nbefore = file_clusters(t, &e, &before);
        uint64_t size = rn(3) ? rn64(n->size + 1) : n->size + rn(big ? 5u << 20 : 300000);
        snprintf(g_last_op, sizeof(g_last_op), "truncate %s from %lu to %lu", path, (unsigned long)n->size, (unsigned long)size);
        int r = exfat_truncate(v, &e, size);
        if (r == 0) node_trunc(n, size), n->gen++;
        CHECK(r == 0 || full, "truncate %s to %lu: %d", path, (unsigned long)size, r);
        audit(t, n, path, before, nbefore);
        tfree(before);
        return;
    }
    if (op < 76) {                              // rename: same folder, another folder, into itself
        if (!(n = pick(t->root, 1, 1)) || !n->parent) return;
        node_t *dir = rn(3) ? pick(t->root, 1, 0) : n->parent;
        if (depth(dir) >= 8) dir = t->root;
        node_path(n, path, sizeof(path));
        if (rn(4) == 0) case_variant(n->name, name, sizeof(name));
        else rand_name(name, sizeof(name));
        node_path(dir, p2, sizeof(p2));
        char to[PMAX];
        join(to, sizeof(to), p2, name);
        node_t *there = node_find(dir, name);
        if (g_d.wb) { free(g_if_from); free(g_if_to); g_if_from = strdup(path); g_if_to = strdup(to); }
        snprintf(g_last_op, sizeof(g_last_op), "rename %s -> %s", path, to);
        int r = exfat_rename(v, path, to);
        if (g_if_from) {
            if (r == 0 && g_nren < MAXREN) { g_ren[g_nren].from = g_if_from; g_ren[g_nren].to = g_if_to; g_nren++; }
            else { free(g_if_from); free(g_if_to); }
            g_if_from = g_if_to = 0;
        }
        if (!valid_name(name)) CHECK(r == -1, "rename to a name not allowed: %s", to);
        else if (n->is_dir && node_under(dir, n)) CHECK(r == -1, "a folder moved into itself: %s -> %s: %d", path, to, r);
        else if (there && there != n) CHECK(r == -1, "rename onto an existing '%s': %d", there->name, r);
        else if (r == 0) {
            node_unlink(n);
            memcpy(n->name, name, strlen(name) + 1);        // (a name allowed is at most 255 bytes)
            n->parent = dir; n->next = dir->kids; dir->kids = n;
            n->gen++;
        } else CHECK(full, "rename %s -> %s: %d", path, to, r);
        audit(t, 0, path, 0, 0);
        return;
    }
    if (op < 86) {                              // delete a file, or a folder (not empty: -2)
        if (!(n = pick(t->root, rn(3) == 0, 1)) || !n->parent) return;
        node_path(n, path, sizeof(path));
        if (!n->is_dir && exfat_lookup(v, path, &e) == 0) nbefore = file_clusters(t, &e, &before);
        snprintf(g_last_op, sizeof(g_last_op), "unlink %s", path);
        int r = exfat_unlink(v, path);
        if (n->is_dir && n->kids) CHECK(r == -2, "delete a folder that is not empty: %d", r);
        else {
            CHECK(r == 0, "delete %s: %d", path, r);
            if (r == 0) {
                for (int i = 0; t->own && i < nbefore; i++) t->own[before[i]] = 0;
                node_unlink(n);
                node_free(n);
                n = 0;
            }
        }
        audit(t, 0, path, 0, 0);
        tfree(before);
        return;
    }
    if (op < 92) {                              // look a name up with other cases
        if (!(n = pick(t->root, 1, 1)) || !n->parent) return;
        node_path(n->parent, p2, sizeof(p2));
        case_variant(n->name, name, sizeof(name));
        join(path, sizeof(path), p2, name);
        CHECK(exfat_lookup(v, path, &e) == 0 && (e.attr & 0x10) == (n->is_dir ? 0x10 : 0) && (n->is_dir || e.size == n->size),
              "lookup of %s by another case", path);
        return;
    }
    if (op < 95) {                              // a folder's listing
        n = pick(t->root, 1, 0);
        compare_tree(t, n);
        return;
    }
    if (op < 97) {                              // a modification time
        if (!(n = pick(t->root, 1, 1)) || !n->parent) return;
        node_path(n, path, sizeof(path));
        uint32_t when = 315532800u + rn(0xB0000000u);
        CHECK(exfat_set_mtime(v, path, when) == 0 && exfat_lookup(v, path, &e) == 0 && e.mtime == when, "set_mtime %s: %u -> %u", path, when, e.mtime);
        audit(t, 0, path, 0, 0);
        return;
    }
    // room for a new file, not written (the swap file, a VM's disk)
    node_t *dir = pick(t->root, 1, 0);
    rand_name(name, sizeof(name));
    if (!valid_name(name) || node_find(dir, name)) return;
    node_path(dir, p2, sizeof(p2));
    join(path, sizeof(path), p2, name);
    if (exfat_create(v, path, 0, &e) != 0) { CHECK(full, "create %s", path); return; }
    n = node_new(dir, name, 0, new_id(t));
    made(path, n->id);
    uint64_t bytes = 1 + rn(big ? 8u << 20 : 400000);
    snprintf(g_last_op, sizeof(g_last_op), "prealloc %lu for %s", (unsigned long)bytes, path);
    if (exfat_prealloc(v, &e, bytes) == 0) {
        static exfat_extent_t ext[4096];
        int k = exfat_extents(v, &e, ext, 4096);
        uint64_t secs = 0;
        for (int i = 0; i < k; i++) secs += ext[i].sectors;
        CHECK(k >= 1 && secs * 512 >= bytes && secs * 512 < bytes + v->cb, "extents of a new room: %d runs, %lu sectors for %lu bytes", k, (unsigned long)secs, (unsigned long)bytes);
        if (k < 1 || secs * 512 < bytes) return;
        // the caller writes every byte itself: here straight to the disk, as the swap does
        uint8_t *b = (uint8_t *)talloc(secs * 512);
        memset(b, 0, secs * 512);
        pattern(b, 0, (uint32_t)bytes, n->id, ++n->gen);
        for (int i = 0, o = 0; i < k; o += (int)ext[i].sectors, i++) d_write(&g_d, ext[i].lba, ext[i].sectors, b + (size_t)o * 512, EXFAT_DATA);
        node_write(n, 0, b, bytes);
        tfree(b);
    } else CHECK(full, "prealloc %lu for %s", (unsigned long)bytes, path);
    g_d.nlog = 0;                        // (the test wrote the bytes itself)
    audit(t, n, path, 0, 0);
}

// A volume made by `how` (0: exfat_mkfs, else the mkfs.exfat command line), phases of random calls.
static void random_volume(const char *what, uint64_t lba, uint64_t sectors, const char *mkfs_cmd, long ops, int phases, int big) {
    tv_t t;
    memset(&t, 0, sizeof(t));
    t.lba = lba; t.sectors = sectors;
    disk_new(lba + sectors + 64, lba, lba + sectors);
    // poison around the volume: nothing may be written there
    uint8_t poison[512];
    memset(poison, 0x5C, sizeof(poison));
    for (uint64_t s = 0; s < lba; s++) media_wr(&g_d.m, s, 1, poison);
    for (uint64_t s = lba + sectors; s < lba + sectors + 64; s++) media_wr(&g_d.m, s, 1, poison);
    if (mkfs_cmd) {
        char img[512], cmd[4096];
        snprintf(img, sizeof(img), "%s/test_exfat_ext.img", g_tmp);
        snprintf(cmd, sizeof(cmd), "rm -f '%s' && truncate -s %lu '%s' && %s '%s' > /dev/null 2>&1", img, (unsigned long)(sectors * 512), img, mkfs_cmd, img);
        media_t m;
        if (system(cmd) != 0 || media_load(&m, img) < 0) { printf("SKIP %s: %s failed\n", what, mkfs_cmd); unlink(img); return; }
        uint8_t *b = (uint8_t *)malloc(CH_SECS * 512);
        for (uint64_t s = 0; s < sectors; s += CH_SECS) {
            uint32_t k = sectors - s < CH_SECS ? (uint32_t)(sectors - s) : CH_SECS;
            media_rd(&m, s, k, b);
            media_wr(&g_d.m, lba + s, k, b);
        }
        free(b);
        media_free(&m);
        unlink(img);
    } else CHECK(exfat_mkfs(&g_io, lba, sectors, "Test Vol") == 0, "mkfs %s", what);
    if (tv_mount(&t) < 0) return;
    t.own = (uint32_t *)calloc(t.v->nclus + 2, 4);
    t.root = node_new(0, "", 1, 0);
    t.next_id = 1;
    tv_check(&t, "after mkfs");
    long fails0 = g_fail;
    for (int ph = 0; ph < phases; ph++) {
        t.full_ok = ph == phases - 1;   // the last phase fills the disk
        for (long i = 0; i < ops; i++) {
            if (t.full_ok && rn(3) == 0) {          // big writes until the disk is full
                node_t *n = pick(t.root, 0, 1);
                if (n) {
                    char path[PMAX];
                    exfat_ent_t e;
                    node_path(n, path, sizeof(path));
                    if (exfat_lookup(t.v, path, &e) == 0) {
                        uint32_t len = 1u << 20;
                        uint8_t *b = (uint8_t *)malloc(len);
                        pattern(b, n->size, len, n->id, ++n->gen);
                        int64_t r = exfat_write(t.v, &e, n->size, b, len);
                        if (r > 0) node_write(n, n->size, b, (uint64_t)r);
                        free(b);
                        g_d.nlog = 0;
                    }
                }
            }
            one_op(&t, big);
            if (rn(50) == 0) exfat_synced(t.v);
            if (g_fail - fails0 > 20) break;
        }
        compare_tree(&t, t.root);
        tv_check(&t, "after a phase");
        if (g_fsck) {
            CHECK(exfat_put_away(t.v) == 0, "put away before fsck");
            run_fsck(what, lba, sectors);
        }
        tv_remount(&t, g_fsck || rn(3) != 0);
        if (!t.v) break;
        compare_tree(&t, t.root);
        exfat_synced(t.v);
        if (g_fail - fails0 > 20) { printf("%s: stopping after too many failures\n", what); break; }
    }
    uint32_t nclus = 0, cb = 0;
    if (t.v) {
        nclus = t.v->nclus; cb = t.v->cb;
        tv_check(&t, "at the end");
        CHECK(exfat_put_away(t.v) == 0, "put away at the end");
        uint8_t b[512];
        media_rd(&g_d.m, lba, 1, b);
        CHECK(!(rd16(b + 106) & 2), "VolumeDirty cleared by put_away");
        exfat_unmount(t.v);
    }
    int clean = 1;
    for (uint64_t s = 0; s < lba + sectors + 64; s++) {
        if (s == lba) s = lba + sectors;
        uint8_t b[512];
        media_rd(&g_d.m, s, 1, b);
        if (memcmp(b, poison, 512)) { clean = 0; break; }
    }
    CHECK(clean && g_d.outside == 0 && g_d.bad_kind == 0, "%s: nothing outside the volume touched, every write DATA or META", what);
    CHECK(t.audit_bad == 0, "%s: every write of the right kind (%ld calls audited, %ld wrong)", what, t.audits, t.audit_bad);
    printf("random %s: %ld calls in %d phases, %u clusters of %u B\n", what, t.ops, phases, nclus, cb);
    free(t.own);
    node_free(t.root);
    CHECK(live_blocks() == 0, "%s: every allocation given back (%ld left)", what, live_blocks());
    disk_free();
}

// ---------------------------------------------------------------- unit tests
static void unit_upcase(void) {
    uint8_t b[sizeof(k_upcase)];
    uint32_t sum = 0;
    for (uint32_t i = 0; i < sizeof(k_upcase) / 2; i++) wr16(b + 2 * i, k_upcase[i]);
    for (uint32_t i = 0; i < sizeof(b); i++) sum = ((sum & 1) ? 0x80000000u : 0) + (sum >> 1) + b[i];
    CHECK(sizeof(b) == 5836 && sum == 0xE619D30Du, "the recommended up-case table: %u bytes, checksum %08X", (unsigned)sizeof(b), sum);
    int ok = 1;
    for (int c = 0; c < 128; c++) ok &= g_up[c] == (c >= 'a' && c <= 'z' ? c - 32 : c);
    CHECK(ok && g_up[0xE9] == 0xC9 && g_up[0x3C3] == 0x3A3 && g_up[0x436] == 0x416 && g_up[0xDF] == 0xDF, "mandatory and some other mappings");
}
static void unit_names(void) {
    uint16_t u[300];
    char back[1024];
    static const char *const good[] = { "a", "caf\xc3\xa9", "\xe6\x97\xa5\xe6\x9c\xac", "\xf0\x9f\x98\x80 x", "\xed\xa0\x80" };
    for (unsigned i = 0; i < sizeof(good) / sizeof(good[0]); i++) {
        int n = to16(good[i], (uint32_t)strlen(good[i]), u, 255);
        CHECK(n > 0 && to8(u, n, back, sizeof(back)) == (int)strlen(good[i]) && !strcmp(back, good[i]), "UTF-8 round trip %u", i);
    }
    CHECK(to16("\xf0\x9f\x98\x80", 4, u, 255) == 2 && u[0] == 0xD83D && u[1] == 0xDE00, "a character past the BMP is a surrogate pair");
    static const char *const bad[] = { "\xc0\xaf", "\xe0\x80\xaf", "\xf4\x90\x80\x80", "\x80", "\xc3", "\xe6\x97", "\xff" };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) CHECK(to16(bad[i], (uint32_t)strlen(bad[i]), u, 255) < 0, "bad UTF-8 %u refused", i);
    char l255[300];
    memset(l255, 'a', 255); l255[255] = 0;
    CHECK(to16(l255, 255, u, 255) == 255, "255 units fit");
    l255[255] = 'b'; l255[256] = 0;
    CHECK(to16(l255, 256, u, 255) < 0, "256 units do not");
    // NameHash of "A" (0041h): the bytes 41h, 00h
    exfat_vol_t fake;
    memset(&fake, 0, sizeof(fake));
    uint16_t a = 'a';
    uint16_t h = name_hash(&fake, &a, 1), want = 0;
    want = (uint16_t)(((want & 1) ? 0x8000 : 0) + (want >> 1) + 0x61);    // (no table: 'a' stays 'a' here)
    want = (uint16_t)(((want & 1) ? 0x8000 : 0) + (want >> 1) + 0x00);
    CHECK(h == want, "NameHash");
}
static void unit_times(void) {
    static const uint32_t ts[] = { 315532800u, 315532801u, 951782400u, 1234567891u, 1758800001u, 4102444799u, 4294967295u };
    for (unsigned i = 0; i < sizeof(ts) / sizeof(ts[0]); i++) {
        uint8_t ms;
        uint32_t x = ts_from_unix(ts[i], &ms);
        CHECK(ts_to_unix(x, ms, 0x80) == ts[i], "time %u round trip: %u", ts[i], ts_to_unix(x, ms, 0x80));
    }
    uint8_t ms;
    uint32_t x = ts_from_unix(1000000000u, &ms);            // 2001-09-09 01:46:40 UTC
    CHECK(x == ((21u << 25) | (9u << 21) | (9u << 16) | (1u << 11) | (46u << 5) | 20u) && ms == 0, "2001-09-09 01:46:40 as a timestamp");
    // the same instant written as local time UTC+01:00 (04h) and UTC-05:00 (6Ch = -20)
    uint32_t plus1 = ts_from_unix(1000000000u + 3600, &ms), minus5 = ts_from_unix(1000000000u - 5 * 3600, &ms);
    CHECK(ts_to_unix(plus1, 0, 0x84) == 1000000000u && ts_to_unix(minus5, 0, 0x80 | 0x6C) == 1000000000u, "UTC offsets read back to UTC");
    CHECK(ts_to_unix(plus1, 0, 0x04) == 1000000000u + 3600, "an offset not marked valid is ignored");
    CHECK(ts_from_unix(0, &ms) == ts_from_unix(315532800u, &ms), "times before 1980 are 1980");
}
// mkfs at many sizes: the geometry, the regions inside the partition, mountable, clean
static void unit_mkfs(void) {
    static const uint64_t mib[] = { 1, 2, 3, 31, 32, 33, 100, 256, 257, 1024, 32768, 32769, 300000 };
    for (unsigned i = 0; i < sizeof(mib) / sizeof(mib[0]); i++) {
        if (g_quick && mib[i] > 2000) continue;
        uint64_t sectors = mib[i] * 2048 + (i & 1) * 7, lba = (i % 3) * 2048 + (i % 2);
        disk_new(lba + sectors, lba, lba + sectors);
        int r = exfat_mkfs(&g_io, lba, sectors, i & 1 ? "\xc3\xa9t\xc3\xa9 2026" : "SMOLOS");
        CHECK(r == 0, "mkfs %lu MiB", (unsigned long)mib[i]);
        exfat_vol_t *v = 0;
        int dirty = 1;
        if (r == 0 && exfat_mount(&g_io, lba, sectors, &v, &dirty) == 0) {
            uint32_t want = sectors <= (256ull << 11) ? 4096 : sectors <= (32ull << 21) ? 32768 : 131072;
            CHECK(v->cb == want && !dirty, "%lu MiB: clusters of %u (want %u)", (unsigned long)mib[i], v->cb, want);
            uint64_t heap = v->heap_lba - lba, fat = v->fat_lba - lba;
            CHECK(heap + ((uint64_t)v->nclus << v->cshift) <= sectors && fat >= 24 && fat + v->fat_len <= heap &&
                  (mib[i] < 32 || (heap % 2048 == 0 && fat % 2048 == 0)), "%lu MiB: regions inside and aligned", (unsigned long)mib[i]);
            CHECK(!strcmp(exfat_label(v), i & 1 ? "\xc3\xa9t\xc3\xa9 2026" : "SMOLOS"), "label '%s'", exfat_label(v));
            char rep[512];
            CHECK(exfat_check(v, 0, rep, sizeof(rep)) == 0, "%lu MiB: a new volume checks clean: %s", (unsigned long)mib[i], rep);
            CHECK(exfat_free_bytes(v) + (uint64_t)v->used * v->cb == exfat_total_bytes(v), "free + used = total");
            exfat_unmount(v);
            if (g_fsck && mib[i] <= 40000) run_fsck("a new volume", lba, sectors);
        } else CHECK(0, "mount a new %lu MiB volume", (unsigned long)mib[i]);
        CHECK(g_d.outside == 0, "mkfs stays inside its partition");
        disk_free();
    }
    disk_new(4096, 0, 4096);
    CHECK(exfat_mkfs(&g_io, 0, 1000, "x") < 0, "a volume under 1 MiB is refused");
    disk_free();
}
// Freed clusters are not given out before exfat_synced (or a flush of the
// driver's own); after it they are, and a full disk with freed ones waiting
// flushes and uses them.
static void unit_pending(void) {
    tv_t t;
    memset(&t, 0, sizeof(t));
    t.sectors = 32 * 2048;
    disk_new(t.sectors, 0, t.sectors);
    exfat_mkfs(&g_io, 0, t.sectors, "p");
    if (tv_mount(&t) < 0) return;
    exfat_vol_t *v = t.v;
    exfat_ent_t a, b, c;
    uint8_t *buf = (uint8_t *)malloc(8u << 20);
    memset(buf, 0x77, 8u << 20);
    CHECK(exfat_create(v, "/a", 0, &a) == 0 && exfat_write(v, &a, 0, buf, 1u << 20) == (1 << 20), "file a, 1 MiB");
    uint32_t *ca = 0, *cb = 0;
    int na = file_clusters(&t, &a, &ca);
    exfat_synced(v);
    uint64_t free0 = exfat_free_bytes(v);
    long fl0 = g_d.flushes;
    CHECK(exfat_unlink(v, "/a") == 0, "delete a");
    CHECK(exfat_free_bytes(v) == free0, "a's clusters are not free to give out yet");
    CHECK(exfat_create(v, "/b", 0, &b) == 0 && exfat_write(v, &b, 0, buf, 2u << 20) == (2 << 20), "file b, 2 MiB");
    int nb = file_clusters(&t, &b, &cb), overlap = 0;
    for (int i = 0; i < na; i++) for (int j = 0; j < nb; j++) overlap += ca[i] == cb[j];
    CHECK(overlap == 0 && g_d.flushes == fl0, "b got none of a's clusters (%d shared)", overlap);
    exfat_synced(v);
    CHECK(exfat_free_bytes(v) == free0 + (1u << 20) - (2u << 20), "after the sync a's clusters count as free");
    // fill the disk; the last write must use a's old clusters
    CHECK(exfat_create(v, "/c", 0, &c) == 0, "file c");
    uint64_t off = 0;
    int64_t r;
    while ((r = exfat_write(v, &c, off, buf, 8u << 20)) > 0) off += (uint64_t)r;
    uint32_t *cc = 0;
    int nc = file_clusters(&t, &c, &cc);
    overlap = 0;
    for (int i = 0; i < na; i++) for (int j = 0; j < nc; j++) overlap += ca[i] == cc[j];
    CHECK(overlap == na && exfat_free_bytes(v) == 0, "the full disk used a's clusters (%d of %d)", overlap, na);
    // freed while the disk is full: a write that needs them flushes and takes them
    free(cc); cc = 0;
    long fl1 = g_d.flushes;
    CHECK(exfat_truncate(v, &c, off - (512u << 10)) == 0, "give 512 KiB back");
    CHECK(exfat_free_bytes(v) == 0, "not free before a sync");
    CHECK(exfat_write(v, &c, c.size, buf, 256u << 10) == (256 << 10) && g_d.flushes > fl1, "a write on the full disk flushed and used freed clusters");
    tv_check(&t, "after the pending test");
    CHECK(exfat_put_away(v) == 0, "put away");
    exfat_unmount(v);
    free(ca); free(cb); free(buf);
    disk_free();
}
// sequential I/O goes in runs of sectors, not one by one
static void unit_runs(void) {
    tv_t t;
    memset(&t, 0, sizeof(t));
    t.sectors = 64 * 2048;
    disk_new(t.sectors, 0, t.sectors);
    exfat_mkfs(&g_io, 0, t.sectors, "runs");
    if (tv_mount(&t) < 0) return;
    exfat_ent_t e;
    uint32_t len = 4u << 20;
    uint8_t *buf = (uint8_t *)malloc(len), *back = (uint8_t *)malloc(len);
    for (uint32_t i = 0; i < len; i++) buf[i] = (uint8_t)(i * 7 + (i >> 12));
    exfat_create(t.v, "/seq.bin", 0, &e);
    long w0 = g_d.data_calls;
    CHECK(exfat_write(t.v, &e, 0, buf, len) == len, "4 MiB in one write");
    long calls = g_d.data_calls - w0;
    CHECK(calls <= (long)(len / (RUN_MAX * 512)) + 2, "4 MiB written in %ld calls (runs of %u sectors)", calls, RUN_MAX);
    long r0 = g_d.reads;
    CHECK(exfat_read(t.v, &e, 0, back, len) == len && !memcmp(buf, back, len), "read back");
    CHECK(g_d.reads - r0 <= (long)(len / (RUN_MAX * 512)) + 4, "4 MiB read in %ld calls", g_d.reads - r0);
    // appended in odd pieces: time grows with the size, not its square
    exfat_create(t.v, "/odd.bin", 0, &e);
    long a0 = g_d.writes;
    for (uint32_t off = 0; off < len; ) {
        uint32_t n = 1 + (off * 7 + 1234) % 3001;
        if (n > len - off) n = len - off;
        if (exfat_write(t.v, &e, off, buf + off, n) != n) { CHECK(0, "odd write at %u", off); break; }
        off += n;
    }
    long per = (g_d.writes - a0) / (long)(len / 3000 + 1);
    CHECK(exfat_read(t.v, &e, 0, back, len) == len && !memcmp(buf, back, len), "odd pieces read back");
    CHECK(per < 12, "an appending write costs %ld disk writes", per);
    tv_check(&t, "after the runs test");
    exfat_put_away(t.v);
    exfat_unmount(t.v);
    free(buf); free(back);
    disk_free();
}
static void unit_misc(void) {
    tv_t t;
    memset(&t, 0, sizeof(t));
    t.lba = 2048; t.sectors = 16 * 2048;
    disk_new(t.lba + t.sectors, t.lba, t.lba + t.sectors);
    exfat_mkfs(&g_io, t.lba, t.sectors, "misc");
    if (tv_mount(&t) < 0) return;
    exfat_vol_t *v = t.v;
    exfat_ent_t e, f;
    uint8_t b0[512];
    media_rd(&g_d.m, t.lba, 1, b0);
    CHECK(exfat_probe(b0) == 1, "probe: exFAT");
    b0[3] = 'F';
    CHECK(exfat_probe(b0) == 0, "probe: not exFAT");
    CHECK(exfat_create(v, "/dir", 1, &e) == 0 && exfat_create(v, "/DIR", 1, &e) == 1 && exfat_create(v, "/Dir", 0, &e) == -1, "create: made, existed, other kind");
    CHECK(exfat_create(v, "/dir/sub", 1, &e) == 0 && exfat_rename(v, "/dir", "/dir/sub/x") == -1, "a folder cannot move into its own child");
    CHECK(exfat_rename(v, "/dir", "/dir") == 0 && exfat_rename(v, "/dir", "/DIR") == 0 && exfat_lookup(v, "/dir", &e) == 0, "rename to itself, in another case");
    exfat_dirent_t de;
    CHECK(exfat_readdir(v, "/", 0, &de) == 0 && !strcmp(de.name, "DIR") && exfat_readdir(v, "/", 1, &de) == 1, "the case of the new spelling is kept");
    CHECK(exfat_unlink(v, "/DIR") == -2 && exfat_unlink(v, "/dir/sub") == 0 && exfat_unlink(v, "/dir") == 0, "delete: not empty (-2), then empty");
    CHECK(exfat_create(v, "/f", 0, &f) == 0 && exfat_write(v, &f, 5000, "xyz", 3) == 3 && f.size == 5003 && f.valid == 5003, "a write past the end");
    uint8_t buf[6000];
    CHECK(exfat_read(v, &f, 0, buf, sizeof(buf)) == 5003 && zeros(buf, 5000) && !memcmp(buf + 5000, "xyz", 3), "the gap reads as zeros");
    CHECK(exfat_truncate(v, &f, 100000) == 0 && f.valid == 5003 && f.size == 100000, "longer: ValidDataLength stays");
    memset(buf, 0xEE, sizeof(buf));
    CHECK(exfat_read(v, &f, 5000, buf, 6000) == 6000 && !memcmp(buf, "xyz", 3) && zeros(buf + 3, 5997), "past ValidDataLength: zeros");
    CHECK(exfat_truncate(v, &f, 5001) == 0 && f.valid == 5001 && exfat_truncate(v, &f, 0) == 0 && f.first == 0, "shorter, then empty");
    CHECK(exfat_set_label(v, "Nouveau \xc3\xa9t\xc3\xa9") == 0 && !strcmp(exfat_label(v), "Nouveau \xc3\xa9t\xc3\xa9"), "set_label");
    CHECK(exfat_set_label(v, "far too long a label") < 0 && exfat_set_label(v, "a:b") < 0, "labels too long or with : are refused");
    // NoFatChain grows into a run that does not follow: it becomes a FAT chain
    exfat_ent_t g, h;
    uint8_t blk[4096];
    memset(blk, 0x42, sizeof(blk));
    CHECK(exfat_create(v, "/g", 0, &g) == 0 && exfat_write(v, &g, 0, blk, 4096) == 4096 && g.nofat, "one cluster: NoFatChain");
    CHECK(exfat_create(v, "/h", 0, &h) == 0 && exfat_write(v, &h, 0, blk, 4096) == 4096, "a file right after it");
    long fl = g_d.flushes;
    CHECK(exfat_write(v, &g, 4096, blk, 4096) == 4096 && !g.nofat && g_d.flushes > fl, "the first file grows: a FAT chain now (with a barrier)");
    uint8_t back[8192];
    exfat_ent_t g2;
    CHECK(exfat_lookup(v, "/g", &g2) == 0 && !g2.nofat && exfat_read(v, &g2, 0, back, 8192) == 8192 && !memcmp(back, blk, 4096) && !memcmp(back + 4096, blk, 4096), "and reads back");
    // a folder with many entries grows by clusters
    char p[64];
    int made = 0;
    for (int i = 0; i < 300; i++) { snprintf(p, sizeof(p), "/many/file number %03d with a longer name", i); if (i == 0) exfat_create(v, "/many", 1, &e); made += exfat_create(v, p, 0, &e) == 0; }
    exfat_lookup(v, "/many", &e);
    CHECK(made == 300 && e.size > v->cb && e.size % v->cb == 0, "a folder of 300 files: %lu bytes", (unsigned long)e.size);
    int listed = 0;
    while (exfat_readdir(v, "/many", (uint32_t)listed, &de) == 0) listed++;
    CHECK(listed == 300, "all 300 listed");
    for (int i = 0; i < 300; i += 2) { snprintf(p, sizeof(p), "/many/file number %03d with a longer name", i); exfat_unlink(v, p); }
    uint64_t sz = e.size;
    for (int i = 0; i < 100; i++) { snprintf(p, sizeof(p), "/many/new %03d", i); exfat_create(v, p, 0, &e); }
    exfat_lookup(v, "/many", &e);
    CHECK(e.size == sz, "deleted entries are used again (the folder did not grow)");
    tv_check(&t, "misc");
    CHECK(exfat_put_away(v) == 0, "put away");
    exfat_unmount(v);
    if (g_fsck) run_fsck("the misc volume", t.lba, t.sectors);
    disk_free();
}

// ---------------------------------------------------------------- files past 4 GiB
static void big(void) {
    tv_t t;
    memset(&t, 0, sizeof(t));
    t.sectors = 64ull << 21;                    // 64 GiB
    disk_new(t.sectors, 0, t.sectors);
    CHECK(exfat_mkfs(&g_io, 0, t.sectors, "BIG") == 0, "mkfs 64 GiB");
    if (tv_mount(&t) < 0) return;
    exfat_vol_t *v = t.v;
    CHECK(v->cb == 131072, "clusters of 128 KiB");
    exfat_ent_t e;
    exfat_extent_t ext[8];
    uint64_t five = 5ull << 30;
    CHECK(exfat_create(v, "/vm.img", 0, &e) == 0 && exfat_prealloc(v, &e, five) == 0 && e.size == five && e.valid == five && e.nofat,
          "prealloc 5 GiB: one run");
    CHECK(exfat_extents(v, &e, ext, 8) == 1 && (uint64_t)ext[0].sectors * 512 == five, "its extent");
    uint32_t len = 1u << 20;
    uint8_t *b = (uint8_t *)malloc(len), *c = (uint8_t *)malloc(len);
    pattern(b, 0, len, 0x01020304, 1);
    uint64_t at = (4ull << 30) - 300000;
    CHECK(exfat_write(v, &e, at, b, len) == len && exfat_read(v, &e, at, c, len) == len && !memcmp(b, c, len), "1 MiB across 4 GiB");
    // a new file written at 4.5 GiB: 4.5 GiB of zeros first
    exfat_ent_t s;
    uint64_t far = (9ull << 29) + 12345;
    time_t t0 = time(0);
    CHECK(exfat_create(v, "/sparse.bin", 0, &s) == 0 && exfat_write(v, &s, far, b, 65536) == 65536 && s.size == far + 65536 && s.valid == far + 65536,
          "a write at 4.5 GiB into a new file");
    printf("big: 4.5 GiB of zeros written in %ld s\n", (long)(time(0) - t0));
    CHECK(exfat_read(v, &s, far, c, 65536) == 65536 && !memcmp(b, c, 65536) && exfat_read(v, &s, 2ull << 30, c, 4096) == 4096 && zeros(c, 4096), "read back: the bytes, and zeros before");
    CHECK(exfat_truncate(v, &s, 6ull << 30) == 0 && exfat_read(v, &s, (6ull << 30) - 4096, c, 4096) == 4096 && zeros(c, 4096), "longer to 6 GiB: zeros");
    CHECK(exfat_truncate(v, &s, 3ull << 30) == 0 && s.valid == 3ull << 30, "shorter to 3 GiB");
    // a FAT chain past 4 GiB: two files grown in turns, then one made longer
    exfat_ent_t f1, f2;
    exfat_create(v, "/frag1", 0, &f1);
    exfat_create(v, "/frag2", 0, &f2);
    for (int i = 0; i < 40; i++) {
        pattern(b, (uint64_t)i * v->cb, v->cb, 0x0A0B0C0D, 2);
        exfat_write(v, &f1, (uint64_t)i * v->cb, b, v->cb);
        exfat_write(v, &f2, (uint64_t)i * v->cb, b, v->cb);
    }
    CHECK(!f1.nofat && !f2.nofat, "files grown in turns are FAT chains");
    CHECK(exfat_truncate(v, &f1, five) == 0, "a FAT chain made 5 GiB long");
    uint64_t marks[] = { (4ull << 30) - 1000, (4ull << 30) + (3u << 20), (4ull << 30) + (10u << 20) + 777777, five - len };
    for (unsigned i = 0; i < 4; i++) {
        pattern(b, marks[i], len, 0x11223344, 3 + i);
        CHECK(exfat_write(v, &f1, marks[i], b, len) == len, "write 1 MiB at %lu of the chain", (unsigned long)marks[i]);
    }
    for (unsigned i = 0; i < 4; i++) {
        pattern(b, marks[i], len, 0x11223344, 3 + i);
        exfat_ent_t r;
        CHECK(exfat_lookup(v, "/frag1", &r) == 0 && exfat_read(v, &r, marks[i], c, len) == len && !memcmp(b, c, len), "read back 1 MiB at %lu", (unsigned long)marks[i]);
    }
    CHECK(exfat_extents(v, &f1, ext, 8) < 0, "more runs than asked for: -1");
    exfat_extent_t *many = (exfat_extent_t *)malloc(4096 * sizeof(*many));
    int k = exfat_extents(v, &f1, many, 4096);
    uint64_t secs = 0;
    for (int i = 0; i < k; i++) secs += many[i].sectors;
    CHECK(k > 1 && secs * 512 == five, "its extents: %d runs covering 5 GiB", k);
    free(many);
    tv_check(&t, "on the 64 GiB volume");
    tv_remount(&t, 1);
    if (t.v) {
        exfat_ent_t r;
        pattern(b, marks[2], len, 0x11223344, 5);
        CHECK(exfat_lookup(t.v, "/frag1", &r) == 0 && r.size == five && exfat_read(t.v, &r, marks[2], c, len) == len && !memcmp(b, c, len), "after a remount");
        CHECK(exfat_lookup(t.v, "/vm.img", &r) == 0 && r.size == five && r.nofat, "vm.img after a remount");
        tv_check(&t, "after the remount");
        CHECK(exfat_put_away(t.v) == 0, "put away");
        exfat_unmount(t.v);
        if (g_fsck) run_fsck("the 64 GiB volume", 0, t.sectors);
    }
    uint64_t chunks = 0;
    for (uint64_t i = 0; i < g_d.m.nch; i++) chunks += g_d.m.ch[i] != 0;
    printf("big: 64 GiB volume, files of 5 GiB (a run and a FAT chain) and one written at 4.5 GiB; %lu MiB of the disk held in memory\n",
           (unsigned long)(chunks * CH_SECS / 2048));
    free(b); free(c);
    disk_free();
}

// ---------------------------------------------------------------- power cuts
// The disk after a cut against two models: `done` (the tree at the last
// commit the driver or the cache finished) and `now` (the tree when the
// power went). A file that is the same in both (same id, path and version)
// must be whole; every file's bytes may carry only its own tag.
static long g_cut_files, g_cut_whole, g_cut_bad;
static char g_cut_rep[1024];
static node_t *by_id(node_t *n, uint32_t id) {
    if (!n->is_dir && n->id == id) return n;
    for (node_t *k = n->kids; k; k = k->next) { node_t *x = by_id(k, id); if (x) return x; }
    return 0;
}
static void cut_explain(tv_t *t, node_t *done, node_t *now, const char *p, exfat_ent_t *e, const uint8_t *b) {
    printf("  file %s: size %lu valid %lu first %u nofat %d; order %d, cut %s; call under way: %s\n", p, (unsigned long)e->size,
           (unsigned long)e->valid, e->first, e->nofat, g_d.order, g_d.cut_done ? "at a commit" : "?", g_last_op);
    uint32_t last = 0;
    for (uint64_t x = 0; x + 16 <= e->size; x += 16) {
        uint32_t id = rd32(b + x);
        if (b[x] && b[x + 1] && b[x + 2] && b[x + 3] && id != last) {
            char q[PMAX] = "?", r[PMAX] = "?";
            node_t *a = by_id(done, id), *z = by_id(now, id);
            if (a) node_path(a, q, sizeof(q));
            if (z) node_path(z, r, sizeof(r));
            uint64_t c = e->nofat ? e->first + x / t->v->cb : 0;
            printf("  from byte %lu (cluster %lu if a run): tag %08X: at the commit %s, now %s\n", (unsigned long)x, (unsigned long)c, id, q, r);
            last = id;
        }
    }
    printf("  repair said: %s", g_cut_rep);
    for (int i = 0; i < g_nren; i++) printf("  renamed since the commit: %s -> %s\n", g_ren[i].from, g_ren[i].to);
    if (g_if_from) printf("  being renamed: %s -> %s\n", g_if_from, g_if_to);
}
// may the file at path p hold bytes tagged id? Yes if it is that file at
// the last commit or now, or that file under a name it had or was getting
// since the last commit.
static int same_path(const char *a, const char *b) { const char *r = under(a, b); return r && !*r; }
// the file at p is file `id` at the commit, now, or made since
static int id_at(node_t *done, node_t *now, const char *p, uint32_t id) {
    node_t *x;
    if (((x = node_at(done, p)) && !x->is_dir && x->id == id) || ((x = node_at(now, p)) && !x->is_dir && x->id == id)) return 1;
    for (int i = 0; i < g_nmade; i++) if (g_made[i].id == id && same_path(g_made[i].path, p)) return 1;
    return 0;
}
static int tag_ok(node_t *done, node_t *now, const char *p, uint32_t id) {
    char q[PMAX], r[PMAX];
    if (id_at(done, now, p, id)) return 1;
    snprintf(q, sizeof(q), "%s", p);
    for (int i = 0; i < g_nren; i++) {             // an old name: moved on through the renames that followed
        const char *rest = under(q, g_ren[i].from);
        if (!rest) continue;
        moved(r, sizeof(r), g_ren[i].to, rest);
        snprintf(q, sizeof(q), "%s", r);
        if (id_at(done, now, q, id)) return 1;
    }
    snprintf(q, sizeof(q), "%s", p);
    if (g_if_to) {                                  // the new name of the rename under way
        const char *rest = under(q, g_if_to);
        if (rest) { moved(r, sizeof(r), g_if_from, rest); snprintf(q, sizeof(q), "%s", r); if (id_at(done, now, q, id)) return 1; }
    }
    for (int i = g_nren - 1; i >= 0; i--) {        // a new name: back through the renames that led to it
        const char *rest = under(q, g_ren[i].to);
        if (!rest) continue;
        moved(r, sizeof(r), g_ren[i].from, rest);
        snprintf(q, sizeof(q), "%s", r);
        if (id_at(done, now, q, id)) return 1;
    }
    return 0;
}
static void cut_verify(tv_t *t, node_t *done, node_t *now, const char *dir) {
    exfat_dirent_t de;
    for (uint32_t i = 0; exfat_readdir(t->v, dir, i, &de) == 0; i++) {
        char p[PMAX];
        if (join(p, sizeof(p), dir, de.name) < 0) continue;
        if (de.is_dir) { cut_verify(t, done, now, p); continue; }
        exfat_ent_t e;
        uint8_t *b = 0;
        if (exfat_lookup(t->v, p, &e) < 0 || read_all(t, &e, &b) < 0) { CHECK(0, "after a cut: read %s", p); continue; }
        g_cut_files++;
        uint32_t id = 0;
        int ok = 1;
        for (uint64_t x = 0; x < e.size && ok; x++) {
            uint32_t j = (uint32_t)(x % 16);
            if (j == 0 && x + 4 <= e.size && b[x] && b[x + 1] && b[x + 2] && b[x + 3]) {
                uint32_t this_id = rd32(b + x);
                if (!id) id = this_id;
                if (this_id != id) ok = 0;
            }
            if (j < 4 && b[x] && id && b[x] != (uint8_t)(id >> (8 * j))) ok = 0;
            if (j >= 8 && b[x] && b[x] != (uint8_t)((x / 16) >> (8 * (j - 8)))) ok = 0;
        }
        if (id && !tag_ok(done, now, p, id)) ok = 0;
        if (!ok && g_cut_bad++ < 5) {
            printf("FAIL after a cut: %s holds bytes that are not its own (tag %08X)\n", p, id);
            cut_explain(t, done, now, p, &e, b);
        }
        g_fail += !ok; g_pass += ok;
        free(b);
    }
}
static void cut_whole(tv_t *t, node_t *done, node_t *now, node_t *n) {
    char p[PMAX];
    node_path(n, p, sizeof(p));
    node_t *z = node_at(now, p);
    if (!z || z->id != n->id || z->gen != n->gen) return;          // changed since: may be either
    if (g_if_from && under(p, g_if_from)) return;                   // (being renamed when the power went)
    if (n->is_dir) {
        exfat_ent_t e;
        if (n->parent) CHECK(exfat_lookup(t->v, p, &e) == 0 && (e.attr & 0x10), "after a cut: folder %s is there", p);
        for (node_t *k = n->kids; k; k = k->next) cut_whole(t, done, now, k);
        return;
    }
    g_cut_whole++;
    compare_file(t, n, p);
}
// (static: a power cut longjmps out of the driver, and what changed since
// the sigsetjmp must not live in a register)
static tv_t g_pt;
static node_t *g_done;
static media_t g_clean;
static long g_cuts_in_driver, g_cuts_between;
static void powercut(long rounds) {
    static long dirty_ok, repaired, rd;
    tv_t *t = &g_pt;
    for (rd = 0; rd < rounds; rd++) {
        memset(t, 0, sizeof(*t));
        t->sectors = (12 + rn(20)) * 2048;
        disk_new(t->sectors, 0, t->sectors);
        exfat_mkfs(&g_io, 0, t->sectors, "cut");
        if (tv_mount(t) < 0) return;
        t->root = node_new(0, "", 1, 0);
        t->next_id = 1 + (uint32_t)rd * 1000;
        t->full_ok = 1;
        for (int i = 0; i < 30; i++) one_op(t, 0);                  // some files first
        CHECK(exfat_put_away(t->v) == 0, "put away before the cuts");
        media_copy(&g_clean, &g_d.m);
        g_done = node_clone(t->root, 0);
        g_d.wb = 1;
        g_d.order = (int)rn(3);
        g_d.commits = 0;
        g_d.cut_at = 1 + rn(40);
        ren_clear();
        if (!sigsetjmp(g_jmp, 1)) {
            for (int i = 0; i < 2000 && !g_d.cut_done; i++) {
                one_op(t, 0);
                if (rn(5) == 0) {                                      // the cache writes its round out
                    if (wb_commit(&g_d)) break;
                    exfat_synced(t->v);
                    node_free(g_done);
                    g_done = node_clone(t->root, 0);
                    ren_clear();
                }
            }
            if (!g_d.cut_done) { g_d.cut_at = g_d.commits + 1; wb_commit(&g_d); }
            g_cuts_between++;
        } else g_cuts_in_driver++;
        // the power went: the volume in memory is gone, and so is what the cache held
        kfree_all();
        tfree_all();
        t->v = 0;
        g_d.wb = 0;
        pw_clear(&g_d);
        int dirty = 0;
        if (exfat_mount(&g_io, 0, t->sectors, &t->v, &dirty) != 0) { CHECK(0, "cut %ld: mount after the cut", rd); goto next; }
        CHECK(dirty || media_same(&g_clean, &g_d.m), "cut %ld: a changed volume says it was not put away", rd);
        dirty_ok += dirty;
        char rep[1024], rep2[1024];
        int r1 = exfat_check(t->v, 1, rep, sizeof(rep));
        int r2 = exfat_check(t->v, 0, rep2, sizeof(rep2));
        CHECK(r1 >= 0 && r2 == 0, "cut %ld: repaired (%d: %s) then clean (%d: %s)", rd, r1, rep, r2, rep2);
        repaired += r1 == 1;
        snprintf(g_cut_rep, sizeof(g_cut_rep), "%s", rep);
        if (g_verbose && r1) printf("cut %ld: %s", rd, rep);
        cut_verify(t, g_done, t->root, "/");
        cut_whole(t, g_done, t->root, g_done);
        CHECK(exfat_put_away(t->v) == 0, "put away after the cut");
        exfat_unmount(t->v);
        if (g_fsck && rd % 10 == 0) run_fsck("a volume repaired after a power cut", 0, t->sectors);
    next:
        ren_clear();
        media_free(&g_clean);
        node_free(g_done);
        node_free(t->root);
        CHECK(live_blocks() == 0, "cut %ld: memory given back", rd);
        disk_free();
    }
    long cuts_in_driver = g_cuts_in_driver, cuts_between = g_cuts_between;
    printf("powercut: %ld rounds (%ld cut inside a flush of the driver, %ld between calls), %ld came back dirty, %ld needed repairs;"
           " %ld files read after the cuts, %ld synced files whole, %ld with bytes of another\n",
           rounds, cuts_in_driver, cuts_between, dirty_ok, repaired, g_cut_files, g_cut_whole, g_cut_bad);
}

// ---------------------------------------------------------------- fuzz
#define FUZZ_IO (4L << 20)                      // sector accesses a round may make
static void on_alarm(int sig) { (void)sig; if (g_in_round) siglongjmp(g_jmp, 3); }
static long g_fz_files, g_fz_dirs, g_fz_bytes;
static void fz_walk(exfat_vol_t *v, const char *path, int depth) {
    if (depth > 10) return;
    g_fz_dirs++;
    exfat_dirent_t d;
    for (uint32_t i = 0; i < 500 && exfat_readdir(v, path, i, &d) == 0; i++) {
        char sub[1024];
        snprintf(sub, sizeof(sub), "%s/%s", strcmp(path, "/") ? path : "", d.name);
        if (strlen(sub) > 900) continue;
        if (d.is_dir) { fz_walk(v, sub, depth + 1); continue; }
        exfat_ent_t e;
        if (exfat_lookup(v, sub, &e) != 0) continue;
        g_fz_files++;
        uint8_t buf[16384];
        uint64_t n = e.size > (128u << 10) ? (128u << 10) : e.size;
        for (uint64_t off = 0; off < n; ) {
            int64_t r = exfat_read(v, &e, off, buf, sizeof(buf));
            if (r <= 0) break;
            off += (uint64_t)r; g_fz_bytes += r;
        }
    }
}
typedef struct { uint64_t off; uint32_t n; } fzset_t;      // an entry set in the seed: byte offset, entries
static fzset_t g_sets[4096];
static int g_nsets;
static uint64_t g_dirclu[512];
static int g_ndirclu;
static void fz_sets(exfat_vol_t *v, exfat_ent_t *d) {
    if (g_ndirclu < 512 && d->first) g_dirclu[g_ndirclu++] = d->first;
    for (uint32_t idx = 0; idx < d->size / 32; idx++) {
        uint8_t *p = ent_ptr(v, d, idx, 0);
        if (!p || !p[0]) break;
        if (p[0] != T_FILE) continue;
        eset_t s;
        if (set_read(v, d, idx, &s, v->ntmp) != 0) continue;
        uint64_t off = (uint64_t)idx * 32, lba = clus_lba(v, chain_at(v, d, (uint32_t)(off >> v->cbits))) + ((off & (v->cb - 1)) >> 9);
        if (((off & (v->cb - 1)) + (s.nsec + 1u) * 32) <= v->cb && g_nsets < 4096) {
            g_sets[g_nsets].off = lba * 512 + (off & 511);
            g_sets[g_nsets].n = s.nsec + 1u;
            g_nsets++;
        }
        if (s.attr & A_DIR) {
            exfat_ent_t c;
            ent_fill(v, &c, &s, d);
            fz_sets(v, &c);
        }
        idx += s.nsec;
    }
}
static void fz_fix_set(uint8_t *img, uint64_t off, uint32_t n) {
    uint16_t sum = sum_entry(0, img + off, 1);
    for (uint32_t k = 1; k < n; k++) sum = sum_entry(sum, img + off + 32 * k, 0);
    wr16(img + off + 2, sum);
}
static void fz_fix_boot(uint8_t *img) {
    uint32_t s = boot_sum(img);
    for (int i = 0; i < 128; i++) wr32(img + 11 * 512 + i * 4, s);
}
typedef struct { uint64_t fat_lba, heap_lba; uint32_t cshift, cbits, cb, root, used, bmc0, upc0; } geo_t;
static void damage(uint8_t *img, uint64_t size, const geo_t *g) {
    uint64_t fat = (g->fat_lba) * 512, heap = g->heap_lba * 512;
    uint32_t used = g->used + 2;
    int k = 1 + (int)rn(5);
    while (k--) {
        switch (rn(16)) {
            case 0: img[rn(512)] = (uint8_t)rnd64(); if (rn(2)) fz_fix_boot(img); break;
            case 1: {
                static const int offs[] = { 72, 80, 84, 88, 92, 96, 104, 106, 108, 109, 110 };
                int o = offs[rn(11)];
                uint64_t x = rn(2) ? ~0ull : rn(3) ? rnd64() : rn(64);
                if (o == 72) wr64(img + o, x);
                else if (o >= 108) img[o] = (uint8_t)x;
                else if (o >= 104) wr16(img + o, (uint16_t)x);
                else wr32(img + o, (uint32_t)x);
                if (rn(5)) fz_fix_boot(img);
                break;
            }
            case 2: img[512 * (1 + rn(23)) + rn(512)] = (uint8_t)rnd64(); break;
            case 3: case 4: {                                   // a FAT entry
                uint32_t c = 2 + rn(used + 10), x;
                switch (rn(6)) {
                    case 0: x = c; break;
                    case 1: x = 2 + rn(used + 10); break;
                    case 2: x = 0; break;
                    case 3: x = BADCL; break;
                    case 4: x = EOC; break;
                    default: x = (uint32_t)rnd64(); break;
                }
                wr32(img + fat + (uint64_t)c * 4, x);
                break;
            }
            case 5: img[(g->heap_lba + ((uint64_t)(g->bmc0 - 2) << g->cshift)) * 512 + rn(64)] ^= (uint8_t)(1u << rn(8)); break;
            case 6: img[(g->heap_lba + ((uint64_t)(g->upc0 - 2) << g->cshift)) * 512 + rn(5836)] = (uint8_t)rnd64(); break;
            case 7: case 8: case 9: case 10: {                  // a field of an entry set, its checksum made right (mostly)
                if (!g_nsets) break;
                fzset_t *s = &g_sets[rn((uint32_t)g_nsets)];
                uint8_t *e = img + s->off;
                switch (rn(12)) {
                    case 0: e[32 * rn(s->n)] = (uint8_t)rnd64(); break;                 // an entry's type
                    case 1: e[1] = (uint8_t)rn(256); break;                             // SecondaryCount
                    case 2: e[32 + 3] = (uint8_t)rn(256); break;                        // NameLength
                    case 3: wr16(e + 32 + 4, (uint16_t)rnd64()); break;                 // NameHash
                    case 4: wr32(e + 32 + 20, rn(2) ? 2 + rn(used + 20) : (uint32_t)rnd64()); break;   // FirstCluster
                    case 5: wr64(e + 32 + 24, rn(2) ? ~0ull >> rn(40) : rn64(1ull << 34)); break;      // DataLength
                    case 6: wr64(e + 32 + 8, rnd64() >> rn(64)); break;                 // ValidDataLength
                    case 7: e[32 + 1] = (uint8_t)rn(256); break;                        // NoFatChain, AllocationPossible
                    case 8: wr16(e + 4, (uint16_t)rnd64()); break;                      // attributes
                    case 9: wr16(e + 64 + 2 + 2 * rn(15), (uint16_t)(rn(2) ? '/' : rnd64())); break;   // a character of the name
                    case 10: memcpy(e + 32, e + 64, 32); break;
                    default: wr32(e + 12, (uint32_t)rnd64()); break;                    // a timestamp
                }
                if (rn(4)) fz_fix_set(img, s->off, s->n);
                break;
            }
            case 11: wr32(img + fat + (uint64_t)g->root * 4, rn(2) ? g->root : 2 + rn(used)); break;   // the root's chain
            case 12: {                                          // a run of random bytes in a folder cluster
                if (!g_ndirclu) break;
                uint64_t off = (g->heap_lba + ((g_dirclu[rn((uint32_t)g_ndirclu)] - 2) << g->cshift)) * 512 + rn(g->cb - 64);
                for (int i = 0; i < 64; i++) img[off + i] = (uint8_t)rnd64();
                break;
            }
            case 13: {                                          // a copy of an entry set in another folder cluster
                if (!g_nsets || !g_ndirclu) break;
                fzset_t *s = &g_sets[rn((uint32_t)g_nsets)];
                uint64_t to = (g->heap_lba + ((g_dirclu[rn((uint32_t)g_ndirclu)] - 2) << g->cshift)) * 512 + 32 * rn(g->cb / 32 - s->n);
                memmove(img + to, img + s->off, (size_t)s->n * 32);
                break;
            }
            case 14: {                                          // a folder cluster's link pointing into another folder
                if (g_ndirclu < 2) break;
                wr32(img + fat + g_dirclu[rn((uint32_t)g_ndirclu)] * 4, (uint32_t)g_dirclu[rn((uint32_t)g_ndirclu)]);
                break;
            }
            default: {                                          // random bytes anywhere in the metadata
                uint64_t off = rn64(heap + ((uint64_t)(used + 8) << g->cbits));
                if (off + 16 < size) for (int i = 0; i < 16; i++) img[off + i] = (uint8_t)rnd64();
                break;
            }
        }
    }
}
static void fz_seed(exfat_vol_t *v) {
    exfat_ent_t e, f1, f2;
    uint8_t buf[8192];
    const char *dirs[] = { "/Users", "/Users/bob", "/Users/bob/Documents", "/system", "/d0", "/d0/d1", "/d0/d1/d2", "/d0/d1/d2/d3" };
    for (unsigned i = 0; i < 8; i++) exfat_create(v, dirs[i], 1, &e);
    for (int i = 0; i < 50; i++) {
        char p[128];
        snprintf(p, sizeof(p), "/Users/bob/file %02d \xe6\x97\xa5\xe6\x9c\xac %s", i, i % 2 ? "x" : "a much longer name for this one.txt");
        if (exfat_create(v, p, 0, &e) == 0) { memset(buf, 'a' + i % 26, sizeof(buf)); exfat_write(v, &e, 0, buf, (uint32_t)(i * 97)); }
    }
    exfat_create(v, "/big.bin", 0, &e);
    for (uint32_t off = 0; off < 300000; off += sizeof(buf)) { memset(buf, (int)(off >> 13), sizeof(buf)); exfat_write(v, &e, off, buf, sizeof(buf)); }
    exfat_create(v, "/frag1", 0, &f1);
    exfat_create(v, "/frag2", 0, &f2);
    for (int i = 0; i < 20; i++) { exfat_write(v, &f1, (uint64_t)i * 4096, buf, 4096); exfat_write(v, &f2, (uint64_t)i * 4096, buf, 4096); }
    exfat_create(v, "/sparse", 0, &e);
    exfat_write(v, &e, 0, "hello", 5);
    exfat_truncate(v, &e, 200000);
    exfat_create(v, "/room", 0, &e);
    exfat_prealloc(v, &e, 100000);
    exfat_create(v, "/empty.txt", 0, &e);
    exfat_create(v, "/system/users.cfg", 0, &e);
    exfat_write(v, &e, 0, "user=1000:bob\n", 14);
}
static long g_fz_mounted, g_fz_refused, g_fz_hangs, g_fz_unclean, g_fz_fatal, g_fz_fsck;
static exfat_vol_t *g_fv;
static void fuzz(long rounds) {
    uint64_t sectors = 16 * 2048;
    disk_new(sectors, 0, sectors);
    exfat_mkfs(&g_io, 0, sectors, "FUZZ");
    exfat_vol_t *v = 0;
    int dirty;
    if (exfat_mount(&g_io, 0, sectors, &v, &dirty) != 0) { CHECK(0, "fuzz: mount the seed"); return; }
    fz_seed(v);
    exfat_ent_t r;
    root_ent(v, &r);
    g_nsets = g_ndirclu = 0;
    fz_sets(v, &r);
    geo_t g = { v->fat_lba, v->heap_lba, v->cshift, v->cbits, v->cb, v->root, v->used, v->bmc[0], v->upc[0] };
    CHECK(exfat_check(v, 0, 0, 0) == 0 && exfat_put_away(v) == 0, "fuzz: the seed is clean");
    exfat_unmount(v);
    uint8_t *seed = (uint8_t *)malloc(sectors * 512), *img = (uint8_t *)malloc(sectors * 512);
    media_rd(&g_d.m, 0, (uint32_t)sectors, seed);
    signal(SIGALRM, on_alarm);
    for (long it = 0; it < rounds; it++) {
        memcpy(img, seed, sectors * 512);
        damage(img, sectors * 512, &g);
        media_free(&g_d.m);
        media_init(&g_d.m, sectors);
        media_wr(&g_d.m, 0, (uint32_t)sectors, img);
        g_d.budget = FUZZ_IO;
        struct itimerval tv = { { 0, 0 }, { 20, 0 } };
        g_fv = 0;
        int j = sigsetjmp(g_jmp, 1);
        if (j) {
            g_in_round = 0;
            { struct itimerval off = { { 0, 0 }, { 0, 0 } }; setitimer(ITIMER_REAL, &off, 0); }
            if (g_fz_hangs++ < 5) {
                char name[600];
                snprintf(name, sizeof(name), "%s/test_exfat_hang_%ld.img", g_tmp, it);
                FILE *f = fopen(name, "wb");
                if (f) { fwrite(img, 512, sectors, f); fclose(f); }
                printf("HANG: fuzz round %ld: %s (image kept as %s)\n", it, j == 2 ? "too many sector accesses" : "more than 20 s", name);
            }
            kfree_all();                // the round's volume, abandoned
            continue;
        }
        exfat_vol_t *fv = 0;
        g_in_round = 1;
        setitimer(ITIMER_REAL, &tv, 0);
        if (exfat_mount(&g_io, 0, sectors, &fv, &dirty) != 0) { g_fz_refused++; g_in_round = 0; goto stop; }
        g_fv = fv;
        g_fz_mounted++;
        fz_walk(fv, "/", 0);
        exfat_ent_t e;
        static const char *const paths[] = { "/Users/bob/Documents", "/big.bin", "/nope/x", "/d0/d1/d2/d3", "/frag1", "/sparse" };
        exfat_lookup(fv, paths[rn(6)], &e);
        if (rn(2)) {
            char p[64];
            uint8_t buf[5000];
            memset(buf, 'x', sizeof(buf));
            snprintf(p, sizeof(p), "/new%u.txt", rn(1000));
            if (exfat_create(fv, p, 0, &e) == 0) { exfat_write(fv, &e, rn(9000), buf, 1 + rn(sizeof(buf))); exfat_truncate(fv, &e, rn(20000)); }
            if (exfat_lookup(fv, "/frag1", &e) == 0 && !(e.attr & A_DIR)) exfat_write(fv, &e, rn(100000), buf, 1 + rn(sizeof(buf)));
            exfat_rename(fv, "/Users/bob/file 03 \xe6\x97\xa5\xe6\x9c\xac x", "/d0/moved");
            exfat_unlink(fv, "/empty.txt");
            exfat_create(fv, "/Users/bob/newdir", 1, &e);
            exfat_free_bytes(fv);
        }
        char rep[1024], rep2[1024];
        int r1 = exfat_check(fv, 1, rep, sizeof(rep));
        int r2 = exfat_check(fv, 0, rep2, sizeof(rep2));
        if (r1 >= 0 && r2 == 1 && strstr(rep2, "cannot be repaired")) g_fz_fatal++;
        else if (r1 >= 0 && r2 != 0) {
            if (g_fz_unclean++ < 5) {
                char name[600];
                snprintf(name, sizeof(name), "%s/test_exfat_unclean_%ld.img", g_tmp, it);
                FILE *f = fopen(name, "wb");
                if (f) { fwrite(img, 512, sectors, f); fclose(f); }
                printf("FAIL fuzz round %ld: repaired (%d: %s) but not clean (%d: %s); damaged image kept as %s\n", it, r1, rep, r2, rep2, name);
            }
        }
        fz_walk(fv, "/", 0);
        exfat_put_away(fv);
        g_in_round = 0;
        { struct itimerval off = { { 0, 0 }, { 0, 0 } }; setitimer(ITIMER_REAL, &off, 0); }
        exfat_unmount(fv);
        g_fv = 0;
        if (g_fsck && r2 == 0 && g_fz_fsck < rounds / 50 + 1 && rn(20) == 0) { g_fz_fsck++; run_fsck("a repaired fuzz volume", 0, sectors); }
    stop:
        g_in_round = 0;
        { struct itimerval off = { { 0, 0 }, { 0, 0 } }; setitimer(ITIMER_REAL, &off, 0); }
        CHECK(live_blocks() == 0, "fuzz round %ld: memory given back", it);
        if ((it + 1) % 1000 == 0) printf("fuzz %ld/%ld\n", it + 1, rounds);
    }
    g_d.budget = -1;
    kfree_all();
    CHECK(g_fz_hangs == 0, "fuzz: no hang (%ld)", g_fz_hangs);
    CHECK(g_fz_unclean == 0, "fuzz: every repaired volume checks clean (%ld did not)", g_fz_unclean);
    printf("fuzz: %ld rounds: %ld mounted, %ld refused, %ld hangs, %ld not clean after a repair, %ld beyond repair;"
           " %ld folders, %ld files, %ld bytes read; fsck.exfat on %ld repaired volumes\n",
           rounds, g_fz_mounted, g_fz_refused, g_fz_hangs, g_fz_unclean, g_fz_fatal, g_fz_dirs, g_fz_files, g_fz_bytes, g_fz_fsck);
    free(seed); free(img);
    disk_free();
}

// ---------------------------------------------------------------- files for the other tools
static int mount_file(const char *img, uint64_t lba, exfat_vol_t **v) {
    media_t m;
    if (media_load(&m, img) < 0) { printf("cannot read %s\n", img); return -1; }
    disk_new(m.sectors, lba, m.sectors);
    media_free(&g_d.m);
    g_d.m = m;
    int dirty;
    if (exfat_mount(&g_io, lba, m.sectors - lba, v, &dirty) != 0) { printf("cannot mount %s at %lu\n", img, (unsigned long)lba); return -1; }
    if (dirty) { char rep[512]; int r = exfat_check(*v, 1, rep, sizeof(rep)); printf("%s was not put away: check %d: %s", img, r, rep); }
    return 0;
}
// check a volume in a file: without repair, with, and again (the file is not changed)
static int mode_checkimg(const char *img, uint64_t lba) {
    media_t m;
    if (media_load(&m, img) < 0) { printf("cannot read %s\n", img); return 1; }
    disk_new(m.sectors, lba, m.sectors);
    media_free(&g_d.m);
    g_d.m = m;
    exfat_vol_t *v;
    int dirty = 0;
    if (exfat_mount(&g_io, lba, m.sectors - lba, &v, &dirty) != 0) { printf("%s does not mount\n", img); return 1; }
    char rep[2048];
    for (int pass = 0; pass < 3; pass++) {
        int r = exfat_check(v, pass > 0, rep, sizeof(rep));
        printf("check %s (%s): %d\n%s", img, pass == 0 ? "without repair" : "with repair", r, rep);
    }
    exfat_unmount(v);
    disk_free();
    return 0;
}
static int mode_mkimg(const char *img, uint64_t mib, uint64_t lba) {
    disk_new(lba + mib * 2048, lba, lba + mib * 2048);
    int r = exfat_mkfs(&g_io, lba, mib * 2048, "SMOLOS");
    if (r == 0) r = media_save(&g_d.m, img, 0, lba + mib * 2048);
    printf("mkimg %s: %s\n", img, r == 0 ? "ok" : "failed");
    disk_free();
    return r ? 1 : 0;
}
// the driver writes a tree of files (content from the seed) and a manifest of it
static int mode_seed(const char *img, uint64_t lba, const char *manifest, uint64_t seed) {
    exfat_vol_t *v;
    if (mount_file(img, lba, &v) < 0) return 1;
    g_rng ^= seed * 0x2545F4914F6CDD1Dull;
    FILE *mf = fopen(manifest, "w");
    static const char *const dirs[] = { "/C made", "/C made/sub dir", "/C made/\xc3\xa9t\xc3\xa9", "/C made/sub dir/deep" };
    for (unsigned i = 0; i < 4; i++) { exfat_ent_t e; exfat_create(v, dirs[i], 1, &e); fprintf(mf, "D %s\n", dirs[i]); }
    int files = 0;
    for (int i = 0; i < 40; i++) {
        char p[512], nm[400];
        rand_name(nm, 300);
        if (!valid_name(nm)) continue;
        snprintf(p, sizeof(p), "%s/%s", dirs[rn(4)], nm);
        exfat_ent_t e;
        if (exfat_create(v, p, 0, &e) != 0) continue;
        uint32_t size = rn(5) == 0 ? rn(3u << 20) : rn(70000);
        uint8_t *b = (uint8_t *)malloc(size ? size : 1);
        for (uint32_t k = 0; k < size; k++) b[k] = (uint8_t)rnd64();
        // written in pieces, some past the end, so gaps and chains happen too
        uint32_t off = 0;
        while (off < size) { uint32_t n = 1 + rn(200000); if (n > size - off) n = size - off; exfat_write(v, &e, off, b + off, n); off += n; }
        if (rn(4) == 0 && size) { exfat_truncate(v, &e, size + 5000); size += 5000; b = (uint8_t *)realloc(b, size); memset(b + size - 5000, 0, 5000); }
        fprintf(mf, "F %u %016llx %s\n", size, (unsigned long long)fnv(b, size, 0xCBF29CE484222325ull), p);
        free(b);
        files++;
    }
    fclose(mf);
    char rep[512];
    int r = exfat_check(v, 0, rep, sizeof(rep));
    exfat_put_away(v);
    exfat_unmount(v);
    media_save(&g_d.m, img, 0, g_d.m.sectors);
    printf("seed %s: %d files; check %d: %s", img, files, r, rep);
    disk_free();
    return r ? 1 : 0;
}
static int mode_verify(const char *img, uint64_t lba, const char *manifest) {
    exfat_vol_t *v;
    if (mount_file(img, lba, &v) < 0) return 1;
    FILE *mf = fopen(manifest, "r");
    if (!mf) { printf("cannot read %s\n", manifest); return 1; }
    char line[2048];
    int ok = 0, bad = 0;
    while (fgets(line, sizeof(line), mf)) {
        line[strcspn(line, "\n")] = 0;
        exfat_ent_t e;
        if (line[0] == 'D') {
            if (exfat_lookup(v, line + 2, &e) == 0 && (e.attr & A_DIR)) ok++;
            else { bad++; printf("verify: folder %s missing\n", line + 2); }
            continue;
        }
        unsigned long long size, h;
        int pos = 0;
        if (sscanf(line, "F %llu %llx %n", &size, &h, &pos) < 2 || !pos) continue;
        const char *p = line + pos;
        uint8_t *b = 0;
        tv_t t = { 0 };
        t.v = v;
        if (exfat_lookup(v, p, &e) != 0 || e.size != size || read_all(&t, &e, &b) < 0 || fnv(b, size, 0xCBF29CE484222325ull) != h) {
            bad++;
            printf("verify: %s differs\n", p);
        } else ok++;
        free(b);
    }
    fclose(mf);
    char rep[512];
    int r = exfat_check(v, 0, rep, sizeof(rep));
    exfat_unmount(v);
    printf("verify %s: %d match, %d differ; check %d: %s", img, ok, bad, r, rep);
    disk_free();
    return bad || r ? 1 : 0;
}

// ---------------------------------------------------------------- main
static void mode_random(long ops) {
    random_volume("64 MiB by exfat_mkfs", 0, 64 * 2048, 0, ops, 4, 0);
    random_volume("300 MiB at LBA 6144 by exfat_mkfs (32 KiB clusters)", 6144, 300 * 2048, 0, ops, 3, 1);
    random_volume("12 MiB by exfat_mkfs (a full disk)", 1, 12 * 2048, 0, ops, 3, 0);
    if (g_fsck) {
        random_volume("48 MiB by mkfs.exfat -c 4K", 0, 48 * 2048, "mkfs.exfat -c 4K", ops, 3, 0);
        random_volume("24 MiB by mkfs.exfat -c 512", 0, 24 * 2048, "mkfs.exfat -c 512", ops / 2, 2, 0);
        random_volume("40 MiB by mkfs.exfat -c 1K", 2048, 40 * 2048, "mkfs.exfat -c 1K", ops, 3, 0);
        random_volume("600 MiB by mkfs.exfat -c 128K", 0, 600 * 2048, "mkfs.exfat -c 128K", ops, 3, 1);
        random_volume("100 MiB by mkfs.exfat", 0, 100 * 2048, "mkfs.exfat", ops, 3, 0);
    }
}
int main(int argc, char **argv) {
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "--seed") && i + 1 < argc) g_rng ^= (uint64_t)atoll(argv[++i]) * 0x2545F4914F6CDD1Dull;
        else if (!strcmp(argv[i], "--quick")) g_quick = 1;
        else if (!strcmp(argv[i], "--fsck")) g_fsck = 1;
        else if (!strcmp(argv[i], "--verbose")) g_verbose = 1;
        else if (!strcmp(argv[i], "--tmp") && i + 1 < argc) g_tmp = argv[++i];
    }
    setvbuf(stdout, 0, _IOLBF, 0);
    up_init();
    const char *mode = i < argc ? argv[i++] : "all";
    long n = i < argc ? atol(argv[i]) : 0;
    int rc = 0;
    if (!strcmp(mode, "mkimg") && i + 1 < argc) return mode_mkimg(argv[i], (uint64_t)atoll(argv[i + 1]), i + 2 < argc ? (uint64_t)atoll(argv[i + 2]) : 0);
    if (!strcmp(mode, "seed") && i + 3 < argc) return mode_seed(argv[i], (uint64_t)atoll(argv[i + 1]), argv[i + 2], (uint64_t)atoll(argv[i + 3]));
    if (!strcmp(mode, "verify") && i + 2 < argc) return mode_verify(argv[i], (uint64_t)atoll(argv[i + 1]), argv[i + 2]);
    if (!strcmp(mode, "checkimg") && i < argc) return mode_checkimg(argv[i], i + 1 < argc ? (uint64_t)atoll(argv[i + 1]) : 0);
    int all = !strcmp(mode, "all");
    if (all || !strcmp(mode, "unit")) {
        unit_upcase(); unit_names(); unit_times(); unit_mkfs(); unit_pending(); unit_runs(); unit_misc();
        printf("unit: done\n");
    }
    if (all || !strcmp(mode, "random")) mode_random(n && !all ? n : g_quick ? 300 : 1500);
    if (all || !strcmp(mode, "big")) big();
    if (all || !strcmp(mode, "powercut")) powercut(n && !all ? n : g_quick ? 60 : 400);
    if (all || !strcmp(mode, "fuzz")) fuzz(n && !all ? n : g_quick ? 1000 : 10000);
    if (g_fsck) printf("fsck.exfat -n: %ld clean, %ld not\n", g_fsck_ok, g_fsck_bad);
    CHECK(g_fsck_bad == 0, "fsck.exfat found every image clean");
    printf("test_exfat: %ld passed, %ld failed\n", g_pass, g_fail);
    rc = g_fail ? 1 : 0;
    return rc;
}
