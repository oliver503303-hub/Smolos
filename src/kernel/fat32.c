// SmolOS — FAT32 driver (v5.0, roadmap item 4).
//
// A real on-disk file system with directories, long file names and
// files of any size, readable by every other OS. The volume is the
// disk's first partition (type 0x0C); Setup and the build format it
// with the same layout (tools/fat32.py is the host-side twin used to
// seed and to verify images).
//
// Design:
//   - One volume. All metadata I/O (boot sector, FAT, directories) goes
//     through a small direct-mapped sector cache (write-through, so a
//     power cut in QEMU never loses more than the last operation).
//     File data is read/written straight through the ATA driver in
//     whole-sector runs; partial sectors take the cache path.
//   - Files are addressed by a fat_ent_t: first cluster, size, attr and
//     the position of the directory entry, plus a cluster cursor so
//     sequential reads/writes do not rewalk the chain.
//   - Long names are stored as VFAT LFN entries with an 8.3 alias
//     (~N when needed) and looked up case-insensitively.
//   - The caller (vfs.c) serialises access; nothing here locks.

#include "kernel.h"
#include "fat32.h"
#if defined(SERVER_BUILD) && !defined(HOST_FUZZ) && !defined(HOST_TEST)
// v5.6 Phase 6: the Server Edition reads and writes through the disk cache
// (srv_bcache.c: write-through, so the disk gets the same writes in the
// same order, each flushed); fat_mkfs writes the disk directly.
// v5.7: several volumes, each on its disk (FAT_DEV: the current volume's;
// C:'s is the system disk)
#include "bcache.h"
#include "srv_bdev.h"
#define FAT_DEV    ((bdev_t *)(g_ctx->dev ? g_ctx->dev : bdev_system()))
#define DISK_READ(l, n, b)      bcache_read_dev(FAT_DEV, (l), (n), (b))
#define DISK_WRITE(l, n, b)     bcache_write_dev(FAT_DEV, (l), (n), (b))
#define DISK_WRITE_RAW(l, n, b) bdev_write(FAT_DEV, (l), (n), (b), 1)
#else
#define DISK_READ  ata_read_sectors
#define DISK_WRITE ata_write_sectors
#define DISK_WRITE_RAW ata_write_sectors
#endif

#define SEC 512
static inline int k_tolower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static inline int k_toupper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
#define ATTR_RO   0x01
#define ATTR_HID  0x02
#define ATTR_SYS  0x04
#define ATTR_VOL  0x08
#define ATTR_DIR  0x10
#define ATTR_ARCH 0x20
#define ATTR_LFN  0x0F
#define EOC       0x0FFFFFF8u
#define BAD       0x0FFFFFF7u

// v5.7: everything that belongs to one volume, in one context. The other
// editions have one volume and use only the first context; the Server
// Edition makes one a volume (fat_vol_new) and vfs.c picks the one each
// call is on (fat_use, under its lock). The names below (V, C, g_rd, ...)
// are the current context's.
#define CACHE_N 128
struct fat_ctx {
    struct {
        int      mounted;
        uint32_t base;          // partition LBA
        uint32_t sectors;
        uint32_t spc, reserved, nfats, fatsz, root, cs;
        uint32_t fat_lba, data_lba, nclusters;
        uint32_t next_free;
        uint32_t free_count;    // -1 = unknown
        char     label[12];
    } v;
    uint8_t (*data)[SEC];                                   // the cache's lines
    struct { uint32_t lba; int valid; uint8_t *d; } c[CACHE_N];
    uint32_t hits, misses;
    struct { int valid; uint32_t dir_first, index, slot, gen; } rd;   // fat_readdir()'s resume point
    uint32_t dir_gen;                                       // bumped by every folder change
    uint32_t fsinfo;                                        // the FSInfo sector in the partition, 0 = none
    void    *dev;                                           // (Server Edition) its disk; 0 = the system disk
    void    *mem;                                           // (a context of fat_vol_new: its allocation)
};
// Cache lines are 512-byte aligned so a pointer into one can be turned
// back into its sector base with p - (p % SEC) (dir_slot_ptr callers).
static uint8_t g_cache_data[CACHE_N][SEC] __attribute__((aligned(512)));
static struct fat_ctx g_ctx0 = { .data = g_cache_data };
static struct fat_ctx *g_ctx = &g_ctx0;
#define V              (g_ctx->v)
#define C              (g_ctx->c)
#define g_cache_hits   (g_ctx->hits)
#define g_cache_misses (g_ctx->misses)
#define g_rd           (g_ctx->rd)
#define g_dir_gen      (g_ctx->dir_gen)
#define g_fsinfo       (g_ctx->fsinfo)

// ---------------------------------------------------------------- cache
static void cache_setup(void) { for (int i = 0; i < CACHE_N; i++) { C[i].d = g_ctx->data[i]; C[i].valid = 0; } }

static void cache_invalidate_all(void) { cache_setup(); }
static void cache_drop(uint32_t lba, uint32_t n) {
    for (uint32_t k = 0; k < n; k++) { int i = (int)((lba + k) % CACHE_N); if (C[i].valid && C[i].lba == lba + k) C[i].valid = 0; }
}
static int rd_sec(uint32_t lba, uint8_t **out) {
    int i = (int)(lba % CACHE_N);
    if (C[i].valid && C[i].lba == lba) { g_cache_hits++; *out = C[i].d; return 0; }
    if (DISK_READ(lba, 1, C[i].d) < 0) { C[i].valid = 0; return -1; }
    C[i].valid = 1; C[i].lba = lba; g_cache_misses++;
    *out = C[i].d;
    return 0;
}
static int wr_sec(uint32_t lba, const uint8_t *d) {
    int i = (int)(lba % CACHE_N);
    if (DISK_WRITE(lba, 1, d) < 0) { C[i].valid = 0; return -1; }
    if (C[i].d != d) memcpy(C[i].d, d, SEC);
    C[i].valid = 1; C[i].lba = lba;
    return 0;
}

// ---------------------------------------------------------------- FAT
static uint32_t clus_lba(uint32_t c) { return V.data_lba + (c - 2) * V.spc; }
static int fat_get(uint32_t c, uint32_t *out) {
    if (c < 2 || c >= V.nclusters + 2) return -1;
    uint8_t *s; uint32_t lba = V.fat_lba + (c * 4) / SEC;
    if (rd_sec(lba, &s) < 0) return -1;
    uint32_t v; memcpy(&v, s + (c * 4) % SEC, 4);
    *out = v & 0x0FFFFFFF;
    return 0;
}
static int fat_set(uint32_t c, uint32_t val) {
    if (c < 2 || c >= V.nclusters + 2) return -1;
    for (uint32_t k = 0; k < V.nfats; k++) {
        uint8_t *s; uint32_t lba = V.fat_lba + k * V.fatsz + (c * 4) / SEC;
        if (rd_sec(lba, &s) < 0) return -1;
        uint32_t old; memcpy(&old, s + (c * 4) % SEC, 4);
        uint32_t v = (old & 0xF0000000u) | (val & 0x0FFFFFFF);
        memcpy(s + (c * 4) % SEC, &v, 4);
        if (wr_sec(lba, s) < 0) return -1;
    }
    return 0;
}
static int is_eoc(uint32_t v) { return v >= EOC; }

static int zero_cluster(uint32_t c) {
    static uint8_t z[SEC];
    memset(z, 0, SEC);
    uint32_t lba = clus_lba(c);
    for (uint32_t k = 0; k < V.spc; k++) if (DISK_WRITE(lba + k, 1, z) < 0) return -1;
    cache_drop(lba, V.spc);
    return 0;
}

