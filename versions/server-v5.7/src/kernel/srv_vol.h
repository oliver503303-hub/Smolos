// SmolOS Server — volumes (v5.7): C: and the drives an Administrator
// added, each FAT32 or exFAT, on any disk (srv_bdev.c). vfs.c calls these
// under its lock with canonical paths ("/a/b"): a path under
// /Volumes/<name> is on that volume, everything else is on C:.
#ifndef SMOLOS_SRV_VOL_H
#define SMOLOS_SRV_VOL_H
#include <stdint.h>
#include "vfs.h"
#include "fat32.h"
#include "exfat.h"

enum { FS_NONE = 0, FS_FAT32 = 1, FS_EXFAT = 2 };
#define VOL_MAX   8                  // C: and up to 7 more
#define VOL_NAME  24

// an open file or folder, on some volume
typedef struct {
    int vol;                         // 0 = C:
    union { fat_ent_t f; exfat_ent_t x; } u;
} vent_t;
typedef struct { uint64_t lba; uint32_t sectors; } vext_t;

// ---- mounting (vfs_init; the volume command, under vfs.c's lock)
int  vol_mount_c(void);                       // C: from the system disk's first partition: 0, or -1
int  vol_c_fs(void);                          // FS_FAT32 / FS_EXFAT / FS_NONE
void vol_mount_others(void);                  // every other disk's volume, at boot
int  vol_c_partition(uint32_t *lba, uint32_t *len);
int  vol_remake_c(uint32_t lba, uint32_t len, int fs);   // C: formatted again over [lba, lba+len) and mounted (grow, convert)
void vol_put_away_all(void);                  // clean shutdown: every volume's "clean" mark

// ---- the file calls (vfs.c), each on the volume its path or entry is on.
// Return values as fat32.h's; vol_rename: -3 = on two volumes.
int      vol_lookup(const char *canon, vent_t *out);
int      vol_readdir(const char *canon, uint32_t index, vfs_dirent_t *out);
int      vol_create(const char *canon, int is_dir, vent_t *out);
int      vol_unlink(const char *canon);
int      vol_rename(const char *from, const char *to);
int64_t  vol_read(vent_t *e, uint64_t off, void *buf, uint32_t n);
int64_t  vol_write(vent_t *e, uint64_t off, const void *buf, uint32_t n);
int      vol_truncate(vent_t *e, uint64_t size);
int      vol_set_mtime(const char *canon, uint32_t unix_time);
uint64_t vol_total_bytes(const char *canon);  // of the volume that path is on
uint64_t vol_free_bytes(const char *canon);
// what vfs.c asks of an entry
uint64_t vol_size(const vent_t *e);
uint32_t vol_mtime(const vent_t *e);
int      vol_is_dir(const vent_t *e);
int      vol_readonly(const vent_t *e);
int      vol_same_file(const vent_t *a, const vent_t *b);
void     vol_follow(vent_t *dst, const vent_t *src);   // dst is another handle on src's file: its size and clusters
uint64_t vol_max_file(const vent_t *e);       // the largest file there (FAT32: 4 GiB - 1)
int      vol_is_mount(const char *canon);     // "/Volumes" or "/Volumes/<a volume>": not to be made, removed or renamed
// the swap file and VM Station's disks (their clusters taken, not written; their runs)
int      vol_prealloc(vent_t *e, uint64_t bytes);
int      vol_extents(vent_t *e, vext_t *out, int max);
struct bdev *vol_disk(const vent_t *e);       // the disk a file's runs are on

// ---- Storage Manager (`volume ...`, srv_vol.c; takes vfs.c's lock itself)
struct cmd_ctx;
void vol_cmd(struct cmd_ctx *c, int argc, char **argv);

#endif
