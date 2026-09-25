// SmolOS Server v5.6 Phase 6: the disk cache (bcache.h).
//
// A copy in RAM of the disk blocks the FAT code (fat32.c) read or wrote
// lately, so that reading them again does not wait for the disk. It sits
// between fat32.c and the IDE driver (ata.c) and is write-through: a write
// goes to the disk (with its flush) exactly as it would without the cache,
// and only then into the cache. So the disk never lags behind the cache: a
// power cut loses nothing the cache held, and giving the cache's memory
// back is only forgetting (no disk I/O at all).
//
// A block is 4 KiB: 8 sectors aligned on the disk's sector numbers (block
// b holds sectors 8b..8b+7), kept in one frame of memory, with a bit per
// sector that says which of the 8 it holds. A read that misses reads
// whole blocks (up to 16, 64 KiB, in one command), so the next sectors of
// a file are usually there already when they are asked for.
//
// Memory: the cache takes a frame only while more than "the floor" of
// memory is free (mem.c sets it from the machine's size), and an
// allocation that finds less than that free first takes memory back from
// the cache (mem.c calls bcache_shrink before it takes its own lock). The
// blocks unused the longest go first: a clock hand passes over them, and a
// block used since the hand last passed gets another round.
//
// Locking: one spinlock, a leaf. Nothing is called under it but memcpy;
// frames are given back after it is released, and new descriptors are
// allocated before it is taken. bcache_read and bcache_write are called by
// fat32.c only, always under vlock (vfs.c): one runs at a time, and the
// bounce buffer is theirs. Writes that do not come through here (setup,
// update, grow, swap) go through ata.c, which calls bcache_forget; a read
// that began before such a write does not put what it read into the cache
// (the generation number).
//
// v5.7: several disks (srv_bdev.c). A block's key is its disk's number in
// the table and its block number: ((uint64_t)disk << 56) | block. The FAT
// code's calls (bcache_read/bcache_write) are on the system disk; the
// volume layer calls bcache_read_dev/bcache_write_dev with a disk.
#include "kernel.h"
#include "spinlock.h"
#include "bcache.h"
#include "srv_bdev.h"

#define BSECS      8                        // sectors a block
#define RUN_MAX    16                       // blocks a miss reads in one command (128 sectors)
#define CHUNK      256                      // descriptors allocated at a time
#define MAX_BLOCKS 262144u                  // 1 GiB of cache at most
#define SCAN_MAX   1024                     // descriptors the clock hand passes under the lock at a time
#define NIL        0xFFFFFFFFu

typedef struct {
    uint64_t pa;                            // the block's frame
    uint64_t key;                           // (its disk << 56) | its first sector / 8
    uint32_t next;                          // the hash chain, or the free list
    uint8_t  valid;                         // bit i: sector 8*blk+i is held
    uint8_t  ref;                           // used since the clock hand passed
    uint8_t  used;
} bdesc_t;

static spinlock_t g_lock = SPINLOCK_INIT("bcache");
static bdesc_t  *g_chunk[MAX_BLOCKS / CHUNK];
static uint32_t  g_ndesc;                   // descriptors made (a multiple of CHUNK)
static uint32_t  g_free = NIL, g_nfree;     // the unused ones
static uint32_t *g_bucket;                  // hash chains' heads
static uint32_t  g_shift;                   // 32 - log2(buckets)
static uint32_t  g_hand;                    // the clock hand
static volatile int g_on;
static volatile uint64_t g_blocks;          // frames held
static uint64_t  g_max;                     // at most this many
static uint64_t  g_gen;                     // bumped by every write and every forget
static uint64_t  g_hit_secs, g_miss_secs, g_disk_reads, g_evictions, g_forgets;
static uint8_t  *g_bounce;                  // RUN_MAX blocks (fat32.c's calls, under vlock)

static bdesc_t *D(uint32_t i) { return &g_chunk[i / CHUNK][i % CHUNK]; }
static uint32_t hash(uint64_t key) { return (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> (32 + g_shift)); }
#define KEY(dev, blk) (((uint64_t)(dev) << 56) | (uint64_t)(blk))