// Allocate one cluster (zeroed), link it after `prev` if given.
static uint32_t alloc_cluster(uint32_t prev) {
    uint32_t start = V.next_free >= 2 && V.next_free < V.nclusters + 2 ? V.next_free : 2;
    for (uint32_t n = 0; n < V.nclusters; n++) {
        uint32_t c = start + n;
        if (c >= V.nclusters + 2) c -= V.nclusters;
        uint32_t v;
        if (fat_get(c, &v) < 0) return 0;
        if (v == 0) {
            if (fat_set(c, EOC | 0x0FFFFFFF) < 0) return 0;
            if (prev && fat_set(prev, c) < 0) return 0;
            if (zero_cluster(c) < 0) return 0;
            V.next_free = c + 1;
            if (V.free_count != 0xFFFFFFFFu) V.free_count--;
            return c;
        }
    }
    return 0;
}
#ifdef SERVER_BUILD
// v5.6 (Server): a chain is freed in runs of FAT sectors, FAT by FAT, as
// fat_prealloc takes one: freed an entry at a time, each a flushed sector
// write in both FATs, a 1 GiB file (262,144 clusters) took 524,288 writes,
// many minutes under the file system's lock (deleting a VM with its disk
// held every shell). The same entries end up 0, in the same FATs. The
// chain is walked FREE_BATCH clusters at a time (static: vfs.c serialises).
#define FREE_BATCH 4096
#define FREE_RUN   16                               // FAT sectors a write
static void free_chain(uint32_t c) {
    static uint32_t cl[FREE_BATCH];
    static uint8_t buf[FREE_RUN * SEC];
    int guard = 0;
    while (c >= 2 && !is_eoc(c) && c != BAD) {
        uint32_t n = 0;
        while (n < FREE_BATCH && c >= 2 && !is_eoc(c) && c != BAD && guard++ < (int)V.nclusters + 2) {
            uint32_t nx;
            if (fat_get(c, &nx) < 0) { c = 0; break; }
            cl[n++] = c;
            c = nx;
        }
        if (!n) return;
        for (uint32_t k = 0; k < V.nfats; k++) {
            uint32_t base = V.fat_lba + k * V.fatsz;
            for (uint32_t i = 0; i < n; ) {
                // the entries of this run: while the next one's sector is within FREE_RUN of s0 and not before it
                uint32_t s0 = cl[i] * 4 / SEC, m = 1, j = i;
                while (j < n && cl[j] * 4 / SEC >= s0 && cl[j] * 4 / SEC < s0 + FREE_RUN) {
                    if (cl[j] * 4 / SEC + 1 - s0 > m) m = cl[j] * 4 / SEC + 1 - s0;
                    j++;
                }
                if (DISK_READ(base + s0, m, buf) < 0) return;
                for (uint32_t q = i; q < j; q++) {
                    uint8_t *at = buf + (cl[q] * 4 - s0 * SEC);
                    uint32_t v;
                    memcpy(&v, at, 4);
                    if (k == 0 && (v & 0x0FFFFFFF)) {       // (counted once, even in a chain that loops)
                        if (V.free_count != 0xFFFFFFFFu) V.free_count++;
                        if (cl[q] < V.next_free) V.next_free = cl[q];
                    }
                    v &= 0xF0000000u;
                    memcpy(at, &v, 4);
                }
                if (DISK_WRITE(base + s0, m, buf) < 0) return;
                cache_drop(base + s0, m);
                i = j;
            }
        }
        if (guard > (int)V.nclusters + 2) return;
    }
}
#else
static void free_chain(uint32_t c) {
    int guard = 0;
    while (c >= 2 && !is_eoc(c) && c != BAD && guard++ < (int)V.nclusters + 2) {
        uint32_t nx;
        if (fat_get(c, &nx) < 0) return;
        fat_set(c, 0);
        if (V.free_count != 0xFFFFFFFFu) V.free_count++;
        if (c < V.next_free) V.next_free = c;
        c = nx;
    }
}
#endif

// Cluster number `idx` clusters into the chain starting at first (0 if
// the chain is shorter). Uses/updates the cursor in e.
static uint32_t chain_at(fat_ent_t *e, uint32_t idx) {
    uint32_t c, i;
    if (e->cur_clus >= 2 && e->cur_idx <= idx) { c = e->cur_clus; i = e->cur_idx; }
    else { c = e->first; i = 0; }
    if (c < 2) return 0;
    while (i < idx) {
        uint32_t nx;
        if (fat_get(c, &nx) < 0 || nx < 2 || is_eoc(nx) || nx == BAD) return 0;
        c = nx; i++;
    }
    e->cur_clus = c; e->cur_idx = i;
    return c;
}
// The chain's last cluster and its length. v5.6: walks on from the
// handle's cursor (valid: truncating resets it, and so does another handle
// changing the file, vfs.c's sync_siblings) instead of from the first
// cluster: every fat_write walked the whole chain, so writing a big file
// took time growing with the square of its size (an SMB upload of 4 MiB
// hit the client's 20 s request timeout).
static uint32_t chain_last_of(fat_ent_t *e, uint32_t *count) {
    uint32_t c = e->first, n = 0, last = 0;
    if (e->cur_clus >= 2 && e->first >= 2) { c = e->cur_clus; n = e->cur_idx; }
    while (c >= 2 && !is_eoc(c) && c != BAD && n <= V.nclusters) {
        last = c; n++;
        uint32_t nx; if (fat_get(c, &nx) < 0) break;
        c = nx;
    }
    if (count) *count = n;
    return last;
}
static uint32_t chain_last(uint32_t first, uint32_t *count) {
    uint32_t c = first, n = 0, last = 0;
    while (c >= 2 && !is_eoc(c) && c != BAD && n <= V.nclusters) {
        last = c; n++;
        uint32_t nx; if (fat_get(c, &nx) < 0) break;
        c = nx;
    }
    if (count) *count = n;
    return last;
}

// ---------------------------------------------------------------- time
static uint32_t days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (uint32_t)(era * 146097 + (int)doe - 719468);
}
static uint32_t dos_to_unix(uint16_t t, uint16_t d) {
    int y = 1980 + (d >> 9), m = (d >> 5) & 15, day = d & 31;
    if (m < 1) m = 1;
    if (day < 1) day = 1;
    return days_from_civil(y, m, day) * 86400u + (uint32_t)((t >> 11) * 3600 + ((t >> 5) & 63) * 60 + (t & 31) * 2);
}
static void now_dos(uint16_t *t, uint16_t *d) {
    rtc_time_t r; rtc_read(&r);
    if (r.year < 1980) r.year = 1980;
    *d = (uint16_t)(((r.year - 1980) << 9) | (r.month << 5) | r.day);
    *t = (uint16_t)((r.hour << 11) | (r.minute << 5) | (r.second / 2));
}

// ---------------------------------------------------------------- dir entries
#define DIR_MAX_SLOTS 65536u          // 32-byte entries in one folder (FAT's own limit: 2 MiB)
typedef struct __attribute__((packed)) {
    uint8_t  name[11];
    uint8_t  attr, ntres, ctime_tenth;
    uint16_t ctime, cdate, adate, clus_hi, mtime, mdate, clus_lo;
    uint32_t size;
} dirent_raw_t;

// Directory as a stream of 32-byte slots: slot i lives in cluster
// i*32/cs of the directory chain (root included).
typedef struct { uint32_t first; fat_ent_t cur; } dirwalk_t;

static int dir_slot_ptr(fat_ent_t *dir, uint32_t slot, uint8_t **ptr, uint32_t *lba_out, int grow) {
    if (slot >= DIR_MAX_SLOTS) return -1;
    uint32_t off = slot * 32;
    uint32_t cidx = off / V.cs;
    uint32_t c = chain_at(dir, cidx);
    if (!c) {
        if (!grow) return -1;
        uint32_t last_n; uint32_t last = chain_last(dir->first, &last_n);
        if (!last) return -1;
        // grow by as many clusters as needed (normally one)
        while (last_n <= cidx) {
            uint32_t nc = alloc_cluster(last);
            if (!nc) return -1;
            last = nc; last_n++;
        }
        c = chain_at(dir, cidx);
        if (!c) return -1;
    }
    uint32_t lba = clus_lba(c) + (off % V.cs) / SEC;
    uint8_t *s;
    if (rd_sec(lba, &s) < 0) return -1;
    *ptr = s + (off % SEC);
    *lba_out = lba;
    return 0;
}

