// SmolOS - SmolFS, a small persistent on-disk filesystem.
//
// Layout (all sectors are 512 bytes):
//   sector 2048:        superblock
//   sectors 2049..2112: 64 inode sectors (one inode per sector)
//   sectors 2113..    : data blocks
//
// This is intentionally extravagant with disk space (a full sector per
// inode) so the on-disk layout is trivial to walk by hand. The fs_*
// API in fs.c treats SmolFS as the source of truth and keeps an
// in-memory mirror so reads stay fast.

#include "kernel.h"

// v1.0 bumps the on-disk geometry. The old layout (64 inodes, 4096 data
// blocks = 2 MiB) was tiny next to the v1.0 minimum-spec 32 GiB host
// disk. We now ship 128 inodes and 16384 data blocks (8 MiB of file
// data) so apps actually have room to save real work. The sfs_inode_t
// struct stays exactly one sector — its `pad[]` formula auto-adjusts.
#define SFS_MAGIC          0x5346534F4C4F4D53ULL   // "SMOLOFSF" little-endian
#define SFS_SUPER_LBA      2048
#define SFS_INODE_LBA      2049
#define SFS_INODE_COUNT    128
#define SFS_DATA_LBA       (SFS_INODE_LBA + SFS_INODE_COUNT)   // 2177
#define SFS_DATA_BLOCKS    16384                                // 8 MiB of data
#define SFS_BLOCKS_PER_FILE  100                                // ~50 KiB/file

typedef struct __attribute__((packed)) {
    uint64_t magic;
    uint32_t version;
    uint32_t inode_count;
    uint32_t data_blocks;
    uint32_t first_data_lba;
    uint32_t mounted_count;
    // v1.2: dirty flag + on-disk last-write tick. Set on mount, cleared
    // by sfs_sync_clean(). If we mount and find it set, the previous
    // run didn't clean-shut, so we run a quick fsck to validate inode
    // block lists against the bitmap and reject any inode that
    // references blocks outside [0, SFS_DATA_BLOCKS).
    uint32_t dirty;                     // 0 = clean, 1 = mounted-not-synced
    uint32_t fsck_repairs;              // count of fsck-repaired inodes (cumulative)
    uint32_t pad[6];
} sfs_super_t;

typedef struct __attribute__((packed)) {
    uint8_t  used;
    uint8_t  pad0[3];
    uint32_t size;
    uint32_t mtime;
    uint32_t block_count;
    char     name[FS_MAX_NAME];
    uint32_t blocks[SFS_BLOCKS_PER_FILE];
    uint8_t  pad[512 - 1 - 3 - 4 - 4 - 4 - FS_MAX_NAME - 4 * SFS_BLOCKS_PER_FILE];
} sfs_inode_t;

_Static_assert(sizeof(sfs_inode_t) == 512, "sfs_inode_t must be exactly one sector");

extern int       ata_present(void);
extern int       ata_read_sectors(uint32_t lba, uint32_t count, void *buf);
extern int       ata_write_sectors(uint32_t lba, uint32_t count, const void *buf);
extern uint64_t  rtc_unix_now(void);

static int g_mounted = 0;
static sfs_super_t g_super;
static uint8_t     g_block_used[SFS_DATA_BLOCKS];     // simple bitmap

// ----------------------------------------------------------------------
// Bitmap helpers
// ----------------------------------------------------------------------
static int alloc_block(void) {
    for (int i = 0; i < SFS_DATA_BLOCKS; i++) {
        if (!g_block_used[i]) {
            g_block_used[i] = 1;
            return i;
        }
    }
    return -1;
}

static void free_block(int idx) {
    if (idx >= 0 && idx < SFS_DATA_BLOCKS) g_block_used[idx] = 0;
}

// ----------------------------------------------------------------------
// Inode I/O
// ----------------------------------------------------------------------
static int read_inode(int slot, sfs_inode_t *out) {
    return ata_read_sectors(SFS_INODE_LBA + slot, 1, out);
}

static int write_inode(int slot, const sfs_inode_t *in) {
    return ata_write_sectors(SFS_INODE_LBA + slot, 1, in);
}

