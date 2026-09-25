// SmolOS Server v5.6 Phase 6: the disk cache (bcache.c).
#ifndef BCACHE_H
#define BCACHE_H
#include <stdint.h>

void bcache_init(void);                     // after ata_init, before C: is mounted
// the FAT code's reads and writes (fat32.c, always under vlock): the same
// results as ata_read_sectors / ata_write_sectors
int  bcache_read(uint32_t lba, uint32_t count, void *buf);
int  bcache_write(uint32_t lba, uint32_t count, const void *buf);
// ata.c: a write that did not come through the cache (setup, update, grow,
// swap) makes the cache forget those sectors
void bcache_forget(uint32_t lba, uint32_t count);
// v5.7: several disks (srv_bdev.c); the calls above are on the system disk
struct bdev;
int  bcache_read_dev(struct bdev *d, uint64_t lba, uint32_t count, void *buf);
int  bcache_write_dev(struct bdev *d, uint64_t lba, uint32_t count, const void *buf);
void bcache_forget_dev(int dev, uint64_t lba, uint64_t count);
// mem.c: memory is short; give back up to n frames (no disk I/O). How many.
uint64_t bcache_shrink(uint64_t n);
uint64_t bcache_shrink_low(uint64_t n);    // (frames of the low zone only)
void bcache_drop_all(void);                 // forget everything (C: mounted again, `cache drop`)
void bcache_set_limit(int on, uint64_t max_frames);   // C:\system\memory.cfg
uint64_t bcache_frames(void);               // frames the cache holds now

typedef struct {
    int      on;
    uint64_t frames, max_frames, floor_frames;
    uint64_t hit_secs, miss_secs, disk_reads, evictions, forgets;
} bcache_stats_t;
void bcache_stats(bcache_stats_t *out);

#endif
