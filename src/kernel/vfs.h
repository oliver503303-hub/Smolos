// SmolOS — virtual file system (v5.0): paths, one volume ("C:"), open
// file handles. Backed by fat32.c on the disk's first partition, or by
// ramfs.c when there is no disk (CD boot, plain QEMU without -drive).
#ifndef SMOLOS_VFS_H
#define SMOLOS_VFS_H
#include <stdint.h>

// open flags (same values as the user ABI in smolos/abi.h)
#define VFS_O_RDONLY    0x0000
#define VFS_O_WRONLY    0x0001
#define VFS_O_RDWR      0x0002
#define VFS_O_CREAT     0x0040
#define VFS_O_EXCL      0x0080
#define VFS_O_TRUNC     0x0200
#define VFS_O_APPEND    0x0400
#define VFS_O_DIRECTORY 0x10000

#define VFS_SEEK_SET 0
#define VFS_SEEK_CUR 1
#define VFS_SEEK_END 2

#define VFS_PATH_MAX 260
#define VFS_MAX_FILE 0xFFFFFFFFull     // the largest file (FAT32); seeks past it are refused
#define VFS_NAME_MAX 255

// errors (negative returns), same numbers as the libc errno
#define VFS_EPERM    1
#define VFS_ENOENT   2
#define VFS_EIO      5
#define VFS_EBADF    9
#define VFS_ENOMEM  12
#define VFS_EACCES  13          // v5.4: access is denied (acc.c); before, "in use"
#define VFS_EBUSY   16          // v5.4: the file is open (unlink / rename)
#define VFS_EEXIST  17
#define VFS_ENOTDIR 20
#define VFS_EISDIR  21
#define VFS_EINVAL  22
#define VFS_EMFILE  24
#define VFS_ENOSPC  28
#define VFS_EXDEV   18          // v5.7: a rename between two volumes (a move is a copy there)
#define VFS_ENOTEMPTY 39
#define VFS_ENAMETOOLONG 36

typedef struct {
    uint64_t size;
    uint32_t mtime;
    uint8_t  is_dir;
    uint8_t  readonly;
} vfs_stat_t;

typedef struct {
    char     name[256];
    uint64_t size;
    uint32_t mtime;
    uint8_t  is_dir;
} vfs_dirent_t;

void    vfs_init(void);                         // mount the disk volume or fall back to ramfs
int     vfs_uses_disk(void);
const char *vfs_volume_name(void);              // "FAT32 on IDE disk" / "ramfs"
void     vfs_quiesce(void);           // v5.5: shutdown: no file operation after this
void     vfs_partition(uint32_t *lba, uint32_t *len);          // v5.5: C:'s place on the disk (0 = none)
int      vfs_remake_volume(uint32_t lba, uint32_t len);        // v5.5: format C: over [lba, lba+len) and mount it
int      vfs_set_mtime(const char *canon, uint32_t unix_time);  // v5.5
int      vfs_freeze(void);            // v5.5: guest agent: no file operation until vfs_thaw(); 1 = frozen now
int      vfs_thaw(void);              //       1 = it was frozen
int      vfs_frozen(void);
uint64_t vfs_total_bytes(void);
uint64_t vfs_free_bytes(void);

// Turn a user path (absolute "C:\a\b", "\a", "/a", or relative to cwd,
// with "." and "..") into the canonical internal form "/a/b". Returns
// 0 or -VFS_E*.
int     vfs_normalize(const char *cwd, const char *path, char *out, int cap);
// Canonical internal path -> user-visible "C:\a\b".
void    vfs_display(const char *canon, char *out, int cap);

// Handles are global; a process's fd table maps onto them (proc.c).
int     vfs_open(const char *canon, int flags);            // handle or -errno
int     vfs_close(int h);
int64_t vfs_read(int h, void *buf, uint64_t n);
int64_t vfs_write(int h, const void *buf, uint64_t n);
int64_t vfs_lseek(int h, int64_t off, int whence);
int     vfs_fstat(int h, vfs_stat_t *st);
int     vfs_ftruncate(int h, uint64_t size);
int     vfs_dup(int h);                                    // one more reference

int     vfs_stat(const char *canon, vfs_stat_t *st);
int     vfs_mkdir(const char *canon);
int     vfs_rmdir(const char *canon);
int     vfs_unlink(const char *canon);
int     vfs_rename(const char *from, const char *to);
int     vfs_readdir(const char *canon, uint32_t index, vfs_dirent_t *out);   // 0 entry, 1 end, -errno

// Whole-file helpers for kernel callers (path in either form).
int64_t vfs_read_file(const char *path, void *buf, uint64_t cap);            // bytes or -errno
int     vfs_write_file(const char *path, const void *buf, uint64_t n);       // create/truncate; 0 or -errno
int     vfs_mkdir_p(const char *path);

const char *vfs_strerror(int err);

#ifdef SERVER_BUILD
#include "fat32.h"
int vfs_swap_prepare(uint64_t bytes, fat_extent_t *ext, int max, int *n);   // v5.6 Phase 6 (srv_swap.c)
int vfs_swap_remove(void);
int vfs_prealloc_new(const char *canon, uint64_t bytes, fat_extent_t *ext, int max, int *n);   // VM Station's new disks (srv_vm.c)
int vfs_vm_disk(const char *canon, int on, fat_extent_t *ext, int max, int *n);            // a running VM's disk: its runs, pinned
int vfs_remake_volume_fs(uint32_t lba, uint32_t len, int fs);   // v5.7: C: formatted as FAT32 (1) or exFAT (2) and mounted (grow, convert, Setup)
void vfs_sync(void);                          // v5.7: the RAM cache's writes to the disk, every volume marked clean (Setup)
#endif
#endif