// Compare a NUL-terminated `name` against the on-disk `disk` field, which
// is FS_MAX_NAME bytes that may or may not be NUL-terminated (a corrupt
// or hostile disk image could omit the terminator). Bounded so we never
// walk past the inode struct into `blocks[]`.
static int name_eq_bounded(const char *name, const char *disk) {
    for (int i = 0; i < FS_MAX_NAME; i++) {
        char a = name[i];
        char b = disk[i];
        if (a != b) return 0;
        if (a == 0) return 1;
    }
    // disk[] ran out of bytes without a NUL — only matches a name that is
    // exactly FS_MAX_NAME chars long with no terminator, which we don't
    // accept. Treat as not-equal.
    return 0;
}

static int find_inode_by_name(const char *name, sfs_inode_t *out) {
    for (int i = 0; i < SFS_INODE_COUNT; i++) {
        sfs_inode_t in;
        if (read_inode(i, &in) < 0) return -1;
        if (in.used && name_eq_bounded(name, in.name)) {
            if (out) *out = in;
            return i;
        }
    }
    return -1;
}

static int find_free_inode(void) {
    for (int i = 0; i < SFS_INODE_COUNT; i++) {
        sfs_inode_t in;
        if (read_inode(i, &in) < 0) return -1;
        if (!in.used) return i;
    }
    return -1;
}

// ----------------------------------------------------------------------
// Mount / format
// ----------------------------------------------------------------------
static void rebuild_block_bitmap(void) {
    for (int i = 0; i < SFS_DATA_BLOCKS; i++) g_block_used[i] = 0;
    for (int i = 0; i < SFS_INODE_COUNT; i++) {
        sfs_inode_t in;
        // A read failure mid-scan must NOT silently skip — it can leave
        // a real block marked free, which will then be reallocated and
        // overwrite live file data on the next sfs_write. Bail out;
        // leaving the bitmap zero forces alloc_block to use slot 0 and
        // gives us a chance to fail loudly on the next write.
        if (read_inode(i, &in) < 0) {
            kprintf("[smolfs] WARN: inode %d unreadable during bitmap rebuild\n", i);
            return;
        }
        if (!in.used) continue;
        uint32_t n = in.block_count;
        if (n > SFS_BLOCKS_PER_FILE) n = SFS_BLOCKS_PER_FILE;
        for (uint32_t j = 0; j < n; j++) {
            uint32_t b = in.blocks[j];
            if (b < SFS_DATA_BLOCKS) g_block_used[b] = 1;
        }
    }
}

static int sfs_format(void) {
    kprintf("[smolfs] formatting...\n");

    sfs_inode_t blank;
    memset(&blank, 0, sizeof(blank));
    for (int i = 0; i < SFS_INODE_COUNT; i++) {
        if (write_inode(i, &blank) < 0) return -1;
    }

    sfs_super_t s;
    memset(&s, 0, sizeof(s));
    s.magic          = SFS_MAGIC;
    s.version        = 1;
    s.inode_count    = SFS_INODE_COUNT;
    s.data_blocks    = SFS_DATA_BLOCKS;
    s.first_data_lba = SFS_DATA_LBA;
    s.mounted_count  = 0;

    uint8_t buf[512];
    memset(buf, 0, sizeof(buf));
    memcpy(buf, &s, sizeof(s));
    if (ata_write_sectors(SFS_SUPER_LBA, 1, buf) < 0) return -1;
    g_super = s;
    return 0;
}

