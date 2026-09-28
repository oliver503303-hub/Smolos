// SmolOS — making C: fill the disk (v5.5, Server edition).
//
// A VM's disk is often made bigger after the image was imported
// (Proxmox: Hardware > Hard Disk > Disk Action > Resize). C: still ends
// where the image ended. At boot, before any service or program runs, C:
// is made again over the whole disk when
//   - this is a new server (no account yet: only the files the image
//     came with), or
//   - an Administrator asked for it: C:\system\grow-c (Storage Manager's
//     "Expand C:", or the "disk grow" command),
// and there are at least 64 MiB after C:.
//
// FAT32 cannot be stretched in place: its tables are sized for the old
// volume, and a big volume wants bigger clusters. So every folder and
// file (with its time) goes into one archive, written to the far end of
// the disk with a SHA-256 and read back; then C: is formatted over the
// whole disk, the partition table updated, and everything written back
// and compared. A header in the disk's last sector (never part of C:)
// marks the archive until the end: if the power fails meanwhile, the
// next boot finds it, checks the SHA-256 and does the rest again. Only
// then is the header cleared.
//
// Limits: at most 256 MiB of files, the archive at most a third of the
// new C:, and C: at most 128 GiB (the IDE driver's 28-bit addresses;
// v5.7 Server Edition: 48-bit, so 1 TiB on FAT32, 2 TiB on exFAT).
#include "kernel.h"
#include "vfs.h"
#include "users.h"
#include "cmdshell.h"
#include "kheap.h"
#include "update_fmt.h"

#define GROW_MAGIC     "SMOLGROW"
#define GROW_FLAG      "/system/grow-c"
#ifdef SERVER_BUILD
// v5.7: C: made again as exFAT (and over the whole disk) by the same
// steps: the owner, "make it exfat". A new server does it by itself at its
// first start while it grows; a set-up one when an Administrator asks
// (Storage Manager's "Convert C: to exFAT", `disk convert`). The copy
// needs room after C:, as a grow does.
#define CONVERT_FLAG   "/system/convert-c"
#include "srv_vol.h"
#endif
#define GROW_MIN       (64u * 2048)                 // sectors after C: worth growing into
#define GROW_MAX_DATA  (256u << 20)
#define LBA28_END      0x0FFFFFFFu
#define REC_DIR        1
#define REC_FILE       2
#define REC_HDR        11                           // type, path length (2), mtime (4), size (4)

typedef struct {
    uint8_t  *buf;
    uint32_t  n, cap;
    uint32_t  dirs, files;
    int       bad;
} arch_t;

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

// the disk's last sector (the grow header's), and C:'s place from the MBR
static int disk_layout(uint32_t *disk_last, uint32_t *lba, uint32_t *len) {
    uint32_t total = sysdisk_present() ? sysdisk_total_sectors() : 0;
    if (total < 8192) return -1;
#ifdef SERVER_BUILD
    // v5.7: the disk drivers take 48-bit addresses (IDE and SATA): C: may
    // grow to 1 TiB on FAT32 (its 4 KiB clusters' limit) and to 2 TiB, the
    // MBR's, on exFAT
    extern int vol_c_fs(void);
    uint32_t cap = vol_c_fs() == 2 ? 0xFFFFFFFFu : 0x80000000u;
    if (total > cap) total = cap;
#else
    if (total > LBA28_END) total = LBA28_END;
#endif
    *disk_last = total - 1;
    uint8_t mbr[512];
#ifdef SERVER_BUILD
    if (sysdisk_read_sectors(0, 1, mbr) < 0 || mbr[510] != 0x55 || mbr[511] != 0xAA || (mbr[446 + 4] != 0x0C && mbr[446 + 4] != 0x07)) return -1;
#else
    if (sysdisk_read_sectors(0, 1, mbr) < 0 || mbr[510] != 0x55 || mbr[511] != 0xAA || mbr[446 + 4] != 0x0C) return -1;
#endif
    memcpy(lba, mbr + 446 + 8, 4);
    memcpy(len, mbr + 446 + 12, 4);
    if (!*lba || !*len || (uint64_t)*lba + *len > (uint64_t)*disk_last + 1) return -1;
    return 0;
}
// the same, for a C: that is mounted
static int layout(uint32_t *disk_last, uint32_t *lba, uint32_t *len) {
    if (!vfs_uses_disk() || disk_layout(disk_last, lba, len) < 0) return -1;
    uint32_t vl, vn;
    vfs_partition(&vl, &vn);
    return vl == *lba ? 0 : -1;
}