static void ent_from_raw(fat_ent_t *e, const dirent_raw_t *r, uint32_t dir_first, uint32_t slot) {
    memset(e, 0, sizeof(*e));
    e->first = ((uint32_t)r->clus_hi << 16) | r->clus_lo;
    if (e->first == 1) e->first = 0;
    e->size = r->size;
    e->attr = r->attr;
    e->dir_first = dir_first;
    e->slot = slot;
    e->mtime = dos_to_unix(r->mtime, r->mdate);
}

// Iterate the directory `dir`: returns 1 with an entry (name filled
// from the LFN chain or the short name), 0 at the end, -1 on error.
// *slot is the cursor (in/out); lfn_start receives the first slot of
// the entry's LFN run (== main slot when there is none).
static int dir_next(fat_ent_t *dir, uint32_t *slot, char *name, int name_cap, fat_ent_t *out, uint32_t *lfn_start) {
    uint16_t lfn[260]; int lfn_len = -1; uint8_t lfn_sum = 0; uint32_t lfn_first = 0; int lfn_ok = 0;
    for (;;) {
        uint8_t *p; uint32_t lba;
        // v5.4: a folder has at most DIR_MAX_SLOTS entries (the FAT limit).
        // A damaged or crafted disk whose folder clusters loop back, with
        // no end marker, made every scan of that folder endless.
        if (*slot >= DIR_MAX_SLOTS) return 0;
        if (dir_slot_ptr(dir, *slot, &p, &lba, 0) < 0) return 0;
        uint32_t here = (*slot)++;
        if (p[0] == 0) return 0;                       // end of directory
        if (p[0] == 0xE5) { lfn_len = -1; continue; }  // deleted
        if (p[11] == ATTR_LFN) {
            int seq = p[0] & 0x1F;
            if (seq < 1 || seq > 20) { lfn_len = -1; continue; }
            if (p[0] & 0x40) { memset(lfn, 0, sizeof(lfn)); lfn_len = seq * 13; lfn_sum = p[13]; lfn_first = here; lfn_ok = 1; }
            if (lfn_len < 0 || p[13] != lfn_sum) { lfn_ok = 0; continue; }
            uint16_t part[13];
            memcpy(part, p + 1, 10); memcpy(part + 5, p + 14, 12); memcpy(part + 11, p + 28, 4);
            for (int i = 0; i < 13; i++) lfn[(seq - 1) * 13 + i] = part[i];
            continue;
        }
        if (p[11] & ATTR_VOL) { lfn_len = -1; continue; }
        const dirent_raw_t *r = (const dirent_raw_t *)p;
        // checksum of the short name
        uint8_t sum = 0;
        for (int i = 0; i < 11; i++) sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + r->name[i]);
        int n = 0;
        if (lfn_len > 0 && lfn_ok && sum == lfn_sum) {
            for (int i = 0; i < lfn_len && lfn[i] && lfn[i] != 0xFFFF && n < name_cap - 1; i++)
                name[n++] = lfn[i] < 0x80 ? (char)lfn[i] : '?';
            name[n] = 0;
        } else {
            lfn_first = here;
            for (int i = 0; i < 8 && r->name[i] != ' ' && n < name_cap - 1; i++)
                name[n++] = (r->ntres & 0x08) ? (char)k_tolower(r->name[i]) : (char)r->name[i];
            if (r->name[8] != ' ') {
                if (n < name_cap - 1) name[n++] = '.';
                for (int i = 8; i < 11 && r->name[i] != ' ' && n < name_cap - 1; i++)
                    name[n++] = (r->ntres & 0x10) ? (char)k_tolower(r->name[i]) : (char)r->name[i];
            }
            name[n] = 0;
            if (name[0] == 0x05) name[0] = (char)0xE5;
        }
        if (out) ent_from_raw(out, r, dir->first, here);
        if (lfn_start) *lfn_start = lfn_first;
        return 1;
    }
}

static int name_eq(const char *a, const char *b) {
    while (*a && *b) { if (k_tolower((uint8_t)*a) != k_tolower((uint8_t)*b)) return 0; a++; b++; }
    return *a == 0 && *b == 0;
}

static void root_ent(fat_ent_t *e) {
    memset(e, 0, sizeof(*e));
    e->first = V.root; e->attr = ATTR_DIR; e->is_root = 1;
}

// Find `name` in `dir`.
static int dir_find(fat_ent_t *dir, const char *name, fat_ent_t *out, uint32_t *lfn_start) {
    uint32_t slot = 0; char nm[256];
    fat_ent_t d = *dir;
    for (;;) {
        fat_ent_t e; uint32_t ls;
        int r = dir_next(&d, &slot, nm, sizeof(nm), &e, &ls);
        if (r <= 0) return -1;
        if (name_eq(nm, name)) { if (out) *out = e; if (lfn_start) *lfn_start = ls; return 0; }
    }
}

// Split path into components and walk from the root. `parent` gets the
// directory containing the last component, `last` the component text.
// Returns 0 if the full path resolves (out filled), 1 if only the parent
// resolved (the last component does not exist), -1 on error.
static int walk(const char *path, fat_ent_t *parent, char *last, int last_cap, fat_ent_t *out, uint32_t *lfn_start) {
    fat_ent_t cur; root_ent(&cur);
    const char *p = path;
    last[0] = 0;
    if (out) *out = cur;
    for (;;) {
        while (*p == '/' || *p == '\\') p++;
        if (!*p) { if (parent) *parent = cur; return 0; }   // path names a directory we already have
        int n = 0;
        while (p[n] && p[n] != '/' && p[n] != '\\') n++;
        if (n >= last_cap) return -1;
        memcpy(last, p, (size_t)n); last[n] = 0;
        const char *rest = p + n;
        while (*rest == '/' || *rest == '\\') rest++;
        if (!strcmp(last, ".")) { p = rest; continue; }
        fat_ent_t e; uint32_t ls;
        if (!(cur.attr & ATTR_DIR)) return -1;
        if (dir_find(&cur, last, &e, &ls) < 0) {
            if (parent) *parent = cur;
            return *rest ? -1 : 1;
        }
        if (!strcmp(last, "..") && e.first == 0) root_ent(&e);
        if (!*rest) { if (parent) *parent = cur; if (out) *out = e; if (lfn_start) *lfn_start = ls; return 0; }
        cur = e;
        p = rest;
    }
}

