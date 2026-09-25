// SmolOS Server — exFAT driver interface (srv_exfat.c).
//
// exFAT is the file system of C: on new installs and of the drives an
// Administrator adds (the owner, 2026-09-25: "make it exfat"): files far
// bigger than FAT32's 4 GiB (virtual machines' disks, Docker's data), and
// readable by Windows, macOS and Linux. Written from Microsoft's published
// specification ("exFAT file system specification", 2019).
//
// The driver is pure: every disk access goes through the callbacks in
// exfat_io_t, so the same file builds in the kernel (over the disk cache
// and the block devices) and on Linux for tests (tools/test_exfat.c, over
// a disk in memory). Nothing here locks: the caller (vfs.c) serialises
// every call on a volume, as with fat32.c.
//
// Paths are "/a/b" relative to the volume's root, in UTF-8; names are
// compared without regard to case through the volume's own up-case table.
#ifndef SMOLOS_EXFAT_H
#define SMOLOS_EXFAT_H
#include <stdint.h>

// ---- the disk under a volume (512-byte sectors, LBAs from the disk's start)
enum { EXFAT_DATA = 0, EXFAT_META = 1 };     // what a write carries
typedef struct {
    void *dev;
    int  (*read)(void *dev, uint64_t lba, uint32_t count, void *buf);                  // 0, or -1
    // kind: EXFAT_DATA for the bytes of files, EXFAT_META for everything
    // else (boot region, FAT, allocation bitmap, up-case table, folders).
    // A write-back cache writes a round's data before its metadata, so a
    // folder entry never reaches the disk before the data it describes.
    int  (*write)(void *dev, uint64_t lba, uint32_t count, const void *buf, int kind); // 0, or -1
    int  (*flush)(void *dev);                // everything written so far is on the medium: 0, or -1
    uint32_t (*now)(void);                   // the time, unix seconds (UTC)
} exfat_io_t;

typedef struct exfat_vol exfat_vol_t;       // one mounted volume (exfat_mount allocates it)

// A file or folder, as vfs.c keeps it in an open handle.
typedef struct {
    uint32_t first;         // first cluster (0: no clusters yet)
    uint64_t size;          // DataLength (a folder: its clusters' bytes)
    uint64_t valid;         // ValidDataLength: bytes past it read as zeros
    uint8_t  nofat;         // NoFatChain: its clusters are first, first+1, ... (no FAT chain)
    uint8_t  is_root;
    uint16_t attr;          // FileAttributes (0x10 folder, 0x01 read-only)
    uint32_t mtime;         // unix seconds (UTC)
    // where its directory entry set is (for writing it back)
    uint32_t dir_first;     // the folder's first cluster
    uint8_t  dir_nofat;     // (that folder's NoFatChain)
    uint64_t dir_size;      //  and its size in bytes
    uint32_t slot;          // the File entry's index (32-byte units) in that folder
    uint8_t  nsec;          // SecondaryCount of the set
    // a cursor, so sequential reads and writes do not walk the chain again
    uint32_t cur_clus, cur_idx;
} exfat_ent_t;

typedef struct {
    char     name[256];     // UTF-8 (at most 255 UTF-16 units on the disk)
    uint64_t size;
    uint32_t mtime;
    uint8_t  is_dir;
    uint16_t attr;
} exfat_dirent_t;

typedef struct { uint64_t lba; uint32_t sectors; } exfat_extent_t;

// 1 if this boot sector is exFAT's ("EXFAT   " at byte 3, and sane numbers)
int  exfat_probe(const uint8_t sector0[512]);

// Mount the volume at [part_lba, part_lba + part_sectors). 0 and *out, or -1
// (the reason in the kernel log). The boot region's checksum, the FAT, the
// allocation bitmap and the up-case table (with its checksum) are checked.
// *was_dirty: the volume was not put away cleanly (VolumeDirty set): the
// caller runs exfat_check(v, 1, ...) before using it.
int  exfat_mount(const exfat_io_t *io, uint64_t part_lba, uint64_t part_sectors, exfat_vol_t **out, int *was_dirty);
void exfat_unmount(exfat_vol_t *v);          // frees v (exfat_put_away first for a clean volume)