// ---- the archive ----
static uint8_t *rec_add(arch_t *a, int type, const char *path, uint32_t mtime, uint32_t size) {
    uint32_t pl = (uint32_t)strlen(path);
    if (a->bad || (uint64_t)a->n + REC_HDR + pl + size + 1 > a->cap) { a->bad = 1; return 0; }
    uint8_t *r = a->buf + a->n;
    r[0] = (uint8_t)type; r[1] = (uint8_t)pl; r[2] = (uint8_t)(pl >> 8);
    wr32(r + 3, mtime); wr32(r + 7, size);
    memcpy(r + REC_HDR, path, pl);
    a->n += REC_HDR + pl + size;
    return r + REC_HDR + pl;
}

// every entry of one folder into the archive
static void list_dir(arch_t *a, const char *dir) {
    vfs_dirent_t de;
    char child[VFS_PATH_MAX];
    for (uint32_t i = 0; !a->bad; i++) {
        int r = vfs_readdir(dir, i, &de);
        if (r == 1) break;
        if (r < 0) { kprintf("[storage] cannot list %s (%d)\n", dir, r); a->bad = 1; break; }
        if (!strcmp(de.name, ".") || !strcmp(de.name, "..")) continue;
        if (ksnprintf(child, sizeof(child), "%s/%s", strcmp(dir, "/") ? dir : "", de.name) >= (int)sizeof(child) - 1) { a->bad = 1; break; }
        if (!strcmp(child, GROW_FLAG)) continue;
#ifdef SERVER_BUILD
        if (!strcmp(child, CONVERT_FLAG)) continue;
#endif
#ifdef SERVER_BUILD
        if (!strcmp(child, "/system/swapfile")) continue;   // v5.6 Phase 6: made again by the swap once C: is up
#endif
        if (de.is_dir) { rec_add(a, REC_DIR, child, de.mtime, 0); a->dirs++; continue; }
        if (de.size > GROW_MAX_DATA) { a->bad = 1; break; }
        uint8_t *data = rec_add(a, REC_FILE, child, de.mtime, (uint32_t)de.size);
        if (!data) break;
        int64_t got = de.size ? vfs_read_file(child, data, de.size) : 0;
        if (got != (int64_t)de.size) { kprintf("[storage] cannot read %s (%ld)\n", child, (long)got); a->bad = 1; break; }
        a->files++;
    }
}

static int collect(arch_t *a) {
    list_dir(a, "/");
    // breadth first: the folders are listed as they are reached
    for (uint32_t off = 0; !a->bad && off < a->n; ) {
        uint8_t *r = a->buf + off;
        uint32_t pl = (uint32_t)r[1] | ((uint32_t)r[2] << 8), size = rd32(r + 7);
        if (r[0] == REC_DIR) {
            char path[VFS_PATH_MAX];
            memcpy(path, r + REC_HDR, pl); path[pl] = 0;
            list_dir(a, path);
        }
        off += REC_HDR + pl + size;
    }
    if (a->bad || a->n + 1 > a->cap) return -1;
    a->buf[a->n++] = 0;                                  // the end
    return 0;
}