// under the lock
static uint32_t lookup(uint64_t key) {
    for (uint32_t i = g_bucket[hash(key)]; i != NIL; i = D(i)->next)
        if (D(i)->key == key) return i;
    return NIL;
}
// under the lock: out of its chain, onto the free list; its frame is the caller's
static uint64_t unlink_blk(uint32_t i) {
    bdesc_t *d = D(i);
    uint32_t *pp = &g_bucket[hash(d->key)];
    while (*pp != i) pp = &D(*pp)->next;
    *pp = d->next;
    d->used = 0;
    d->next = g_free; g_free = i; g_nfree++;
    g_blocks--;
    return d->pa;
}
// under the lock: the next block the clock hand finds unused since it last
// passed (force: any block; low: only a block in the low zone); NIL after
// SCAN_MAX descriptors without one
static uint32_t victim(int force, int low) {
    for (uint32_t n = 0; n < SCAN_MAX && g_ndesc; n++) {
        uint32_t i = g_hand;
        g_hand = g_hand + 1 >= g_ndesc ? 0 : g_hand + 1;
        bdesc_t *d = D(i);
        if (!d->used || (low && d->pa >= PMM_LOW_LIMIT)) continue;
        if (d->ref && !force) { d->ref = 0; continue; }
        return i;
    }
    return NIL;
}

void bcache_init(void) {
    if (!bdev_count()) return;
    uint64_t t = pmm_total_frames();
    g_max = t / 2 < MAX_BLOCKS ? t / 2 : MAX_BLOCKS;
    uint32_t nb = 256, bits = 8;
    while (nb < g_max / 4 && nb < (1u << 16)) { nb <<= 1; bits++; }
    g_bucket = (uint32_t *)kmalloc(sizeof(uint32_t) * nb);
    uint64_t bpa = pmm_alloc_contig(RUN_MAX);           // (low zone: identity mapped)
    if (!g_bucket || !bpa) {
        kprintf("[cache] no memory for the disk cache: it stays off\n");
        if (g_bucket) kfree(g_bucket);
        g_bucket = 0;
        return;
    }
    g_bounce = (uint8_t *)(uintptr_t)bpa;
    for (uint32_t i = 0; i < nb; i++) g_bucket[i] = NIL;
    g_shift = 32 - bits;
    g_on = 1;
    kprintf("[cache] disk cache on: up to %lu MiB, only while more than %lu MiB of memory is free\n",
            (unsigned long)(g_max >> 8), (unsigned long)(pmm_cache_floor() >> 8));
}

// C:\system\memory.cfg (mem.c): on or off, and at most so many frames (0: the default)
void bcache_set_limit(int on, uint64_t max_frames) {
    if (!g_bucket) return;
    uint64_t t = pmm_total_frames();
    uint64_t def = t / 2 < MAX_BLOCKS ? t / 2 : MAX_BLOCKS;
    g_max = max_frames && max_frames < def ? max_frames : def;
    if (!on) { g_on = 0; bcache_drop_all(); }
    else g_on = 1;
    if (g_blocks > g_max) bcache_shrink(g_blocks - g_max);
}

uint64_t bcache_frames(void) { return g_blocks; }

// a new descriptor ready (before the lock is taken: kmalloc may itself
// have to take memory back from the cache)
static void desc_reserve(void) {
    if (g_nfree || g_ndesc >= MAX_BLOCKS) return;
    bdesc_t *c = (bdesc_t *)kmalloc(sizeof(bdesc_t) * CHUNK);
    if (!c) return;
    uint64_t fl = spin_lock_irqsave(&g_lock);
    if (g_nfree || g_ndesc >= MAX_BLOCKS) { spin_unlock_irqrestore(&g_lock, fl); kfree(c); return; }
    uint32_t base = g_ndesc;
    g_chunk[base / CHUNK] = c;
    for (uint32_t k = CHUNK; k-- > 0; ) { c[k].used = 0; c[k].next = g_free; g_free = base + k; }
    g_nfree += CHUNK;
    g_ndesc += CHUNK;
    spin_unlock_irqrestore(&g_lock, fl);
}

