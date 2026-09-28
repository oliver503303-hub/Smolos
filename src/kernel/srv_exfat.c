// SmolOS Server — the exFAT driver (exfat.h).
//
// exFAT is the file system of C: on new installs and of the drives an
// Administrator adds: files far bigger than FAT32's 4 GiB, and readable by
// Windows, macOS and Linux. Written from Microsoft's "exFAT file system
// specification" (the 2019 text); "section" below means a section of it.
//
// Design:
//   - Pure: every disk access goes through the exfat_io_t callbacks, so the
//     same file builds on Linux for tools/test_exfat.c. The caller (vfs.c)
//     serialises every call on a volume; nothing here locks.
//   - Metadata (the FAT, folders) goes through a small sector cache of the
//     volume's own. A call collects its changes there and writes them before
//     it returns (cflush), so the disk is never behind by more than the call
//     under way. The allocation bitmap is kept whole in memory (in 64 KiB
//     pieces) and its changed sectors are written the same way. The bytes of
//     files go straight to the disk, in runs of up to 128 sectors.
//   - Every write says what it carries: EXFAT_DATA for the bytes of files,
//     EXFAT_META for everything else. The write-back cache under the volume
//     writes a round's data before its metadata, but may write the metadata
//     of a round in any order; where the order matters the driver flushes in
//     between (barrier()): a new folder cluster is zeroed before a folder
//     points at it, a FAT chain is whole before an entry names it, and a
//     renamed file's new entry is on the disk before its old one goes.
//   - A freed cluster is not given out again until everything written before
//     is on the medium (exfat_synced, or a flush of the driver's own): a crash
//     can never leave a file pointing at another file's new data.
//   - The first change after a mount sets VolumeDirty and flushes before
//     anything else is written; exfat_put_away clears it. A volume found dirty
//     is checked and repaired by exfat_check before it is used.
//   - A contiguous file or folder is NoFatChain (it has no FAT entries); one
//     that has to grow into clusters that do not follow becomes a FAT chain
//     (the FAT entries of its clusters so far are written first).
//   - Names are UTF-8 in the API and UTF-16 on the disk, compared without
//     regard to case through the volume's own up-case table.
//   - Only 512-byte sectors (every disk SmolOS drives); other sizes are
//     refused at mount.
#include "kernel.h"
#include "exfat.h"

#define SEC       512u
#define RUN_MAX   128u                  // sectors one read or write of file data carries (ATA_MAX_SECTORS)
#define ZBUF      (RUN_MAX * SEC)       // zeros for gaps and new folder clusters, per write
#define CN        128u                  // the sector cache: 128 sectors ...
#define CWAYS     4u                    // ... in sets of 4
#define CSETS     (CN / CWAYS)
#define RA        8u                    // sectors a cache miss reads (the rest of a folder cluster, FAT sectors)
#define BCH       65536u                // bytes of the allocation bitmap per piece of memory
#define EOC       0xFFFFFFFFu           // the end of a cluster chain
#define BADCL     0xFFFFFFF7u           // a bad cluster (section 4.1.3)
#define DIR_MAX   (256ull << 20)        // a folder's largest size (section 7.6.7)
#define NONE      0xFFFFFFFFu

// directory entry types (section 7)
#define T_END     0x00
#define T_BITMAP  0x81
#define T_UPCASE  0x82
#define T_LABEL   0x83
#define T_FILE    0x85
#define T_STREAM  0xC0
#define T_NAME    0xC1
#define F_ALLOC   0x01                  // GeneralSecondaryFlags: AllocationPossible
#define F_NOFAT   0x02                  //                        NoFatChain
#define A_DIR     0x10
#define A_ARCH    0x20

typedef struct { uint64_t lba; uint32_t tick; uint8_t valid, dirty; } cline_t;

struct exfat_vol {
    exfat_io_t io;
    uint64_t base, vol_len;             // the partition's first LBA; VolumeLength (sectors)
    uint64_t fat_lba, heap_lba;         // the active FAT and cluster 2, as disk LBAs
    uint32_t fat_len, nclus, root;      // FAT sectors; ClusterCount; the root folder's first cluster
    uint32_t cshift, cbits, cb;         // log2 sectors per cluster; log2 bytes per cluster; bytes per cluster
    uint8_t  dirty_disk;                // VolumeDirty is set on the disk (by us, or found so)
    uint8_t  needs_check;               // not known to be consistent: VolumeDirty stays until a check
    uint64_t root_size;                 // bytes: the root folder's clusters
    // the allocation bitmap
    uint32_t *bmc, nbmc;                // its clusters
    uint32_t *upc, nupc;                // (and the up-case table's, for exfat_check)
    uint32_t bsecs, npieces;            // its sectors kept in memory (ClusterCount bits), pieces of BCH bytes
    uint8_t **bmp, **pend;              // a copy of it; clusters freed since the last sync (not given out)
    uint8_t *bdirty;                    // a bit per bitmap sector to write
    uint32_t bd_lo, bd_hi;              // sectors with dirty bits (lo > hi: none)
    uint32_t pd_lo, pd_hi;              // pieces of pend with bits set (lo > hi: none)
    uint32_t used, npend, hint;         // clusters in use; waiting for a sync; where the next search starts
    uint16_t *up[256];                  // the up-case table, 256 characters a page (0: each maps to itself)
    char     label[48];
    uint32_t label_slot;
    uint8_t  has_label;
    uint8_t *boot_copy;                 // the backup boot region, when the main one was damaged
    // the sector cache
    uint8_t *cdata;
    cline_t  cl[CN];
    uint32_t tick;
    uint8_t *rabuf;                     // RA sectors
    uint8_t *sec;                       // one sector: parts of sectors of file data, the boot sector
    uint8_t *zero;                      // ZBUF bytes of zeros
    uint8_t  setbuf[19 * 32];           // a File entry set being made (the longest name: 17 name entries)
    uint16_t nm1[255], nm2[255], upn[255], ntmp[255];   // names being worked on
    uint32_t gen;                       // bumped by every change to a folder (exfat_readdir's resume point)
    struct { uint8_t valid; uint32_t dir, index, slot, gen; } rd;
};

typedef struct {                        // a File entry set as read from a folder
    uint32_t slot, first, mtime;
    uint8_t  nsec, sflags, nlen;
    uint16_t attr, hash;
    uint64_t size, valid;
} eset_t;
#define SET_BAD  -1                     // its entries do not fit together
#define SET_SUM  -2                     // SetChecksum does not match
#define SET_IO   -3
#define SET_LEN  -4                     // more File Name entries than NameLength needs (a damaged NameLength)

// ---------------------------------------------------------------- bytes
static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }
static inline void wr16(uint8_t *p, uint16_t x) { p[0] = (uint8_t)x; p[1] = (uint8_t)(x >> 8); }
static inline void wr32(uint8_t *p, uint32_t x) { wr16(p, (uint16_t)x); wr16(p + 2, (uint16_t)(x >> 16)); }
static inline void wr64(uint8_t *p, uint64_t x) { wr32(p, (uint32_t)x); wr32(p + 4, (uint32_t)(x >> 32)); }
static uint32_t pop64(uint64_t x) {
    x = x - ((x >> 1) & 0x5555555555555555ull);
    x = (x & 0x3333333333333333ull) + ((x >> 2) & 0x3333333333333333ull);
    x = (x + (x >> 4)) & 0x0F0F0F0F0F0F0F0Full;
    return (uint32_t)((x * 0x0101010101010101ull) >> 56);
}

static inline int cl_ok(const exfat_vol_t *v, uint32_t c) { return c >= 2 && c <= v->nclus + 1; }
static inline uint64_t clus_lba(const exfat_vol_t *v, uint32_t c) { return v->heap_lba + ((uint64_t)(c - 2) << v->cshift); }
static inline uint32_t nclu(const exfat_vol_t *v, uint64_t size) { return (uint32_t)((size + v->cb - 1) >> v->cbits); }
static inline uint64_t max_bytes(const exfat_vol_t *v) { return (uint64_t)v->nclus << v->cbits; }
static uint32_t now(const exfat_vol_t *v) { return v->io.now ? v->io.now() : 0; }

// ---------------------------------------------------------------- the disk
// Every access stays inside the volume: a damaged or crafted volume (or a
// bug) can never make the driver touch another partition.
static int dev_read(exfat_vol_t *v, uint64_t lba, uint32_t n, void *buf) {
    if (lba < v->base || lba + n > v->base + v->vol_len) return -1;
    if (v->io.read(v->io.dev, lba, n, buf) == 0) return 0;
    kprintf("[exfat] read error at LBA %lu\n", (unsigned long)lba);
    return -1;
}
static int dev_write(exfat_vol_t *v, uint64_t lba, uint32_t n, const void *buf, int kind) {
    if (lba < v->base || lba + n > v->base + v->vol_len) { v->needs_check = 1; return -1; }
    if (v->io.write(v->io.dev, lba, n, buf, kind) == 0) return 0;
    kprintf("[exfat] write error at LBA %lu\n", (unsigned long)lba);
    v->needs_check = 1;                 // what is on the disk is no longer known
    return -1;
}

// ---------------------------------------------------------------- the sector cache
// FAT and folder sectors, 4-way set associative. Changes stay here during a
// call (a line is "dirty") and cflush writes them, runs of neighbouring
// sectors together; a dirty line that has to make room is written first.
#define CL(v, i) ((v)->cdata + (size_t)(i) * SEC)
static uint32_t cset_of(uint64_t lba) { return (uint32_t)((lba * 0x9E3779B97F4A7C15ull) >> 40) % CSETS; }
static int cfind(exfat_vol_t *v, uint64_t lba) {
    uint32_t s = cset_of(lba) * CWAYS;
    for (uint32_t w = 0; w < CWAYS; w++)
        if (v->cl[s + w].valid && v->cl[s + w].lba == lba) return (int)(s + w);
    return -1;
}
static int cwrite_line(exfat_vol_t *v, uint32_t i) {
    v->cl[i].dirty = 0;
    if (dev_write(v, v->cl[i].lba, 1, CL(v, i), EXFAT_META) < 0) { v->cl[i].valid = 0; return -1; }
    return 0;
}
// a line for lba (its old sector written first if it was changed); -1 on a write error
static int cslot(exfat_vol_t *v, uint64_t lba) {
    uint32_t s = cset_of(lba) * CWAYS, best = s;
    for (uint32_t w = 0; w < CWAYS; w++) {
        if (!v->cl[s + w].valid) { best = s + w; goto take; }
        if (v->cl[s + w].tick < v->cl[best].tick) best = s + w;
    }
    if (v->cl[best].dirty && cwrite_line(v, best) < 0) return -1;
take:
    v->cl[best].valid = 0;
    v->cl[best].dirty = 0;
    return (int)best;
}
// The line holding sector lba, read with up to RA sectors after it (not past
// lim) on a miss; -1 on an error. A pointer into the line stays good until
// the next cget: callers copy or change what they need at once.
static int cget(exfat_vol_t *v, uint64_t lba, uint64_t lim) {
    int i = cfind(v, lba);
    if (i >= 0) { v->cl[i].tick = ++v->tick; return i; }
    uint32_t n = RA;
    if (lim <= lba) lim = lba + 1;
    if (lim - lba < n) n = (uint32_t)(lim - lba);
    if (dev_read(v, lba, n, v->rabuf) < 0) {
        if (n == 1 || dev_read(v, lba, 1, v->rabuf) < 0) return -1;
        n = 1;
    }
    for (uint32_t k = n; k-- > 0; ) {   // the sector asked for last, so it is the newest
        if (cfind(v, lba + k) >= 0) continue;   // (a copy here may be newer than the disk's)
        int j = cslot(v, lba + k);
        if (j < 0) { if (k == 0) return -1; continue; }
        memcpy(CL(v, j), v->rabuf + (size_t)k * SEC, SEC);
        v->cl[j].lba = lba + k;
        v->cl[j].valid = 1;
        v->cl[j].tick = ++v->tick;
    }
    return cfind(v, lba);
}
// forget sectors [lba, lba+n) (they were just written some other way)
static void cdrop(exfat_vol_t *v, uint64_t lba, uint64_t n) {
    if (n > CN) {
        for (uint32_t i = 0; i < CN; i++)
            if (v->cl[i].valid && v->cl[i].lba >= lba && v->cl[i].lba < lba + n) v->cl[i].valid = v->cl[i].dirty = 0;
        return;
    }
    for (uint64_t k = 0; k < n; k++) {
        int i = cfind(v, lba + k);
        if (i >= 0) v->cl[i].valid = v->cl[i].dirty = 0;
    }
}

static int bitmap_flush(exfat_vol_t *v);
// Write every change of this call: the cache's sectors, then the bitmap's.
static int cflush(exfat_vol_t *v) {
    int rc = 0;
    for (;;) {
        int f = -1;
        for (uint32_t i = 0; i < CN; i++)
            if (v->cl[i].valid && v->cl[i].dirty && (f < 0 || v->cl[i].lba < v->cl[f].lba)) f = (int)i;
        if (f < 0) break;
        uint64_t l0 = v->cl[f].lba;
        uint32_t n = 0;
        for (int j; n < RA && (j = cfind(v, l0 + n)) >= 0 && v->cl[j].dirty; n++)
            memcpy(v->rabuf + (size_t)n * SEC, CL(v, j), SEC);
        int bad = dev_write(v, l0, n, v->rabuf, EXFAT_META) < 0;
        if (bad) rc = -1;
        for (uint32_t k = 0; k < n; k++) {
            int j = cfind(v, l0 + k);
            v->cl[j].dirty = 0;
            if (bad) v->cl[j].valid = 0;
        }
    }
    if (bitmap_flush(v) < 0) rc = -1;
    return rc;
}

// ---------------------------------------------------------------- the allocation bitmap
// Bit i is cluster i + 2. pend holds the clusters freed since the last sync:
// they are free on the disk, but not given out again until the write-back
// cache says the change that freed them is on the medium.
static inline uint8_t *bbyte(uint8_t **m, uint32_t i) { return &m[i >> 19][(i >> 3) & (BCH - 1)]; }
static inline int busy(exfat_vol_t *v, uint32_t i) {
    return ((*bbyte(v->bmp, i) | *bbyte(v->pend, i)) >> (i & 7)) & 1;
}
// 64 bits of "in use or waiting" from bit 64w; bits past the last cluster read as in use
static uint64_t busy64(exfat_vol_t *v, uint32_t w) {
    uint32_t p = w >> 13, o = (w & 8191) * 8;
    uint64_t x = rd64(v->bmp[p] + o) | rd64(v->pend[p] + o);
    uint64_t end = (uint64_t)w * 64 + 64;
    if (end > v->nclus) {
        uint32_t keep = v->nclus > w * 64 ? v->nclus - w * 64 : 0;
        x |= keep ? ~0ull << keep : ~0ull;
    }
    return x;
}
static uint32_t piece_bytes(const exfat_vol_t *v, uint32_t p) {
    uint64_t total = (uint64_t)v->bsecs * SEC, left = total - (uint64_t)p * BCH;
    return left < BCH ? (uint32_t)left : BCH;
}
static void bdirty_mark(exfat_vol_t *v, uint32_t i, uint32_t n) {
    uint32_t s0 = i >> 12, s1 = (i + n - 1) >> 12;
    for (uint32_t s = s0; s <= s1; s++) v->bdirty[s >> 3] |= (uint8_t)(1u << (s & 7));
    if (s0 < v->bd_lo) v->bd_lo = s0;
    if (s1 > v->bd_hi) v->bd_hi = s1;
}
static void take(exfat_vol_t *v, uint32_t i, uint32_t n) {
    if (!n) return;
    for (uint32_t k = 0; k < n; k++) {
        uint8_t *b = bbyte(v->bmp, i + k), m = (uint8_t)(1u << ((i + k) & 7));
        if (!(*b & m)) { *b |= m; v->used++; }
    }
    bdirty_mark(v, i, n);
}
static void give_back(exfat_vol_t *v, uint32_t i, uint32_t n) {
    if (!n) return;
    for (uint32_t k = 0; k < n; k++) {
        uint8_t *b = bbyte(v->bmp, i + k), m = (uint8_t)(1u << ((i + k) & 7));
        if (*b & m) { *b &= (uint8_t)~m; *bbyte(v->pend, i + k) |= m; v->used--; v->npend++; }
    }
    uint32_t p0 = i >> 19, p1 = (i + n - 1) >> 19;
    if (p0 < v->pd_lo) v->pd_lo = p0;
    if (p1 > v->pd_hi) v->pd_hi = p1;
    bdirty_mark(v, i, n);
}
static void release_pending(exfat_vol_t *v) {
    if (v->npend && v->pd_lo <= v->pd_hi)
        for (uint32_t p = v->pd_lo; p <= v->pd_hi && p < v->npieces; p++) memset(v->pend[p], 0, piece_bytes(v, p));
    v->npend = 0;
    v->pd_lo = NONE; v->pd_hi = 0;
}
// the disk LBA of sector s of the bitmap
static uint64_t bsec_lba(const exfat_vol_t *v, uint32_t s) {
    return clus_lba(v, v->bmc[s >> v->cshift]) + (s & ((1u << v->cshift) - 1));
}
static int bitmap_flush(exfat_vol_t *v) {
    int rc = 0;
    if (v->bd_lo > v->bd_hi) return 0;
    for (uint32_t s = v->bd_lo; s <= v->bd_hi && s < v->bsecs; ) {
        if (!(v->bdirty[s >> 3] & (1u << (s & 7)))) { s++; continue; }
        uint64_t lba = bsec_lba(v, s);
        uint32_t n = 1;
        while (s + n <= v->bd_hi && s + n < v->bsecs && n < RUN_MAX && ((s + n) >> 7) == (s >> 7) &&
               (v->bdirty[(s + n) >> 3] & (1u << ((s + n) & 7))) && bsec_lba(v, s + n) == lba + n) n++;
        if (dev_write(v, lba, n, v->bmp[s >> 7] + (size_t)(s & 127) * SEC, EXFAT_META) < 0) rc = -1;
        for (uint32_t k = 0; k < n; k++) v->bdirty[(s + k) >> 3] &= (uint8_t)~(1u << ((s + k) & 7));
        s += n;
    }
    v->bd_lo = NONE; v->bd_hi = 0;
    return rc;
}
// How many free clusters follow from bit i on, up to max.
static uint32_t free_run_at(exfat_vol_t *v, uint32_t i, uint32_t max) {
    uint32_t n = 0;
    while (n < max && i + n < v->nclus) {
        uint32_t j = i + n;
        if ((j & 63) == 0 && max - n >= 64 && busy64(v, j >> 6) == 0) { n += 64; continue; }
        if (busy(v, j)) break;
        n++;
    }
    return n < max ? n : max;
}
// A run of free clusters: the first at or after bit `from` (going round once)
// that is `want` long, else the longest there is. Its first bit; *len is how
// much of it to use (0: nothing is free).
static uint32_t find_run(exfat_vol_t *v, uint32_t from, uint32_t want, uint32_t *len) {
    uint32_t n = v->nclus, best = 0, best_len = 0;
    if (from >= n) from = 0;
    for (int pass = 0; pass < 2; pass++) {
        uint32_t i = pass ? 0 : from, stop = pass ? from : n, rs = 0, rl = 0;
        // (on the second pass a run under way may go on past `from`)
        while (i < n && (i < stop || rl)) {
            if ((i & 63) == 0) {
                uint64_t w = busy64(v, i >> 6);
                if (w == 0) {
                    if (!rl) rs = i;
                    rl += 64; i += 64;
                    if (rl >= want) { *len = want; return rs; }
                    continue;
                }
                if (w == ~0ull) {
                    if (rl > best_len) { best = rs; best_len = rl; }
                    rl = 0; i += 64;
                    continue;
                }
            }
            if (busy(v, i)) {
                if (rl > best_len) { best = rs; best_len = rl; }
                rl = 0;
            } else {
                if (!rl) rs = i;
                if (++rl >= want) { *len = want; return rs; }
            }
            i++;
        }
        if (rl > best_len) { best = rs; best_len = rl; }
    }
    *len = best_len;
    return best;
}
static inline uint32_t avail(const exfat_vol_t *v) { return v->nclus - v->used - v->npend; }

// Everything written so far is on the medium: after it, clusters freed
// before may be given out again. Used where the order of two metadata writes
// matters, since the cache under us may write a round's metadata in any order.
static int barrier(exfat_vol_t *v) {
    if (cflush(v) < 0) return -1;
    if (v->io.flush && v->io.flush(v->io.dev) < 0) { v->needs_check = 1; return -1; }
    release_pending(v);
    return 0;
}
// n clusters can be given out now (after a flush, when freed ones are waiting)
static int room(exfat_vol_t *v, uint32_t n) {
    if (avail(v) >= n) return 1;
    if (v->npend) barrier(v);
    return avail(v) >= n;
}