// ---- the disk ----
static int write_verify(uint32_t lba, const uint8_t *src, uint32_t bytes) {
    static uint8_t chunk[64 * 512], back[64 * 512];
    uint32_t sectors = (bytes + 511) / 512;
    for (uint32_t s = 0; s < sectors; s += 64) {
        uint32_t n = sectors - s < 64 ? sectors - s : 64;
        uint32_t off = s * 512, have = bytes - off < n * 512 ? bytes - off : n * 512;
        memset(chunk, 0, n * 512);
        memcpy(chunk, src + off, have);
        if (sysdisk_write_sectors(lba + s, n, chunk) < 0) return -1;
        if (sysdisk_read_sectors(lba + s, n, back) < 0 || memcmp(chunk, back, n * 512)) return -2;
    }
    return 0;
}
static int read_all(uint32_t lba, uint8_t *dst, uint32_t bytes) {
    static uint8_t sec[64 * 512];
    uint32_t sectors = (bytes + 511) / 512;
    for (uint32_t s = 0; s < sectors; s += 64) {
        uint32_t n = sectors - s < 64 ? sectors - s : 64;
        if (sysdisk_read_sectors(lba + s, n, sec) < 0) return -1;
        uint32_t off = s * 512, have = bytes - off < n * 512 ? bytes - off : n * 512;
        memcpy(dst + off, sec, have);
    }
    return 0;
}

// header sector: magic, version, archive lba, bytes, new C: lba and length, SHA-256 of the archive, SHA-256 of 0..59
// (v5.7: the version's second byte is the file system the new C: gets,
// FS_FAT32 or FS_EXFAT; 0, as every header before v5.7 has, is FAT32)
static int header_write(uint32_t at, uint32_t alba, uint32_t abytes, uint32_t plba, uint32_t plen, const uint8_t sha[32], int fs) {
    uint8_t h[512];
    memset(h, 0, sizeof(h));
    memcpy(h, GROW_MAGIC, 8);
    wr32(h + 8, 1u | ((uint32_t)(fs == 2 ? 2 : 0) << 8));   // (FAT32: 1, as before)
    wr32(h + 12, alba); wr32(h + 16, abytes); wr32(h + 20, plba); wr32(h + 24, plen);
    memcpy(h + 28, sha, 32);
    upd_sha256(h, 60, h + 60);
    return write_verify(at, h, 512);
}
static int header_clear(uint32_t at) {
    uint8_t z[512];
    memset(z, 0, sizeof(z));
    return write_verify(at, z, 512);
}

// C: over [plba, plba+plen), the partition table, then the archive back
// The record at off, whole inside the archive (64-bit sums: a size near
// 4 GiB must not wrap past the check): 1 and its path length and size,
// else 0. (The archive's SHA-256 was checked, so a bad record means a
// bug; it is still never read past its end.)
static int rec_at(const uint8_t *arch, uint32_t abytes, uint32_t off, uint32_t *pl, uint32_t *size) {
    if ((uint64_t)off + REC_HDR > abytes) return 0;
    const uint8_t *r = arch + off;
    *pl = (uint32_t)r[1] | ((uint32_t)r[2] << 8);
    *size = rd32(r + 7);
    return *pl && *pl < VFS_PATH_MAX && (uint64_t)off + REC_HDR + *pl + *size <= abytes;
}

