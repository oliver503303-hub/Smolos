// SmolOS — installing an update file (v5.5): the "update" command.
//
//   update check [file]    is the file whole, undamaged and for this edition?
//   update apply [file]    install it (Administrators); the new version
//                          starts at the next restart
//
// The file defaults to C:\system\update.sup, where the web admin's
// Update & Restore puts an uploaded one. It is read as the user who
// runs the command, and checked completely (update_fmt.c) before
// anything is written.
//
// Installing rewrites the disk's boot area the way Setup's repair does:
// stage2 (LBA 4), the kernel (LBA 68) and the app pack (LBA 2048) are
// each written and read back, then the MBR's boot code and pack fields
// (the partition table stays). Nothing in the FAT32 partition (LBA
// 6144 on) is touched; the running system keeps its copies in memory.
// The file is removed after a successful install.
//
// The boot area is written in place: a power cut during those seconds
// can leave the disk unable to start. The web admin says to take a
// snapshot of the virtual machine first.
#include "kernel.h"
#include "vfs.h"
#include "users.h"
#include "cmdshell.h"
#include "update_fmt.h"
#include "kheap.h"
#include "smolos/version.h"

#define LBA_STAGE2  4u
#define LBA_KERNEL  68u
#define LBA_PACK    2048u
#define LBA_PART1   6144u

#ifdef SERVER_BUILD
#define UPD_EDITION "server"
#define UPD_THIS    "The server"
#else
#define UPD_EDITION "xp"
#define UPD_THIS    "SmolOS"
#endif

static void line(cmd_ctx_t *c, const char *key, const char *val) {
    char b[300];
    ksnprintf(b, sizeof(b), "%s=%s", key, val);
    cmd_out(c, b);
}
static void fail(cmd_ctx_t *c, const char *why) {
    line(c, "ok", "0");
    line(c, "error", why);
}

// the whole file into memory (as the caller), or 0 and a sentence
static uint8_t *load(const char *canon, uint32_t *len, const char **why) {
    vfs_stat_t st;
    int r = vfs_stat(canon, &st);
    if (r == -VFS_EACCES) { *why = "You may not read that file."; return 0; }
    if (r < 0) { *why = "There is no update file (upload one first)."; return 0; }
    if (st.is_dir) { *why = "That is a folder, not an update file."; return 0; }
    if (st.size < UPD_HEADER || st.size > UPD_FILE_MAX) { *why = "That file is not a SmolOS update file (its size is wrong)."; return 0; }
    uint8_t *buf = (uint8_t *)kmalloc((size_t)st.size);
    if (!buf) { *why = "There is not enough memory to check the file."; return 0; }
    int h = vfs_open(canon, VFS_O_RDONLY);
    if (h < 0) { kfree(buf); *why = h == -VFS_EACCES ? "You may not read that file." : "The update file could not be opened."; return 0; }
    uint64_t got = 0;
    while (got < st.size) {
        int64_t n = vfs_read(h, buf + got, st.size - got);
        if (n <= 0) break;
        got += (uint64_t)n;
    }
    vfs_close(h);
    if (got != st.size) { kfree(buf); *why = "The update file could not be read."; return 0; }
    *len = (uint32_t)st.size;
    return buf;
}

// write whole sectors (the last one padded with zeros), read them back
static int write_verify(uint32_t lba, const uint8_t *src, uint32_t bytes) {
    static uint8_t chunk[64 * 512], back[64 * 512];
    uint32_t sectors = (bytes + 511) / 512;
    for (uint32_t s = 0; s < sectors; s += 64) {
        uint32_t n = sectors - s < 64 ? sectors - s : 64;
        uint32_t off = s * 512, have = bytes - off < n * 512 ? bytes - off : n * 512;
        memset(chunk, 0, n * 512);
        memcpy(chunk, src + off, have);
        if (sysdisk_write_sectors(lba + s, n, chunk) < 0) return -1;
        if (sysdisk_read_sectors(lba + s, n, back) < 0) return -2;
        if (memcmp(chunk, back, n * 512)) return -3;
    }
    return 0;
}