// ---------------------------------------------------------------- the FAT
static int fat_get(exfat_vol_t *v, uint32_t c, uint32_t *out) {
    if (!cl_ok(v, c)) return -1;
    uint64_t off = (uint64_t)c * 4, lba = v->fat_lba + (off >> 9);
    int i = cget(v, lba, v->fat_lba + v->fat_len);
    if (i < 0) return -1;
    *out = rd32(CL(v, i) + (off & 511));
    return 0;
}
static int fat_set(exfat_vol_t *v, uint32_t c, uint32_t x) {
    if (!cl_ok(v, c)) return -1;
    uint64_t off = (uint64_t)c * 4, lba = v->fat_lba + (off >> 9);
    int i = cget(v, lba, v->fat_lba + v->fat_len);
    if (i < 0) return -1;
    wr32(CL(v, i) + (off & 511), x);
    v->cl[i].dirty = 1;
    return 0;
}
// FAT entries a -> a+1 -> ... -> b -> end. Whole FAT sectors of a long run are
// written directly (all their entries are new), the ends through the cache.
static int fat_run(exfat_vol_t *v, uint32_t a, uint32_t b) {
    uint32_t c = a;
    while (c <= b) {
        if ((c & 127) == 0 && b - c >= 128) {
            uint32_t ns = (b - c) / 128;
            if (ns > RA) ns = RA;
            for (uint32_t k = 0; k < ns * 128; k++) wr32(v->rabuf + (size_t)k * 4, c + k + 1);
            uint64_t lba = v->fat_lba + c / 128;
            cdrop(v, lba, ns);
            if (dev_write(v, lba, ns, v->rabuf, EXFAT_META) < 0) return -1;
            c += ns * 128;
            continue;
        }
        if (fat_set(v, c, c < b ? c + 1 : EOC) < 0) return -1;
        c++;
    }
    return 0;
}
// 1 and the next cluster, 0 at an end mark, -1 if the entry is not a cluster
static int fat_next(exfat_vol_t *v, uint32_t c, uint32_t *nx) {
    if (fat_get(v, c, nx) < 0) return -1;
    if (*nx >= 0xFFFFFFF8u) return 0;
    return cl_ok(v, *nx) ? 1 : -1;
}
// How many clusters the chain from x0 has (at most limit): up to an end mark,
// a value that is not a cluster, or the point where it comes back to a cluster
// it had (a loop, found without memory: Brent's method). *clean: it ended at
// an end mark.
static uint32_t chain_count(exfat_vol_t *v, uint32_t x0, uint32_t limit, int *clean) {
    *clean = 0;
    if (!cl_ok(v, x0) || !limit) return 0;
    uint32_t power = 1, lam = 1, tort = x0, hare, steps = 1;
    int r = fat_next(v, x0, &hare);
    if (r <= 0) { *clean = r == 0; return 1; }
    while (tort != hare) {
        if (++steps > limit && steps > 3 * (uint64_t)limit) return limit;
        if (power == lam) { tort = hare; power <<= 1; lam = 0; }
        r = fat_next(v, hare, &hare);
        if (r <= 0) { *clean = r == 0; return steps < limit ? steps : limit; }
        lam++;
    }
    uint32_t mu = 0, t = x0, h = x0;
    for (uint32_t k = 0; k < lam; k++) fat_next(v, h, &h);
    while (t != h && mu < limit) { fat_next(v, t, &t); fat_next(v, h, &h); mu++; }
    return mu + lam < limit ? mu + lam : limit;
}

// The cluster at index idx of e's chain (0: past it, or the chain is
// broken). The cursor in e makes going on from the last place cheap.
static uint32_t chain_at(exfat_vol_t *v, exfat_ent_t *e, uint32_t idx) {
    if (e->first < 2) return 0;
    if (e->nofat) {
        uint64_t c = (uint64_t)e->first + idx;
        return c <= (uint64_t)v->nclus + 1 ? (uint32_t)c : 0;
    }
    uint32_t c = e->first, i = 0;
    if (e->cur_clus >= 2 && e->cur_idx <= idx) { c = e->cur_clus; i = e->cur_idx; }
    while (i < idx) {
        uint32_t nx;
        if (fat_next(v, c, &nx) <= 0) return 0;
        c = nx; i++;
    }
    e->cur_clus = c; e->cur_idx = i;
    return c;
}
// How many clusters from c (index ci of e) follow each other on the disk, up to max.
static uint32_t contig(exfat_vol_t *v, exfat_ent_t *e, uint32_t ci, uint32_t c, uint32_t max) {
    if (max > v->nclus + 2 - c) max = v->nclus + 2 - c;
    if (e->nofat || max <= 1) return max ? max : 1;
    uint32_t k = 1, nx;
    while (k < max && fat_get(v, c + k - 1, &nx) == 0 && nx == c + k) k++;
    e->cur_clus = c + k - 1; e->cur_idx = ci + k - 1;
    return k;
}

// Give e `want` clusters in all (it has `have`): the new ones marked in the
// bitmap and, for a FAT chain, linked. They go right after e's last cluster
// when those are free (a NoFatChain e stays one), else wherever a run starts;
// a NoFatChain e that has to leave its run becomes a FAT chain. As many as
// there is room for: how many e has now, or -1 on an error. *fat: FAT
// entries were written (a barrier is due before e's entry names them).
static int64_t grow(exfat_vol_t *v, exfat_ent_t *e, uint32_t have, uint32_t want, int *fat) {
    if (want <= have) return have;
    uint32_t need = want - have, got = 0, last = 0;
    if (!room(v, need)) need = avail(v);
    if (have && !(last = chain_at(v, e, have - 1))) return -1;
    int nofat = have ? e->nofat : 1;
    while (got < need) {
        uint32_t start = 0, k = 0;
        if (last) { k = free_run_at(v, last - 1, need - got); start = last + 1; }
        if (!k) {
            uint32_t s = find_run(v, v->hint, need - got, &k);
            if (!k) break;
            start = s + 2;
            if (last) {                             // not after the last one: a FAT chain from now on
                if (nofat && fat_run(v, e->first, last) < 0) return -1;
                nofat = 0;
            }
        }
        take(v, start - 2, k);
        if (!nofat) {
            if (last && fat_set(v, last, start) < 0) return -1;
            if (fat_run(v, start, start + k - 1) < 0) return -1;
            *fat = 1;
        }
        if (!have && !got) e->first = start;
        last = start + k - 1;
        got += k;
        v->hint = last - 1;
    }
    e->nofat = (uint8_t)(e->first >= 2 ? nofat : 0);
    return (int64_t)have + got;
}
// Give back e's clusters from index keep on (it has `have`); a FAT chain ends
// at keep - 1. They wait in pend until the next sync.
static int shrink(exfat_vol_t *v, exfat_ent_t *e, uint32_t keep, uint32_t have) {
    if (keep < have && e->first >= 2) {
        if (e->nofat) {
            if ((uint64_t)e->first + have <= (uint64_t)v->nclus + 2) give_back(v, e->first - 2 + keep, have - keep);
        } else {
            uint32_t c = e->first;
            if (keep) {
                uint32_t last = chain_at(v, e, keep - 1);
                if (!last || fat_get(v, last, &c) < 0 || fat_set(v, last, EOC) < 0) return -1;
            }
            for (uint32_t i = keep; i < have && cl_ok(v, c); i++) {
                uint32_t nx = EOC;
                if (i + 1 < have && fat_get(v, c, &nx) < 0) return -1;
                give_back(v, c - 2, 1);
                c = nx;
            }
        }
    }
    if (!keep) { e->first = 0; e->nofat = 0; }
    e->cur_clus = 0; e->cur_idx = 0;
    return 0;
}
static int set_write_back(exfat_vol_t *v, exfat_ent_t *e);
// A grow that cannot be used after all (the disk filled up): its clusters go
// back. If it made e a FAT chain, the chain is on the disk (a barrier) before
// e's entry says so, as after any grow.
static void undo_grow(exfat_vol_t *v, exfat_ent_t *e, uint32_t have, uint32_t got, int fat) {
    shrink(v, e, have, got);
    if (fat) barrier(v);
    set_write_back(v, e);
    cflush(v);
}
static int zero_clusters(exfat_vol_t *v, uint32_t c, uint32_t n) {
    uint64_t lba = clus_lba(v, c), left = (uint64_t)n << v->cshift;
    cdrop(v, lba, left);
    while (left) {
        uint32_t k = left > RUN_MAX ? RUN_MAX : (uint32_t)left;
        if (dev_write(v, lba, k, v->zero, EXFAT_META) < 0) return -1;
        lba += k; left -= k;
    }
    return 0;
}

// ---------------------------------------------------------------- the dirty flag
// VolumeDirty (section 3.1.13.2) is set, and flushed, before the first change
// after a mount; exfat_put_away clears it. PercentInUse reads "not known"
// (FFh) meanwhile. A main boot region found damaged is written again here
// from the backup's copy.
static int mark_dirty(exfat_vol_t *v) {
    if (v->dirty_disk) return 0;
    if (v->boot_copy) {
        uint16_t fl = rd16(v->boot_copy + 106);
        wr16(v->boot_copy + 106, (uint16_t)((fl | 2) & ~8u));
        v->boot_copy[112] = 0xFF;
        if (dev_write(v, v->base, 12, v->boot_copy, EXFAT_META) < 0) return -1;
        kfree(v->boot_copy);
        v->boot_copy = 0;
    } else {
        if (dev_read(v, v->base, 1, v->sec) < 0) return -1;
        uint16_t fl = rd16(v->sec + 106);
        wr16(v->sec + 106, (uint16_t)((fl | 2) & ~8u));   // (ClearToZero goes before any change: section 3.1.13.4)
        v->sec[112] = 0xFF;
        if (dev_write(v, v->base, 1, v->sec, EXFAT_META) < 0) return -1;
    }
    if (v->io.flush && v->io.flush(v->io.dev) < 0) return -1;
    release_pending(v);
    v->dirty_disk = 1;
    return 0;
}

// ---------------------------------------------------------------- time
// Timestamps are stored in UTC, with UtcOffset "valid, +00:00" (80h), and
// the odd second in the 10 ms field. Any offset reads back correctly.
static int64_t days_from_civil(int64_t y, int m, int d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}
static uint32_t ts_from_unix(uint32_t t, uint8_t *ms10) {
    if (t < 315532800u) t = 315532800u;             // 1980-01-01, the first time exFAT has
    int64_t z = t / 86400 + 719468;
    uint32_t secs = t % 86400;
    int64_t era = z / 146097;
    uint32_t doe = (uint32_t)(z - era * 146097);
    uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    uint32_t mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    uint32_t y = (uint32_t)(yoe + era * 400) + (m <= 2);
    if (ms10) *ms10 = (uint8_t)((secs & 1) * 100);
    return (y - 1980) << 25 | m << 21 | d << 16 | (secs / 3600) << 11 | ((secs / 60) % 60) << 5 | (secs % 60) / 2;
}
static uint32_t ts_to_unix(uint32_t ts, uint8_t ms10, uint8_t utc) {
    int m = (ts >> 21) & 15, d = (ts >> 16) & 31;
    if (m < 1) m = 1;
    if (m > 12) m = 12;
    if (d < 1) d = 1;
    int64_t t = days_from_civil(1980 + (ts >> 25), m, d) * 86400 + ((ts >> 11) & 31) * 3600 +
                ((ts >> 5) & 63) * 60 + (ts & 31) * 2 + (ms10 <= 199 ? ms10 / 100 : 0);
    if (utc & 0x80) {                               // local time = UTC + offset (15-minute steps, 7-bit signed)
        int off = utc & 0x7F;
        if (off & 0x40) off -= 0x80;
        t -= (int64_t)off * 15 * 60;
    }
    if (t < 0) return 0;
    return t > 0xFFFFFFFFll ? 0xFFFFFFFFu : (uint32_t)t;
}