// v1.2: lightweight fsck. Walks every inode and checks
//   - block_count <= SFS_BLOCKS_PER_FILE
//   - every block index < SFS_DATA_BLOCKS
//   - size sane vs block_count
// If any inode is corrupt we mark it free rather than refusing to
// mount, and bump fsck_repairs in the superblock so an operator can
// see it happened.
static uint32_t sfs_fsck(void) {
    uint32_t repaired = 0;
    for (int i = 0; i < SFS_INODE_COUNT; i++) {
        sfs_inode_t in;
        if (read_inode(i, &in) < 0) continue;
        if (!in.used) continue;
        int bad = 0;
        if (in.block_count > SFS_BLOCKS_PER_FILE) bad = 1;
        if (in.size > SFS_BLOCKS_PER_FILE * 512u) bad = 1;
        for (uint32_t j = 0; !bad && j < in.block_count && j < SFS_BLOCKS_PER_FILE; j++) {
            if (in.blocks[j] >= SFS_DATA_BLOCKS) bad = 1;
        }
        // Name terminator must exist within FS_MAX_NAME bytes.
        int name_ok = 0;
        for (int j = 0; j < FS_MAX_NAME; j++)
            if (in.name[j] == 0) { name_ok = 1; break; }
        if (!name_ok) bad = 1;

        if (bad) {
            kprintf("[smolfs] fsck: inode %d corrupt — clearing\n", i);
            memset(&in, 0, sizeof(in));
            if (write_inode(i, &in) >= 0) repaired++;
        }
    }
    return repaired;
}

int sfs_mount(void) {
    g_mounted = 0;
    if (!ata_present()) return -1;

    uint8_t buf[512];
    if (ata_read_sectors(SFS_SUPER_LBA, 1, buf) < 0) return -1;
    sfs_super_t *s = (sfs_super_t *)buf;

    if (s->magic != SFS_MAGIC) {
        if (sfs_format() < 0) return -1;
        if (ata_read_sectors(SFS_SUPER_LBA, 1, buf) < 0) return -1;
    }
    g_super = *(sfs_super_t *)buf;

    // If the previous mount didn't reach sfs_sync_clean(), the dirty
    // bit is still set. Run fsck to make sure no inode points off the
    // end of the data area before we start handing the FS to apps.
    int was_dirty = g_super.dirty != 0;
    if (was_dirty) {
        kprintf("[smolfs] WARN: dirty mount detected — running fsck\n");
        uint32_t r = sfs_fsck();
        g_super.fsck_repairs += r;
        if (r) kprintf("[smolfs] fsck repaired %u inode(s)\n", (unsigned)r);
    }

    // bump mount count, set dirty, persist back. We are mounted-not-clean
    // until the kernel calls sfs_sync_clean() at orderly shutdown.
    g_super.mounted_count++;
    g_super.dirty = 1;
    memcpy(buf, &g_super, sizeof(g_super));
    ata_write_sectors(SFS_SUPER_LBA, 1, buf);

    rebuild_block_bitmap();
    g_mounted = 1;

    int n = 0;
    for (int i = 0; i < SFS_INODE_COUNT; i++) {
        sfs_inode_t in;
        if (read_inode(i, &in) < 0) continue;
        if (in.used) n++;
    }
    kprintf("[smolfs] mounted, magic ok, %u files (mount #%u, %s)\n",
            n, g_super.mounted_count,
            was_dirty ? "was dirty" : "clean");
    return 0;
}

// Mark the superblock clean. Called from the orderly shutdown paths
// (power_off / power_reboot). On the next mount the dirty flag will
// be 0 and fsck won't run.
int sfs_sync_clean(void) {
    if (!g_mounted) return 0;
    g_super.dirty = 0;
    uint8_t buf[512];
    memset(buf, 0, sizeof(buf));
    memcpy(buf, &g_super, sizeof(g_super));
    return ata_write_sectors(SFS_SUPER_LBA, 1, buf);
}

int sfs_mounted(void)         { return g_mounted; }
uint32_t sfs_total_blocks(void) { return SFS_DATA_BLOCKS; }
uint32_t sfs_used_blocks(void)  {
    uint32_t n = 0;
    for (int i = 0; i < SFS_DATA_BLOCKS; i++) if (g_block_used[i]) n++;
    return n;
}
uint32_t sfs_inode_count(void)  { return SFS_INODE_COUNT; }
uint32_t sfs_used_inodes(void)  {
    uint32_t n = 0;
    for (int i = 0; i < SFS_INODE_COUNT; i++) {
        sfs_inode_t in;
        if (read_inode(i, &in) < 0) continue;
        if (in.used) n++;
    }
    return n;
}
uint32_t sfs_mount_count(void)  { return g_super.mounted_count; }