// ---------------------------------------------------------------- short names
static int short_char_ok(uint8_t c) {
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '~' || c == '!' || c == '#' || c == '$' || c == '%' || c == '&' || c == '@' || c == '^' || c == '{' || c == '}';
}
static int short_exists(fat_ent_t *dir, const uint8_t *sn) {
    uint32_t slot = 0; fat_ent_t d = *dir;
    for (;;) {
        uint8_t *p; uint32_t lba;
        if (dir_slot_ptr(&d, slot, &p, &lba, 0) < 0) return 0;
        if (p[0] == 0) return 0;
        if (p[0] != 0xE5 && p[11] != ATTR_LFN && !memcmp(p, sn, 11)) return 1;
        slot++;
    }
}
// Build an 8.3 alias for name. Returns 1 if the name needs LFN entries.
static int make_short(fat_ent_t *dir, const char *name, uint8_t sn[11], uint8_t *ntres) {
    char base[256], ext[8]; int bl = 0, el = 0;
    const char *dot = 0;
    for (const char *q = name; *q; q++) if (*q == '.') dot = q;
    if (dot && dot != name) {
        for (const char *q = name; q < dot && bl < 255; q++) base[bl++] = *q;
        for (const char *q = dot + 1; *q && el < 7; q++) ext[el++] = *q;
    } else {
        for (const char *q = name; *q && bl < 255; q++) base[bl++] = *q;
    }
    base[bl] = 0; ext[el] = 0;
    int lossy = 0, base_lower = 1, base_upper = 1, ext_lower = 1, ext_upper = 1;
    uint8_t b[8], x[3]; int bn = 0, xn = 0;
    for (int i = 0; i < bl; i++) {
        uint8_t c = (uint8_t)base[i];
        if (c == ' ' || c == '.') { lossy = 1; continue; }
        if (c >= 'a' && c <= 'z') base_upper = 0; else if (c >= 'A' && c <= 'Z') base_lower = 0;
        uint8_t u = (uint8_t)k_toupper(c);
        if (!short_char_ok(u)) { u = '_'; lossy = 1; }
        if (bn < 8) b[bn++] = u; else lossy = 1;
    }
    for (int i = 0; i < el; i++) {
        uint8_t c = (uint8_t)ext[i];
        if (c >= 'a' && c <= 'z') ext_upper = 0; else if (c >= 'A' && c <= 'Z') ext_lower = 0;
        uint8_t u = (uint8_t)k_toupper(c);
        if (!short_char_ok(u)) { u = '_'; lossy = 1; }
        if (xn < 3) x[xn++] = u; else lossy = 1;
    }
    if (bn == 0) { b[bn++] = '_'; lossy = 1; }
    memset(sn, ' ', 11);
    memcpy(sn, b, (size_t)bn); memcpy(sn + 8, x, (size_t)xn);
    *ntres = 0;
    int mixed = (!base_lower && !base_upper) || (!ext_lower && !ext_upper);
    if (!lossy && !mixed && !short_exists(dir, sn)) {
        if (!base_upper) *ntres |= 0x08;
        if (!ext_upper) *ntres |= 0x10;
        return 0;                               // plain 8.3, maybe with lowercase flags
    }
    // ~N alias
    for (int n = 1; n < 10000; n++) {
        char tail[8]; int tl = ksnprintf(tail, sizeof(tail), "~%d", n);
        int keep = 8 - tl; if (keep > bn) keep = bn;
        memset(sn, ' ', 8);
        memcpy(sn, b, (size_t)keep); memcpy(sn + keep, tail, (size_t)tl);
        if (!short_exists(dir, sn)) return 1;
    }
    return -1;
}

// Write `n` consecutive raw entries into dir, growing it. Returns the
// first slot or -1.
static int64_t dir_insert(fat_ent_t *dir, const uint8_t *entries, int n) {
    uint32_t slot = 0, run = 0, start = 0;
    fat_ent_t d = *dir;
    for (;;) {
        uint8_t *p; uint32_t lba;
        if (dir_slot_ptr(&d, slot, &p, &lba, 1) < 0) return -1;
        if (p[0] == 0) { if (run == 0) start = slot; run = (uint32_t)n; }     // free to the end
        else if (p[0] == 0xE5) { if (run == 0) start = slot; run++; }
        else run = 0;
        if (run >= (uint32_t)n) break;
        slot++;
    }
    // If we are writing over the end marker, the slot after our run must
    // become the new end marker (it is already 0 in a fresh cluster).
    for (int i = 0; i < n; i++) {
        uint8_t *p; uint32_t lba;
        if (dir_slot_ptr(&d, start + (uint32_t)i, &p, &lba, 1) < 0) return -1;
        memcpy(p, entries + i * 32, 32);
        if (wr_sec(lba, p - ((uintptr_t)p % SEC)) < 0) return -1;
    }
    // make sure the slot after the run exists (grows the dir) and stays 0 if it was the end
    {
        uint8_t *p; uint32_t lba;
        if (dir_slot_ptr(&d, start + (uint32_t)n, &p, &lba, 1) < 0) return -1;
    }
    *dir = d;
    return start;
}

static int64_t dir_add(fat_ent_t *dir, const char *name, uint8_t attr, uint32_t first, uint32_t size, fat_ent_t *out) {
    uint8_t sn[11], ntres;
    int need_lfn = make_short(dir, name, sn, &ntres);
    if (need_lfn < 0) return -1;
    uint8_t buf[21 * 32]; int n = 0;
    if (need_lfn) {
        int len = (int)strlen(name);
        int parts = (len + 12) / 13;
        if (parts > 20) return -1;
        uint8_t sum = 0;
        for (int i = 0; i < 11; i++) sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + sn[i]);
        for (int i = parts - 1; i >= 0; i--) {
            uint8_t *e = buf + n * 32; n++;
            memset(e, 0xFF, 32);
            e[0] = (uint8_t)((i + 1) | (i == parts - 1 ? 0x40 : 0));
            e[11] = ATTR_LFN; e[12] = 0; e[13] = sum; e[26] = 0; e[27] = 0;
            uint16_t part[13];
            for (int k = 0; k < 13; k++) {
                int idx = i * 13 + k;
                part[k] = idx < len ? (uint16_t)(uint8_t)name[idx] : idx == len ? 0 : 0xFFFF;
            }
            memcpy(e + 1, part, 10); memcpy(e + 14, part + 5, 12); memcpy(e + 28, part + 11, 4);
        }
    }
    dirent_raw_t *r = (dirent_raw_t *)(buf + n * 32); n++;
    memset(r, 0, 32);
    memcpy(r->name, sn, 11);
    r->attr = attr; r->ntres = ntres;
    uint16_t t, d; now_dos(&t, &d);
    r->ctime = t; r->cdate = d; r->adate = d; r->mtime = t; r->mdate = d;
    r->clus_hi = (uint16_t)(first >> 16); r->clus_lo = (uint16_t)first; r->size = size;
    int64_t slot = dir_insert(dir, buf, n);
    if (slot < 0) return -1;
    if (out) { ent_from_raw(out, r, dir->first, (uint32_t)slot + (uint32_t)n - 1); }
    return slot + n - 1;
}

// Update size/first cluster/mtime of an entry on disk.
static int ent_sync(fat_ent_t *e) {
    if (e->is_root) return 0;
    fat_ent_t dir; memset(&dir, 0, sizeof(dir)); dir.first = e->dir_first; dir.attr = ATTR_DIR;
    if (dir.first == V.root) dir.is_root = 1;
    uint8_t *p; uint32_t lba;
    if (dir_slot_ptr(&dir, e->slot, &p, &lba, 0) < 0) return -1;
    dirent_raw_t *r = (dirent_raw_t *)p;
    r->size = e->size;
    r->clus_hi = (uint16_t)(e->first >> 16); r->clus_lo = (uint16_t)e->first;
    uint16_t t, d; now_dos(&t, &d);
    r->mtime = t; r->mdate = d; r->adate = d;
    e->mtime = dos_to_unix(t, d);
    return wr_sec(lba, p - ((uintptr_t)p % SEC));
}

static int dir_remove_slots(uint32_t dir_first, uint32_t from, uint32_t to) {
    fat_ent_t dir; memset(&dir, 0, sizeof(dir)); dir.first = dir_first; dir.attr = ATTR_DIR;
    for (uint32_t s = from; s <= to; s++) {
        uint8_t *p; uint32_t lba;
        if (dir_slot_ptr(&dir, s, &p, &lba, 0) < 0) return -1;
        p[0] = 0xE5;
        if (wr_sec(lba, p - ((uintptr_t)p % SEC)) < 0) return -1;
    }
    return 0;
}

static int dir_is_empty(fat_ent_t *dir) {
    uint32_t slot = 0; char nm[256]; fat_ent_t d = *dir;
    for (;;) {
        int r = dir_next(&d, &slot, nm, sizeof(nm), 0, 0);
        if (r <= 0) return r == 0;
        if (strcmp(nm, ".") && strcmp(nm, "..")) return 0;
    }
}

