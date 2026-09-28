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
void bcache_drop_dev(int dev);              // forget every block of that disk (a volume mounted again)
// v5.7: write-back. BC_THROUGH: to the disk now, flushed (FAT32); BC_DATA /
// BC_META: into the cache, dirty, written by the flush task (exFAT's file
// data, then its structures). bcache_sync: every dirty block of that disk
// (-1: all) onto it now (the caller holds vfs.c's lock).
enum { BC_THROUGH = 0, BC_DATA = 1, BC_META = 2 };
int  bcache_write_kind(struct bdev *d, uint64_t lba, uint32_t count, const void *buf, int kind);
int  bcache_sync(int dev);
void bcache_set_writeback(int on);          // memory.cfg wcache=on|off
int  bcache_writeback(void);
void bcache_start_flusher(void);            // once the scheduler runs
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
    int      wb_on;                          // v5.7: write-back
    uint64_t dirty_secs, wb_secs, rounds, flushed_secs, flush_errors;
} bcache_stats_t;
void bcache_stats(bcache_stats_t *out);

#endif