static int rebuild(const uint8_t *arch, uint32_t abytes, uint32_t plba, uint32_t plen, int fs) {
#ifdef SERVER_BUILD
    kprintf("[storage] formatting C: over %u MiB (%s)\n", plen / 2048, fs == FS_EXFAT ? "exFAT" : "FAT32");
    if (vfs_remake_volume_fs(plba, plen, fs) < 0) { kprintf("[storage] formatting C: failed\n"); return -1; }
    { uint32_t l; vfs_partition(&l, &plen); }             // (a FAT32 made instead of exFAT ends by 1 TiB)
#else
    (void)fs;
    kprintf("[storage] formatting C: over %u MiB\n", plen / 2048);
    if (vfs_remake_volume(plba, plen) < 0) { kprintf("[storage] formatting C: failed\n"); return -1; }
#endif
    uint8_t mbr[512];
    if (sysdisk_read_sectors(0, 1, mbr) < 0) return -1;
    uint32_t cur;
    memcpy(&cur, mbr + 446 + 8, 4);
    if (cur != plba) return -1;
    memcpy(mbr + 446 + 12, &plen, 4);
#ifdef SERVER_BUILD
    mbr[446 + 4] = vol_c_fs() == FS_EXFAT ? 0x07 : 0x0C;   // (the type of what C: became)
#endif
    if (write_verify(0, mbr, 512) < 0) { kprintf("[storage] writing the partition table failed\n"); return -1; }
    uint32_t dirs = 0, files = 0;
    // folders and files in the order they were listed (a folder before its contents)
    for (uint32_t off = 0; off < abytes && arch[off]; ) {
        const uint8_t *r = arch + off;
        uint32_t pl, size;
        if (!rec_at(arch, abytes, off, &pl, &size)) return -1;
        char path[VFS_PATH_MAX];
        memcpy(path, r + REC_HDR, pl); path[pl] = 0;
        int e;
        if (r[0] == REC_DIR) { e = vfs_mkdir(path); if (e == -VFS_EEXIST) e = 0; dirs++; }
        else if (r[0] == REC_FILE) { e = vfs_write_file(path, r + REC_HDR + pl, size); files++; }
        else return -1;
        if (e < 0) { kprintf("[storage] cannot write %s back (%d)\n", path, e); return -1; }
        off += REC_HDR + pl + size;
    }
    // compare every file, then put the times back
    static uint8_t cmpbuf[64 * 1024];
    for (uint32_t off = 0; off < abytes && arch[off]; ) {
        const uint8_t *r = arch + off;
        uint32_t pl, size;
        if (!rec_at(arch, abytes, off, &pl, &size)) return -1;
        char path[VFS_PATH_MAX];
        memcpy(path, r + REC_HDR, pl); path[pl] = 0;
        if (r[0] == REC_FILE && size) {
            int h = vfs_open(path, VFS_O_RDONLY);
            if (h < 0) return -1;
            uint32_t done = 0;
            while (done < size) {
                uint32_t want = size - done < sizeof(cmpbuf) ? size - done : (uint32_t)sizeof(cmpbuf);
                int64_t got = vfs_read(h, cmpbuf, want);
                if (got != (int64_t)want || memcmp(cmpbuf, r + REC_HDR + pl + done, want)) { vfs_close(h); kprintf("[storage] %s did not read back the same\n", path); return -1; }
                done += want;
            }
            vfs_close(h);
        }
        vfs_set_mtime(path, rd32(r + 3));
        off += REC_HDR + pl + size;
    }
#ifdef SERVER_BUILD
    // v5.7: what the write cache holds of the new C: on the disk before the
    // caller clears the header (the copy is the only one until then)
    vfs_sync();
#endif
    kprintf("[storage] C: now fills the disk: %u MiB, %u folders and %u files copied back and compared\n", plen / 2048, dirs, files);
#ifdef SERVER_BUILD
    kprintf("[storage] C: is %s\n", vol_c_fs() == FS_EXFAT ? "exFAT" : "FAT32");
    if (fs == FS_EXFAT && vol_c_fs() == FS_EXFAT) vfs_unlink(CONVERT_FLAG);
#endif
    return 0;
}