// ---------------------------------------------------------------- public
int fat_mounted(void) { return V.mounted; }

#ifndef PIHOLE_BUILD
// v5.5: the free cluster count across restarts. Counting it means reading
// the whole FAT (about a minute for 128 GiB without KVM, under the file
// system lock). FAT32 keeps a count in the FSInfo sector, trustworthy
// only if the volume was put away cleanly: FAT[1] bit 27 says so. It is
// cleared at mount and set again, with the count, at a clean shutdown
// (fat_put_away); after a crash or a power cut the count is made again.
// Other writers leave that bit alone (SmolOS before v5.5, the image
// tools), so the count is trusted only next to "SMOLFREE" at FSInfo
// offset 4 (reserved space), which only fat_put_away writes and every
// mount clears.
#define FAT1_CLEAN 0x08000000u
#define FSI_MARK   "SMOLFREE"
static int set_clean(int clean) {
    for (uint32_t k = 0; k < V.nfats; k++) {
        uint8_t *s; uint32_t lba = V.fat_lba + k * V.fatsz;
        if (rd_sec(lba, &s) < 0) return -1;
        uint32_t v; memcpy(&v, s + 4, 4);
        uint32_t nv = clean ? (v | FAT1_CLEAN) : (v & ~FAT1_CLEAN);
        if (nv != v) { memcpy(s + 4, &nv, 4); if (wr_sec(lba, s) < 0) return -1; }
    }
    return 0;
}
static void fsinfo_load(void) {
    uint8_t *f, *f1;
    if (!g_fsinfo || rd_sec(V.base + g_fsinfo, &f) < 0) return;
    uint32_t s1, s2, cnt, hint;
    memcpy(&s1, f, 4); memcpy(&s2, f + 484, 4); memcpy(&cnt, f + 488, 4); memcpy(&hint, f + 492, 4);
    if (s1 != 0x41615252u || s2 != 0x61417272u) return;
    int marked = !memcmp(f + 4, FSI_MARK, 8);
    if (marked) {                                    // cleared: until the next clean put-away
        memset(f + 4, 0, 8);
        if (wr_sec(V.base + g_fsinfo, f) < 0) return;
    }
    if (rd_sec(V.fat_lba, &f1) < 0) return;
    uint32_t fat1; memcpy(&fat1, f1 + 4, 4);
    if (marked && (fat1 & FAT1_CLEAN) && cnt <= V.nclusters) V.free_count = cnt;
    if (marked && hint >= 2 && hint < V.nclusters + 2) V.next_free = hint;
}
// a clean shutdown (vfs_quiesce): the count for the next start, then "clean"
int fat_put_away(void) {
    if (!V.mounted) return -1;
    uint8_t *f;
    if (g_fsinfo && rd_sec(V.base + g_fsinfo, &f) == 0) {
        uint32_t s1; memcpy(&s1, f, 4);
        if (s1 == 0x41615252u) {
            memcpy(f + 488, &V.free_count, 4);     // (0xFFFFFFFF = unknown: counted at the next start)
            memcpy(f + 492, &V.next_free, 4);
            memcpy(f + 4, FSI_MARK, 8);
            if (wr_sec(V.base + g_fsinfo, f) < 0) return -1;
        }
    }
    return set_clean(1);
}
#endif

int fat_mount(uint32_t part_lba, uint32_t part_sectors) {
    g_dir_gen++;
    memset(&V, 0, sizeof(V));
    cache_invalidate_all();
#if defined(SERVER_BUILD) && !defined(HOST_FUZZ) && !defined(HOST_TEST)
    bcache_drop_dev(FAT_DEV ? FAT_DEV->id : -1);   // (C: may have been made again under it: grow)
#endif
    uint8_t *bs;
    if (rd_sec(part_lba, &bs) < 0) return -1;
    uint16_t bps; memcpy(&bps, bs + 11, 2);
#ifndef PIHOLE_BUILD
    uint16_t fsi_sec; memcpy(&fsi_sec, bs + 48, 2);  // v5.5: the FSInfo sector
#endif
    uint32_t fatsz32; memcpy(&fatsz32, bs + 36, 4);
    uint16_t fatsz16; memcpy(&fatsz16, bs + 22, 2);
    if (bs[510] != 0x55 || bs[511] != 0xAA || bps != 512 || fatsz16 != 0 || fatsz32 == 0 || bs[13] == 0)
        return -1;
    V.base = part_lba; V.spc = bs[13];
    memcpy(&V.reserved, bs + 14, 2); V.reserved &= 0xFFFF;
    V.nfats = bs[16]; V.fatsz = fatsz32;
    uint32_t tot32; memcpy(&tot32, bs + 32, 4);
    uint16_t tot16; memcpy(&tot16, bs + 19, 2);
    V.sectors = tot32 ? tot32 : tot16;
    if (part_sectors && V.sectors > part_sectors) V.sectors = part_sectors;
    memcpy(&V.root, bs + 44, 4);
    if (V.nfats < 1 || V.nfats > 2 || (V.spc & (V.spc - 1)) || V.spc > 128) return -1;
    V.cs = V.spc * SEC;
    V.fat_lba = part_lba + V.reserved;
    V.data_lba = V.fat_lba + V.nfats * V.fatsz;
    if (V.sectors <= V.reserved + V.nfats * V.fatsz) return -1;
    V.nclusters = (V.sectors - V.reserved - V.nfats * V.fatsz) / V.spc;
    if (V.root < 2 || V.root >= V.nclusters + 2) return -1;
    memcpy(V.label, bs + 71, 11); V.label[11] = 0;
    for (int i = 10; i >= 0 && V.label[i] == ' '; i--) V.label[i] = 0;
    V.next_free = 2; V.free_count = 0xFFFFFFFFu;
    V.mounted = 1;
#ifndef PIHOLE_BUILD
    g_fsinfo = fsi_sec >= 1 && fsi_sec < V.reserved ? fsi_sec : 0;
    fsinfo_load();
    set_clean(0);                         // in use until fat_put_away()
#endif
    kprintf("[fat32] mounted '%s' at LBA %u: %u clusters of %u B, %u sectors, root cluster %u\n",
            V.label, part_lba, V.nclusters, V.cs, V.sectors, V.root);
    return 0;
}

void fat_unmount(void) {
    g_dir_gen++; V.mounted = 0; cache_invalidate_all(); }

int fat_lookup(const char *path, fat_ent_t *out) {
    if (!V.mounted) return -1;
    fat_ent_t parent; char last[256];
    return walk(path, &parent, last, sizeof(last), out, 0) == 0 ? 0 : -1;
}

// v5.4: a folder is listed with fat_readdir(path, 0), (path, 1), ...; each
// call used to scan from the first entry, so listing took quadratic time
// (a crafted folder of 65,536 entries froze Explorer and "ls" for many
// minutes). A call for the entry after the one last returned, in the same
// folder, carries on from there. Any change to any folder resets it.
int fat_readdir(const char *path, uint32_t index, fat_dirent_t *out) {
    if (!V.mounted) return -1;
    fat_ent_t dir;
    if (fat_lookup(path, &dir) < 0 || !(dir.attr & ATTR_DIR)) return -1;
    uint32_t slot = 0, n = 0; char nm[256];
    if (g_rd.valid && g_rd.gen == g_dir_gen && g_rd.dir_first == dir.first && g_rd.index == index && index > 0) {
        slot = g_rd.slot; n = index;
    }
    g_rd.valid = 0;
    for (;;) {
        fat_ent_t e;
        int r = dir_next(&dir, &slot, nm, sizeof(nm), &e, 0);
        if (r <= 0) return r == 0 ? 1 : -1;      // 1 = end
        if (!strcmp(nm, ".") || !strcmp(nm, "..")) continue;
        if (n++ < index) continue;
        strncpy(out->name, nm, sizeof(out->name) - 1); out->name[sizeof(out->name) - 1] = 0;
        out->size = e.size; out->is_dir = (e.attr & ATTR_DIR) != 0; out->mtime = e.mtime;
        out->attr = e.attr;
        g_rd.valid = 1; g_rd.gen = g_dir_gen; g_rd.dir_first = dir.first; g_rd.index = index + 1; g_rd.slot = slot;
        return 0;
    }
}