// a frame for a new block: a free one while there is memory to spare, else
// the oldest block's
static uint64_t frame_get(void) {
    if (g_blocks < g_max) {
        uint64_t pa = pmm_alloc_frame_cache();
        if (pa) return pa;
    }
    uint64_t pa = 0;
    uint64_t fl = spin_lock_irqsave(&g_lock);
    for (int tries = 0; tries < 3 && !pa; tries++) {
        uint32_t i = victim(0, 0);
        if (i != NIL) { pa = unlink_blk(i); g_evictions++; }
    }
    spin_unlock_irqrestore(&g_lock, fl);
    return pa;
}

// sectors [first, first+cnt) of block blk (cnt*512 bytes at src) into the
// cache. gen0: the generation when src was read from the disk or written
// to it; a write or forget since then: not put (it may be older than the
// disk now).
static void put(uint64_t key, uint32_t first, uint32_t cnt, const uint8_t *src, uint64_t gen0) {
    uint8_t mask = (uint8_t)(((1u << cnt) - 1) << first);
    uint64_t fl = spin_lock_irqsave(&g_lock);
    if (g_gen != gen0 || !g_on) { spin_unlock_irqrestore(&g_lock, fl); return; }
    uint32_t i = lookup(key);
    if (i != NIL) {
        bdesc_t *d = D(i);
        memcpy((uint8_t *)pmm_p2v(d->pa) + first * 512, src, cnt * 512);
        d->valid |= mask;
        d->ref = 1;
        spin_unlock_irqrestore(&g_lock, fl);
        return;
    }
    spin_unlock_irqrestore(&g_lock, fl);
    desc_reserve();
    uint64_t pa = frame_get();
    if (!pa) return;
    memcpy((uint8_t *)pmm_p2v(pa) + first * 512, src, cnt * 512);
    fl = spin_lock_irqsave(&g_lock);
    if (g_gen == gen0 && g_on && g_free != NIL && lookup(key) == NIL) {
        uint32_t k = g_free;
        bdesc_t *d = D(k);
        g_free = d->next; g_nfree--;
        d->pa = pa; d->key = key; d->valid = mask; d->ref = 1; d->used = 1;
        uint32_t h = hash(key);
        d->next = g_bucket[h]; g_bucket[h] = k;
        g_blocks++;
        pa = 0;
    }
    spin_unlock_irqrestore(&g_lock, fl);
    if (pa) pmm_free_frame(pa);
}

// sectors [first, first+cnt) of block blk into out, if the cache has them all
static int hit(uint64_t key, uint32_t first, uint32_t cnt, uint8_t *out) {
    uint8_t mask = (uint8_t)(((1u << cnt) - 1) << first);
    uint64_t fl = spin_lock_irqsave(&g_lock);
    uint32_t i = lookup(key);
    int ok = i != NIL && (D(i)->valid & mask) == mask;
    if (ok) {
        memcpy(out, (uint8_t *)pmm_p2v(D(i)->pa) + first * 512, cnt * 512);
        D(i)->ref = 1;
        g_hit_secs += cnt;
    }
    spin_unlock_irqrestore(&g_lock, fl);
    return ok;
}

// the cache has every sector of block blk of disk dev that [lba, lba+count) covers
static int has(int dev, uint64_t blk, uint64_t lba, uint32_t count) {
    uint64_t a = blk * BSECS > lba ? blk * BSECS : lba;
    uint64_t b = blk * BSECS + BSECS < lba + count ? blk * BSECS + BSECS : lba + count;
    uint8_t mask = (uint8_t)(((1u << (b - a)) - 1) << (a - blk * BSECS));
    uint64_t fl = spin_lock_irqsave(&g_lock);
    uint32_t i = lookup(KEY(dev, blk));
    int ok = i != NIL && (D(i)->valid & mask) == mask;
    spin_unlock_irqrestore(&g_lock, fl);
    return ok;
}