// a grow that the power interrupted: finish it (before C: is mounted)
static void recover(uint32_t disk_last, uint32_t cur_lba, uint32_t cur_len) {
    uint8_t h[512], sum[32];
    // The header is trusted only in a sector outside C:, which no file can
    // reach: a grow keeps the disk's last sector out of C: before and
    // after. On a disk where C: runs to the end (made by Setup), the last
    // sector may hold anybody's file: a forged header there must not
    // make the next start replace C: with the forger's files.
    if ((uint64_t)cur_lba + cur_len > disk_last) return;
    if (sysdisk_read_sectors(disk_last, 1, h) < 0 || memcmp(h, GROW_MAGIC, 8)) return;
    upd_sha256(h, 60, sum);
    if (memcmp(sum, h + 60, 32) || (rd32(h + 8) & 0xFF) != 1) { kprintf("[storage] the grow header at the end of the disk is damaged: ignored\n"); return; }
    int fs = (int)(rd32(h + 8) >> 8);
    if (!fs) fs = 1;                                      // (before v5.7: FAT32)
    uint32_t alba = rd32(h + 12), abytes = rd32(h + 16), plba = rd32(h + 20), plen = rd32(h + 24);
    if (plba != cur_lba || abytes == 0 || abytes > GROW_MAX_DATA + (16u << 20) || alba <= plba || (uint64_t)alba + (abytes + 511) / 512 > disk_last ||
        (uint64_t)plba + plen > disk_last) {
        kprintf("[storage] the grow header does not fit this disk: ignored\n");
        return;
    }
    kprintf("[storage] an interrupted grow of C: was found: finishing it\n");
    uint8_t *arch = (uint8_t *)kmalloc(abytes);
    if (!arch) { kprintf("[storage] not enough memory to finish growing C:\n"); return; }
    if (read_all(alba, arch, abytes) < 0) { kfree(arch); kprintf("[storage] the copy of C: could not be read\n"); return; }
    upd_sha256(arch, abytes, sum);
    if (memcmp(sum, h + 28, 32)) {
        kfree(arch);
        kprintf("[storage] the copy of C: at the end of the disk is damaged: C: is left as it is (restore the VM snapshot)\n");
        return;
    }
    if (rebuild(arch, abytes, plba, plen, fs) == 0) header_clear(disk_last);
    else kprintf("[storage] finishing the grow failed: it is tried again at the next start\n");
    kfree(arch);
}

// Before the file system starts (fs_init): a grow that a power cut
// interrupted leaves C: half formatted, so this cannot wait for C: to be
// mounted, and the accounts must be read from the finished C:.
void vfs_grow_recover(void) {
    uint32_t disk_last, lba, len;
    if (disk_layout(&disk_last, &lba, &len) == 0) recover(disk_last, lba, len);
}