// the disk this system started from must have the SmolOS layout
static const char *layout_problem(void) {
    if (!vfs_uses_disk()) return "This system is not running from a disk.";
    uint8_t mbr[512];
    if (sysdisk_read_sectors(0, 1, mbr) < 0) return "The disk's boot sector could not be read.";
    uint32_t start, pack_off;
    memcpy(&start, mbr + 446 + 8, 4);
    memcpy(&pack_off, mbr + 438, 4);
    if (mbr[510] != 0x55 || mbr[511] != 0xAA || mbr[446 + 4] != 0x0C || start != LBA_PART1 ||
        (pack_off && pack_off != LBA_PACK * 512u))
        return "This disk does not have the layout of a SmolOS disk: the update cannot be installed on it.";
    return 0;
}

static void describe(cmd_ctx_t *c, const upd_info_t *u) {
    char n[24];
    line(c, "edition", u->edition);
    line(c, "version", u->version);
    line(c, "build", u->build);
    ksnprintf(n, sizeof(n), "%u", u->kernel_bytes); line(c, "kernel", n);
    ksnprintf(n, sizeof(n), "%u", u->pack_bytes);   line(c, "programs", n);
    line(c, "installed", SMOLOS_VERSION_STR);
}

void update_cmd(cmd_ctx_t *c, int argc, char **argv) {
    int apply = argc >= 2 && !strcmp(argv[1], "apply");
    if (argc < 2 || (!apply && strcmp(argv[1], "check"))) {
        cmd_out(c, "usage: update check [file]    update apply [file]   (default C:\\system\\update.sup)");
        return;
    }
    if (!users_caller_is_admin()) { fail(c, "Only an Administrator can install updates."); return; }
    char canon[VFS_PATH_MAX];
    if (vfs_normalize(c->cwd[0] ? c->cwd : "/", argc >= 3 ? argv[2] : "/system/update.sup", canon, sizeof(canon)) < 0) {
        fail(c, "That is not a valid file name."); return;
    }
    uint32_t len = 0;
    const char *why = 0;
    uint8_t *f = load(canon, &len, &why);
    if (!f) { fail(c, why); return; }
    upd_info_t u;
    char err[160];
    // v5.6 Phase 3: the checksums of the whole file run on another core
    int back = task_offload_begin();
    int bad_file = upd_verify(f, len, UPD_EDITION, &u, err, sizeof(err)) != 0;
    task_offload_end(back);
    if (bad_file) {
        kprintf("[update] %s refused: %s\n", canon, err);
        kfree(f); fail(c, err); return;
    }
    if (!apply) { describe(c, &u); line(c, "ok", "1"); kfree(f); return; }

    const char *bad = layout_problem();
    if (bad) { kfree(f); fail(c, bad); return; }
    kprintf("[update] installing SmolOS %s %s (build %s) from %s\n", u.edition, u.version, u.build, canon);
    int r;
    const char *step = "stage2";
    if ((r = write_verify(LBA_STAGE2, u.stage2, u.stage2_bytes)) == 0) {
        step = "the kernel";
        if ((r = write_verify(LBA_KERNEL, u.kernel, u.kernel_bytes)) == 0) {
            step = "the programs";
            r = write_verify(LBA_PACK, u.pack, u.pack_bytes);
        }
    }
    if (r == 0) {
        // last: the boot code and where the pack is (the table stays)
        step = "the boot sector";
        uint8_t mbr[512];
        if (sysdisk_read_sectors(0, 1, mbr) < 0) r = -2;
        else {
            memcpy(mbr, u.stage1, 438);
            memset(mbr + 8, 0, 56);                   // (the CD's El Torito table: zeros on a disk)
            uint32_t off = LBA_PACK * 512u, pb = u.pack_bytes;
            memcpy(mbr + 438, &off, 4);
            memcpy(mbr + 442, &pb, 4);
            mbr[510] = 0x55; mbr[511] = 0xAA;
            r = write_verify(0, mbr, 512);
        }
    }
    kfree(f);
    if (r != 0) {
        char b[200];
        ksnprintf(b, sizeof(b), "Writing %s to the disk failed (%s). " UPD_THIS " may not start: restore the VM snapshot, or install the update again before restarting.",
                  step, r == -3 ? "it did not read back the same" : "disk error");
        kprintf("[update] FAILED writing %s (%d)\n", step, r);
        fail(c, b);
        return;
    }
    vfs_unlink(canon);
    kprintf("[update] installed SmolOS %s %s: it starts at the next restart\n", u.edition, u.version);
    describe(c, &u);
    line(c, "ok", "1");
    cmd_out(c, "The update is installed. Restart to start the new version.");
}