static int name_valid(const char *n) {
    if (!n || !*n || !strcmp(n, ".") || !strcmp(n, "..")) return 0;
    int len = 0;
    for (const char *p = n; *p; p++, len++) {
        uint8_t c = (uint8_t)*p;
        if (c < 0x20 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') return 0;
    }
    return len <= 255 && n[len - 1] != ' ' && n[len - 1] != '.';
}

int fat_create(const char *path, int is_dir, fat_ent_t *out) {
    if (!V.mounted) return -1;
    g_dir_gen++;
    fat_ent_t parent, found; char last[256];
    int r = walk(path, &parent, last, sizeof(last), &found, 0);
    if (r == 0) {                                          // exists already
        if (out) *out = found;
        return (found.attr & ATTR_DIR) == (is_dir ? ATTR_DIR : 0) ? 1 : -1;
    }
    if (r < 0 || !name_valid(last) || !(parent.attr & ATTR_DIR)) return -1;
    uint32_t first = 0;
    if (is_dir) {
        first = alloc_cluster(0);
        if (!first) { kprintf("[fat32] create '%s': no free cluster\n", path); return -1; }
        // "." and ".."
        uint8_t dots[64]; memset(dots, 0, 64);
        dirent_raw_t *d1 = (dirent_raw_t *)dots, *d2 = (dirent_raw_t *)(dots + 32);
        memset(d1->name, ' ', 11); d1->name[0] = '.'; d1->attr = ATTR_DIR;
        memset(d2->name, ' ', 11); d2->name[0] = '.'; d2->name[1] = '.'; d2->attr = ATTR_DIR;
        uint16_t t, d; now_dos(&t, &d);
        d1->ctime = d2->ctime = d1->mtime = d2->mtime = t; d1->cdate = d2->cdate = d1->mdate = d2->mdate = d1->adate = d2->adate = d;
        d1->clus_hi = (uint16_t)(first >> 16); d1->clus_lo = (uint16_t)first;
        uint32_t pc = parent.is_root ? 0 : parent.first;
        d2->clus_hi = (uint16_t)(pc >> 16); d2->clus_lo = (uint16_t)pc;
        uint8_t *p; uint32_t lba = clus_lba(first);
        if (rd_sec(lba, &p) < 0) { free_chain(first); return -1; }
        memcpy(p, dots, 64);
        if (wr_sec(lba, p) < 0) { free_chain(first); return -1; }
    }
    fat_ent_t e;
    if (dir_add(&parent, last, is_dir ? ATTR_DIR : ATTR_ARCH, first, 0, &e) < 0) {
        kprintf("[fat32] create '%s': cannot add the folder entry\n", path);
        if (first) free_chain(first);
        return -1;
    }
    if (out) *out = e;
    return 0;
}

#if defined(SERVER_BUILD) && !defined(HOST_FUZZ) && !defined(HOST_TEST)
// ----------------------------------------------------------------------
// v5.6 Phase 6: the swap file's room (srv_swap.c through vfs.c). A new,
// empty file e gets clusters for `bytes` without their being written (the
// swap file is open to nobody, so what was in them before is never read):
// the chain goes into FAT1, then FAT2, whole runs of FAT sectors at a
// time, and only then is the directory entry updated. A power cut in
// between leaves lost clusters and an empty file, nothing worse. 0 or -1.
// ----------------------------------------------------------------------
#define PRE_RUN 64                                  // FAT sectors a write
int fat_prealloc(fat_ent_t *e, uint32_t bytes) {
    if (!V.mounted || e->first >= 2 || e->size || (e->attr & ATTR_DIR)) return -1;
    uint32_t need = (uint32_t)(((uint64_t)bytes + V.cs - 1) / V.cs);
    if (!need) return 0;
    uint32_t *cl = (uint32_t *)kmalloc((uint64_t)need * 4);
    uint8_t *buf = (uint8_t *)kmalloc(PRE_RUN * SEC);
    if (!cl || !buf) { kfree(cl); kfree(buf); return -1; }
    // the free clusters, from where the last allocation ended on
    uint32_t got = 0, start = V.next_free >= 2 && V.next_free < V.nclusters + 2 ? V.next_free : 2;
    for (uint32_t n = 0; n < V.nclusters && got < need; n++) {
        uint32_t c = start + n, v;
        if (c >= V.nclusters + 2) c -= V.nclusters;
        if (fat_get(c, &v) < 0) { kfree(cl); kfree(buf); return -1; }
        if (v == 0) cl[got++] = c;
    }
    if (got < need) { kfree(cl); kfree(buf); return -1; }
    // the chain, FAT by FAT, in runs of consecutive FAT sectors
    for (uint32_t k = 0; k < V.nfats; k++) {
        uint32_t base = V.fat_lba + k * V.fatsz;
        for (uint32_t i = 0; i < need; ) {
            uint32_t s0 = cl[i] * 4 / SEC, m = 1;
            // the entries of this run: while the next entry's sector is within PRE_RUN of s0 and not before it
            uint32_t j = i;
            while (j < need && cl[j] * 4 / SEC >= s0 && cl[j] * 4 / SEC < s0 + PRE_RUN) {
                if (cl[j] * 4 / SEC + 1 - s0 > m) m = cl[j] * 4 / SEC + 1 - s0;
                j++;
            }
            if (DISK_READ(base + s0, m, buf) != (int)m) { kfree(cl); kfree(buf); return -1; }
            for (uint32_t q = i; q < j; q++) {
                uint32_t v = q + 1 < need ? cl[q + 1] : (EOC | 0x0FFFFFFF), old;
                uint8_t *at = buf + (cl[q] * 4 - s0 * SEC);
                memcpy(&old, at, 4);
                v = (old & 0xF0000000u) | (v & 0x0FFFFFFF);
                memcpy(at, &v, 4);
            }
            if (DISK_WRITE(base + s0, m, buf) != (int)m) { kfree(cl); kfree(buf); return -1; }
            cache_drop(base + s0, m);
            i = j;
        }
    }
    e->first = cl[0];
    e->size = bytes;
    e->cur_clus = 0;
    e->cur_idx = 0;
    V.next_free = cl[need - 1] + 1;
    if (V.free_count != 0xFFFFFFFFu) V.free_count = V.free_count > need ? V.free_count - need : 0;
    kfree(cl);
    kfree(buf);
    return ent_sync(e);
}

// the disk sectors of file e as runs (lba, sectors); how many, or -1 (more
// than max, or the chain is broken)
int fat_extents(fat_ent_t *e, fat_extent_t *out, int max) {
    if (!V.mounted || (e->attr & ATTR_DIR)) return -1;
    int n = 0;
    uint64_t left = e->size;
    for (uint32_t c = e->first, steps = 0; left && c >= 2 && c < V.nclusters + 2; steps++) {
        if (steps > V.nclusters) return -1;
        uint32_t lba = clus_lba(c), secs = V.spc;
        if (n > 0 && out[n - 1].lba + out[n - 1].sectors == lba) out[n - 1].sectors += secs;
        else {
            if (n >= max) return -1;
            out[n].lba = lba; out[n].sectors = secs; n++;
        }
        left = left > V.cs ? left - V.cs : 0;
        uint32_t nx;
        if (fat_get(c, &nx) < 0) return -1;
        if (is_eoc(nx)) break;
        c = nx;
    }
    return left ? -1 : n;
}
#endif

int fat_unlink(const char *path) {
    g_dir_gen++;
    if (!V.mounted) return -1;
    fat_ent_t parent, e; char last[256]; uint32_t ls;
    if (walk(path, &parent, last, sizeof(last), &e, &ls) != 0) return -1;
    if (e.is_root) return -1;
    if (e.attr & ATTR_DIR) { if (!dir_is_empty(&e)) return -2; }
    if (dir_remove_slots(e.dir_first, ls, e.slot) < 0) return -1;
    if (e.first >= 2) free_chain(e.first);
    return 0;
}

int fat_rename(const char *from, const char *to) {
    g_dir_gen++;
    if (!V.mounted) return -1;
    fat_ent_t p1, e; char l1[256]; uint32_t ls;
    if (walk(from, &p1, l1, sizeof(l1), &e, &ls) != 0 || e.is_root) return -1;
    fat_ent_t p2, dummy; char l2[256];
    int r = walk(to, &p2, l2, sizeof(l2), &dummy, 0);
    if (r == 0) return -1;                             // target exists
    if (r < 0 || !name_valid(l2) || !(p2.attr & ATTR_DIR)) return -1;
    // Moving a directory into itself?
    if ((e.attr & ATTR_DIR)) {
        fat_ent_t t = p2;
        while (!t.is_root) {
            if (t.first == e.first) return -1;
            // climb via ".."
            fat_ent_t up; if (dir_find(&t, "..", &up, 0) < 0) break;
            if (up.first == 0) break;
            t = up;
        }
    }
    fat_ent_t ne;
    if (dir_add(&p2, l2, e.attr, e.first, e.size, &ne) < 0) return -1;
    if (dir_remove_slots(e.dir_first, ls, e.slot) < 0) return -1;
    if ((e.attr & ATTR_DIR) && e.first >= 2) {
        // fix ".." of a moved directory
        uint8_t *p; uint32_t lba = clus_lba(e.first);
        if (rd_sec(lba, &p) == 0) {
            dirent_raw_t *d2 = (dirent_raw_t *)(p + 32);
            uint32_t pc = p2.is_root ? 0 : p2.first;
            d2->clus_hi = (uint16_t)(pc >> 16); d2->clus_lo = (uint16_t)pc;
            wr_sec(lba, p);
        }
    }
    return 0;
}

// Read up to n bytes at off; returns bytes read (0 at EOF) or -1.
int64_t fat_read(fat_ent_t *e, uint64_t off, void *buf, uint32_t n) {
    if (!V.mounted) return -1;
    if (e->attr & ATTR_DIR) return -1;
    if (off >= e->size) return 0;
    if (off + n > e->size) n = (uint32_t)(e->size - off);
    uint8_t *out = (uint8_t *)buf; uint32_t done = 0;
    while (done < n) {
        uint64_t pos = off + done;
        uint32_t c = chain_at(e, (uint32_t)(pos / V.cs));
        if (!c) return done ? (int64_t)done : -1;
        uint32_t in_c = (uint32_t)(pos % V.cs);
        uint32_t lba = clus_lba(c) + in_c / SEC;
        uint32_t in_s = in_c % SEC;
        uint32_t want = n - done;
        if (in_s == 0 && want >= SEC) {
            // whole sectors, up to the end of this cluster
            uint32_t secs = want / SEC;
            uint32_t left_in_c = (V.cs - in_c) / SEC;
            if (secs > left_in_c) secs = left_in_c;
            if (secs > 64) secs = 64;
            if (DISK_READ(lba, secs, out + done) < 0) return -1;
            done += secs * SEC;
        } else {
            uint8_t *s;
            if (rd_sec(lba, &s) < 0) return -1;
            uint32_t k = SEC - in_s; if (k > want) k = want;
            memcpy(out + done, s + in_s, k);
            done += k;
        }
    }
    return (int64_t)done;
}

// Write n bytes at off (may extend the file). Returns bytes written or -1.
int64_t fat_write(fat_ent_t *e, uint64_t off, const void *buf, uint32_t n) {
    if (!V.mounted) return -1;
    if (e->attr & ATTR_DIR) return -1;
    if (off + n > 0xFFFFFFFFull) return -1;
    if (n == 0) return 0;
    const uint8_t *in = (const uint8_t *)buf; uint32_t done = 0;
    // make sure the chain covers [0, off+n)
    uint64_t need = off + n;
    uint32_t need_clusters = (uint32_t)((need + V.cs - 1) / V.cs);
    uint32_t have; uint32_t last = chain_last_of(e, &have);
    if (e->first < 2) have = 0;
    while (have < need_clusters) {
        uint32_t c = alloc_cluster(last);
        if (!c) { if (done == 0 && have == 0) return -1; break; }
        if (!last) { e->first = c; e->cur_clus = 0; }
        last = c; have++;
    }
    uint64_t writable = (uint64_t)have * V.cs;
    if (off >= writable) return -1;
    if (off + n > writable) n = (uint32_t)(writable - off);
    while (done < n) {
        uint64_t pos = off + done;
        uint32_t c = chain_at(e, (uint32_t)(pos / V.cs));
        if (!c) break;
        uint32_t in_c = (uint32_t)(pos % V.cs);
        uint32_t lba = clus_lba(c) + in_c / SEC;
        uint32_t in_s = in_c % SEC;
        uint32_t want = n - done;
        if (in_s == 0 && want >= SEC) {
            uint32_t secs = want / SEC;
            uint32_t left_in_c = (V.cs - in_c) / SEC;
            if (secs > left_in_c) secs = left_in_c;
            if (secs > 64) secs = 64;
            if (DISK_WRITE(lba, secs, in + done) < 0) break;
            cache_drop(lba, secs);
            done += secs * SEC;
        } else {
            uint8_t *s;
            if (rd_sec(lba, &s) < 0) break;
            uint32_t k = SEC - in_s; if (k > want) k = want;
            memcpy(s + in_s, in + done, k);
            if (wr_sec(lba, s) < 0) break;
            done += k;
        }
    }
    if (off + done > e->size) e->size = (uint32_t)(off + done);
    if (ent_sync(e) < 0) return -1;
    return done ? (int64_t)done : -1;
}

int fat_truncate(fat_ent_t *e, uint64_t size) {
    if (!V.mounted || (e->attr & ATTR_DIR)) return -1;
    if (size >= e->size) return 0;
    uint32_t keep = (uint32_t)((size + V.cs - 1) / V.cs);
    if (keep == 0) {
        if (e->first >= 2) free_chain(e->first);
        e->first = 0;
    } else {
        e->cur_clus = 0;
        uint32_t c = chain_at(e, keep - 1);
        if (c) {
            uint32_t nx; if (fat_get(c, &nx) == 0 && nx >= 2 && !is_eoc(nx)) { free_chain(nx); }
            fat_set(c, EOC | 0x0FFFFFFF);
        }
    }
    e->cur_clus = 0; e->cur_idx = 0;
    e->size = (uint32_t)size;
    return ent_sync(e);
}

int fat_sync_mtime(fat_ent_t *e) { return ent_sync(e); }

#ifndef PIHOLE_BUILD
// v5.5: give an entry a modification time (vfs_grow.c puts the old times
// back on the files it copies)
int fat_set_mtime(const char *path, uint32_t unix_time) {
    fat_ent_t e;
    if (fat_lookup(path, &e) < 0 || e.is_root) return -1;
    uint32_t days = unix_time / 86400u, secs = unix_time % 86400u;
    // civil date from days since 1970-01-01 (H. Hinnant's algorithm)
    uint32_t z = days + 719468u, era = z / 146097u, doe = z - era * 146097u;
    uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    uint32_t y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    uint32_t mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    if (m <= 2) y++;
    if (y < 1980) { y = 1980; m = 1; d = 1; secs = 0; }
    if (y > 2107) { y = 2107; m = 12; d = 31; secs = 86399; }
    uint16_t dd = (uint16_t)(((y - 1980) << 9) | (m << 5) | d);
    uint16_t tt = (uint16_t)(((secs / 3600) << 11) | (((secs / 60) % 60) << 5) | ((secs % 60) / 2));
    fat_ent_t dir; memset(&dir, 0, sizeof(dir)); dir.first = e.dir_first; dir.attr = ATTR_DIR;
    if (dir.first == V.root) dir.is_root = 1;
    uint8_t *p; uint32_t lba;
    if (dir_slot_ptr(&dir, e.slot, &p, &lba, 0) < 0) return -1;
    dirent_raw_t *r = (dirent_raw_t *)p;
    r->mtime = tt; r->mdate = dd; r->adate = dd;
    return wr_sec(lba, p - ((uintptr_t)p % SEC));
}
#endif

uint64_t fat_total_bytes(void) { return V.mounted ? (uint64_t)V.nclusters * V.cs : 0; }
uint64_t fat_free_bytes(void) {
    if (!V.mounted) return 0;
    if (V.free_count == 0xFFFFFFFFu) {
        uint32_t n = 0;
        for (uint32_t c = 2; c < V.nclusters + 2; c++) { uint32_t v; if (fat_get(c, &v) == 0 && v == 0) n++; }
        V.free_count = n;
    }
    return (uint64_t)V.free_count * V.cs;
}
const char *fat_label(void) { return V.mounted ? V.label : ""; }
uint32_t fat_cluster_bytes(void) { return V.cs; }
void fat_cache_stats(uint32_t *hits, uint32_t *misses) { if (hits) *hits = g_cache_hits; if (misses) *misses = g_cache_misses; }

// Format [lba, lba+sectors) as FAT32 (same layout as tools/fat32.py):
// 32 reserved sectors, two FATs, root at cluster 2, cluster size by
// volume size (512 B <= 64 MiB, 1 KiB <= 256 MiB, else 4 KiB).
int fat_mkfs(uint32_t lba, uint32_t sectors, const char *label) {
    g_dir_gen++;
    if (sectors < 4096) return -1;
    uint32_t mib = sectors / 2048;
    uint32_t cb = mib <= 64 ? 512 : mib <= 256 ? 1024 : 4096;
    uint32_t spc = cb / SEC, reserved = 32, nfats = 2, fatsz = 1, clusters = 0;
    for (int i = 0; i < 4; i++) {
        clusters = (sectors - reserved - nfats * fatsz) / spc;
        fatsz = ((clusters + 2) * 4 + SEC - 1) / SEC;
    }
    clusters = (sectors - reserved - nfats * fatsz) / spc;
    uint8_t bs[SEC]; memset(bs, 0, SEC);
    bs[0] = 0xEB; bs[1] = 0x58; bs[2] = 0x90; memcpy(bs + 3, "SMOLOS  ", 8);
    uint16_t v16; uint32_t v32;
    v16 = 512; memcpy(bs + 11, &v16, 2); bs[13] = (uint8_t)spc;
    v16 = (uint16_t)reserved; memcpy(bs + 14, &v16, 2); bs[16] = (uint8_t)nfats;
    bs[21] = 0xF8; v16 = 63; memcpy(bs + 24, &v16, 2); v16 = 255; memcpy(bs + 26, &v16, 2);
    memcpy(bs + 28, &lba, 4); memcpy(bs + 32, &sectors, 4);
    memcpy(bs + 36, &fatsz, 4); v32 = 2; memcpy(bs + 44, &v32, 4);
    v16 = 1; memcpy(bs + 48, &v16, 2); v16 = 6; memcpy(bs + 50, &v16, 2);
    bs[64] = 0x80; bs[66] = 0x29; v32 = 0x534D4F4C; memcpy(bs + 67, &v32, 4);
    memset(bs + 71, ' ', 11);
    for (int i = 0; i < 11 && label && label[i]; i++) bs[71 + i] = (uint8_t)k_toupper((uint8_t)label[i]);
    memcpy(bs + 82, "FAT32   ", 8); bs[510] = 0x55; bs[511] = 0xAA;
    uint8_t fsi[SEC]; memset(fsi, 0, SEC);
    v32 = 0x41615252; memcpy(fsi, &v32, 4); v32 = 0x61417272; memcpy(fsi + 484, &v32, 4);
    v32 = clusters - 1; memcpy(fsi + 488, &v32, 4); v32 = 3; memcpy(fsi + 492, &v32, 4);
#ifndef PIHOLE_BUILD
    memcpy(fsi + 4, "SMOLFREE", 8);                  // v5.5: the count above is exact (see fsinfo_load)
#endif
    fsi[510] = 0x55; fsi[511] = 0xAA;
    uint8_t z[SEC]; memset(z, 0, SEC);
#if defined(SERVER_BUILD) && !defined(HOST_FUZZ) && !defined(HOST_TEST)
    // v5.7: a big drive's FATs are many MiB: zeros in 64 KiB writes, one
    // flush at the end (a flushed write a sector took hours on a big disk)
    {
        uint8_t *zz = (uint8_t *)kmalloc(128 * SEC);
        if (!zz) return -1;
        memset(zz, 0, 128 * SEC);
        uint32_t total = reserved + nfats * fatsz + spc;
        for (uint32_t s = 0; s < total; s += 128) {
            uint32_t k = total - s < 128 ? total - s : 128;
            if (bdev_write(FAT_DEV, lba + s, k, zz, 0) != (int)k) { kfree(zz); return -1; }
        }
        kfree(zz);
        if (bdev_flush(FAT_DEV) < 0) return -1;
    }
#else
    for (uint32_t s = 0; s < reserved + nfats * fatsz + spc; s++)
        if (DISK_WRITE_RAW(lba + s, 1, z) < 0) return -1;
#endif
    if (DISK_WRITE_RAW(lba, 1, bs) < 0 || DISK_WRITE_RAW(lba + 1, 1, fsi) < 0) return -1;
    if (DISK_WRITE_RAW(lba + 6, 1, bs) < 0 || DISK_WRITE_RAW(lba + 7, 1, fsi) < 0) return -1;
    uint8_t f0[SEC]; memset(f0, 0, SEC);
    v32 = 0x0FFFFFF8; memcpy(f0, &v32, 4); v32 = 0x0FFFFFFF; memcpy(f0 + 4, &v32, 4); memcpy(f0 + 8, &v32, 4);
    for (uint32_t k = 0; k < nfats; k++) if (DISK_WRITE_RAW(lba + reserved + k * fatsz, 1, f0) < 0) return -1;
    cache_invalidate_all();
    kprintf("[fat32] mkfs: LBA %u, %u sectors, %u clusters of %u B\n", lba, sectors, clusters, cb);
    return 0;
}

#if defined(SERVER_BUILD) && !defined(HOST_FUZZ) && !defined(HOST_TEST)
// ---------------------------------------------------------------- v5.7: several volumes
// A context for one more FAT32 volume, on disk dev, with a sector cache of
// its own (its lines 512-byte aligned, like the first context's).
fat_vol_t *fat_vol_new(void *dev) {
    uint8_t *m = (uint8_t *)kmalloc(sizeof(struct fat_ctx) + (CACHE_N + 1) * SEC);
    if (!m) return 0;
    struct fat_ctx *x = (struct fat_ctx *)m;
    memset(x, 0, sizeof(*x));
    uintptr_t d = ((uintptr_t)(m + sizeof(*x)) + SEC - 1) & ~(uintptr_t)(SEC - 1);
    x->data = (uint8_t (*)[SEC])d;
    x->dev = dev;
    x->mem = m;
    return x;
}
void fat_vol_free(fat_vol_t *v) {
    if (!v || v == &g_ctx0) return;
    if (g_ctx == v) g_ctx = &g_ctx0;
    kfree(v->mem);
}
void fat_use(fat_vol_t *v) { g_ctx = v ? v : &g_ctx0; }
fat_vol_t *fat_vol0(void) { return &g_ctx0; }
#endif