void vfs_grow_at_boot(int new_server) {
    uint32_t disk_last, lba, len;
    if (layout(&disk_last, &lba, &len) < 0) return;
    vfs_stat_t st;
    int asked = vfs_stat(GROW_FLAG, &st) == 0;
    int fs = 1;                                           // (FAT32)
#ifdef SERVER_BUILD
    // v5.7: exFAT when asked, and for a new server as it grows
    fs = vol_c_fs();
    int conv_asked = vfs_stat(CONVERT_FLAG, &st) == 0;
    if (conv_asked && fs == FS_EXFAT) { vfs_unlink(CONVERT_FLAG); conv_asked = 0; }
    if (conv_asked || (new_server && fs == FS_FAT32)) fs = FS_EXFAT;
    if (conv_asked) asked = 1;
#endif
    uint32_t plen = disk_last - lba;                      // up to the header sector
    if (plen < len + GROW_MIN) {
        if (asked) { vfs_unlink(GROW_FLAG); kprintf("[storage] C: already fills the disk\n"); }
#ifdef SERVER_BUILD
        if (conv_asked) {
            vfs_unlink(CONVERT_FLAG);
            kprintf("[storage] C: cannot become exFAT: its copy needs 64 MiB after C: (make the virtual disk a little bigger, then ask again)\n");
        }
#endif
        return;
    }
    if (!new_server && !asked) {
#ifdef SERVER_BUILD
        kprintf("[storage] the disk has %u MiB after C: (Storage Manager can expand C:)\n", (plen - len) / 2048);
#else
        kprintf("[storage] the disk has %u MiB after C: (disk grow in a Terminal expands C:)\n", (plen - len) / 2048);
#endif
        return;
    }
    uint64_t used = vfs_total_bytes() - vfs_free_bytes();
#ifdef SERVER_BUILD
    if (vfs_stat("/system/swapfile", &st) == 0 && st.size <= used) used -= st.size;   // (not copied: made again)
#endif
    if (used > GROW_MAX_DATA) {
        kprintf("[storage] C: holds more than 256 MiB: it is not grown\n");
        if (asked) vfs_unlink(GROW_FLAG);
#ifdef SERVER_BUILD
        vfs_unlink(CONVERT_FLAG);
#endif
        return;
    }
    arch_t a;
    memset(&a, 0, sizeof(a));
    a.cap = (uint32_t)used + (8u << 20);
    a.buf = (uint8_t *)kmalloc(a.cap);
    if (!a.buf) { kprintf("[storage] not enough memory to grow C:\n"); return; }
    kprintf("[storage] growing C: from %u MiB to %u MiB%s%s\n", len / 2048, plen / 2048, asked ? " (an Administrator asked)" : " (a new server)",
            fs == 2 ? ", as exFAT" : "");
    if (collect(&a) < 0) { kprintf("[storage] C: could not be read completely: it is not grown\n"); kfree(a.buf); return; }
    uint32_t asec = (a.n + 511) / 512, alba = disk_last - asec;
    if (alba < lba + len || (uint64_t)a.n * 3 > (uint64_t)plen * 512) {
        kprintf("[storage] not enough room after C: for its copy: it is not grown\n");
        kfree(a.buf);
        return;
    }
    uint8_t sha[32];
    upd_sha256(a.buf, a.n, sha);
    // the copy first (after the old C:, where nothing lives), then the header
    if (write_verify(alba, a.buf, a.n) < 0 || header_write(disk_last, alba, a.n, lba, plen, sha, fs) < 0) {
        kprintf("[storage] writing the copy of C: failed: C: is left as it is\n");
        header_clear(disk_last);
        kfree(a.buf);
        return;
    }
    if (rebuild(a.buf, a.n, lba, plen, fs) == 0) header_clear(disk_last);
    else kprintf("[storage] growing C: failed: it is tried again from the copy at the next start\n");
    kfree(a.buf);
}

