// SmolOS — FAT32 driver interface (used by vfs.c and Setup).
#ifndef SMOLOS_FAT32_H
#define SMOLOS_FAT32_H
#include <stdint.h>

typedef struct {
    uint32_t first;        // first cluster (0 = empty file)
    uint32_t size;
    uint8_t  attr;         // FAT attribute bits (0x10 = directory)
    uint8_t  is_root;
    uint32_t dir_first;    // directory holding the entry
    uint32_t slot;         // 32-byte slot of the main entry in that directory
    uint32_t mtime;        // unix seconds
    uint32_t cur_clus, cur_idx;   // chain cursor (cluster number, index)
} fat_ent_t;

typedef struct {
    char     name[256];
    uint32_t size;
    uint32_t mtime;
    uint8_t  is_dir;
    uint8_t  attr;
} fat_dirent_t;

int      fat_mount(uint32_t part_lba, uint32_t part_sectors);
void     fat_unmount(void);
int      fat_mounted(void);
int      fat_mkfs(uint32_t lba, uint32_t sectors, const char *label);
int      fat_lookup(const char *path, fat_ent_t *out);
int      fat_readdir(const char *path, uint32_t index, fat_dirent_t *out);   // 0 entry, 1 end, -1 error
int      fat_create(const char *path, int is_dir, fat_ent_t *out);           // 0 created, 1 existed (same kind), -1
int      fat_unlink(const char *path);                                       // -2 = directory not empty
int      fat_rename(const char *from, const char *to);
int64_t  fat_read(fat_ent_t *e, uint64_t off, void *buf, uint32_t n);
int64_t  fat_write(fat_ent_t *e, uint64_t off, const void *buf, uint32_t n);
int      fat_truncate(fat_ent_t *e, uint64_t size);
int      fat_sync_mtime(fat_ent_t *e);
int      fat_set_mtime(const char *path, uint32_t unix_time);                 // v5.5 (not in the Pi-hole build)
int      fat_put_away(void);                     // v5.5: a clean shutdown: FSInfo's free count, "clean" (not Pi-hole)
uint64_t fat_total_bytes(void);
uint64_t fat_free_bytes(void);
const char *fat_label(void);
uint32_t fat_cluster_bytes(void);
void     fat_cache_stats(uint32_t *hits, uint32_t *misses);
// v5.6 Phase 6 (Server Edition): the swap file's room
typedef struct { uint32_t lba, sectors; } fat_extent_t;
int      fat_prealloc(fat_ent_t *e, uint32_t bytes);                         // clusters for a new, empty file, not written
int      fat_extents(fat_ent_t *e, fat_extent_t *out, int max);              // its disk runs; how many, or -1
// v5.7 (Server Edition): several volumes. Each has a context (its place,
// its sector cache); the calls above act on the one fat_use() chose (0:
// C:'s, the first). vfs.c chooses under its lock.
#ifdef SERVER_BUILD
typedef struct fat_ctx fat_vol_t;
fat_vol_t *fat_vol_new(void *dev);          // a context for a volume on that disk (a bdev_t); 0: no memory
void       fat_vol_free(fat_vol_t *v);
void       fat_use(fat_vol_t *v);
fat_vol_t *fat_vol0(void);
#endif

#endif