// Format [part_lba, part_lba + part_sectors) (label: up to 11 characters).
// Cluster size by volume size; the recommended up-case table; the boot
// region and its backup with their checksums. 0, or -1.
int  exfat_mkfs(const exfat_io_t *io, uint64_t part_lba, uint64_t part_sectors, const char *label);

// The same calls as fat32.c's (fat32.h), on one volume:
int  exfat_lookup(exfat_vol_t *v, const char *path, exfat_ent_t *out);                        // 0, or -1
int  exfat_readdir(exfat_vol_t *v, const char *path, uint32_t index, exfat_dirent_t *out);    // 0 entry, 1 end, -1 error
int  exfat_create(exfat_vol_t *v, const char *path, int is_dir, exfat_ent_t *out);            // 0 made, 1 existed (same kind), -1
int  exfat_unlink(exfat_vol_t *v, const char *path);                                          // 0; -2 folder not empty; -1
int  exfat_rename(exfat_vol_t *v, const char *from, const char *to);                          // 0, or -1 (also: to exists)
int64_t exfat_read(exfat_vol_t *v, exfat_ent_t *e, uint64_t off, void *buf, uint32_t n);      // bytes, or -1
int64_t exfat_write(exfat_vol_t *v, exfat_ent_t *e, uint64_t off, const void *buf, uint32_t n); // bytes, or -1 (a short count: disk full)
int  exfat_truncate(exfat_vol_t *v, exfat_ent_t *e, uint64_t size);                           // shorter or longer (zeros); 0, or -1
int  exfat_sync_mtime(exfat_vol_t *v, exfat_ent_t *e);                                         // write e->mtime to its entry
int  exfat_set_mtime(exfat_vol_t *v, const char *path, uint32_t unix_time);
uint64_t exfat_total_bytes(exfat_vol_t *v);
uint64_t exfat_free_bytes(exfat_vol_t *v);
uint32_t exfat_cluster_bytes(exfat_vol_t *v);
const char *exfat_label(exfat_vol_t *v);
int  exfat_set_label(exfat_vol_t *v, const char *label);                                      // 0, or -1

// Clusters for a new, empty file, `bytes` long, in one contiguous run when
// the volume has one (NoFatChain), else in as few runs as it can. The
// clusters are not written: the caller writes every byte itself (the swap
// file, virtual machines' disks). Size and ValidDataLength become `bytes`.
int  exfat_prealloc(exfat_vol_t *v, exfat_ent_t *e, uint64_t bytes);
// A file's runs of disk sectors, in order, covering its size: how many, or
// -1 (more than max).
int  exfat_extents(exfat_vol_t *v, exfat_ent_t *e, exfat_extent_t *out, int max);

// Clean shutdown: every change written, VolumeDirty cleared, PercentInUse
// set, then io->flush. (The first change after a mount sets VolumeDirty and
// flushes before anything else is written.)
int  exfat_put_away(exfat_vol_t *v);
// The write-back cache tells the driver that everything written before is
// now on the medium: clusters freed before this may be given out again.
// (Until then a freed cluster is not reused, so a crash can never leave an
// old file pointing at another file's new data.)
void exfat_synced(exfat_vol_t *v);

// Walk the whole volume: every entry set's checksum and names, every
// file's clusters (in range, not shared with another file, FAT chains
// without loops). repair: the allocation bitmap is made again from what
// the files use (clusters marked used but not used are freed; used but
// not marked, marked), broken entry sets are removed, files whose
// clusters are bad are cut at the first bad cluster. A short report in
// `report` (plain English, one line per kind of problem). 0 = clean,
// 1 = problems found (repaired if asked), -1 = could not read the volume.
int  exfat_check(exfat_vol_t *v, int repair, char *report, int cap);

#endif