// ---------------------------------------------------------------- names
// UTF-8 (len bytes) to UTF-16: units, or -1 (not UTF-8, or more than cap
// units). A lone surrogate written in three bytes passes through, so a name
// from another system that holds one can be opened again.
static int to16(const char *s, uint32_t len, uint16_t *out, int cap) {
    int n = 0;
    for (uint32_t i = 0; i < len; ) {
        uint32_t c = (uint8_t)s[i], need, min;
        if (c < 0x80) { need = 0; min = 0; }
        else if ((c & 0xE0) == 0xC0) { c &= 0x1F; need = 1; min = 0x80; }
        else if ((c & 0xF0) == 0xE0) { c &= 0x0F; need = 2; min = 0x800; }
        else if ((c & 0xF8) == 0xF0) { c &= 0x07; need = 3; min = 0x10000; }
        else return -1;
        if (len - i - 1 < need) return -1;
        for (uint32_t k = 1; k <= need; k++) {
            uint8_t b = (uint8_t)s[i + k];
            if ((b & 0xC0) != 0x80) return -1;
            c = c << 6 | (b & 0x3F);
        }
        if (c < min || c > 0x10FFFF) return -1;
        i += need + 1;
        if (c >= 0x10000) {
            if (n + 2 > cap) return -1;
            c -= 0x10000;
            out[n++] = (uint16_t)(0xD800 | (c >> 10));
            out[n++] = (uint16_t)(0xDC00 | (c & 0x3FF));
        } else {
            if (n + 1 > cap) return -1;
            out[n++] = (uint16_t)c;
        }
    }
    return n;
}
// UTF-16 to UTF-8 with a NUL: its length, or -1 if it does not fit in cap bytes
static int to8(const uint16_t *u, int n, char *out, int cap) {
    int o = 0;
    for (int i = 0; i < n; i++) {
        uint32_t c = u[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && u[i + 1] >= 0xDC00 && u[i + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (u[++i] - 0xDC00u);
        int k = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
        if (o + k >= cap) return -1;
        if (k == 1) out[o++] = (char)c;
        else {
            static const uint8_t lead[5] = { 0, 0, 0xC0, 0xE0, 0xF0 };
            out[o++] = (char)(lead[k] | (c >> (6 * (k - 1))));
            for (int j = k - 2; j >= 0; j--) out[o++] = (char)(0x80 | ((c >> (6 * j)) & 0x3F));
        }
    }
    out[o] = 0;
    return o;
}
static inline uint16_t up(const exfat_vol_t *v, uint16_t c) {
    const uint16_t *p = v->up[c >> 8];
    return p ? p[c & 255] : c;
}
// NameHash (section 7.6.4) of the up-cased name
static uint16_t name_hash(const exfat_vol_t *v, const uint16_t *u, int n) {
    uint16_t h = 0;
    for (int i = 0; i < n; i++) {
        uint16_t c = up(v, u[i]);
        h = (uint16_t)(((h & 1) ? 0x8000 : 0) + (h >> 1) + (c & 0xFF));
        h = (uint16_t)(((h & 1) ? 0x8000 : 0) + (h >> 1) + (c >> 8));
    }
    return h;
}
static int bad_char(uint16_t c) {
    return c < 0x20 || c == '"' || c == '*' || c == '/' || c == ':' || c == '<' || c == '>' || c == '?' || c == '\\' || c == '|';
}
// a name the spec allows (section 7.7.3): no control characters or " * / : < > ? \ |, not "." or ".."
static int name_ok(const uint16_t *u, int n) {
    if (n < 1 || n > 255 || (n == 1 && u[0] == '.') || (n == 2 && u[0] == '.' && u[1] == '.')) return 0;
    for (int i = 0; i < n; i++) if (bad_char(u[i])) return 0;
    return 1;
}
// ... and one this driver makes: its UTF-8 fits the 255 bytes a name has in the API
static int name_new_ok(exfat_vol_t *v, const uint16_t *u, int n) {
    char tmp[256];
    (void)v;
    return name_ok(u, n) && to8(u, n, tmp, sizeof(tmp)) >= 0;
}

// ---------------------------------------------------------------- folder entries
static void root_ent(const exfat_vol_t *v, exfat_ent_t *e) {
    memset(e, 0, sizeof(*e));
    e->first = v->root;
    e->size = e->valid = v->root_size;
    e->is_root = 1;
    e->attr = A_DIR;
}
// the folder holding e, as e says where its entry set is
static void dir_of(const exfat_vol_t *v, const exfat_ent_t *e, exfat_ent_t *d) {
    if (e->dir_first == v->root) { root_ent(v, d); return; }
    memset(d, 0, sizeof(*d));
    d->first = e->dir_first;
    d->nofat = e->dir_nofat;
    d->size = d->valid = e->dir_size;
    d->attr = A_DIR;
}
// A pointer to entry idx of folder d, in the cache (*line: its line), or 0.
// On a miss the rest of the folder's cluster is read too.
static uint8_t *ent_ptr(exfat_vol_t *v, exfat_ent_t *d, uint32_t idx, int *line) {
    uint64_t off = (uint64_t)idx * 32;
    if (off >= d->size) return 0;
    uint32_t c = chain_at(v, d, (uint32_t)(off >> v->cbits));
    if (!c) return 0;
    uint64_t base = clus_lba(v, c), lba = base + ((off & (v->cb - 1)) >> 9);
    int i = cget(v, lba, base + (1u << v->cshift));
    if (i < 0) return 0;
    if (line) *line = i;
    return CL(v, i) + (off & 511);
}
static uint16_t sum_entry(uint16_t sum, const uint8_t *e, int primary) {
    for (int i = 0; i < 32; i++) {
        if (primary && (i == 2 || i == 3)) continue;
        sum = (uint16_t)(((sum & 1) ? 0x8000 : 0) + (sum >> 1) + e[i]);
    }
    return sum;
}
// Read the File entry set at slot of folder d; the name's units into name
// (when given). Its SetChecksum is checked. 0, or SET_*.
static int set_read(exfat_vol_t *v, exfat_ent_t *d, uint32_t slot, eset_t *s, uint16_t *name) {
    uint8_t e[32];
    uint8_t *p = ent_ptr(v, d, slot, 0);
    if (!p) return SET_IO;
    memcpy(e, p, 32);
    if (e[0] != T_FILE || e[1] < 2 || ((uint64_t)slot + e[1] + 1) * 32 > d->size) return SET_BAD;
    memset(s, 0, sizeof(*s));
    s->slot = slot;
    s->nsec = e[1];
    s->attr = rd16(e + 4);
    s->mtime = ts_to_unix(rd32(e + 12), e[21], e[23]);
    uint16_t want = rd16(e + 2), sum = sum_entry(0, e, 1);
    uint32_t nnames = 0;
    for (uint32_t k = 1; k <= s->nsec; k++) {
        p = ent_ptr(v, d, slot + k, 0);
        if (!p) return SET_IO;
        memcpy(e, p, 32);
        if (k == 1) {
            if (e[0] != T_STREAM) return SET_BAD;
            s->sflags = e[1];
            s->nlen = e[3];
            s->hash = rd16(e + 4);
            s->valid = rd64(e + 8);
            s->first = rd32(e + 20);
            s->size = rd64(e + 24);
            nnames = (s->nlen + 14u) / 15;
            if (!s->nlen || nnames > s->nsec - 1u) return SET_BAD;
        } else if (k < 2 + nnames) {
            if (e[0] != T_NAME) return SET_BAD;
            if (name)
                for (uint32_t j = 0; j < 15; j++) {
                    uint32_t at = (k - 2) * 15 + j;
                    if (at < s->nlen) name[at] = rd16(e + 2 + 2 * j);
                }
        } else if (e[0] == T_NAME) return SET_LEN;             // (the spec wants exactly the entries the name needs)
        else if ((e[0] & 0xC0) != 0xC0) return SET_BAD;       // (other secondary entries: kept, not read)
        sum = sum_entry(sum, e, 0);
    }
    return sum == want ? 0 : SET_SUM;
}
// The stream's numbers fit this volume (a set that does not is not used; exfat_check repairs it).
static int set_sane(const exfat_vol_t *v, eset_t *s) {
    if (!(s->sflags & F_ALLOC) || s->size > max_bytes(v)) return 0;
    if (!s->first) {
        s->sflags &= (uint8_t)~F_NOFAT;
        return s->size == 0;
    }
    if (!cl_ok(v, s->first)) return 0;
    if ((s->sflags & F_NOFAT) && (uint64_t)s->first + nclu(v, s->size) > (uint64_t)v->nclus + 2) return 0;
    if (s->attr & A_DIR) {
        if (s->size > DIR_MAX || (s->size & (v->cb - 1))) return 0;
        s->valid = s->size;
    }
    if (s->valid > s->size) s->valid = s->size;
    return 1;
}
static void ent_fill(const exfat_vol_t *v, exfat_ent_t *out, const eset_t *s, const exfat_ent_t *d) {
    memset(out, 0, sizeof(*out));
    out->first = s->first;
    out->size = s->size;
    out->valid = s->valid;
    out->nofat = (s->sflags & F_NOFAT) && s->first ? 1 : 0;
    out->attr = s->attr;
    out->mtime = s->mtime;
    out->dir_first = d->is_root ? v->root : d->first;
    out->dir_nofat = d->is_root ? 0 : d->nofat;
    out->dir_size = d->size;
    out->slot = s->slot;
    out->nsec = s->nsec;
}
// The next File entry set of folder d at or after *idx: 1 (s, and the name
// when asked), 0 at the end, -1 on an error. Sets that do not fit together,
// fail their checksum or make no sense are passed over.
static int dir_next(exfat_vol_t *v, exfat_ent_t *d, uint32_t *idx, eset_t *s, uint16_t *name) {
    uint32_t max = (uint32_t)(d->size / 32);
    while (*idx < max) {
        uint8_t *p = ent_ptr(v, d, *idx, 0);
        if (!p) return -1;
        if (p[0] == T_END) return 0;
        if (p[0] == T_FILE) {
            int r = set_read(v, d, *idx, s, name);
            if (r == SET_IO) return -1;
            if (r == 0 && set_sane(v, s)) { *idx += 1u + s->nsec; return 1; }
        }
        (*idx)++;                       // unused entries, the root's own, a broken set's first entry, ...
    }
    return 0;
}
// Find the name (up-cased, n units, its hash) in folder d: 1 and *out, 0 if it is not there, -1.
static int dir_find(exfat_vol_t *v, exfat_ent_t *d, const uint16_t *upname, int n, uint16_t hash, exfat_ent_t *out) {
    uint32_t max = (uint32_t)(d->size / 32);
    for (uint32_t idx = 0; idx < max; idx++) {
        uint8_t *p = ent_ptr(v, d, idx, 0);
        if (!p) return -1;
        if (p[0] == T_END) return 0;
        if (p[0] != T_FILE || p[1] < 2 || idx + 1 >= max) continue;
        p = ent_ptr(v, d, idx + 1, 0);           // the stream entry: NameLength and NameHash first
        if (!p) return -1;
        if (p[0] != T_STREAM || p[3] != n || rd16(p + 4) != hash) continue;
        eset_t s;
        int r = set_read(v, d, idx, &s, v->ntmp);
        if (r == SET_IO) return -1;
        if (r || !set_sane(v, &s)) continue;
        int k = 0;
        while (k < n && up(v, v->ntmp[k]) == upname[k]) k++;
        if (k < n) continue;
        ent_fill(v, out, &s, d);
        return 1;
    }
    return 0;
}
static int same_ent(const exfat_ent_t *a, const exfat_ent_t *b) {
    return !a->is_root && !b->is_root && a->dir_first == b->dir_first && a->slot == b->slot;
}
// Resolve path: 0 (found: *out, and *parent its folder), 1 (the folder is
// there, the last name is not: *parent), -1. The last name's units are left
// in name[0..*nlen). A path through `avoid` fails (a folder moved into itself).
static int walk(exfat_vol_t *v, const char *path, exfat_ent_t *parent, exfat_ent_t *out, uint16_t *name,
                int *nlen, const exfat_ent_t *avoid) {
    exfat_ent_t cur, next;
    root_ent(v, &cur);
    if (parent) *parent = cur;
    if (out) *out = cur;
    *nlen = 0;
    const char *p = path ? path : "";
    for (;;) {
        while (*p == '/' || *p == '\\') p++;
        if (!*p) { if (out) *out = cur; return 0; }
        const char *e = p;
        while (*e && *e != '/' && *e != '\\') e++;
        const char *rest = e;
        while (*rest == '/' || *rest == '\\') rest++;
        int n = to16(p, (uint32_t)(e - p), name, 255);
        if (n <= 0) return -1;
        *nlen = n;
        // "." and ".." are not names on an exFAT disk (section 7.7.3); vfs.c
        // hands over canonical paths without them
        if (name[0] == '.' && (n == 1 || (n == 2 && name[1] == '.'))) return -1;
        if (!(cur.attr & A_DIR) || (avoid && same_ent(&cur, avoid))) return -1;
        for (int i = 0; i < n; i++) v->upn[i] = up(v, name[i]);
        int r = dir_find(v, &cur, v->upn, n, name_hash(v, name, n), &next);
        if (r < 0) return -1;
        if (!r) {
            if (*rest) return -1;
            if (parent) *parent = cur;
            return 1;
        }
        if (!*rest) {
            if (parent) *parent = cur;
            if (out) *out = next;
            return 0;
        }
        cur = next;
        p = rest;
    }
}
// Write e's File and Stream entries again (times, clusters, sizes) with a
// new SetChecksum. It checks first that the set is still where e says.
static int set_write_back(exfat_vol_t *v, exfat_ent_t *e) {
    if (e->is_root) return 0;
    exfat_ent_t d;
    dir_of(v, e, &d);
    uint8_t f[32], st[32];
    uint8_t *p = ent_ptr(v, &d, e->slot, 0);
    if (!p) return -1;
    memcpy(f, p, 32);
    if (f[0] != T_FILE || f[1] != e->nsec || e->nsec < 2) return -1;
    if (!(p = ent_ptr(v, &d, e->slot + 1, 0))) return -1;
    memcpy(st, p, 32);
    if (st[0] != T_STREAM) return -1;
    uint8_t ms;
    uint32_t ts = ts_from_unix(e->mtime, &ms);
    wr32(f + 12, ts); wr32(f + 16, ts);             // LastModified, LastAccessed
    f[21] = ms; f[23] = 0x80; f[24] = 0x80;
    if (e->first < 2) e->nofat = 0;
    st[1] = (uint8_t)((st[1] & ~(F_ALLOC | F_NOFAT)) | F_ALLOC | (e->nofat ? F_NOFAT : 0));
    wr64(st + 8, (e->attr & A_DIR) ? e->size : e->valid);
    wr32(st + 20, e->first);
    wr64(st + 24, e->size);
    uint16_t sum = sum_entry(sum_entry(0, f, 1), st, 0);
    for (uint32_t k = 2; k <= e->nsec; k++) {
        if (!(p = ent_ptr(v, &d, e->slot + k, 0))) return -1;
        sum = sum_entry(sum, p, 0);
    }
    wr16(f + 2, sum);
    int li;
    if (!(p = ent_ptr(v, &d, e->slot, &li))) return -1;
    memcpy(p, f, 32);
    v->cl[li].dirty = 1;
    if (!(p = ent_ptr(v, &d, e->slot + 1, &li))) return -1;
    memcpy(p, st, 32);
    v->cl[li].dirty = 1;
    return 0;
}
// Folder d gets one more cluster, zeroed, and on the disk before the folder
// points at it (else the folder could show whatever the cluster held). d and
// its own entry are updated (the root has none: its FAT chain says its size).
static int dir_grow(exfat_vol_t *v, exfat_ent_t *d) {
    if (d->size + v->cb > DIR_MAX || !room(v, 1)) return -1;
    uint32_t have = nclu(v, d->size), last = 0, c, len;
    if (have && !(last = chain_at(v, d, have - 1))) return -1;
    if (last && free_run_at(v, last - 1, 1)) c = last + 1;
    else {
        uint32_t s = find_run(v, v->hint, 1, &len);
        if (!len) return -1;
        c = s + 2;
    }
    take(v, c - 2, 1);
    v->hint = c - 1;
    int chain = d->is_root || (have && (!d->nofat || c != last + 1));
    if (zero_clusters(v, c, 1) < 0) return -1;
    if (chain) {
        if (d->nofat && have && fat_run(v, d->first, last) < 0) return -1;   // (its clusters so far, as a chain)
        if (fat_set(v, c, EOC) < 0) return -1;
    }
    if (barrier(v) < 0) return -1;
    if (chain && have && fat_set(v, last, c) < 0) return -1;
    if (!have) d->first = c;
    d->nofat = (uint8_t)!chain;
    d->size += v->cb;
    d->valid = d->size;
    v->gen++;
    if (d->is_root) { v->root_size = d->size; return 0; }
    return set_write_back(v, d);
}
// A run of `count` free entries in folder d (it grows when it has none): its first slot, or -1.
static int64_t dir_room(exfat_vol_t *v, exfat_ent_t *d, uint32_t count) {
    uint32_t max = (uint32_t)(d->size / 32), run = 0, start = 0, idx;
    int at_end = 0;
    for (idx = 0; idx < max; idx++) {
        uint8_t *p = ent_ptr(v, d, idx, 0);
        if (!p) return -1;
        if (p[0] == T_END) { if (!run) start = idx; run += max - idx; at_end = 1; break; }
        if (p[0] & 0x80) { run = 0; continue; }
        if (!run) start = idx;
        if (++run >= count) return start;
    }
    if (!run) start = max;
    while (run < count) {
        if (dir_grow(v, d) < 0) return -1;
        run += v->cb / 32;
        at_end = 1;
    }
    // Entries after an end mark are end marks too (section 6.2.1): if the set
    // covers the mark, the entry after it must read as one.
    if (at_end && (uint64_t)(start + count) * 32 < d->size) {
        int li;
        uint8_t *p = ent_ptr(v, d, start + count, &li);
        if (!p) return -1;
        if (p[0] != T_END) { p[0] = T_END; v->cl[li].dirty = 1; }
    }
    return start;
}
static int set_put(exfat_vol_t *v, exfat_ent_t *d, uint32_t slot, const uint8_t *set, uint32_t count) {
    for (uint32_t k = 0; k < count; k++) {
        int li;
        uint8_t *p = ent_ptr(v, d, slot + k, &li);
        if (!p) return -1;
        memcpy(p, set + 32 * k, 32);
        v->cl[li].dirty = 1;
    }
    return 0;
}
// A set's entries become unused (InUse cleared, section 6.2.1.4).
static int set_delete(exfat_vol_t *v, exfat_ent_t *d, uint32_t slot, uint32_t count) {
    for (uint32_t k = 0; k < count; k++) {
        int li;
        uint8_t *p = ent_ptr(v, d, slot + k, &li);
        if (!p) return -1;
        if (p[0] & 0x80) { p[0] &= 0x7F; v->cl[li].dirty = 1; }
    }
    return 0;
}
static uint16_t set_sum(const uint8_t *set, uint32_t count) {
    uint16_t sum = sum_entry(0, set, 1);
    for (uint32_t k = 1; k < count; k++) sum = sum_entry(sum, set + 32 * k, 0);
    return sum;
}
// A File entry set for a new name (n units) into buf: its entry count.
static uint32_t set_build(exfat_vol_t *v, uint8_t *buf, const uint16_t *name, int n, uint16_t attr,
                          uint32_t first, int nofat, uint64_t size, uint32_t t) {
    uint32_t nn = ((uint32_t)n + 14) / 15, count = 2 + nn;
    uint8_t ms;
    uint32_t ts = ts_from_unix(t, &ms);
    memset(buf, 0, (size_t)count * 32);
    uint8_t *f = buf, *s = buf + 32;
    f[0] = T_FILE; f[1] = (uint8_t)(count - 1);
    wr16(f + 4, attr);
    wr32(f + 8, ts); wr32(f + 12, ts); wr32(f + 16, ts);   // created, modified, accessed
    f[20] = ms; f[21] = ms;
    f[22] = f[23] = f[24] = 0x80;
    s[0] = T_STREAM;
    s[1] = (uint8_t)(F_ALLOC | (nofat && first ? F_NOFAT : 0));
    s[3] = (uint8_t)n;
    wr16(s + 4, name_hash(v, name, n));
    wr64(s + 8, size);
    wr32(s + 20, first);
    wr64(s + 24, size);
    for (uint32_t k = 0; k < nn; k++) {
        uint8_t *e = buf + 64 + 32 * k;
        e[0] = T_NAME;
        for (uint32_t j = 0; j < 15 && k * 15 + j < (uint32_t)n; j++) wr16(e + 2 + 2 * j, name[k * 15 + j]);
    }
    wr16(f + 2, set_sum(buf, count));
    return count;
}
// 1 if folder d holds no file or folder, 0 if it does, -1
static int dir_empty(exfat_vol_t *v, exfat_ent_t *d) {
    uint32_t idx = 0;
    eset_t s;
    int r = dir_next(v, d, &idx, &s, 0);
    return r < 0 ? -1 : r == 0;
}

// ---------------------------------------------------------------- file data
// Read [pos, pos+len) of e (all below its ValidDataLength) into buf.
static int data_read(exfat_vol_t *v, exfat_ent_t *e, uint64_t pos, uint8_t *buf, uint64_t len) {
    while (len) {
        uint32_t ci = (uint32_t)(pos >> v->cbits), c = chain_at(v, e, ci);
        if (!c) return -1;
        uint64_t in = pos & (v->cb - 1);
        uint32_t k = contig(v, e, ci, c, (uint32_t)((in + len + v->cb - 1) >> v->cbits));
        uint64_t span = ((uint64_t)k << v->cbits) - in, done = 0;
        if (span > len) span = len;
        uint64_t lba = clus_lba(v, c) + (in >> 9);
        uint32_t so = (uint32_t)(pos & 511);
        while (done < span) {
            if (so || span - done < SEC) {                  // part of a sector
                uint32_t m = SEC - so;
                if (m > span - done) m = (uint32_t)(span - done);
                if (dev_read(v, lba, 1, v->sec) < 0) return -1;
                memcpy(buf + done, v->sec + so, m);
                done += m; so = 0; lba++;
            } else {
                uint64_t ns = (span - done) >> 9;
                if (ns > RUN_MAX) ns = RUN_MAX;
                if (dev_read(v, lba, (uint32_t)ns, buf + done) < 0) return -1;
                done += ns << 9; lba += ns;
            }
        }
        pos += span; buf += span; len -= span;
    }
    return 0;
}
// Write [pos, end) of e: the bytes before zend are zeros, the rest come from
// src (src[0] is at zend). A sector written in part keeps what it held below
// old_valid; above it, it holds zeros.
static int data_write(exfat_vol_t *v, exfat_ent_t *e, uint64_t pos, uint64_t end, uint64_t zend,
                      const uint8_t *src, uint64_t old_valid) {
    while (pos < end) {
        uint32_t ci = (uint32_t)(pos >> v->cbits), c = chain_at(v, e, ci);
        if (!c) return -1;
        uint64_t in = pos & (v->cb - 1);
        uint32_t k = contig(v, e, ci, c, (uint32_t)((in + (end - pos) + v->cb - 1) >> v->cbits));
        uint64_t span_end = pos - in + ((uint64_t)k << v->cbits);
        if (span_end > end) span_end = end;
        uint64_t lba = clus_lba(v, c) + (in >> 9);
        while (pos < span_end) {
            uint32_t so = (uint32_t)(pos & 511);
            if (so || span_end - pos < SEC || (pos < zend && zend < pos + SEC)) {   // part of a sector, or zeros and data
                uint32_t m = SEC - so;
                if (m > span_end - pos) m = (uint32_t)(span_end - pos);
                uint64_t s0 = pos - so;
                if ((so && s0 < old_valid) || (so + m < SEC && pos + m < old_valid)) {
                    if (dev_read(v, lba, 1, v->sec) < 0) return -1;
                } else memset(v->sec, 0, SEC);
                uint32_t zm = zend > pos ? (zend - pos < m ? (uint32_t)(zend - pos) : m) : 0;
                memset(v->sec + so, 0, zm);
                if (m > zm) memcpy(v->sec + so + zm, src + (pos + zm - zend), m - zm);
                cdrop(v, lba, 1);
                if (dev_write(v, lba, 1, v->sec, EXFAT_DATA) < 0) return -1;
                pos += m; lba++;
            } else {
                uint64_t ns = (span_end - pos) >> 9;
                if (ns > RUN_MAX) ns = RUN_MAX;
                const uint8_t *from;
                if (pos < zend) {
                    if (ns > (zend - pos) >> 9) ns = (zend - pos) >> 9;
                    from = v->zero;
                } else from = src + (pos - zend);
                cdrop(v, lba, ns);
                if (dev_write(v, lba, (uint32_t)ns, from, EXFAT_DATA) < 0) return -1;
                pos += ns << 9; lba += ns;
            }
        }
    }
    return 0;
}

// ---------------------------------------------------------------- mount
int exfat_probe(const uint8_t sector0[512]) {
    const uint8_t *s = sector0;
    if (memcmp(s + 3, "EXFAT   ", 8) || s[510] != 0x55 || s[511] != 0xAA) return 0;
    for (int i = 11; i < 64; i++) if (s[i]) return 0;       // MustBeZero: no FAT12/16/32 BPB
    if (s[108] < 9 || s[108] > 12 || s[109] > 25 - s[108] || s[110] < 1 || s[110] > 2) return 0;
    return 1;
}
static uint32_t boot_sum(const uint8_t *r) {       // section 3.4: sectors 0..10, VolumeFlags and PercentInUse left out
    uint32_t sum = 0;
    for (uint32_t i = 0; i < 11 * SEC; i++) {
        if (i == 106 || i == 107 || i == 112) continue;
        sum = ((sum & 1) ? 0x80000000u : 0) + (sum >> 1) + r[i];
    }
    return sum;
}
static int boot_ok(const uint8_t *r) {
    if (!exfat_probe(r) || r[108] != 9) return 0;
    uint32_t sum = boot_sum(r);
    for (int i = 0; i < 128; i++) if (rd32(r + 11 * SEC + i * 4) != sum) return 0;
    return 1;
}
static void vol_free(exfat_vol_t *v) {
    if (!v) return;
    for (uint32_t p = 0; p < v->npieces; p++) {
        if (v->bmp) kfree(v->bmp[p]);
        if (v->pend) kfree(v->pend[p]);
    }
    kfree(v->bmp); kfree(v->pend); kfree(v->bdirty); kfree(v->bmc); kfree(v->upc);
    for (int i = 0; i < 256; i++) kfree(v->up[i]);
    kfree(v->cdata); kfree(v->rabuf); kfree(v->sec); kfree(v->zero); kfree(v->boot_copy);
    kfree(v);
}
// The clusters of a bitmap or up-case table `len` bytes long from first:
// the FAT chain, or the next cluster where the FAT has nothing for it (a
// formatter that did not write chains for them). -1 if they leave the heap
// or come back to one of their own.
static int meta_clusters(exfat_vol_t *v, uint32_t first, uint64_t len, uint32_t **out, uint32_t *count) {
    uint32_t n = nclu(v, len);
    if (!len || !cl_ok(v, first) || n > v->nclus) return -1;
    uint32_t *a = (uint32_t *)kmalloc((size_t)n * 4);
    if (!a) return -1;
    uint32_t c = first;
    int straight = 1;
    for (uint32_t i = 0; i < n; i++) {
        if (!cl_ok(v, c)) { kfree(a); return -1; }
        a[i] = c;
        if (i && c != a[i - 1] + 1) straight = 0;
        uint32_t nx;
        if (i + 1 < n) {
            if (fat_get(v, c, &nx) < 0) { kfree(a); return -1; }
            c = cl_ok(v, nx) ? nx : c + 1;
        }
    }
    if (!straight)
        for (uint32_t i = 0; i < n; i++)
            for (uint32_t j = i + 1; j < n; j++)
                if (a[i] == a[j]) { kfree(a); return -1; }
    *out = a;
    *count = n;
    return 0;
}
static int bitmap_load(exfat_vol_t *v, uint32_t first, uint64_t len) {
    uint64_t need = ((uint64_t)v->nclus + 7) / 8;
    if (len < need || meta_clusters(v, first, len, &v->bmc, &v->nbmc) < 0) return -1;
    v->bsecs = (uint32_t)((need + SEC - 1) / SEC);
    v->npieces = (uint32_t)(((uint64_t)v->bsecs * SEC + BCH - 1) / BCH);
    v->bmp = (uint8_t **)kmalloc(v->npieces * sizeof(uint8_t *));
    v->pend = (uint8_t **)kmalloc(v->npieces * sizeof(uint8_t *));
    v->bdirty = (uint8_t *)kmalloc((v->bsecs + 7) / 8);
    if (!v->bmp || !v->pend || !v->bdirty) return -1;
    memset(v->bmp, 0, v->npieces * sizeof(uint8_t *));
    memset(v->pend, 0, v->npieces * sizeof(uint8_t *));
    memset(v->bdirty, 0, (v->bsecs + 7) / 8);
    for (uint32_t p = 0; p < v->npieces; p++) {
        v->bmp[p] = (uint8_t *)kmalloc(piece_bytes(v, p));
        v->pend[p] = (uint8_t *)kmalloc(piece_bytes(v, p));
        if (!v->bmp[p] || !v->pend[p]) return -1;
        memset(v->pend[p], 0, piece_bytes(v, p));
    }
    for (uint32_t s = 0; s < v->bsecs; ) {
        uint64_t lba = bsec_lba(v, s);
        uint32_t n = 1;
        while (s + n < v->bsecs && n < RUN_MAX && ((s + n) >> 7) == (s >> 7) && bsec_lba(v, s + n) == lba + n) n++;
        if (dev_read(v, lba, n, v->bmp[s >> 7] + (size_t)(s & 127) * SEC) < 0) return -1;
        s += n;
    }
    uint32_t words = (v->nclus + 63) / 64;
    v->used = 0;
    for (uint32_t w = 0; w < words; w++) {
        uint32_t p = w >> 13, o = (w & 8191) * 8;
        uint64_t x = rd64(v->bmp[p] + o);
        uint32_t keep = v->nclus - w * 64;
        if (keep < 64) x &= (1ull << keep) - 1;
        v->used += pop64(x);
    }
    v->bd_lo = v->pd_lo = NONE;
    return 0;
}
// The up-case table: compressed (a run of characters that map to themselves
// written as FFFFh and its length, section 7.2.5) or not (exactly 64 Ki
// entries). Its TableChecksum is checked first.
static int upcase_load(exfat_vol_t *v, uint32_t first, uint64_t len, uint32_t want) {
    if (len < 2 || len > 131072 || meta_clusters(v, first, len, &v->upc, &v->nupc) < 0) return -1;
    uint32_t secs = (uint32_t)((len + SEC - 1) / SEC), spc = 1u << v->cshift;
    uint8_t *t = (uint8_t *)kmalloc((size_t)secs * SEC);
    if (!t) return -1;
    for (uint32_t s = 0; s < secs; ) {
        uint32_t n = spc - (s & (spc - 1));
        if (n > secs - s) n = secs - s;
        if (n > RUN_MAX) n = RUN_MAX;
        if (dev_read(v, clus_lba(v, v->upc[s >> v->cshift]) + (s & (spc - 1)), n, t + (size_t)s * SEC) < 0) { kfree(t); return -1; }
        s += n;
    }
    uint32_t sum = 0;
    for (uint32_t i = 0; i < len; i++) sum = ((sum & 1) ? 0x80000000u : 0) + (sum >> 1) + t[i];
    if (sum != want) { kfree(t); return -2; }
    int packed = len != 131072;
    uint32_t code = 0;
    for (uint32_t i = 0; i + 1 < len && code < 65536; i += 2) {
        uint16_t x = rd16(t + i);
        if (packed && x == 0xFFFF && i + 3 < len) { code += rd16(t + i + 2); i += 2; continue; }
        if (x != code) {
            uint16_t **pg = &v->up[code >> 8];
            if (!*pg) {
                if (!(*pg = (uint16_t *)kmalloc(256 * 2))) { kfree(t); return -1; }
                for (uint32_t j = 0; j < 256; j++) (*pg)[j] = (uint16_t)((code & ~255u) + j);
            }
            (*pg)[code & 255] = x;
        }
        code++;
    }
    kfree(t);
    return 0;
}

int exfat_mount(const exfat_io_t *io, uint64_t part_lba, uint64_t part_sectors, exfat_vol_t **out, int *was_dirty) {
    if (out) *out = 0;
    if (was_dirty) *was_dirty = 0;
    if (!io || !io->read || !io->write || !out || (part_sectors && part_sectors < 24)) return -1;
    uint8_t *b = (uint8_t *)kmalloc(24 * SEC);
    if (!b) return -1;
    if (io->read(io->dev, part_lba, 24, b) < 0) {
        kprintf("[exfat] LBA %lu: cannot read the boot region\n", (unsigned long)part_lba);
        kfree(b);
        return -1;
    }
    if (exfat_probe(b) && b[108] != 9) {
        kprintf("[exfat] LBA %lu: sectors of %u bytes are not supported (only 512)\n", (unsigned long)part_lba, 1u << b[108]);
        kfree(b);
        return -1;
    }
    int use = boot_ok(b) ? 0 : boot_ok(b + 12 * SEC) ? 12 : -1;
    if (use < 0) {
        kprintf("[exfat] LBA %lu: no exFAT boot region with a good checksum\n", (unsigned long)part_lba);
        kfree(b);
        return -1;
    }
    const uint8_t *bs = b + (size_t)use * SEC;
    uint64_t vol_len = rd64(bs + 72);
    uint32_t fat_off = rd32(bs + 80), fat_len = rd32(bs + 84), heap = rd32(bs + 88), nclus = rd32(bs + 92);
    uint32_t root = rd32(bs + 96), cshift = bs[109], nfats = bs[110];
    uint16_t flags = rd16(bs + 106);
    const char *why = 0;
    if ((rd16(bs + 104) >> 8) != 1) why = "a file system revision other than 1.x";
    else if (vol_len < 24 || (part_sectors && vol_len > part_sectors)) why = "a volume bigger than its partition";
    else if (cshift > 16 || nfats < 1 || nfats > 2 || ((flags & 1) && nfats < 2)) why = "a bad cluster size or FAT count";
    else if (nclus < 1 || nclus > 0xFFFFFFF5u || fat_off < 24 || fat_len < ((uint64_t)nclus + 2) * 4 / SEC + (((uint64_t)nclus + 2) * 4 % SEC != 0))
        why = "a FAT too small for its clusters";
    else if ((uint64_t)fat_off + (uint64_t)fat_len * nfats > heap || (uint64_t)heap + ((uint64_t)nclus << cshift) > vol_len)
        why = "regions that overlap or pass the end of the volume";
    else if (root < 2 || root > nclus + 1) why = "a root folder outside the cluster heap";
    if (why) {
        kprintf("[exfat] LBA %lu: refused: %s\n", (unsigned long)part_lba, why);
        kfree(b);
        return -1;
    }
    exfat_vol_t *v = (exfat_vol_t *)kmalloc(sizeof(*v));
    if (!v) { kfree(b); return -1; }
    memset(v, 0, sizeof(*v));
    v->io = *io;
    v->base = part_lba;
    v->vol_len = vol_len;
    v->fat_len = fat_len;
    v->fat_lba = part_lba + fat_off + ((flags & 1) ? fat_len : 0);   // ActiveFat (section 3.1.13.1)
    v->heap_lba = part_lba + heap;
    v->nclus = nclus;
    v->root = root;
    v->cshift = cshift;
    v->cbits = cshift + 9;
    v->cb = 1u << v->cbits;
    v->bd_lo = v->pd_lo = NONE;
    if (use) {                          // the main region is damaged: the backup's copy goes back at the first change
        v->boot_copy = (uint8_t *)kmalloc(12 * SEC);
        if (v->boot_copy) memcpy(v->boot_copy, b + 12 * SEC, 12 * SEC);
    }
    kfree(b);
    v->cdata = (uint8_t *)kmalloc(CN * SEC);
    v->rabuf = (uint8_t *)kmalloc(RA * SEC);
    v->sec = (uint8_t *)kmalloc(SEC);
    v->zero = (uint8_t *)kmalloc(ZBUF);
    if (!v->cdata || !v->rabuf || !v->sec || !v->zero || (use && !v->boot_copy)) { vol_free(v); return -1; }
    memset(v->zero, 0, ZBUF);
    // the root folder's chain (a loop or a broken link cuts it: exfat_check repairs it)
    int clean;
    uint32_t n = chain_count(v, root, (uint32_t)(DIR_MAX >> v->cbits), &clean);
    if (!n) { kprintf("[exfat] LBA %lu: cannot read the root folder\n", (unsigned long)part_lba); vol_free(v); return -1; }
    if (!clean) v->needs_check = 1;
    v->root_size = (uint64_t)n << v->cbits;
    // its critical entries: the allocation bitmap, the up-case table, the label
    exfat_ent_t r;
    root_ent(v, &r);
    uint32_t bm_first = 0, up_first = 0, up_sum = 0;
    uint64_t bm_len = 0, up_len = 0;
    int nbm = 0, nup = 0;
    why = 0;
    for (uint32_t idx = 0; idx < (uint32_t)(v->root_size / 32) && !why; idx++) {
        uint8_t *p = ent_ptr(v, &r, idx, 0);
        if (!p) { why = "cannot read the root folder"; break; }
        uint8_t t = p[0];
        if (t == T_END) break;
        if (t == T_BITMAP) {
            if ((p[1] & 1) != (flags & 1)) continue;      // (the other FAT's bitmap, TexFAT)
            nbm++; bm_first = rd32(p + 20); bm_len = rd64(p + 24);
        } else if (t == T_UPCASE) {
            nup++; up_sum = rd32(p + 4); up_first = rd32(p + 20); up_len = rd64(p + 24);
        } else if (t == T_LABEL) {
            uint16_t u[11];
            int cnt = p[1] > 11 ? 11 : p[1];
            for (int i = 0; i < cnt; i++) u[i] = rd16(p + 2 + 2 * i);
            if (to8(u, cnt, v->label, sizeof(v->label)) < 0) v->label[0] = 0;
            v->label_slot = idx;
            v->has_label = 1;
        } else if (t >= 0x80 && t < 0xA0 && t != T_FILE) {
            // Revision 1.x has no other critical entries (section 8.2): this
            // one is damage, left to exfat_check rather than refusing the volume.
            v->needs_check = 1;
        }
    }
    if (!why && (nbm != 1 || nup != 1)) why = "no single allocation bitmap and up-case table in the root folder";
    int ur = 0;
    if (!why && bitmap_load(v, bm_first, bm_len) < 0) why = "a bad allocation bitmap";
    if (!why && (ur = upcase_load(v, up_first, up_len, up_sum)) < 0)
        why = ur == -2 ? "an up-case table that fails its checksum" : "a bad up-case table";
    if (why) {
        kprintf("[exfat] LBA %lu: refused: %s\n", (unsigned long)part_lba, why);
        vol_free(v);
        return -1;
    }
    int dirty = (flags & 2) || use;
    v->dirty_disk = (uint8_t)((flags & 2) && !use);
    if (dirty) v->needs_check = 1;
    if (was_dirty) *was_dirty = v->needs_check;
    v->gen = 1;
    kprintf("[exfat] mounted '%s' at LBA %lu: %u clusters of %u B, %u in use%s\n", v->label, (unsigned long)part_lba,
            v->nclus, v->cb, v->used, v->needs_check ? " (not put away cleanly: to be checked)" : "");
    *out = v;
    return 0;
}

void exfat_unmount(exfat_vol_t *v) { vol_free(v); }

// ---------------------------------------------------------------- the calls
int exfat_lookup(exfat_vol_t *v, const char *path, exfat_ent_t *out) {
    exfat_ent_t parent;
    int n;
    if (!v || !out) return -1;
    return walk(v, path, &parent, out, v->nm1, &n, 0) == 0 ? 0 : -1;
}

// Listing a folder asks for index 0, 1, 2, ...: a call for the entry after
// the last one given, in the same folder, goes on from there instead of
// counting from the start (a big folder would take quadratic time). Any
// change to any folder starts it again.
int exfat_readdir(exfat_vol_t *v, const char *path, uint32_t index, exfat_dirent_t *out) {
    exfat_ent_t d;
    int n;
    if (!v || !out || walk(v, path, 0, &d, v->nm1, &n, 0) != 0 || !(d.attr & A_DIR)) return -1;
    uint32_t slot = 0, k = 0;
    if (v->rd.valid && v->rd.gen == v->gen && v->rd.dir == d.first && v->rd.index == index && index > 0) {
        slot = v->rd.slot;
        k = index;
    }
    v->rd.valid = 0;
    for (;;) {
        eset_t s;
        int r = dir_next(v, &d, &slot, &s, v->ntmp);
        if (r <= 0) return r == 0 ? 1 : -1;
        // a name whose UTF-8 is longer than the 255 bytes the API has is not listed
        if (to8(v->ntmp, s.nlen, out->name, sizeof(out->name)) < 0) continue;
        if (k++ < index) continue;
        out->size = s.size;
        out->mtime = s.mtime;
        out->is_dir = (s.attr & A_DIR) != 0;
        out->attr = s.attr;
        v->rd.valid = 1;
        v->rd.gen = v->gen;
        v->rd.dir = d.first;
        v->rd.index = index + 1;
        v->rd.slot = slot;
        return 0;
    }
}

int exfat_create(exfat_vol_t *v, const char *path, int is_dir, exfat_ent_t *out) {
    exfat_ent_t parent, e;
    int n;
    if (!v) return -1;
    int r = walk(v, path, &parent, &e, v->nm1, &n, 0);
    if (r == 0) {
        if (out) *out = e;
        return ((e.attr & A_DIR) != 0) == (is_dir != 0) ? 1 : -1;
    }
    if (r < 0 || !name_new_ok(v, v->nm1, n) || !(parent.attr & A_DIR)) return -1;
    if (mark_dirty(v) < 0) return -1;
    v->gen++;
    uint32_t t = now(v), first = 0;
    if (is_dir) {                       // a folder has a cluster from the start, zeroed and on the disk first
        uint32_t len, s;
        if (!room(v, 1) || (s = find_run(v, v->hint, 1, &len), !len)) return -1;
        first = s + 2;
        take(v, s, 1);
        v->hint = s + 1;
        if (zero_clusters(v, first, 1) < 0 || barrier(v) < 0) { give_back(v, s, 1); cflush(v); return -1; }
    }
    uint32_t count = set_build(v, v->setbuf, v->nm1, n, is_dir ? A_DIR : A_ARCH, first, 1, is_dir ? v->cb : 0, t);
    int64_t slot = dir_room(v, &parent, count);
    if (slot < 0 || set_put(v, &parent, (uint32_t)slot, v->setbuf, count) < 0) {
        if (first) give_back(v, first - 2, 1);
        cflush(v);
        kprintf("[exfat] create: no room for the entry of '%s'\n", path);
        return -1;
    }
    if (cflush(v) < 0) return -1;
    if (out) {
        memset(out, 0, sizeof(*out));
        out->first = first;
        out->size = out->valid = is_dir ? v->cb : 0;
        out->nofat = first ? 1 : 0;
        out->attr = is_dir ? A_DIR : A_ARCH;
        out->mtime = t;
        out->dir_first = parent.first;
        out->dir_nofat = parent.is_root ? 0 : parent.nofat;
        out->dir_size = parent.size;
        out->slot = (uint32_t)slot;
        out->nsec = (uint8_t)(count - 1);
    }
    return 0;
}

// Free the clusters an entry set's other secondary entries hold (a vendor
// allocation, section 7.9): deleting a set frees them all (section 8.2).
static void free_extra(exfat_vol_t *v, exfat_ent_t *d, const exfat_ent_t *e, uint32_t names) {
    for (uint32_t k = 2 + names; k <= e->nsec; k++) {
        uint8_t *p = ent_ptr(v, d, e->slot + k, 0);
        if (!p || !(p[1] & F_ALLOC) || !cl_ok(v, rd32(p + 20))) continue;
        exfat_ent_t x;
        memset(&x, 0, sizeof(x));
        x.first = rd32(p + 20);
        x.size = rd64(p + 24);
        x.nofat = (p[1] & F_NOFAT) ? 1 : 0;
        if (x.size <= max_bytes(v)) shrink(v, &x, 0, nclu(v, x.size));
    }
}

int exfat_unlink(exfat_vol_t *v, const char *path) {
    exfat_ent_t parent, e, d;
    int n;
    if (!v || walk(v, path, &parent, &e, v->nm1, &n, 0) != 0 || e.is_root) return -1;
    if (e.attr & A_DIR) {
        int r = dir_empty(v, &e);
        if (r < 0) return -1;
        if (!r) return -2;
    }
    if (mark_dirty(v) < 0) return -1;
    v->gen++;
    dir_of(v, &e, &d);
    uint8_t *p = ent_ptr(v, &d, e.slot + 1, 0);
    uint32_t names = p ? (p[3] + 14u) / 15 : 0;
    free_extra(v, &d, &e, names);
    // the entry set goes first, then the clusters (section 8.1)
    int rc = set_delete(v, &d, e.slot, 1u + e.nsec);
    if (rc == 0) rc = shrink(v, &e, 0, nclu(v, e.size));
    if (cflush(v) < 0) rc = -1;
    return rc < 0 ? -1 : 0;
}

int exfat_rename(exfat_vol_t *v, const char *from, const char *to) {
    exfat_ent_t p1, e, p2, e2, d1;
    int n1, n2;
    if (!v || walk(v, from, &p1, &e, v->nm1, &n1, 0) != 0 || e.is_root) return -1;
    int r = walk(v, to, &p2, &e2, v->nm2, &n2, (e.attr & A_DIR) ? &e : 0);
    if (r < 0) return -1;
    if (r == 0 && !same_ent(&e, &e2)) return -1;       // `to` is another file (the same one: a new spelling)
    if (!name_new_ok(v, v->nm2, n2) || !(p2.attr & A_DIR)) return -1;
    dir_of(v, &e, &d1);
    uint32_t old_count = 1u + e.nsec;
    uint8_t *old = (uint8_t *)kmalloc((size_t)old_count * 32);
    if (!old) return -1;
    for (uint32_t k = 0; k < old_count; k++) {
        uint8_t *p = ent_ptr(v, &d1, e.slot + k, 0);
        if (!p) { kfree(old); return -1; }
        memcpy(old + 32 * k, p, 32);
    }
    uint32_t onames = (old[32 + 3] + 14u) / 15;
    if (old[0] != T_FILE || old[32] != T_STREAM || 1 + onames > e.nsec) { kfree(old); return -1; }
    // the same name exactly: nothing to do
    if (r == 0 && old[32 + 3] == n2) {
        int k = 0;
        while (k < n2 && rd16(old + 64 + (k / 15) * 32 + 2 + (k % 15) * 2) == v->nm2[k]) k++;
        if (k == n2) { kfree(old); return 0; }
    }
    // the new set: the File and Stream entries kept (times, attributes,
    // clusters), the new name, and the old set's other secondary entries
    uint32_t extra = e.nsec - 1 - onames, nn = ((uint32_t)n2 + 14) / 15, count = 2 + nn + extra;
    uint8_t *nw = count <= 256 ? (uint8_t *)kmalloc((size_t)count * 32) : 0;
    if (!nw) { kfree(old); return -1; }
    if (mark_dirty(v) < 0) { kfree(old); kfree(nw); return -1; }
    v->gen++;
    memset(nw, 0, (size_t)count * 32);
    memcpy(nw, old, 64);
    nw[1] = (uint8_t)(count - 1);
    nw[32 + 3] = (uint8_t)n2;
    wr16(nw + 32 + 4, name_hash(v, v->nm2, n2));
    for (uint32_t k = 0; k < nn; k++) {
        uint8_t *x = nw + 64 + 32 * k;
        x[0] = T_NAME;
        for (uint32_t j = 0; j < 15 && k * 15 + j < (uint32_t)n2; j++) wr16(x + 2 + 2 * j, v->nm2[k * 15 + j]);
    }
    memcpy(nw + (2 + nn) * 32, old + (2 + onames) * 32, (size_t)extra * 32);
    wr16(nw + 2, set_sum(nw, count));
    int64_t slot = dir_room(v, &p2, count);
    int rc = slot < 0 || set_put(v, &p2, (uint32_t)slot, nw, count) < 0 ? -1 : 0;
    // the new entry is on the disk before the old one goes: a crash in
    // between leaves both (exfat_check keeps one), never neither
    if (rc == 0 && barrier(v) < 0) rc = -1;
    if (rc == 0) {
        uint8_t *p = ent_ptr(v, &d1, e.slot, 0);
        if (!p || p[0] != T_FILE || p[1] != e.nsec) rc = -1;
        else rc = set_delete(v, &d1, e.slot, old_count);
    }
    if (cflush(v) < 0) rc = -1;
    kfree(old);
    kfree(nw);
    return rc;
}

int64_t exfat_read(exfat_vol_t *v, exfat_ent_t *e, uint64_t off, void *buf, uint32_t n) {
    if (!v || !e || e->is_root || (e->attr & A_DIR)) return -1;
    if (off >= e->size) return 0;
    if (n > e->size - off) n = (uint32_t)(e->size - off);
    uint64_t valid = e->valid < e->size ? e->valid : e->size;
    uint64_t rd = off < valid ? (valid - off < n ? valid - off : n) : 0;
    if (rd && data_read(v, e, off, (uint8_t *)buf, rd) < 0) return -1;
    if (rd < n) memset((uint8_t *)buf + rd, 0, n - rd);      // past ValidDataLength: zeros (section 7.6.5)
    return n;
}

int64_t exfat_write(exfat_vol_t *v, exfat_ent_t *e, uint64_t off, const void *buf, uint32_t n) {
    if (!v || !e || e->is_root || (e->attr & A_DIR)) return -1;
    if (!n) return 0;
    if (off >= max_bytes(v)) return -1;
    uint64_t end = off + n;
    if (end > max_bytes(v)) end = max_bytes(v);
    if (mark_dirty(v) < 0) return -1;
    uint32_t have = nclu(v, e->size), want = nclu(v, end);
    int fat = 0;
    if (want > have) {
        int64_t got = grow(v, e, have, want, &fat);
        if (got < 0) { v->needs_check = 1; cflush(v); return -1; }
        uint64_t cap = (uint64_t)got << v->cbits;
        if (cap <= off) {               // the disk is full before the write's first byte
            undo_grow(v, e, have, (uint32_t)got, fat);
            return -1;
        }
        if (end > cap) end = cap;       // a short write: the disk is full
    }
    // a FAT chain is whole on the disk before the entry names it
    if (fat && barrier(v) < 0) return -1;
    // bytes from ValidDataLength to off become zeros on the way (section 7.6.5)
    uint64_t old_valid = e->valid, start = off < old_valid ? off : old_valid;
    int rc = data_write(v, e, start, end, off, (const uint8_t *)buf, old_valid);
    if (end > e->size) e->size = end;
    if (rc == 0 && end > e->valid) e->valid = end;
    e->mtime = now(v);
    if (set_write_back(v, e) < 0) rc = -1;
    if (cflush(v) < 0) rc = -1;
    return rc < 0 ? -1 : (int64_t)(end - off);
}

int exfat_truncate(exfat_vol_t *v, exfat_ent_t *e, uint64_t size) {
    if (!v || !e || e->is_root || (e->attr & A_DIR) || size > max_bytes(v)) return -1;
    if (size == e->size) return 0;
    if (mark_dirty(v) < 0) return -1;
    uint32_t have = nclu(v, e->size), want = nclu(v, size);
    int rc = 0;
    if (want > have) {                  // longer: clusters, not written (they read as zeros past ValidDataLength)
        int fat = 0;
        if (!room(v, want - have)) return -1;
        int64_t got = grow(v, e, have, want, &fat);
        if (got < (int64_t)want) {
            if (got < 0) { v->needs_check = 1; cflush(v); }
            else undo_grow(v, e, have, (uint32_t)got, fat);
            return -1;
        }
        if (fat && barrier(v) < 0) return -1;
    } else if (want < have) {
        rc = shrink(v, e, want, have);
    }
    e->size = size;
    if (e->valid > size) e->valid = size;
    e->mtime = now(v);
    if (set_write_back(v, e) < 0) rc = -1;
    if (cflush(v) < 0) rc = -1;
    return rc < 0 ? -1 : 0;
}

int exfat_sync_mtime(exfat_vol_t *v, exfat_ent_t *e) {
    if (!v || !e) return -1;
    if (e->is_root) return 0;
    if (mark_dirty(v) < 0) return -1;
    int rc = set_write_back(v, e);
    if (cflush(v) < 0) rc = -1;
    return rc;
}

int exfat_set_mtime(exfat_vol_t *v, const char *path, uint32_t unix_time) {
    exfat_ent_t e;
    if (exfat_lookup(v, path, &e) < 0 || e.is_root) return -1;
    e.mtime = unix_time;
    return exfat_sync_mtime(v, &e);
}

uint64_t exfat_total_bytes(exfat_vol_t *v) { return v ? max_bytes(v) : 0; }
// what can be given out now: clusters freed since the last sync are not
// (they are, once exfat_synced or a flush of the driver's own has come)
uint64_t exfat_free_bytes(exfat_vol_t *v) { return v ? (uint64_t)avail(v) << v->cbits : 0; }
uint32_t exfat_cluster_bytes(exfat_vol_t *v) { return v ? v->cb : 0; }
const char *exfat_label(exfat_vol_t *v) { return v ? v->label : ""; }

int exfat_set_label(exfat_vol_t *v, const char *label) {
    uint16_t u[11];
    int n = label ? to16(label, (uint32_t)strlen(label), u, 11) : -1;
    if (!v || n < 0) return -1;
    for (int i = 0; i < n; i++) if (bad_char(u[i])) return -1;
    if (mark_dirty(v) < 0) return -1;
    exfat_ent_t r;
    root_ent(v, &r);
    int li;
    uint8_t *p = v->has_label ? ent_ptr(v, &r, v->label_slot, 0) : 0;
    if (!p || p[0] != T_LABEL) {
        int64_t s = dir_room(v, &r, 1);
        if (s < 0) { cflush(v); return -1; }
        v->label_slot = (uint32_t)s;
    }
    if (!(p = ent_ptr(v, &r, v->label_slot, &li))) return -1;
    memset(p, 0, 32);
    p[0] = T_LABEL;
    p[1] = (uint8_t)n;
    for (int i = 0; i < n; i++) wr16(p + 2 + 2 * i, u[i]);
    v->cl[li].dirty = 1;
    v->has_label = 1;
    to8(u, n, v->label, sizeof(v->label));
    v->gen++;
    return cflush(v);
}

int exfat_prealloc(exfat_vol_t *v, exfat_ent_t *e, uint64_t bytes) {
    if (!v || !e || e->is_root || (e->attr & A_DIR) || e->first || e->size) return -1;
    if (!bytes) return 0;
    if (bytes > max_bytes(v)) return -1;
    uint32_t need = nclu(v, bytes), len;
    if (mark_dirty(v) < 0) return -1;
    if (!room(v, need)) return -1;
    uint32_t s = find_run(v, v->hint, need, &len);
    int rc = 0;
    if (len >= need) {                  // one run: NoFatChain, no FAT entries at all
        take(v, s, need);
        e->first = s + 2;
        e->nofat = 1;
        v->hint = s + need;
    } else {                            // the longest runs first, as a FAT chain
        uint32_t got = 0, last = 0;
        e->nofat = 0;
        while (got < need && rc == 0) {
            s = find_run(v, 0, need - got, &len);
            if (!len) { rc = -1; break; }
            take(v, s, len);
            if (last) rc = fat_set(v, last, s + 2);
            else e->first = s + 2;
            if (rc == 0) rc = fat_run(v, s + 2, s + 1 + len);
            last = s + 1 + len;
            got += len;
        }
        if (rc == 0) rc = barrier(v);  // the chain is whole on the disk before the entry names it
    }
    if (rc < 0) {
        e->size = (uint64_t)need << v->cbits;
        shrink(v, e, 0, need);
        e->size = e->valid = 0;
        cflush(v);
        return -1;
    }
    e->size = e->valid = bytes;
    e->cur_clus = e->cur_idx = 0;
    e->mtime = now(v);
    if (set_write_back(v, e) < 0) rc = -1;
    if (cflush(v) < 0) rc = -1;
    return rc;
}

int exfat_extents(exfat_vol_t *v, exfat_ent_t *e, exfat_extent_t *out, int max) {
    if (!v || !e || e->is_root || (e->attr & A_DIR)) return -1;
    exfat_ent_t w = *e;
    uint32_t total = nclu(v, e->size), i = 0;
    int n = 0;
    w.cur_clus = w.cur_idx = 0;
    while (i < total) {
        uint32_t c = chain_at(v, &w, i);
        if (!c) return -1;
        uint32_t k = contig(v, &w, i, c, total - i);
        uint64_t lba = clus_lba(v, c), secs = (uint64_t)k << v->cshift;
        while (secs) {
            uint32_t s = secs > 0x80000000ull ? 0x80000000u : (uint32_t)secs;
            if (n > 0 && out[n - 1].lba + out[n - 1].sectors == lba && (uint64_t)out[n - 1].sectors + s <= 0x80000000ull)
                out[n - 1].sectors += s;
            else {
                if (n >= max) return -1;
                out[n].lba = lba;
                out[n].sectors = s;
                n++;
            }
            lba += s;
            secs -= s;
        }
        i += k;
    }
    return n;
}

int exfat_put_away(exfat_vol_t *v) {
    if (!v) return -1;
    if (cflush(v) < 0) return -1;
    if (!v->dirty_disk) return 0;
    // every change on the medium first, then "clean" (with how full it is)
    if (v->io.flush && v->io.flush(v->io.dev) < 0) return -1;
    release_pending(v);
    if (dev_read(v, v->base, 1, v->sec) < 0) return -1;
    v->sec[112] = (uint8_t)((uint64_t)v->used * 100 / v->nclus);
    if (!v->needs_check) wr16(v->sec + 106, (uint16_t)(rd16(v->sec + 106) & ~2u));
    else kprintf("[exfat] '%s' stays marked dirty: it needs a check\n", v->label);
    if (dev_write(v, v->base, 1, v->sec, EXFAT_META) < 0) return -1;
    if (v->io.flush && v->io.flush(v->io.dev) < 0) return -1;
    if (!v->needs_check) v->dirty_disk = 0;
    return 0;
}

void exfat_synced(exfat_vol_t *v) { if (v) release_pending(v); }

// ---------------------------------------------------------------- the check
// exfat_check walks the whole volume. Clusters are marked in `seen` as the
// walk finds them in use (a cluster found twice is shared or in a loop); at
// the end `seen` is compared with the allocation bitmap, and with repair it
// becomes the bitmap. Folders are visited from an explicit stack (no
// recursion: a kernel stack is 32 KiB), each at most once.
typedef struct {
    uint32_t bad_sets, sums, hashes, names, lens, cut, shared, dups, long_chains, stray, unknown;
    uint32_t root_cut, lost, unmarked, backup, mainboot, dirs, files;
} ck_t;

static inline int seen_get(uint8_t **m, uint32_t c) { return (*bbyte(m, c - 2) >> ((c - 2) & 7)) & 1; }
static inline void seen_set(uint8_t **m, uint32_t c) { *bbyte(m, c - 2) |= (uint8_t)(1u << ((c - 2) & 7)); }
static void pieces_free(exfat_vol_t *v, uint8_t **m) {
    if (!m) return;
    for (uint32_t p = 0; p < v->npieces; p++) kfree(m[p]);
    kfree(m);
}
static uint8_t **pieces_new(exfat_vol_t *v) {
    uint8_t **m = (uint8_t **)kmalloc(v->npieces * sizeof(uint8_t *));
    if (!m) return 0;
    memset(m, 0, v->npieces * sizeof(uint8_t *));
    for (uint32_t p = 0; p < v->npieces; p++) {
        if (!(m[p] = (uint8_t *)kmalloc(piece_bytes(v, p)))) { pieces_free(v, m); return 0; }
        memset(m[p], 0, piece_bytes(v, p));
    }
    return m;
}
// room for one more element in a growing array (elements of `size` bytes)
static int more(void **a, uint32_t n, uint32_t *cap, uint32_t size) {
    if (n < *cap) return 0;
    uint32_t nc = *cap ? *cap * 2 : 64;
    void *b = kmalloc((size_t)nc * size);
    if (!b) return -1;
    if (*a) { memcpy(b, *a, (size_t)n * size); kfree(*a); }
    *a = b;
    *cap = nc;
    return 0;
}
// For a set with more File Name entries than its NameLength needs: the
// length the entries hold (up to a 0000h), read into v->ntmp; 0 when that
// does not fill exactly the entries there are; -1 on an error.
static int name_fit(exfat_vol_t *v, exfat_ent_t *d, const eset_t *s) {
    uint32_t m = 0, n = 0;
    int stop = 0;
    for (uint32_t k = 2; k <= s->nsec; k++) {
        uint8_t *p = ent_ptr(v, d, s->slot + k, 0);
        if (!p) return -1;
        if (p[0] != T_NAME) break;
        m++;
        for (uint32_t j = 0; j < 15; j++) {
            uint16_t c = rd16(p + 2 + 2 * j);
            if (!c) stop = 1;
            if (!stop && n < 255) v->ntmp[n++] = c;
        }
    }
    return n && (n + 14) / 15 == m ? (int)n : 0;
}
// An entry made unused: InUse cleared, but never 00h, which would end the
// folder there (an entry of type 80h would become one) and hide what follows.
static void ent_unuse(uint8_t *p) { p[0] &= 0x7F; if (!p[0]) p[0] = 0x01; }
// A set the check cannot trust: its File entry and the secondary entries in
// use right after it (up to its SecondaryCount) become unused.
static int set_drop(exfat_vol_t *v, exfat_ent_t *d, uint32_t slot) {
    uint32_t max = (uint32_t)(d->size / 32);
    int li;
    uint8_t *p = ent_ptr(v, d, slot, &li);
    if (!p) return -1;
    uint32_t n = p[1];
    ent_unuse(p);
    v->cl[li].dirty = 1;
    for (uint32_t k = 1; k <= n && slot + k < max; k++) {
        if (!(p = ent_ptr(v, d, slot + k, &li))) return -1;
        if ((p[0] & 0xC0) != 0xC0) break;
        ent_unuse(p);
        v->cl[li].dirty = 1;
    }
    return 0;
}
// A set the check changed: the stream's numbers from s, the name (same
// length) when given, then its checksum.
static int set_fix(exfat_vol_t *v, exfat_ent_t *d, const eset_t *s, const uint16_t *name) {
    int li;
    uint8_t *p;
    for (uint32_t k = 0; name && k < (s->nlen + 14u) / 15; k++) {
        if (!(p = ent_ptr(v, d, s->slot + 2 + k, &li))) return -1;
        for (uint32_t j = 0; j < 15 && k * 15 + j < s->nlen; j++) wr16(p + 2 + 2 * j, name[k * 15 + j]);
        v->cl[li].dirty = 1;
    }
    if (!(p = ent_ptr(v, d, s->slot + 1, &li))) return -1;
    p[1] = s->sflags;
    wr16(p + 4, s->hash);
    wr64(p + 8, s->valid);
    wr32(p + 20, s->first);
    wr64(p + 24, s->size);
    v->cl[li].dirty = 1;
    uint8_t f[32];
    if (!(p = ent_ptr(v, d, s->slot, 0))) return -1;
    memcpy(f, p, 32);
    uint16_t sum = sum_entry(0, f, 1);
    for (uint32_t k = 1; k <= s->nsec; k++) {
        if (!(p = ent_ptr(v, d, s->slot + k, 0))) return -1;
        sum = sum_entry(sum, p, 0);
    }
    if (!(p = ent_ptr(v, d, s->slot, &li))) return -1;
    wr16(p + 2, sum);
    v->cl[li].dirty = 1;
    return 0;
}
static void sort64(uint64_t *a, uint32_t n) {
    for (uint32_t gap = n / 2; gap; gap = gap == 2 ? 1 : gap * 5 / 11) {
        for (uint32_t i = gap; i < n; i++) {
            uint64_t x = a[i];
            uint32_t j = i;
            while (j >= gap && a[j - gap] > x) { a[j] = a[j - gap]; j -= gap; }
            a[j] = x;
        }
    }
}
// Names used twice in folder d (the spec wants each name once, up-cased,
// section 7.7): the later set goes if it holds nothing, else its last
// character is changed until the name is unique. dl: (NameHash << 32 | slot).
static int check_dups(exfat_vol_t *v, exfat_ent_t *d, uint64_t *dl, uint32_t dn, ck_t *k, int repair) {
    static const char alt[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    sort64(dl, dn);
    for (uint32_t i = 0; i < dn; i++) {
        for (uint32_t j = i + 1; j < dn && (dl[j] >> 32) == (dl[i] >> 32); j++) {
            eset_t a, b;
            if ((uint32_t)dl[i] == NONE || (uint32_t)dl[j] == NONE) continue;
            int ra = set_read(v, d, (uint32_t)dl[i], &a, v->nm1), rb = set_read(v, d, (uint32_t)dl[j], &b, v->nm2);
            if (ra == SET_IO || rb == SET_IO) return -1;
            if (ra || rb || a.nlen != b.nlen) continue;
            int x = 0;
            while (x < a.nlen && up(v, v->nm1[x]) == up(v, v->nm2[x])) x++;
            if (x < a.nlen) continue;
            k->dups++;
            eset_t *late = a.slot > b.slot ? &a : &b;
            uint16_t *nm = late == &a ? v->nm1 : v->nm2;
            if (late == &a) dl[i] = ((dl[i] >> 32) << 32) | NONE;
            else dl[j] = ((dl[j] >> 32) << 32) | NONE;
            if (!repair) continue;
            if (!late->first) { if (set_drop(v, d, late->slot) < 0) return -1; continue; }
            for (const char *c = alt; *c; c++) {
                nm[late->nlen - 1] = (uint16_t)*c;
                for (int q = 0; q < late->nlen; q++) v->upn[q] = up(v, nm[q]);
                uint16_t h = name_hash(v, nm, late->nlen);
                exfat_ent_t tmp;
                int r = dir_find(v, d, v->upn, late->nlen, h, &tmp);
                if (r < 0) return -1;
                if (r == 0) {
                    late->hash = h;
                    if (set_fix(v, d, late, nm) < 0) return -1;
                    break;
                }
            }
        }
    }
    return 0;
}

#define RP(...) do { if (report && cap > 1) { int l_ = (int)strlen(report); \
    if (l_ < cap - 1) ksnprintf(report + l_, (size_t)(cap - l_), __VA_ARGS__); } } while (0)

int exfat_check(exfat_vol_t *v, int repair, char *report, int cap) {
    if (report && cap > 0) report[0] = 0;
    if (!v) return -1;
    if (cflush(v) < 0 || (repair && mark_dirty(v) < 0)) return -1;
    ck_t k;
    memset(&k, 0, sizeof(k));
    int rc = -1, fatal = 0;
    uint8_t **seen = pieces_new(v), *bb = (uint8_t *)kmalloc(24 * SEC);
    exfat_ent_t *stack = 0, d;
    uint64_t *dl = 0;
    uint32_t sp = 0, scap = 0, dn = 0, dcap = 0;
    if (!seen || !bb) goto out;
    // bad clusters (FAT entry FFFFFFF7h) stay in use; then the bitmap's own
    // clusters and the up-case table's
    for (uint64_t s = 0; s < v->fat_len && s * 128 < (uint64_t)v->nclus + 2; s += RA) {
        uint32_t n = v->fat_len - s < RA ? (uint32_t)(v->fat_len - s) : RA;
        if (dev_read(v, v->fat_lba + s, n, v->rabuf) < 0) goto out;
        for (uint32_t i = 0; i < n * 128; i++) {
            uint64_t c = s * 128 + i;
            if (c >= 2 && c <= (uint64_t)v->nclus + 1 && rd32(v->rabuf + (size_t)i * 4) == BADCL) seen_set(seen, (uint32_t)c);
        }
    }
    for (uint32_t i = 0; i < v->nbmc; i++) seen_set(seen, v->bmc[i]);
    for (uint32_t i = 0; i < v->nupc; i++) {
        if (seen_get(seen, v->upc[i])) fatal = 1;
        seen_set(seen, v->upc[i]);
    }
    // the root folder's chain: cut where it leaves the heap, loops or meets
    // the clusters above; it ends with an end mark
    {
        uint32_t rn = (uint32_t)(v->root_size >> v->cbits), c = v->root, last = 0, j, nx = 0;
        for (j = 0; j < rn; j++) {
            if (!cl_ok(v, c) || seen_get(seen, c)) break;
            seen_set(seen, c);
            last = c;
            if (fat_get(v, c, &nx) < 0) goto out;
            c = nx;
        }
        if (!j) fatal = 1;
        else if (j < rn || nx != EOC) {
            k.root_cut++;
            v->root_size = (uint64_t)j << v->cbits;
            if (repair && fat_set(v, last, EOC) < 0) goto out;
        }
    }
    if (fatal) goto report;
    // every folder, from the root down
    root_ent(v, &d);
    if (more((void **)&stack, sp, &scap, sizeof(exfat_ent_t)) < 0) goto out;
    stack[sp++] = d;
    while (sp) {
        d = stack[--sp];
        dn = 0;
        uint32_t max = (uint32_t)(d.size / 32);
        for (uint32_t idx = 0; idx < max; ) {
            uint8_t *p = ent_ptr(v, &d, idx, 0);
            if (!p) goto out;
            uint8_t t = p[0];
            if (t == T_END) break;
            if (!(t & 0x80)) { idx++; continue; }
            if (t != T_FILE) {
                if (d.is_root && (t == T_BITMAP || t == T_UPCASE || t == T_LABEL)) { idx++; continue; }
                if ((t & 0xE0) == 0xA0) {   // a benign primary entry (a volume GUID, TexFAT padding): kept, and its clusters
                    uint32_t c = rd32(p + 20);
                    uint64_t len = rd64(p + 24);
                    int nofat = (p[4] & F_NOFAT) != 0;
                    if ((p[4] & F_ALLOC) && len <= max_bytes(v)) {
                        for (uint32_t j = 0, n = nclu(v, len); j < n && cl_ok(v, c) && !seen_get(seen, c); j++) {
                            seen_set(seen, c);
                            if (nofat) c++;
                            else if (fat_get(v, c, &c) < 0) goto out;
                        }
                    }
                    idx++;
                    continue;
                }
                if (t & 0x40) k.stray++;    // a secondary entry that belongs to no set
                else k.unknown++;           // a critical entry revision 1.x does not have
                if (repair) {
                    int li;
                    if (!(p = ent_ptr(v, &d, idx, &li))) goto out;
                    ent_unuse(p);
                    v->cl[li].dirty = 1;
                }
                idx++;
                continue;
            }
            eset_t s;
            int r = set_read(v, &d, idx, &s, v->ntmp), fix = 0, named = 0;
            if (r == SET_IO) goto out;
            if (r == SET_LEN && repair) {
                // NameLength shorter than its File Name entries: the name is as
                // long as they hold, up to a 0000h (as exfatprogs repairs it)
                int nl = name_fit(v, &d, &s);
                if (nl < 0) goto out;
                if (nl > 0) {
                    int li;
                    uint8_t *q = ent_ptr(v, &d, idx + 1, &li);
                    if (!q) goto out;
                    q[3] = (uint8_t)nl;
                    v->cl[li].dirty = 1;
                    s.nlen = (uint8_t)nl;
                    s.hash = name_hash(v, v->ntmp, nl);
                    if (set_fix(v, &d, &s, 0) < 0) goto out;
                    k.lens++;
                    if ((r = set_read(v, &d, idx, &s, v->ntmp)) == SET_IO) goto out;
                }
            }
            if (r == SET_LEN) r = SET_BAD;
            uint16_t h = r == SET_BAD ? 0 : name_hash(v, v->ntmp, s.nlen);
            // a set whose entries do not fit together, or whose checksum fails
            // with a name that does not match its hash (torn), is not trusted;
            // a checksum that fails alone is written again (an update of the
            // File and Stream entries cut in half by a crash)
            if (r == SET_BAD || (r == SET_SUM && h != s.hash) || !(s.sflags & F_ALLOC)) {
                k.bad_sets++;
                if (repair && set_drop(v, &d, idx) < 0) goto out;
                idx++;
                continue;
            }
            if (r == SET_SUM) { k.sums++; fix = 1; }
            else if (h != s.hash) { k.hashes++; s.hash = h; fix = 1; }
            if (!name_ok(v->ntmp, s.nlen)) {
                for (int i = 0; i < s.nlen; i++) if (bad_char(v->ntmp[i])) v->ntmp[i] = '_';
                if (!name_ok(v->ntmp, s.nlen)) v->ntmp[0] = '_';        // "." or ".."
                s.hash = name_hash(v, v->ntmp, s.nlen);
                k.names++; fix = named = 1;
            }
            // the stream's numbers
            int is_dir = (s.attr & A_DIR) != 0;
            if (!s.first ? (s.size || (s.sflags & F_NOFAT)) : (!cl_ok(v, s.first) || !s.size || s.size > max_bytes(v))) {
                s.first = 0; s.size = s.valid = 0; s.sflags &= (uint8_t)~F_NOFAT;
                k.cut++; fix = 1;
            }
            if (is_dir && (s.size > DIR_MAX || (s.size & (v->cb - 1)))) {
                s.size = (s.size > DIR_MAX ? DIR_MAX : s.size) & ~(uint64_t)(v->cb - 1);
                // (less than a cluster: none at all, as the rule above wants a
                // folder with no clusters; else the next check cut it again)
                if (!s.size) { s.first = 0; s.valid = 0; s.sflags &= (uint8_t)~F_NOFAT; }
                k.cut++; fix = 1;
            }
            if (s.valid > s.size || (is_dir && s.valid != s.size)) {
                s.valid = s.size;
                k.cut++; fix = 1;
            }
            // its clusters: in the heap, found once, a chain that ends with an end mark
            uint32_t want = nclu(v, s.size), got = 0, c = s.first, last = 0, nx = 0;
            int shared = 0;
            while (got < want) {
                if (!cl_ok(v, c)) break;
                if (seen_get(seen, c)) { shared = 1; break; }
                seen_set(seen, c);
                last = c;
                got++;
                if (s.sflags & F_NOFAT) { c++; continue; }
                if (fat_get(v, c, &nx) < 0) goto out;
                if (got == want) break;
                c = nx;
            }
            if (got && got == want && !(s.sflags & F_NOFAT) && nx != EOC) {
                k.long_chains++;
                if (repair && fat_set(v, last, EOC) < 0) goto out;
            }
            if (got < want) {
                if (!got && shared) {       // its first cluster is another's: a copy of an entry (a rename cut short), or damage
                    k.shared++;
                    if (repair && set_drop(v, &d, idx) < 0) goto out;
                    idx++;
                    continue;
                }
                if (shared) k.shared++; else k.cut++;
                s.size = (uint64_t)got << v->cbits;
                if (s.valid > s.size || is_dir) s.valid = s.size;
                if (!got) { s.first = 0; s.sflags &= (uint8_t)~F_NOFAT; }
                else if (!(s.sflags & F_NOFAT) && repair && fat_set(v, last, EOC) < 0) goto out;
                fix = 1;
            }
            if (fix && repair && set_fix(v, &d, &s, named ? v->ntmp : 0) < 0) goto out;
            if (more((void **)&dl, dn, &dcap, sizeof(uint64_t)) < 0) goto out;
            dl[dn++] = (uint64_t)s.hash << 32 | idx;
            if (is_dir) {
                k.dirs++;
                if (s.first) {
                    if (more((void **)&stack, sp, &scap, sizeof(exfat_ent_t)) < 0) goto out;
                    ent_fill(v, &stack[sp++], &s, &d);
                }
            } else k.files++;
            idx += 1u + s.nsec;
        }
        if (check_dups(v, &d, dl, dn, &k, repair) < 0) goto out;
    }
    // the allocation bitmap against what the walk found
    {
        uint32_t words = (v->nclus + 63) / 64, used = 0;
        for (uint32_t w = 0; w < words; w++) {
            uint32_t p = w >> 13, o = (w & 8191) * 8, keep = v->nclus - w * 64;
            uint64_t sn = rd64(seen[p] + o), b = rd64(v->bmp[p] + o), m = keep < 64 ? (1ull << keep) - 1 : ~0ull;
            k.unmarked += pop64(sn & ~b & m);
            k.lost += pop64(b & ~sn & m);
            used += pop64(sn & m);
            if (repair) wr64(v->bmp[p] + o, (b & ~m) | (sn & m));
        }
        if (repair && (k.unmarked || k.lost)) {
            v->used = used;
            bdirty_mark(v, 0, v->nclus);
        }
    }
    // the boot regions: the backup has a good checksum and the main one's numbers
    if (dev_read(v, v->base, 24, bb) < 0) goto out;
    if (v->boot_copy) k.mainboot++;
    else if (!boot_ok(bb + 12 * SEC) || memcmp(bb + 64, bb + 12 * SEC + 64, 42) || memcmp(bb + 108, bb + 12 * SEC + 108, 3)) {
        k.backup++;
        if (repair && boot_ok(bb)) {
            wr16(bb + 106, 0);
            bb[112] = 0xFF;             // (the backup's VolumeFlags and PercentInUse are stale anyway)
            if (dev_write(v, v->base + 12, 12, bb, EXFAT_META) < 0) goto out;
        }
    }
report:
    if (cflush(v) < 0) goto out;
    {
        uint32_t problems = k.bad_sets + k.sums + k.hashes + k.names + k.lens + k.cut + k.shared + k.dups + k.long_chains +
                            k.stray + k.unknown + k.root_cut + k.lost + k.unmarked + k.backup + k.mainboot;
        const char *fx = repair ? " (repaired)" : "";
        if (fatal) RP("The root folder overlaps the allocation bitmap or the up-case table: cannot be repaired.\n");
        if (k.mainboot) RP("The main boot region was damaged: the backup's copy is used%s.\n", repair ? " (written back)" : "");
        if (k.backup) RP("The backup boot region is damaged%s.\n", fx);
        if (k.root_cut) RP("The root folder's cluster chain is damaged%s.\n", fx);
        if (k.bad_sets) RP("%u damaged file entries%s.\n", k.bad_sets, repair ? " (removed)" : "");
        if (k.sums) RP("%u file entries with a wrong checksum%s.\n", k.sums, fx);
        if (k.hashes) RP("%u file entries with a wrong name hash%s.\n", k.hashes, fx);
        if (k.names) RP("%u names with characters that are not allowed%s.\n", k.names, repair ? " (replaced with _)" : "");
        if (k.lens) RP("%u names whose length was wrong (repaired).\n", k.lens);
        if (k.dups) RP("%u names used twice in one folder%s.\n", k.dups, repair ? " (renamed)" : "");
        if (k.cut) RP("%u files with sizes or clusters that do not fit%s.\n", k.cut, repair ? " (cut)" : "");
        if (k.shared) RP("%u files sharing clusters with another%s.\n", k.shared, repair ? " (cut)" : "");
        if (k.long_chains) RP("%u cluster chains longer than their file%s.\n", k.long_chains, fx);
        if (k.stray) RP("%u stray entries%s.\n", k.stray, repair ? " (removed)" : "");
        if (k.unknown) RP("%u entries of an unknown kind%s.\n", k.unknown, repair ? " (removed)" : "");
        if (k.unmarked) RP("%u clusters in use were marked free%s.\n", k.unmarked, fx);
        if (k.lost) RP("%u clusters marked in use belong to nothing%s.\n", k.lost, repair ? " (freed)" : "");
        if (!problems && !fatal) RP("No problems: %u folders, %u files.\n", k.dirs, k.files);
        if (fatal) { rc = 1; v->needs_check = 1; }
        else if (!problems) { rc = 0; v->needs_check = 0; }
        else { rc = 1; v->needs_check = (uint8_t)!repair; }
        if (repair) v->gen++;
    }
out:
    if (rc < 0) { RP("Could not read the volume.\n"); v->needs_check = 1; }
    pieces_free(v, seen);
    kfree(bb);
    kfree(stack);
    kfree(dl);
    return rc;
}

// ---------------------------------------------------------------- formatting
// The recommended up-case table in its compressed form, as Microsoft's exFAT
// specification gives it (section 7.2.5.1, Table 25): 2918 values, 5836
// bytes, TableChecksum E619D30Dh. (mkfs.exfat of exfatprogs 1.2.2 writes the
// same bytes; tools/test_exfat.c checks the checksum.)
static const uint16_t k_upcase[2918] = {
    0x0000, 0x0001, 0x0002, 0x0003, 0x0004, 0x0005, 0x0006, 0x0007, 0x0008, 0x0009, 0x000A, 0x000B,
    0x000C, 0x000D, 0x000E, 0x000F, 0x0010, 0x0011, 0x0012, 0x0013, 0x0014, 0x0015, 0x0016, 0x0017,
    0x0018, 0x0019, 0x001A, 0x001B, 0x001C, 0x001D, 0x001E, 0x001F, 0x0020, 0x0021, 0x0022, 0x0023,
    0x0024, 0x0025, 0x0026, 0x0027, 0x0028, 0x0029, 0x002A, 0x002B, 0x002C, 0x002D, 0x002E, 0x002F,
    0x0030, 0x0031, 0x0032, 0x0033, 0x0034, 0x0035, 0x0036, 0x0037, 0x0038, 0x0039, 0x003A, 0x003B,
    0x003C, 0x003D, 0x003E, 0x003F, 0x0040, 0x0041, 0x0042, 0x0043, 0x0044, 0x0045, 0x0046, 0x0047,
    0x0048, 0x0049, 0x004A, 0x004B, 0x004C, 0x004D, 0x004E, 0x004F, 0x0050, 0x0051, 0x0052, 0x0053,
    0x0054, 0x0055, 0x0056, 0x0057, 0x0058, 0x0059, 0x005A, 0x005B, 0x005C, 0x005D, 0x005E, 0x005F,
    0x0060, 0x0041, 0x0042, 0x0043, 0x0044, 0x0045, 0x0046, 0x0047, 0x0048, 0x0049, 0x004A, 0x004B,
    0x004C, 0x004D, 0x004E, 0x004F, 0x0050, 0x0051, 0x0052, 0x0053, 0x0054, 0x0055, 0x0056, 0x0057,
    0x0058, 0x0059, 0x005A, 0x007B, 0x007C, 0x007D, 0x007E, 0x007F, 0x0080, 0x0081, 0x0082, 0x0083,
    0x0084, 0x0085, 0x0086, 0x0087, 0x0088, 0x0089, 0x008A, 0x008B, 0x008C, 0x008D, 0x008E, 0x008F,
    0x0090, 0x0091, 0x0092, 0x0093, 0x0094, 0x0095, 0x0096, 0x0097, 0x0098, 0x0099, 0x009A, 0x009B,
    0x009C, 0x009D, 0x009E, 0x009F, 0x00A0, 0x00A1, 0x00A2, 0x00A3, 0x00A4, 0x00A5, 0x00A6, 0x00A7,
    0x00A8, 0x00A9, 0x00AA, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x00AF, 0x00B0, 0x00B1, 0x00B2, 0x00B3,
    0x00B4, 0x00B5, 0x00B6, 0x00B7, 0x00B8, 0x00B9, 0x00BA, 0x00BB, 0x00BC, 0x00BD, 0x00BE, 0x00BF,
    0x00C0, 0x00C1, 0x00C2, 0x00C3, 0x00C4, 0x00C5, 0x00C6, 0x00C7, 0x00C8, 0x00C9, 0x00CA, 0x00CB,
    0x00CC, 0x00CD, 0x00CE, 0x00CF, 0x00D0, 0x00D1, 0x00D2, 0x00D3, 0x00D4, 0x00D5, 0x00D6, 0x00D7,
    0x00D8, 0x00D9, 0x00DA, 0x00DB, 0x00DC, 0x00DD, 0x00DE, 0x00DF, 0x00C0, 0x00C1, 0x00C2, 0x00C3,
    0x00C4, 0x00C5, 0x00C6, 0x00C7, 0x00C8, 0x00C9, 0x00CA, 0x00CB, 0x00CC, 0x00CD, 0x00CE, 0x00CF,
    0x00D0, 0x00D1, 0x00D2, 0x00D3, 0x00D4, 0x00D5, 0x00D6, 0x00F7, 0x00D8, 0x00D9, 0x00DA, 0x00DB,
    0x00DC, 0x00DD, 0x00DE, 0x0178, 0x0100, 0x0100, 0x0102, 0x0102, 0x0104, 0x0104, 0x0106, 0x0106,
    0x0108, 0x0108, 0x010A, 0x010A, 0x010C, 0x010C, 0x010E, 0x010E, 0x0110, 0x0110, 0x0112, 0x0112,
    0x0114, 0x0114, 0x0116, 0x0116, 0x0118, 0x0118, 0x011A, 0x011A, 0x011C, 0x011C, 0x011E, 0x011E,
    0x0120, 0x0120, 0x0122, 0x0122, 0x0124, 0x0124, 0x0126, 0x0126, 0x0128, 0x0128, 0x012A, 0x012A,
    0x012C, 0x012C, 0x012E, 0x012E, 0x0130, 0x0131, 0x0132, 0x0132, 0x0134, 0x0134, 0x0136, 0x0136,
    0x0138, 0x0139, 0x0139, 0x013B, 0x013B, 0x013D, 0x013D, 0x013F, 0x013F, 0x0141, 0x0141, 0x0143,
    0x0143, 0x0145, 0x0145, 0x0147, 0x0147, 0x0149, 0x014A, 0x014A, 0x014C, 0x014C, 0x014E, 0x014E,
    0x0150, 0x0150, 0x0152, 0x0152, 0x0154, 0x0154, 0x0156, 0x0156, 0x0158, 0x0158, 0x015A, 0x015A,
    0x015C, 0x015C, 0x015E, 0x015E, 0x0160, 0x0160, 0x0162, 0x0162, 0x0164, 0x0164, 0x0166, 0x0166,
    0x0168, 0x0168, 0x016A, 0x016A, 0x016C, 0x016C, 0x016E, 0x016E, 0x0170, 0x0170, 0x0172, 0x0172,
    0x0174, 0x0174, 0x0176, 0x0176, 0x0178, 0x0179, 0x0179, 0x017B, 0x017B, 0x017D, 0x017D, 0x017F,
    0x0243, 0x0181, 0x0182, 0x0182, 0x0184, 0x0184, 0x0186, 0x0187, 0x0187, 0x0189, 0x018A, 0x018B,
    0x018B, 0x018D, 0x018E, 0x018F, 0x0190, 0x0191, 0x0191, 0x0193, 0x0194, 0x01F6, 0x0196, 0x0197,
    0x0198, 0x0198, 0x023D, 0x019B, 0x019C, 0x019D, 0x0220, 0x019F, 0x01A0, 0x01A0, 0x01A2, 0x01A2,
    0x01A4, 0x01A4, 0x01A6, 0x01A7, 0x01A7, 0x01A9, 0x01AA, 0x01AB, 0x01AC, 0x01AC, 0x01AE, 0x01AF,
    0x01AF, 0x01B1, 0x01B2, 0x01B3, 0x01B3, 0x01B5, 0x01B5, 0x01B7, 0x01B8, 0x01B8, 0x01BA, 0x01BB,
    0x01BC, 0x01BC, 0x01BE, 0x01F7, 0x01C0, 0x01C1, 0x01C2, 0x01C3, 0x01C4, 0x01C5, 0x01C4, 0x01C7,
    0x01C8, 0x01C7, 0x01CA, 0x01CB, 0x01CA, 0x01CD, 0x01CD, 0x01CF, 0x01CF, 0x01D1, 0x01D1, 0x01D3,
    0x01D3, 0x01D5, 0x01D5, 0x01D7, 0x01D7, 0x01D9, 0x01D9, 0x01DB, 0x01DB, 0x018E, 0x01DE, 0x01DE,
    0x01E0, 0x01E0, 0x01E2, 0x01E2, 0x01E4, 0x01E4, 0x01E6, 0x01E6, 0x01E8, 0x01E8, 0x01EA, 0x01EA,
    0x01EC, 0x01EC, 0x01EE, 0x01EE, 0x01F0, 0x01F1, 0x01F2, 0x01F1, 0x01F4, 0x01F4, 0x01F6, 0x01F7,
    0x01F8, 0x01F8, 0x01FA, 0x01FA, 0x01FC, 0x01FC, 0x01FE, 0x01FE, 0x0200, 0x0200, 0x0202, 0x0202,
    0x0204, 0x0204, 0x0206, 0x0206, 0x0208, 0x0208, 0x020A, 0x020A, 0x020C, 0x020C, 0x020E, 0x020E,
    0x0210, 0x0210, 0x0212, 0x0212, 0x0214, 0x0214, 0x0216, 0x0216, 0x0218, 0x0218, 0x021A, 0x021A,
    0x021C, 0x021C, 0x021E, 0x021E, 0x0220, 0x0221, 0x0222, 0x0222, 0x0224, 0x0224, 0x0226, 0x0226,
    0x0228, 0x0228, 0x022A, 0x022A, 0x022C, 0x022C, 0x022E, 0x022E, 0x0230, 0x0230, 0x0232, 0x0232,
    0x0234, 0x0235, 0x0236, 0x0237, 0x0238, 0x0239, 0x2C65, 0x023B, 0x023B, 0x023D, 0x2C66, 0x023F,
    0x0240, 0x0241, 0x0241, 0x0243, 0x0244, 0x0245, 0x0246, 0x0246, 0x0248, 0x0248, 0x024A, 0x024A,
    0x024C, 0x024C, 0x024E, 0x024E, 0x0250, 0x0251, 0x0252, 0x0181, 0x0186, 0x0255, 0x0189, 0x018A,
    0x0258, 0x018F, 0x025A, 0x0190, 0x025C, 0x025D, 0x025E, 0x025F, 0x0193, 0x0261, 0x0262, 0x0194,
    0x0264, 0x0265, 0x0266, 0x0267, 0x0197, 0x0196, 0x026A, 0x2C62, 0x026C, 0x026D, 0x026E, 0x019C,
    0x0270, 0x0271, 0x019D, 0x0273, 0x0274, 0x019F, 0x0276, 0x0277, 0x0278, 0x0279, 0x027A, 0x027B,
    0x027C, 0x2C64, 0x027E, 0x027F, 0x01A6, 0x0281, 0x0282, 0x01A9, 0x0284, 0x0285, 0x0286, 0x0287,
    0x01AE, 0x0244, 0x01B1, 0x01B2, 0x0245, 0x028D, 0x028E, 0x028F, 0x0290, 0x0291, 0x01B7, 0x0293,
    0x0294, 0x0295, 0x0296, 0x0297, 0x0298, 0x0299, 0x029A, 0x029B, 0x029C, 0x029D, 0x029E, 0x029F,
    0x02A0, 0x02A1, 0x02A2, 0x02A3, 0x02A4, 0x02A5, 0x02A6, 0x02A7, 0x02A8, 0x02A9, 0x02AA, 0x02AB,
    0x02AC, 0x02AD, 0x02AE, 0x02AF, 0x02B0, 0x02B1, 0x02B2, 0x02B3, 0x02B4, 0x02B5, 0x02B6, 0x02B7,
    0x02B8, 0x02B9, 0x02BA, 0x02BB, 0x02BC, 0x02BD, 0x02BE, 0x02BF, 0x02C0, 0x02C1, 0x02C2, 0x02C3,
    0x02C4, 0x02C5, 0x02C6, 0x02C7, 0x02C8, 0x02C9, 0x02CA, 0x02CB, 0x02CC, 0x02CD, 0x02CE, 0x02CF,
    0x02D0, 0x02D1, 0x02D2, 0x02D3, 0x02D4, 0x02D5, 0x02D6, 0x02D7, 0x02D8, 0x02D9, 0x02DA, 0x02DB,
    0x02DC, 0x02DD, 0x02DE, 0x02DF, 0x02E0, 0x02E1, 0x02E2, 0x02E3, 0x02E4, 0x02E5, 0x02E6, 0x02E7,
    0x02E8, 0x02E9, 0x02EA, 0x02EB, 0x02EC, 0x02ED, 0x02EE, 0x02EF, 0x02F0, 0x02F1, 0x02F2, 0x02F3,
    0x02F4, 0x02F5, 0x02F6, 0x02F7, 0x02F8, 0x02F9, 0x02FA, 0x02FB, 0x02FC, 0x02FD, 0x02FE, 0x02FF,
    0x0300, 0x0301, 0x0302, 0x0303, 0x0304, 0x0305, 0x0306, 0x0307, 0x0308, 0x0309, 0x030A, 0x030B,
    0x030C, 0x030D, 0x030E, 0x030F, 0x0310, 0x0311, 0x0312, 0x0313, 0x0314, 0x0315, 0x0316, 0x0317,
    0x0318, 0x0319, 0x031A, 0x031B, 0x031C, 0x031D, 0x031E, 0x031F, 0x0320, 0x0321, 0x0322, 0x0323,
    0x0324, 0x0325, 0x0326, 0x0327, 0x0328, 0x0329, 0x032A, 0x032B, 0x032C, 0x032D, 0x032E, 0x032F,
    0x0330, 0x0331, 0x0332, 0x0333, 0x0334, 0x0335, 0x0336, 0x0337, 0x0338, 0x0339, 0x033A, 0x033B,
    0x033C, 0x033D, 0x033E, 0x033F, 0x0340, 0x0341, 0x0342, 0x0343, 0x0344, 0x0345, 0x0346, 0x0347,
    0x0348, 0x0349, 0x034A, 0x034B, 0x034C, 0x034D, 0x034E, 0x034F, 0x0350, 0x0351, 0x0352, 0x0353,
    0x0354, 0x0355, 0x0356, 0x0357, 0x0358, 0x0359, 0x035A, 0x035B, 0x035C, 0x035D, 0x035E, 0x035F,
    0x0360, 0x0361, 0x0362, 0x0363, 0x0364, 0x0365, 0x0366, 0x0367, 0x0368, 0x0369, 0x036A, 0x036B,
    0x036C, 0x036D, 0x036E, 0x036F, 0x0370, 0x0371, 0x0372, 0x0373, 0x0374, 0x0375, 0x0376, 0x0377,
    0x0378, 0x0379, 0x037A, 0x03FD, 0x03FE, 0x03FF, 0x037E, 0x037F, 0x0380, 0x0381, 0x0382, 0x0383,
    0x0384, 0x0385, 0x0386, 0x0387, 0x0388, 0x0389, 0x038A, 0x038B, 0x038C, 0x038D, 0x038E, 0x038F,
    0x0390, 0x0391, 0x0392, 0x0393, 0x0394, 0x0395, 0x0396, 0x0397, 0x0398, 0x0399, 0x039A, 0x039B,
    0x039C, 0x039D, 0x039E, 0x039F, 0x03A0, 0x03A1, 0x03A2, 0x03A3, 0x03A4, 0x03A5, 0x03A6, 0x03A7,
    0x03A8, 0x03A9, 0x03AA, 0x03AB, 0x0386, 0x0388, 0x0389, 0x038A, 0x03B0, 0x0391, 0x0392, 0x0393,
    0x0394, 0x0395, 0x0396, 0x0397, 0x0398, 0x0399, 0x039A, 0x039B, 0x039C, 0x039D, 0x039E, 0x039F,
    0x03A0, 0x03A1, 0x03A3, 0x03A3, 0x03A4, 0x03A5, 0x03A6, 0x03A7, 0x03A8, 0x03A9, 0x03AA, 0x03AB,
    0x038C, 0x038E, 0x038F, 0x03CF, 0x03D0, 0x03D1, 0x03D2, 0x03D3, 0x03D4, 0x03D5, 0x03D6, 0x03D7,
    0x03D8, 0x03D8, 0x03DA, 0x03DA, 0x03DC, 0x03DC, 0x03DE, 0x03DE, 0x03E0, 0x03E0, 0x03E2, 0x03E2,
    0x03E4, 0x03E4, 0x03E6, 0x03E6, 0x03E8, 0x03E8, 0x03EA, 0x03EA, 0x03EC, 0x03EC, 0x03EE, 0x03EE,
    0x03F0, 0x03F1, 0x03F9, 0x03F3, 0x03F4, 0x03F5, 0x03F6, 0x03F7, 0x03F7, 0x03F9, 0x03FA, 0x03FA,
    0x03FC, 0x03FD, 0x03FE, 0x03FF, 0x0400, 0x0401, 0x0402, 0x0403, 0x0404, 0x0405, 0x0406, 0x0407,
    0x0408, 0x0409, 0x040A, 0x040B, 0x040C, 0x040D, 0x040E, 0x040F, 0x0410, 0x0411, 0x0412, 0x0413,
    0x0414, 0x0415, 0x0416, 0x0417, 0x0418, 0x0419, 0x041A, 0x041B, 0x041C, 0x041D, 0x041E, 0x041F,
    0x0420, 0x0421, 0x0422, 0x0423, 0x0424, 0x0425, 0x0426, 0x0427, 0x0428, 0x0429, 0x042A, 0x042B,
    0x042C, 0x042D, 0x042E, 0x042F, 0x0410, 0x0411, 0x0412, 0x0413, 0x0414, 0x0415, 0x0416, 0x0417,
    0x0418, 0x0419, 0x041A, 0x041B, 0x041C, 0x041D, 0x041E, 0x041F, 0x0420, 0x0421, 0x0422, 0x0423,
    0x0424, 0x0425, 0x0426, 0x0427, 0x0428, 0x0429, 0x042A, 0x042B, 0x042C, 0x042D, 0x042E, 0x042F,
    0x0400, 0x0401, 0x0402, 0x0403, 0x0404, 0x0405, 0x0406, 0x0407, 0x0408, 0x0409, 0x040A, 0x040B,
    0x040C, 0x040D, 0x040E, 0x040F, 0x0460, 0x0460, 0x0462, 0x0462, 0x0464, 0x0464, 0x0466, 0x0466,
    0x0468, 0x0468, 0x046A, 0x046A, 0x046C, 0x046C, 0x046E, 0x046E, 0x0470, 0x0470, 0x0472, 0x0472,
    0x0474, 0x0474, 0x0476, 0x0476, 0x0478, 0x0478, 0x047A, 0x047A, 0x047C, 0x047C, 0x047E, 0x047E,
    0x0480, 0x0480, 0x0482, 0x0483, 0x0484, 0x0485, 0x0486, 0x0487, 0x0488, 0x0489, 0x048A, 0x048A,
    0x048C, 0x048C, 0x048E, 0x048E, 0x0490, 0x0490, 0x0492, 0x0492, 0x0494, 0x0494, 0x0496, 0x0496,
    0x0498, 0x0498, 0x049A, 0x049A, 0x049C, 0x049C, 0x049E, 0x049E, 0x04A0, 0x04A0, 0x04A2, 0x04A2,
    0x04A4, 0x04A4, 0x04A6, 0x04A6, 0x04A8, 0x04A8, 0x04AA, 0x04AA, 0x04AC, 0x04AC, 0x04AE, 0x04AE,
    0x04B0, 0x04B0, 0x04B2, 0x04B2, 0x04B4, 0x04B4, 0x04B6, 0x04B6, 0x04B8, 0x04B8, 0x04BA, 0x04BA,
    0x04BC, 0x04BC, 0x04BE, 0x04BE, 0x04C0, 0x04C1, 0x04C1, 0x04C3, 0x04C3, 0x04C5, 0x04C5, 0x04C7,
    0x04C7, 0x04C9, 0x04C9, 0x04CB, 0x04CB, 0x04CD, 0x04CD, 0x04C0, 0x04D0, 0x04D0, 0x04D2, 0x04D2,
    0x04D4, 0x04D4, 0x04D6, 0x04D6, 0x04D8, 0x04D8, 0x04DA, 0x04DA, 0x04DC, 0x04DC, 0x04DE, 0x04DE,
    0x04E0, 0x04E0, 0x04E2, 0x04E2, 0x04E4, 0x04E4, 0x04E6, 0x04E6, 0x04E8, 0x04E8, 0x04EA, 0x04EA,
    0x04EC, 0x04EC, 0x04EE, 0x04EE, 0x04F0, 0x04F0, 0x04F2, 0x04F2, 0x04F4, 0x04F4, 0x04F6, 0x04F6,
    0x04F8, 0x04F8, 0x04FA, 0x04FA, 0x04FC, 0x04FC, 0x04FE, 0x04FE, 0x0500, 0x0500, 0x0502, 0x0502,
    0x0504, 0x0504, 0x0506, 0x0506, 0x0508, 0x0508, 0x050A, 0x050A, 0x050C, 0x050C, 0x050E, 0x050E,
    0x0510, 0x0510, 0x0512, 0x0512, 0x0514, 0x0515, 0x0516, 0x0517, 0x0518, 0x0519, 0x051A, 0x051B,
    0x051C, 0x051D, 0x051E, 0x051F, 0x0520, 0x0521, 0x0522, 0x0523, 0x0524, 0x0525, 0x0526, 0x0527,
    0x0528, 0x0529, 0x052A, 0x052B, 0x052C, 0x052D, 0x052E, 0x052F, 0x0530, 0x0531, 0x0532, 0x0533,
    0x0534, 0x0535, 0x0536, 0x0537, 0x0538, 0x0539, 0x053A, 0x053B, 0x053C, 0x053D, 0x053E, 0x053F,
    0x0540, 0x0541, 0x0542, 0x0543, 0x0544, 0x0545, 0x0546, 0x0547, 0x0548, 0x0549, 0x054A, 0x054B,
    0x054C, 0x054D, 0x054E, 0x054F, 0x0550, 0x0551, 0x0552, 0x0553, 0x0554, 0x0555, 0x0556, 0x0557,
    0x0558, 0x0559, 0x055A, 0x055B, 0x055C, 0x055D, 0x055E, 0x055F, 0x0560, 0x0531, 0x0532, 0x0533,
    0x0534, 0x0535, 0x0536, 0x0537, 0x0538, 0x0539, 0x053A, 0x053B, 0x053C, 0x053D, 0x053E, 0x053F,
    0x0540, 0x0541, 0x0542, 0x0543, 0x0544, 0x0545, 0x0546, 0x0547, 0x0548, 0x0549, 0x054A, 0x054B,
    0x054C, 0x054D, 0x054E, 0x054F, 0x0550, 0x0551, 0x0552, 0x0553, 0x0554, 0x0555, 0x0556, 0xFFFF,
    0x17F6, 0x2C63, 0x1D7E, 0x1D7F, 0x1D80, 0x1D81, 0x1D82, 0x1D83, 0x1D84, 0x1D85, 0x1D86, 0x1D87,
    0x1D88, 0x1D89, 0x1D8A, 0x1D8B, 0x1D8C, 0x1D8D, 0x1D8E, 0x1D8F, 0x1D90, 0x1D91, 0x1D92, 0x1D93,
    0x1D94, 0x1D95, 0x1D96, 0x1D97, 0x1D98, 0x1D99, 0x1D9A, 0x1D9B, 0x1D9C, 0x1D9D, 0x1D9E, 0x1D9F,
    0x1DA0, 0x1DA1, 0x1DA2, 0x1DA3, 0x1DA4, 0x1DA5, 0x1DA6, 0x1DA7, 0x1DA8, 0x1DA9, 0x1DAA, 0x1DAB,
    0x1DAC, 0x1DAD, 0x1DAE, 0x1DAF, 0x1DB0, 0x1DB1, 0x1DB2, 0x1DB3, 0x1DB4, 0x1DB5, 0x1DB6, 0x1DB7,
    0x1DB8, 0x1DB9, 0x1DBA, 0x1DBB, 0x1DBC, 0x1DBD, 0x1DBE, 0x1DBF, 0x1DC0, 0x1DC1, 0x1DC2, 0x1DC3,
    0x1DC4, 0x1DC5, 0x1DC6, 0x1DC7, 0x1DC8, 0x1DC9, 0x1DCA, 0x1DCB, 0x1DCC, 0x1DCD, 0x1DCE, 0x1DCF,
    0x1DD0, 0x1DD1, 0x1DD2, 0x1DD3, 0x1DD4, 0x1DD5, 0x1DD6, 0x1DD7, 0x1DD8, 0x1DD9, 0x1DDA, 0x1DDB,
    0x1DDC, 0x1DDD, 0x1DDE, 0x1DDF, 0x1DE0, 0x1DE1, 0x1DE2, 0x1DE3, 0x1DE4, 0x1DE5, 0x1DE6, 0x1DE7,
    0x1DE8, 0x1DE9, 0x1DEA, 0x1DEB, 0x1DEC, 0x1DED, 0x1DEE, 0x1DEF, 0x1DF0, 0x1DF1, 0x1DF2, 0x1DF3,
    0x1DF4, 0x1DF5, 0x1DF6, 0x1DF7, 0x1DF8, 0x1DF9, 0x1DFA, 0x1DFB, 0x1DFC, 0x1DFD, 0x1DFE, 0x1DFF,
    0x1E00, 0x1E00, 0x1E02, 0x1E02, 0x1E04, 0x1E04, 0x1E06, 0x1E06, 0x1E08, 0x1E08, 0x1E0A, 0x1E0A,
    0x1E0C, 0x1E0C, 0x1E0E, 0x1E0E, 0x1E10, 0x1E10, 0x1E12, 0x1E12, 0x1E14, 0x1E14, 0x1E16, 0x1E16,
    0x1E18, 0x1E18, 0x1E1A, 0x1E1A, 0x1E1C, 0x1E1C, 0x1E1E, 0x1E1E, 0x1E20, 0x1E20, 0x1E22, 0x1E22,
    0x1E24, 0x1E24, 0x1E26, 0x1E26, 0x1E28, 0x1E28, 0x1E2A, 0x1E2A, 0x1E2C, 0x1E2C, 0x1E2E, 0x1E2E,
    0x1E30, 0x1E30, 0x1E32, 0x1E32, 0x1E34, 0x1E34, 0x1E36, 0x1E36, 0x1E38, 0x1E38, 0x1E3A, 0x1E3A,
    0x1E3C, 0x1E3C, 0x1E3E, 0x1E3E, 0x1E40, 0x1E40, 0x1E42, 0x1E42, 0x1E44, 0x1E44, 0x1E46, 0x1E46,
    0x1E48, 0x1E48, 0x1E4A, 0x1E4A, 0x1E4C, 0x1E4C, 0x1E4E, 0x1E4E, 0x1E50, 0x1E50, 0x1E52, 0x1E52,
    0x1E54, 0x1E54, 0x1E56, 0x1E56, 0x1E58, 0x1E58, 0x1E5A, 0x1E5A, 0x1E5C, 0x1E5C, 0x1E5E, 0x1E5E,
    0x1E60, 0x1E60, 0x1E62, 0x1E62, 0x1E64, 0x1E64, 0x1E66, 0x1E66, 0x1E68, 0x1E68, 0x1E6A, 0x1E6A,
    0x1E6C, 0x1E6C, 0x1E6E, 0x1E6E, 0x1E70, 0x1E70, 0x1E72, 0x1E72, 0x1E74, 0x1E74, 0x1E76, 0x1E76,
    0x1E78, 0x1E78, 0x1E7A, 0x1E7A, 0x1E7C, 0x1E7C, 0x1E7E, 0x1E7E, 0x1E80, 0x1E80, 0x1E82, 0x1E82,
    0x1E84, 0x1E84, 0x1E86, 0x1E86, 0x1E88, 0x1E88, 0x1E8A, 0x1E8A, 0x1E8C, 0x1E8C, 0x1E8E, 0x1E8E,
    0x1E90, 0x1E90, 0x1E92, 0x1E92, 0x1E94, 0x1E94, 0x1E96, 0x1E97, 0x1E98, 0x1E99, 0x1E9A, 0x1E9B,
    0x1E9C, 0x1E9D, 0x1E9E, 0x1E9F, 0x1EA0, 0x1EA0, 0x1EA2, 0x1EA2, 0x1EA4, 0x1EA4, 0x1EA6, 0x1EA6,
    0x1EA8, 0x1EA8, 0x1EAA, 0x1EAA, 0x1EAC, 0x1EAC, 0x1EAE, 0x1EAE, 0x1EB0, 0x1EB0, 0x1EB2, 0x1EB2,
    0x1EB4, 0x1EB4, 0x1EB6, 0x1EB6, 0x1EB8, 0x1EB8, 0x1EBA, 0x1EBA, 0x1EBC, 0x1EBC, 0x1EBE, 0x1EBE,
    0x1EC0, 0x1EC0, 0x1EC2, 0x1EC2, 0x1EC4, 0x1EC4, 0x1EC6, 0x1EC6, 0x1EC8, 0x1EC8, 0x1ECA, 0x1ECA,
    0x1ECC, 0x1ECC, 0x1ECE, 0x1ECE, 0x1ED0, 0x1ED0, 0x1ED2, 0x1ED2, 0x1ED4, 0x1ED4, 0x1ED6, 0x1ED6,
    0x1ED8, 0x1ED8, 0x1EDA, 0x1EDA, 0x1EDC, 0x1EDC, 0x1EDE, 0x1EDE, 0x1EE0, 0x1EE0, 0x1EE2, 0x1EE2,
    0x1EE4, 0x1EE4, 0x1EE6, 0x1EE6, 0x1EE8, 0x1EE8, 0x1EEA, 0x1EEA, 0x1EEC, 0x1EEC, 0x1EEE, 0x1EEE,
    0x1EF0, 0x1EF0, 0x1EF2, 0x1EF2, 0x1EF4, 0x1EF4, 0x1EF6, 0x1EF6, 0x1EF8, 0x1EF8, 0x1EFA, 0x1EFB,
    0x1EFC, 0x1EFD, 0x1EFE, 0x1EFF, 0x1F08, 0x1F09, 0x1F0A, 0x1F0B, 0x1F0C, 0x1F0D, 0x1F0E, 0x1F0F,
    0x1F08, 0x1F09, 0x1F0A, 0x1F0B, 0x1F0C, 0x1F0D, 0x1F0E, 0x1F0F, 0x1F18, 0x1F19, 0x1F1A, 0x1F1B,
    0x1F1C, 0x1F1D, 0x1F16, 0x1F17, 0x1F18, 0x1F19, 0x1F1A, 0x1F1B, 0x1F1C, 0x1F1D, 0x1F1E, 0x1F1F,
    0x1F28, 0x1F29, 0x1F2A, 0x1F2B, 0x1F2C, 0x1F2D, 0x1F2E, 0x1F2F, 0x1F28, 0x1F29, 0x1F2A, 0x1F2B,
    0x1F2C, 0x1F2D, 0x1F2E, 0x1F2F, 0x1F38, 0x1F39, 0x1F3A, 0x1F3B, 0x1F3C, 0x1F3D, 0x1F3E, 0x1F3F,
    0x1F38, 0x1F39, 0x1F3A, 0x1F3B, 0x1F3C, 0x1F3D, 0x1F3E, 0x1F3F, 0x1F48, 0x1F49, 0x1F4A, 0x1F4B,
    0x1F4C, 0x1F4D, 0x1F46, 0x1F47, 0x1F48, 0x1F49, 0x1F4A, 0x1F4B, 0x1F4C, 0x1F4D, 0x1F4E, 0x1F4F,
    0x1F50, 0x1F59, 0x1F52, 0x1F5B, 0x1F54, 0x1F5D, 0x1F56, 0x1F5F, 0x1F58, 0x1F59, 0x1F5A, 0x1F5B,
    0x1F5C, 0x1F5D, 0x1F5E, 0x1F5F, 0x1F68, 0x1F69, 0x1F6A, 0x1F6B, 0x1F6C, 0x1F6D, 0x1F6E, 0x1F6F,
    0x1F68, 0x1F69, 0x1F6A, 0x1F6B, 0x1F6C, 0x1F6D, 0x1F6E, 0x1F6F, 0x1FBA, 0x1FBB, 0x1FC8, 0x1FC9,
    0x1FCA, 0x1FCB, 0x1FDA, 0x1FDB, 0x1FF8, 0x1FF9, 0x1FEA, 0x1FEB, 0x1FFA, 0x1FFB, 0x1F7E, 0x1F7F,
    0x1F88, 0x1F89, 0x1F8A, 0x1F8B, 0x1F8C, 0x1F8D, 0x1F8E, 0x1F8F, 0x1F88, 0x1F89, 0x1F8A, 0x1F8B,
    0x1F8C, 0x1F8D, 0x1F8E, 0x1F8F, 0x1F98, 0x1F99, 0x1F9A, 0x1F9B, 0x1F9C, 0x1F9D, 0x1F9E, 0x1F9F,
    0x1F98, 0x1F99, 0x1F9A, 0x1F9B, 0x1F9C, 0x1F9D, 0x1F9E, 0x1F9F, 0x1FA8, 0x1FA9, 0x1FAA, 0x1FAB,
    0x1FAC, 0x1FAD, 0x1FAE, 0x1FAF, 0x1FA8, 0x1FA9, 0x1FAA, 0x1FAB, 0x1FAC, 0x1FAD, 0x1FAE, 0x1FAF,
    0x1FB8, 0x1FB9, 0x1FB2, 0x1FBC, 0x1FB4, 0x1FB5, 0x1FB6, 0x1FB7, 0x1FB8, 0x1FB9, 0x1FBA, 0x1FBB,
    0x1FBC, 0x1FBD, 0x1FBE, 0x1FBF, 0x1FC0, 0x1FC1, 0x1FC2, 0x1FC3, 0x1FC4, 0x1FC5, 0x1FC6, 0x1FC7,
    0x1FC8, 0x1FC9, 0x1FCA, 0x1FCB, 0x1FC3, 0x1FCD, 0x1FCE, 0x1FCF, 0x1FD8, 0x1FD9, 0x1FD2, 0x1FD3,
    0x1FD4, 0x1FD5, 0x1FD6, 0x1FD7, 0x1FD8, 0x1FD9, 0x1FDA, 0x1FDB, 0x1FDC, 0x1FDD, 0x1FDE, 0x1FDF,
    0x1FE8, 0x1FE9, 0x1FE2, 0x1FE3, 0x1FE4, 0x1FEC, 0x1FE6, 0x1FE7, 0x1FE8, 0x1FE9, 0x1FEA, 0x1FEB,
    0x1FEC, 0x1FED, 0x1FEE, 0x1FEF, 0x1FF0, 0x1FF1, 0x1FF2, 0x1FF3, 0x1FF4, 0x1FF5, 0x1FF6, 0x1FF7,
    0x1FF8, 0x1FF9, 0x1FFA, 0x1FFB, 0x1FF3, 0x1FFD, 0x1FFE, 0x1FFF, 0x2000, 0x2001, 0x2002, 0x2003,
    0x2004, 0x2005, 0x2006, 0x2007, 0x2008, 0x2009, 0x200A, 0x200B, 0x200C, 0x200D, 0x200E, 0x200F,
    0x2010, 0x2011, 0x2012, 0x2013, 0x2014, 0x2015, 0x2016, 0x2017, 0x2018, 0x2019, 0x201A, 0x201B,
    0x201C, 0x201D, 0x201E, 0x201F, 0x2020, 0x2021, 0x2022, 0x2023, 0x2024, 0x2025, 0x2026, 0x2027,
    0x2028, 0x2029, 0x202A, 0x202B, 0x202C, 0x202D, 0x202E, 0x202F, 0x2030, 0x2031, 0x2032, 0x2033,
    0x2034, 0x2035, 0x2036, 0x2037, 0x2038, 0x2039, 0x203A, 0x203B, 0x203C, 0x203D, 0x203E, 0x203F,
    0x2040, 0x2041, 0x2042, 0x2043, 0x2044, 0x2045, 0x2046, 0x2047, 0x2048, 0x2049, 0x204A, 0x204B,
    0x204C, 0x204D, 0x204E, 0x204F, 0x2050, 0x2051, 0x2052, 0x2053, 0x2054, 0x2055, 0x2056, 0x2057,
    0x2058, 0x2059, 0x205A, 0x205B, 0x205C, 0x205D, 0x205E, 0x205F, 0x2060, 0x2061, 0x2062, 0x2063,
    0x2064, 0x2065, 0x2066, 0x2067, 0x2068, 0x2069, 0x206A, 0x206B, 0x206C, 0x206D, 0x206E, 0x206F,
    0x2070, 0x2071, 0x2072, 0x2073, 0x2074, 0x2075, 0x2076, 0x2077, 0x2078, 0x2079, 0x207A, 0x207B,
    0x207C, 0x207D, 0x207E, 0x207F, 0x2080, 0x2081, 0x2082, 0x2083, 0x2084, 0x2085, 0x2086, 0x2087,
    0x2088, 0x2089, 0x208A, 0x208B, 0x208C, 0x208D, 0x208E, 0x208F, 0x2090, 0x2091, 0x2092, 0x2093,
    0x2094, 0x2095, 0x2096, 0x2097, 0x2098, 0x2099, 0x209A, 0x209B, 0x209C, 0x209D, 0x209E, 0x209F,
    0x20A0, 0x20A1, 0x20A2, 0x20A3, 0x20A4, 0x20A5, 0x20A6, 0x20A7, 0x20A8, 0x20A9, 0x20AA, 0x20AB,
    0x20AC, 0x20AD, 0x20AE, 0x20AF, 0x20B0, 0x20B1, 0x20B2, 0x20B3, 0x20B4, 0x20B5, 0x20B6, 0x20B7,
    0x20B8, 0x20B9, 0x20BA, 0x20BB, 0x20BC, 0x20BD, 0x20BE, 0x20BF, 0x20C0, 0x20C1, 0x20C2, 0x20C3,
    0x20C4, 0x20C5, 0x20C6, 0x20C7, 0x20C8, 0x20C9, 0x20CA, 0x20CB, 0x20CC, 0x20CD, 0x20CE, 0x20CF,
    0x20D0, 0x20D1, 0x20D2, 0x20D3, 0x20D4, 0x20D5, 0x20D6, 0x20D7, 0x20D8, 0x20D9, 0x20DA, 0x20DB,
    0x20DC, 0x20DD, 0x20DE, 0x20DF, 0x20E0, 0x20E1, 0x20E2, 0x20E3, 0x20E4, 0x20E5, 0x20E6, 0x20E7,
    0x20E8, 0x20E9, 0x20EA, 0x20EB, 0x20EC, 0x20ED, 0x20EE, 0x20EF, 0x20F0, 0x20F1, 0x20F2, 0x20F3,
    0x20F4, 0x20F5, 0x20F6, 0x20F7, 0x20F8, 0x20F9, 0x20FA, 0x20FB, 0x20FC, 0x20FD, 0x20FE, 0x20FF,
    0x2100, 0x2101, 0x2102, 0x2103, 0x2104, 0x2105, 0x2106, 0x2107, 0x2108, 0x2109, 0x210A, 0x210B,
    0x210C, 0x210D, 0x210E, 0x210F, 0x2110, 0x2111, 0x2112, 0x2113, 0x2114, 0x2115, 0x2116, 0x2117,
    0x2118, 0x2119, 0x211A, 0x211B, 0x211C, 0x211D, 0x211E, 0x211F, 0x2120, 0x2121, 0x2122, 0x2123,
    0x2124, 0x2125, 0x2126, 0x2127, 0x2128, 0x2129, 0x212A, 0x212B, 0x212C, 0x212D, 0x212E, 0x212F,
    0x2130, 0x2131, 0x2132, 0x2133, 0x2134, 0x2135, 0x2136, 0x2137, 0x2138, 0x2139, 0x213A, 0x213B,
    0x213C, 0x213D, 0x213E, 0x213F, 0x2140, 0x2141, 0x2142, 0x2143, 0x2144, 0x2145, 0x2146, 0x2147,
    0x2148, 0x2149, 0x214A, 0x214B, 0x214C, 0x214D, 0x2132, 0x214F, 0x2150, 0x2151, 0x2152, 0x2153,
    0x2154, 0x2155, 0x2156, 0x2157, 0x2158, 0x2159, 0x215A, 0x215B, 0x215C, 0x215D, 0x215E, 0x215F,
    0x2160, 0x2161, 0x2162, 0x2163, 0x2164, 0x2165, 0x2166, 0x2167, 0x2168, 0x2169, 0x216A, 0x216B,
    0x216C, 0x216D, 0x216E, 0x216F, 0x2160, 0x2161, 0x2162, 0x2163, 0x2164, 0x2165, 0x2166, 0x2167,
    0x2168, 0x2169, 0x216A, 0x216B, 0x216C, 0x216D, 0x216E, 0x216F, 0x2180, 0x2181, 0x2182, 0x2183,
    0x2183, 0xFFFF, 0x034B, 0x24B6, 0x24B7, 0x24B8, 0x24B9, 0x24BA, 0x24BB, 0x24BC, 0x24BD, 0x24BE,
    0x24BF, 0x24C0, 0x24C1, 0x24C2, 0x24C3, 0x24C4, 0x24C5, 0x24C6, 0x24C7, 0x24C8, 0x24C9, 0x24CA,
    0x24CB, 0x24CC, 0x24CD, 0x24CE, 0x24CF, 0xFFFF, 0x0746, 0x2C00, 0x2C01, 0x2C02, 0x2C03, 0x2C04,
    0x2C05, 0x2C06, 0x2C07, 0x2C08, 0x2C09, 0x2C0A, 0x2C0B, 0x2C0C, 0x2C0D, 0x2C0E, 0x2C0F, 0x2C10,
    0x2C11, 0x2C12, 0x2C13, 0x2C14, 0x2C15, 0x2C16, 0x2C17, 0x2C18, 0x2C19, 0x2C1A, 0x2C1B, 0x2C1C,
    0x2C1D, 0x2C1E, 0x2C1F, 0x2C20, 0x2C21, 0x2C22, 0x2C23, 0x2C24, 0x2C25, 0x2C26, 0x2C27, 0x2C28,
    0x2C29, 0x2C2A, 0x2C2B, 0x2C2C, 0x2C2D, 0x2C2E, 0x2C5F, 0x2C60, 0x2C60, 0x2C62, 0x2C63, 0x2C64,
    0x2C65, 0x2C66, 0x2C67, 0x2C67, 0x2C69, 0x2C69, 0x2C6B, 0x2C6B, 0x2C6D, 0x2C6E, 0x2C6F, 0x2C70,
    0x2C71, 0x2C72, 0x2C73, 0x2C74, 0x2C75, 0x2C75, 0x2C77, 0x2C78, 0x2C79, 0x2C7A, 0x2C7B, 0x2C7C,
    0x2C7D, 0x2C7E, 0x2C7F, 0x2C80, 0x2C80, 0x2C82, 0x2C82, 0x2C84, 0x2C84, 0x2C86, 0x2C86, 0x2C88,
    0x2C88, 0x2C8A, 0x2C8A, 0x2C8C, 0x2C8C, 0x2C8E, 0x2C8E, 0x2C90, 0x2C90, 0x2C92, 0x2C92, 0x2C94,
    0x2C94, 0x2C96, 0x2C96, 0x2C98, 0x2C98, 0x2C9A, 0x2C9A, 0x2C9C, 0x2C9C, 0x2C9E, 0x2C9E, 0x2CA0,
    0x2CA0, 0x2CA2, 0x2CA2, 0x2CA4, 0x2CA4, 0x2CA6, 0x2CA6, 0x2CA8, 0x2CA8, 0x2CAA, 0x2CAA, 0x2CAC,
    0x2CAC, 0x2CAE, 0x2CAE, 0x2CB0, 0x2CB0, 0x2CB2, 0x2CB2, 0x2CB4, 0x2CB4, 0x2CB6, 0x2CB6, 0x2CB8,
    0x2CB8, 0x2CBA, 0x2CBA, 0x2CBC, 0x2CBC, 0x2CBE, 0x2CBE, 0x2CC0, 0x2CC0, 0x2CC2, 0x2CC2, 0x2CC4,
    0x2CC4, 0x2CC6, 0x2CC6, 0x2CC8, 0x2CC8, 0x2CCA, 0x2CCA, 0x2CCC, 0x2CCC, 0x2CCE, 0x2CCE, 0x2CD0,
    0x2CD0, 0x2CD2, 0x2CD2, 0x2CD4, 0x2CD4, 0x2CD6, 0x2CD6, 0x2CD8, 0x2CD8, 0x2CDA, 0x2CDA, 0x2CDC,
    0x2CDC, 0x2CDE, 0x2CDE, 0x2CE0, 0x2CE0, 0x2CE2, 0x2CE2, 0x2CE4, 0x2CE5, 0x2CE6, 0x2CE7, 0x2CE8,
    0x2CE9, 0x2CEA, 0x2CEB, 0x2CEC, 0x2CED, 0x2CEE, 0x2CEF, 0x2CF0, 0x2CF1, 0x2CF2, 0x2CF3, 0x2CF4,
    0x2CF5, 0x2CF6, 0x2CF7, 0x2CF8, 0x2CF9, 0x2CFA, 0x2CFB, 0x2CFC, 0x2CFD, 0x2CFE, 0x2CFF, 0x10A0,
    0x10A1, 0x10A2, 0x10A3, 0x10A4, 0x10A5, 0x10A6, 0x10A7, 0x10A8, 0x10A9, 0x10AA, 0x10AB, 0x10AC,
    0x10AD, 0x10AE, 0x10AF, 0x10B0, 0x10B1, 0x10B2, 0x10B3, 0x10B4, 0x10B5, 0x10B6, 0x10B7, 0x10B8,
    0x10B9, 0x10BA, 0x10BB, 0x10BC, 0x10BD, 0x10BE, 0x10BF, 0x10C0, 0x10C1, 0x10C2, 0x10C3, 0x10C4,
    0x10C5, 0xFFFF, 0xD21B, 0xFF21, 0xFF22, 0xFF23, 0xFF24, 0xFF25, 0xFF26, 0xFF27, 0xFF28, 0xFF29,
    0xFF2A, 0xFF2B, 0xFF2C, 0xFF2D, 0xFF2E, 0xFF2F, 0xFF30, 0xFF31, 0xFF32, 0xFF33, 0xFF34, 0xFF35,
    0xFF36, 0xFF37, 0xFF38, 0xFF39, 0xFF3A, 0xFF5B, 0xFF5C, 0xFF5D, 0xFF5E, 0xFF5F, 0xFF60, 0xFF61,
    0xFF62, 0xFF63, 0xFF64, 0xFF65, 0xFF66, 0xFF67, 0xFF68, 0xFF69, 0xFF6A, 0xFF6B, 0xFF6C, 0xFF6D,
    0xFF6E, 0xFF6F, 0xFF70, 0xFF71, 0xFF72, 0xFF73, 0xFF74, 0xFF75, 0xFF76, 0xFF77, 0xFF78, 0xFF79,
    0xFF7A, 0xFF7B, 0xFF7C, 0xFF7D, 0xFF7E, 0xFF7F, 0xFF80, 0xFF81, 0xFF82, 0xFF83, 0xFF84, 0xFF85,
    0xFF86, 0xFF87, 0xFF88, 0xFF89, 0xFF8A, 0xFF8B, 0xFF8C, 0xFF8D, 0xFF8E, 0xFF8F, 0xFF90, 0xFF91,
    0xFF92, 0xFF93, 0xFF94, 0xFF95, 0xFF96, 0xFF97, 0xFF98, 0xFF99, 0xFF9A, 0xFF9B, 0xFF9C, 0xFF9D,
    0xFF9E, 0xFF9F, 0xFFA0, 0xFFA1, 0xFFA2, 0xFFA3, 0xFFA4, 0xFFA5, 0xFFA6, 0xFFA7, 0xFFA8, 0xFFA9,
    0xFFAA, 0xFFAB, 0xFFAC, 0xFFAD, 0xFFAE, 0xFFAF, 0xFFB0, 0xFFB1, 0xFFB2, 0xFFB3, 0xFFB4, 0xFFB5,
    0xFFB6, 0xFFB7, 0xFFB8, 0xFFB9, 0xFFBA, 0xFFBB, 0xFFBC, 0xFFBD, 0xFFBE, 0xFFBF, 0xFFC0, 0xFFC1,
    0xFFC2, 0xFFC3, 0xFFC4, 0xFFC5, 0xFFC6, 0xFFC7, 0xFFC8, 0xFFC9, 0xFFCA, 0xFFCB, 0xFFCC, 0xFFCD,
    0xFFCE, 0xFFCF, 0xFFD0, 0xFFD1, 0xFFD2, 0xFFD3, 0xFFD4, 0xFFD5, 0xFFD6, 0xFFD7, 0xFFD8, 0xFFD9,
    0xFFDA, 0xFFDB, 0xFFDC, 0xFFDD, 0xFFDE, 0xFFDF, 0xFFE0, 0xFFE1, 0xFFE2, 0xFFE3, 0xFFE4, 0xFFE5,
    0xFFE6, 0xFFE7, 0xFFE8, 0xFFE9, 0xFFEA, 0xFFEB, 0xFFEC, 0xFFED, 0xFFEE, 0xFFEF, 0xFFF0, 0xFFF1,
    0xFFF2, 0xFFF3, 0xFFF4, 0xFFF5, 0xFFF6, 0xFFF7, 0xFFF8, 0xFFF9, 0xFFFA, 0xFFFB, 0xFFFC, 0xFFFD,
    0xFFFE, 0xFFFF,
};
#define UPCASE_BYTES ((uint32_t)sizeof(k_upcase))

// Format [part_lba, part_lba + part_sectors). The cluster size goes with
// the volume's size (as Windows chooses it: 4 KiB up to 256 MiB, 32 KiB up
// to 32 GiB, 128 KiB above); the FAT and the cluster heap start on 1 MiB
// boundaries of the partition from 32 MiB on. One FAT; the allocation bitmap,
// the up-case table and the root folder are the first clusters. The boot
// region is written last (backup, then main): a format cut short is not
// taken for an exFAT volume.
int exfat_mkfs(const exfat_io_t *io, uint64_t part_lba, uint64_t part_sectors, const char *label) {
    if (!io || !io->write || part_sectors < 2048) return -1;
    uint32_t cshift = part_sectors <= (256ull << 11) ? 3 : part_sectors <= (32ull << 21) ? 6 : 8;
    uint64_t align = part_sectors >= (32ull << 11) ? 2048 : 8;
    uint64_t fat_off = (24 + align - 1) / align * align, fat_len, heap, nclus;
    for (;;) {
        uint64_t most = (part_sectors - fat_off) >> cshift;     // clusters if the FAT took no room: its length is enough
        fat_len = ((most + 2) * 4 + SEC - 1) / SEC;
        heap = (fat_off + fat_len + align - 1) / align * align;
        if (heap + (16ull << cshift) > part_sectors) return -1;
        nclus = (part_sectors - heap) >> cshift;
        if (nclus <= 0xFFFFFFF5ull) break;
        if (++cshift > 16) return -1;
    }
    if (heap > 0xFFFFFFFFull) return -1;
    uint32_t cb = SEC << cshift, spc = 1u << cshift;
    uint64_t bm_bytes = (nclus + 7) / 8;
    uint32_t bm_cl = (uint32_t)((bm_bytes + cb - 1) / cb), up_cl = (UPCASE_BYTES + cb - 1) / cb;
    uint32_t root = 2 + bm_cl + up_cl, used = bm_cl + up_cl + 1;
    if ((uint64_t)used + 1 > nclus || (2 + (uint64_t)used) * 4 > (uint64_t)ZBUF) return -1;
    uint8_t *buf = (uint8_t *)kmalloc(ZBUF);
    if (!buf) return -1;
    int rc = -1;
    uint64_t base = part_lba, lba;
    uint32_t n;
#define W(at, cnt) do { if (io->write(io->dev, (at), (cnt), buf, EXFAT_META) < 0) goto done; } while (0)
    // the FAT: zeros, then entries 0 and 1 and the chains of the bitmap, the up-case table and the root
    memset(buf, 0, ZBUF);
    for (uint64_t s = 0; s < fat_len; s += n) {
        n = fat_len - s < RUN_MAX ? (uint32_t)(fat_len - s) : RUN_MAX;
        W(base + fat_off + s, n);
    }
    wr32(buf, 0xFFFFFFF8u);
    wr32(buf + 4, EOC);
    for (uint32_t c = 2; c < 2 + used; c++) {
        int end = c == 1 + bm_cl || c == 1 + bm_cl + up_cl || c == root;
        wr32(buf + (size_t)c * 4, end ? EOC : c + 1);
    }
    W(base + fat_off, (uint32_t)(((2 + used) * 4 + SEC - 1) / SEC));
    // the bitmap: the first `used` clusters are in use
    memset(buf, 0, ZBUF);
    for (uint32_t i = 0; i < used; i++) buf[i >> 3] |= (uint8_t)(1u << (i & 7));
    lba = base + heap;
    for (uint64_t s = 0, secs = (uint64_t)bm_cl << cshift; s < secs; s += n) {
        n = secs - s < RUN_MAX ? (uint32_t)(secs - s) : RUN_MAX;
        W(lba + s, n);
        if (!s) memset(buf, 0, ZBUF);
    }
    // the up-case table
    memset(buf, 0, ZBUF);
    uint32_t sum = 0;
    for (uint32_t i = 0; i < UPCASE_BYTES / 2; i++) wr16(buf + 2 * i, k_upcase[i]);
    for (uint32_t i = 0; i < UPCASE_BYTES; i++) sum = ((sum & 1) ? 0x80000000u : 0) + (sum >> 1) + buf[i];
    lba = base + heap + ((uint64_t)bm_cl << cshift);
    for (uint64_t s = 0, secs = (uint64_t)up_cl << cshift; s < secs; s += n) {
        n = secs - s < RUN_MAX ? (uint32_t)(secs - s) : RUN_MAX;
        W(lba + s, n);
        if (!s) memset(buf, 0, ZBUF);
    }
    // the root folder: the label, the bitmap, the up-case table
    memset(buf, 0, ZBUF);
    {
        uint16_t u[255];
        int k = label ? to16(label, (uint32_t)strlen(label), u, 255) : 0;
        if (k < 0) k = 0;
        if (k > 11) k = 11;
        buf[0] = T_LABEL;
        buf[1] = (uint8_t)k;
        for (int i = 0; i < k; i++) wr16(buf + 2 + 2 * i, bad_char(u[i]) ? '_' : u[i]);
        buf[32] = T_BITMAP;
        wr32(buf + 32 + 20, 2);
        wr64(buf + 32 + 24, bm_bytes);
        buf[64] = T_UPCASE;
        wr32(buf + 64 + 4, sum);
        wr32(buf + 64 + 20, 2 + bm_cl);
        wr64(buf + 64 + 24, UPCASE_BYTES);
    }
    lba = base + heap + ((uint64_t)(root - 2) << cshift);
    for (uint32_t s = 0; s < spc; s += n) {
        n = spc - s < RUN_MAX ? spc - s : RUN_MAX;
        W(lba + s, n);
        if (!s) memset(buf, 0, 128);
    }
    // the boot region (section 3): boot sector, 8 extended boot sectors, OEM
    // parameters and a reserved sector (zeros), the checksum sector
    memset(buf, 0, 12 * SEC);
    {
        uint8_t *b = buf;
        uint32_t t = io->now ? io->now() : 0;
        b[0] = 0xEB; b[1] = 0x76; b[2] = 0x90;
        memcpy(b + 3, "EXFAT   ", 8);
        wr64(b + 64, part_lba);
        wr64(b + 72, part_sectors);
        wr32(b + 80, (uint32_t)fat_off);
        wr32(b + 84, (uint32_t)fat_len);
        wr32(b + 88, (uint32_t)heap);
        wr32(b + 92, (uint32_t)nclus);
        wr32(b + 96, root);
        wr32(b + 100, (t * 2654435761u) ^ (uint32_t)((part_lba * 0x9E3779B97F4A7C15ull) >> 32) ^ (uint32_t)part_sectors);
        wr16(b + 104, 0x0100);
        b[108] = 9;
        b[109] = (uint8_t)cshift;
        b[110] = 1;
        b[111] = 0x80;
        b[112] = (uint8_t)((uint64_t)used * 100 / nclus);
        memset(b + 120, 0xF4, 390);     // no boot code: halt (section 3.1.19)
        b[510] = 0x55; b[511] = 0xAA;
        for (int s = 1; s <= 8; s++) { b[s * SEC + 510] = 0x55; b[s * SEC + 511] = 0xAA; }
        uint32_t bsum = boot_sum(b);
        for (int i = 0; i < 128; i++) wr32(b + 11 * SEC + i * 4, bsum);
    }
    W(base + 12, 12);
    W(base, 12);
    if (io->flush && io->flush(io->dev) < 0) goto done;
    rc = 0;
    kprintf("[exfat] formatted LBA %lu: %lu sectors, %lu clusters of %u B\n", (unsigned long)part_lba,
            (unsigned long)part_sectors, (unsigned long)nclus, cb);
done:
#undef W
    kfree(buf);
    return rc;
}