int bcache_read_dev(bdev_t *d, uint64_t lba, uint32_t count, void *buf) {
    if (!d || d->kind != BDEV_DISK) return -1;
    if (!g_on || !buf || count == 0 || count > ATA_MAX_SECTORS) return bdev_read(d, lba, count, buf);
    uint8_t *out = (uint8_t *)buf;
    uint64_t total = d->sectors;
    if (lba >= total || count > total - lba) return -1;
    for (uint32_t s = 0; s < count; ) {
        uint64_t l = lba + s, blk = l / BSECS;
        uint32_t first = (uint32_t)(l % BSECS);
        uint32_t cnt = BSECS - first < count - s ? BSECS - first : count - s;
        if (hit(KEY(d->id, blk), first, cnt, out + (uint64_t)s * 512)) { s += cnt; continue; }
        // a miss: this block and the following ones the request still
        // needs that are not all there, whole, in one command
        uint64_t last = (lba + count - 1) / BSECS;
        uint32_t nb = 1;
        while (blk + nb <= last && nb < RUN_MAX && !has(d->id, blk + nb, lba, count)) nb++;
        uint64_t start = blk * BSECS;
        uint32_t secs = nb * BSECS;
        if (start + secs > total) secs = (uint32_t)(total - start);
        uint64_t fl = spin_lock_irqsave(&g_lock);
        uint64_t gen0 = g_gen;
        spin_unlock_irqrestore(&g_lock, fl);
        if (bdev_read(d, start, secs, g_bounce) != (int)secs) return -1;
        uint64_t upto = lba + count < start + secs ? lba + count : start + secs;
        memcpy(out + (uint64_t)s * 512, g_bounce + (l - start) * 512, (upto - l) * 512);
        fl = spin_lock_irqsave(&g_lock);
        g_miss_secs += upto - l;
        g_disk_reads++;
        spin_unlock_irqrestore(&g_lock, fl);
        for (uint32_t k = 0; k * BSECS < secs; k++) {
            uint32_t n8 = secs - k * BSECS < BSECS ? secs - k * BSECS : BSECS;
            put(KEY(d->id, blk + k), 0, n8, g_bounce + (uint64_t)k * BSECS * 512, gen0);
        }
        s = (uint32_t)(upto - lba);
    }
    return (int)count;
}

int bcache_write_dev(bdev_t *d, uint64_t lba, uint32_t count, const void *buf) {
    if (!d || d->kind != BDEV_DISK) return -1;
    if (!g_on || !buf || count == 0 || count > ATA_MAX_SECTORS) return bdev_write(d, lba, count, buf, 1);
    int r = bdev_write_keep(d, lba, count, buf, 1);         // to the disk first, with its flush
    const uint8_t *in = (const uint8_t *)buf;
    uint64_t b0 = lba / BSECS, b1 = (lba + count - 1) / BSECS;
    uint32_t absent = 0;                        // (at most 17 blocks: bit k = block b0+k)
    uint64_t pas[RUN_MAX + 2];
    int np = 0;
    uint64_t fl = spin_lock_irqsave(&g_lock);
    g_gen++;
    uint64_t gen0 = g_gen;
    for (uint64_t b = b0; b <= b1; b++) {
        uint32_t i = lookup(KEY(d->id, b));
        if (r != (int)count) {                  // what the disk holds now is not known: forget it
            if (i != NIL) { pas[np++] = unlink_blk(i); g_forgets++; }
            continue;
        }
        uint64_t a = b * BSECS > lba ? b * BSECS : lba;
        uint64_t e = b * BSECS + BSECS < lba + count ? b * BSECS + BSECS : lba + count;
        if (i == NIL) { absent |= 1u << (b - b0); continue; }
        bdesc_t *dd = D(i);
        memcpy((uint8_t *)pmm_p2v(dd->pa) + (a - b * BSECS) * 512, in + (a - lba) * 512, (e - a) * 512);
        dd->valid |= (uint8_t)(((1u << (e - a)) - 1) << (a - b * BSECS));
    }
    spin_unlock_irqrestore(&g_lock, fl);
    for (int k = 0; k < np; k++) pmm_free_frame(pas[k]);
    if (r != (int)count) return r;
    // the blocks the cache did not have: put in too (a file just uploaded
    // is often read soon: a download, a copy)
    for (uint64_t b = b0; b <= b1; b++) {
        if (!(absent & (1u << (b - b0)))) continue;
        uint64_t a = b * BSECS > lba ? b * BSECS : lba;
        uint64_t e = b * BSECS + BSECS < lba + count ? b * BSECS + BSECS : lba + count;
        put(KEY(d->id, b), (uint32_t)(a - b * BSECS), (uint32_t)(e - a), in + (a - lba) * 512, gen0);
    }
    return r;
}