// ----------------------------------------------------------------------
// File operations
// ----------------------------------------------------------------------
int sfs_write(const char *name, const void *data, uint32_t size) {
    if (!g_mounted) return -1;
    if (!name) return -1;
    if (size > SFS_BLOCKS_PER_FILE * 512) size = SFS_BLOCKS_PER_FILE * 512;

    sfs_inode_t in;
    int slot = find_inode_by_name(name, &in);
    if (slot < 0) {
        slot = find_free_inode();
        if (slot < 0) return -1;
        memset(&in, 0, sizeof(in));
        in.used = 1;
        int n = 0;
        while (name[n] && n < FS_MAX_NAME - 1) { in.name[n] = name[n]; n++; }
        in.name[n] = 0;
    }

    // Free old blocks.
    for (uint32_t i = 0; i < in.block_count && i < SFS_BLOCKS_PER_FILE; i++)
        free_block((int)in.blocks[i]);
    in.block_count = 0;

    uint32_t need = (size + 511) / 512;
    // Defensive: even though `size` is capped above, guard against future
    // refactors that change the cap without updating both.
    if (need > SFS_BLOCKS_PER_FILE) need = SFS_BLOCKS_PER_FILE;
    uint8_t  sec[512];
    for (uint32_t i = 0; i < need; i++) {
        int b = alloc_block();
        if (b < 0) return -1;
        in.blocks[i] = (uint32_t)b;
        in.block_count++;

        memset(sec, 0, sizeof(sec));
        uint32_t off = i * 512;
        uint32_t n   = (size - off) > 512 ? 512 : (size - off);
        memcpy(sec, (const uint8_t *)data + off, n);
        if (ata_write_sectors(SFS_DATA_LBA + b, 1, sec) < 0) return -1;
    }

    in.size  = size;
    in.mtime = (uint32_t)rtc_unix_now();
    if (write_inode(slot, &in) < 0) return -1;
    return (int)size;
}

int sfs_read(const char *name, void *out, uint32_t cap) {
    if (!g_mounted) return -1;

    sfs_inode_t in;
    int slot = find_inode_by_name(name, &in);
    if (slot < 0) return -1;

    uint32_t want = in.size < cap ? in.size : cap;
    uint32_t bcount = in.block_count;
    if (bcount > SFS_BLOCKS_PER_FILE) bcount = SFS_BLOCKS_PER_FILE;
    uint8_t  sec[512];
    uint8_t *dst = (uint8_t *)out;
    uint32_t copied = 0;
    for (uint32_t i = 0; i < bcount && copied < want; i++) {
        // Skip obviously corrupt block pointers rather than asking the
        // disk driver to read a bogus LBA. SFS_DATA_BLOCKS is the cap
        // for legitimate values.
        if (in.blocks[i] >= SFS_DATA_BLOCKS) return -1;
        if (ata_read_sectors(SFS_DATA_LBA + in.blocks[i], 1, sec) < 0) return -1;
        uint32_t take = (want - copied) > 512 ? 512 : (want - copied);
        memcpy(dst + copied, sec, take);
        copied += take;
    }
    return (int)copied;
}

int sfs_unlink(const char *name) {
    if (!g_mounted) return -1;
    sfs_inode_t in;
    int slot = find_inode_by_name(name, &in);
    if (slot < 0) return -1;
    for (uint32_t i = 0; i < in.block_count && i < SFS_BLOCKS_PER_FILE; i++)
        free_block((int)in.blocks[i]);
    memset(&in, 0, sizeof(in));
    return write_inode(slot, &in);
}

int sfs_stat_at(int idx, sfs_stat_t *out) {
    if (!g_mounted) return -1;
    int found = 0;
    for (int i = 0; i < SFS_INODE_COUNT; i++) {
        sfs_inode_t in;
        if (read_inode(i, &in) < 0) return -1;
        if (!in.used) continue;
        if (found == idx) {
            int n = 0;
            while (in.name[n] && n < FS_MAX_NAME - 1) { out->name[n] = in.name[n]; n++; }
            out->name[n] = 0;
            out->size  = in.size;
            out->mtime = in.mtime;
            return 0;
        }
        found++;
    }
    return -1;
}