// ---- the "disk" command (Storage Manager) ----
void disk_cmd(cmd_ctx_t *c, int argc, char **argv) {
    char b[160];
    uint32_t disk_last = 0, lba = 0, len = 0;
    int ok = layout(&disk_last, &lba, &len) == 0;
    if (argc >= 2 && !strcmp(argv[1], "grow")) {
        if (!users_caller_is_admin()) { cmd_out(c, "Access is denied: only an Administrator can do that."); return; }
        if (!ok) { cmd_out(c, "C: is not on a disk."); return; }
        if (argc >= 3 && !strcmp(argv[2], "off")) {
            vfs_unlink(GROW_FLAG);
            cmd_out(c, "C: will not be grown.");
            return;
        }
        if (disk_last - lba < len + GROW_MIN) { cmd_out(c, "C: already uses the disk (less than 64 MiB after it)."); return; }
        uint64_t used = vfs_total_bytes() - vfs_free_bytes();
        if (used > GROW_MAX_DATA) { cmd_out(c, "C: holds more than 256 MiB: it cannot be grown."); return; }
        int r = vfs_write_file(GROW_FLAG, "grow C: to the whole disk at the next start\n", 44);
        if (r < 0) { ksnprintf(b, sizeof(b), "could not write C:\\system\\grow-c (%s)", vfs_strerror(r)); cmd_out(c, b); return; }
        kprintf("[storage] an Administrator asked to grow C: at the next start\n");
        ksnprintf(b, sizeof(b), "C: grows to %u MiB at the next restart.", (disk_last - lba) / 2048);
        cmd_out(c, b);
        return;
    }
#ifdef SERVER_BUILD
    // v5.7: C: made again as exFAT at the next start (the room after C:
    // holds the copy; C: grows over the whole disk at the same time)
    if (argc >= 2 && !strcmp(argv[1], "convert")) {
        if (!users_caller_is_admin()) { cmd_out(c, "Access is denied: only an Administrator can do that."); return; }
        if (!ok) { cmd_out(c, "C: is not on a disk."); return; }
        if (argc >= 3 && !strcmp(argv[2], "off")) { vfs_unlink(CONVERT_FLAG); cmd_out(c, "C: will not be converted."); return; }
        if (vol_c_fs() == FS_EXFAT) { cmd_out(c, "C: is exFAT already."); return; }
        if (disk_last - lba < len + GROW_MIN) {
            cmd_out(c, "C: cannot be converted now: its copy needs 64 MiB after C: on the disk. Make the virtual disk a little bigger "
                       "(Proxmox: Hardware > Hard Disk > Disk Action > Resize), restart, then convert.");
            return;
        }
        vfs_stat_t sw;
        uint64_t used = vfs_total_bytes() - vfs_free_bytes();
        if (vfs_stat("/system/swapfile", &sw) == 0 && sw.size <= used) used -= sw.size;
        if (used > GROW_MAX_DATA) { cmd_out(c, "C: holds more than 256 MiB of files: it cannot be converted (move files to another volume first)."); return; }
        int r = vfs_write_file(CONVERT_FLAG, "make C: exFAT (and grow it over the disk) at the next start\n", 60);
        if (r < 0) { ksnprintf(b, sizeof(b), "could not write C:\\system\\convert-c (%s)", vfs_strerror(r)); cmd_out(c, b); return; }
        kprintf("[storage] an Administrator asked to make C: exFAT at the next start\n");
        ksnprintf(b, sizeof(b), "C: becomes exFAT (%u MiB) at the next restart.", (disk_last - lba) / 2048);
        cmd_out(c, b);
        return;
    }
#endif
    vfs_stat_t st;
    ksnprintf(b, sizeof(b), "model=%s", sysdisk_present() ? sysdisk_model() : ""); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "disk_bytes=%lu", (unsigned long)((uint64_t)sysdisk_total_sectors() * 512)); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "c_start=%lu", (unsigned long)((uint64_t)lba * 512)); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "c_bytes=%lu", (unsigned long)((uint64_t)len * 512)); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "c_total=%lu", (unsigned long)vfs_total_bytes()); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "c_free=%lu", (unsigned long)vfs_free_bytes()); cmd_out(c, b);
    uint32_t after = ok && disk_last > lba + len ? disk_last - (lba + len) : 0;
    ksnprintf(b, sizeof(b), "after_c=%lu", (unsigned long)((uint64_t)after * 512)); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "grow_possible=%d", ok && after >= GROW_MIN && vfs_total_bytes() - vfs_free_bytes() <= GROW_MAX_DATA); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "grow_to=%lu", (unsigned long)(ok ? (uint64_t)(disk_last - lba) * 512 : 0)); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "grow_pending=%d", vfs_stat(GROW_FLAG, &st) == 0); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "volume=%s", vfs_volume_name()); cmd_out(c, b);
#ifdef SERVER_BUILD
    ksnprintf(b, sizeof(b), "fs=%s", vol_c_fs() == FS_EXFAT ? "exFAT" : vol_c_fs() == FS_FAT32 ? "FAT32" : "none"); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "convert_possible=%d", ok && vol_c_fs() == FS_FAT32 && after >= GROW_MIN); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "convert_pending=%d", vfs_stat(CONVERT_FLAG, &st) == 0); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "bus=%s", sysdisk_bus()); cmd_out(c, b);
#endif
#ifdef SERVER_BUILD
    char m[140];                                    // v5.6 Phase 6: how the disk is driven (ata.c)
    sysdisk_mode(m, sizeof(m));
    ksnprintf(b, sizeof(b), "mode=%s", m); cmd_out(c, b);
#endif
}