void bcache_forget_dev(int dev, uint64_t lba, uint64_t count) {
    if (!g_bucket || count == 0 || dev < 0) return;
    uint64_t b0 = lba / BSECS, b1 = (lba + count - 1) / BSECS;
    for (uint64_t b = b0; ; ) {
        uint64_t pas[32];
        int np = 0;
        uint64_t fl = spin_lock_irqsave(&g_lock);
        g_gen++;
        for (; b <= b1 && np < 32; b++) {
            uint32_t i = lookup(KEY(dev, b));
            if (i != NIL) { pas[np++] = unlink_blk(i); g_forgets++; }
        }
        spin_unlock_irqrestore(&g_lock, fl);
        for (int k = 0; k < np; k++) pmm_free_frame(pas[k]);
        if (b > b1) break;
    }
}

// the FAT code's calls and the older forgets: on the system disk
int bcache_read(uint32_t lba, uint32_t count, void *buf) { return bcache_read_dev(bdev_system(), lba, count, buf); }
int bcache_write(uint32_t lba, uint32_t count, const void *buf) { return bcache_write_dev(bdev_system(), lba, count, buf); }
void bcache_forget(uint32_t lba, uint32_t count) { bdev_t *d = bdev_system(); if (d) bcache_forget_dev(d->id, lba, count); }

// up to n frames back (the oldest blocks); force: whatever their age; low:
// frames of the low zone only. The lock is held for at most 32 blocks at a
// time; the clock hand goes round the descriptors twice at most.
static uint64_t shrink(uint64_t n, int force, int low) {
    uint64_t done = 0, misses = 0, limit = (uint64_t)g_ndesc / SCAN_MAX * 2 + 4;
    while (done < n && g_blocks && misses < limit) {
        uint64_t pas[32];
        int np = 0;
        uint64_t fl = spin_lock_irqsave(&g_lock);
        while (np < 32 && done + (uint64_t)np < n) {
            uint32_t i = victim(force, low);
            if (i == NIL) { misses++; break; }
            pas[np++] = unlink_blk(i);
            g_evictions++;
        }
        spin_unlock_irqrestore(&g_lock, fl);
        for (int k = 0; k < np; k++) pmm_free_frame(pas[k]);
        done += (uint64_t)np;
    }
    return done;
}

uint64_t bcache_shrink(uint64_t n) { return shrink(n, 0, 0); }
uint64_t bcache_shrink_low(uint64_t n) { return shrink(n, 1, 1); }

void bcache_drop_all(void) { shrink(g_blocks, 1, 0); }

void bcache_stats(bcache_stats_t *out) {
    uint64_t fl = spin_lock_irqsave(&g_lock);
    out->on = g_on && g_bucket;
    out->frames = g_blocks;
    out->max_frames = g_max;
    out->floor_frames = pmm_cache_floor();
    out->hit_secs = g_hit_secs;
    out->miss_secs = g_miss_secs;
    out->disk_reads = g_disk_reads;
    out->evictions = g_evictions;
    out->forgets = g_forgets;
    spin_unlock_irqrestore(&g_lock, fl);
}
