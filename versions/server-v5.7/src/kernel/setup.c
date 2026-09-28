// SmolOS Setup — the installer, plus first-boot account setup.
//
// Runs when the kernel was booted from the installer CD (bootinfo
// boot_sector_size == 2048). Looks like the classic blue text-mode
// setup of an early-2000s desktop OS, and unlike a cosmetic one it does
// the work:
//
//   1. Finds the first IDE disk (ATA primary master) and its size.
//   2. Writes an MBR partition table covering the disk.
//   3. Writes stage1 (the MBR boot code), stage2 and the kernel to the
//      disk-image layout stage1/stage2 expect (bytes 0, 2048, 34816).
//      The bytes come from the copies still sitting in low memory from
//      this very boot: stage1 at 0x7C00, stage2 at 0x8000 and the kernel
//      in stage2's load buffer at 0x10000. The kernel copy carries its
//      boot header, so its CRC32 is verified before it is written, and
//      every sector is read back and compared afterwards.
//   4. Formats SmolFS on the disk and seeds it with the doc set, a
//      welcome note and setup.cfg (first-boot marker).
//   5. Reboots. The installed system's first boot asks for a computer
//      name, a user name and a password (setup_oobe): the name goes into
//      setup.cfg, the account becomes the first Administrator in
//      C:\system\users.cfg (v5.4, users.c).
//
// "Repair" rewrites the boot code and kernel and leaves SmolFS alone.
//
// Everything here runs on the boot stack before the scheduler exists,
// with the PIT and keyboard IRQs on (kbd_getc blocks with hlt).

#include "kernel.h"
#ifdef SERVER_BUILD
#include "srv_bdev.h"
#endif
#include "vfs.h"
#include "fat32.h"
#include "io.h"
#include "smolos/version.h"
#include "includes.h"          // lib/crypto: explicit_bzero
#ifndef PIHOLE_BUILD
#include "users.h"
#endif

// What Setup's screens call the file system and the edition. v5.5: the
// disk has been FAT32 since v5.0 (the Pi-hole edition is frozen, the
// owner's decision, and keeps its old wording), and the Server
// edition's CD says so in its title.
#ifdef PIHOLE_BUILD
#define SETUP_FS    "SmolFS"
#elif defined(SERVER_BUILD)
#define SETUP_FS    "exFAT"          // v5.7: the owner, "make it exfat" (FAT32 only if exFAT cannot be made)
#include "srv_vol.h"
#else
#define SETUP_FS    "FAT32"
#endif
#ifdef SERVER_BUILD
#define SETUP_TITLE SMOLOS_NAME " " SMOLOS_EDITION_SERVER " " SMOLOS_VERSION_TAG " Setup"
#else
#define SETUP_TITLE SMOLOS_NAME " " SMOLOS_VERSION_TAG " Setup"
#endif

// ---- on-disk layout (must match Makefile / boot.asm / stage2.asm) ----
#define LAY_STAGE1_LBA    0
#define LAY_STAGE2_LBA    4              // byte 2048
#define LAY_STAGE2_BYTES  (32 * 1024)
#define LAY_KERNEL_LBA    68             // byte 34816
#define LAY_KERNEL_MAX    (574 * 1024)
#define LAY_PACK_LBA      2048           // v5.0: app pack (up to 2 MiB) right after the boot area
#define LAY_PART1_LBA     6144           // v5.0: FAT32 partition from 3 MiB to the end of the disk
#define LAY_MIN_SECTORS   (2177 + 16384) // SmolFS superblock + inodes + 8 MiB data

// ---- where this boot left the pristine images ----
#define MEM_STAGE1        0x7C00
#define MEM_STAGE2        0x8000
#define MEM_KERNEL        0x10000

// kernel boot header (entry.asm / patch_kheader.py)
#define KH_MAGIC          "SMOLKERN"
#define KH_IMAGE_SIZE     20
#define KH_CHECKSUM       32

// ---- screen ----
#define SC              2                 // 8x8 font scaled 2x: 64 cols x 48 rows on 1024x768
#define CELL            (8 * SC)
#define COL_BG          0x0000A8
#define COL_TXT         0xF8F8F8
#define COL_DIM         0xA8A8A8
#define COL_BAR         0xC0C0C0
#define COL_BARTXT      0x000000
#define COL_HILITE_BG   0xC0C0C0
#define COL_HILITE_FG   0x0000A8
#define COL_BOX         0xF8F8F8
#define COL_PROG        0xF8F800

static int g_cols, g_rows;

static void tx(int col, int row, const char *s, color_t fg) {
    gfx_text(col * CELL, row * CELL, s, fg, COL_BG, SC);
}
static void tx_bg(int col, int row, const char *s, color_t fg, color_t bg) {
    gfx_text(col * CELL, row * CELL, s, fg, bg, SC);
}
static void hline(int row, color_t c) {
    gfx_fill(0, row * CELL + CELL / 2 - SC, g_cols * CELL, 2 * SC, c);
}
static void screen(const char *status) {
    g_cols = (int)gfx_w() / CELL;
    g_rows = (int)gfx_h() / CELL;
    gfx_clear(COL_BG);
    tx(1, 0, SETUP_TITLE, COL_TXT);
    hline(1, COL_BAR);
    gfx_fill(0, (g_rows - 1) * CELL, g_cols * CELL, CELL, COL_BAR);
    tx_bg(2, g_rows - 1, status, COL_BARTXT, COL_BAR);
}
static void status(const char *s) {
    gfx_fill(0, (g_rows - 1) * CELL, g_cols * CELL, CELL, COL_BAR);
    tx_bg(2, g_rows - 1, s, COL_BARTXT, COL_BAR);
}
// Print a paragraph, wrapping at `width` columns on spaces. Returns the
// next free row.
static int para(int col, int row, int width, const char *s, color_t fg) {
    char line[128];
    while (*s) {
        int n = 0, last_sp = -1;
        while (s[n] && s[n] != '\n' && n < width && n < (int)sizeof(line) - 1) {
            if (s[n] == ' ') last_sp = n;
            n++;
        }
        int take = n;
        if (s[n] && s[n] != '\n' && last_sp > 0) take = last_sp;
        memcpy(line, s, take); line[take] = 0;
        tx(col, row++, line, fg);
        s += take;
        while (*s == ' ') s++;
        if (*s == '\n') s++;
    }
    return row;
}
static void progress_box(int row, const char *title, int pct) {
    int w = 44, x = (g_cols - w) / 2;
    gfx_fill(x * CELL - CELL / 2, row * CELL - CELL / 2, (w + 1) * CELL, 4 * CELL, COL_BG);
    gfx_rect(x * CELL - CELL / 2, row * CELL - CELL / 2, (w + 1) * CELL, 4 * CELL, COL_BOX);
    tx(x, row, title, COL_TXT);
    char b[8];
    ksnprintf(b, sizeof(b), "%3d%%", pct);
    tx(x + w - 4, row, b, COL_TXT);
    int bar_w = w * CELL, bar_x = x * CELL, bar_y = (row + 2) * CELL;
    gfx_fill(bar_x, bar_y, bar_w, CELL / 2 + 2, 0x000058);
    gfx_fill(bar_x, bar_y, bar_w * pct / 100, CELL / 2 + 2, COL_PROG);
}
static char wait_key(void) {
    char c = kbd_getc();
    if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    return c;
}

// ---- CRC32 (IEEE, same polynomial as zlib / patch_kheader.py) ----
static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n) {
    crc = ~crc;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

// ---- the in-memory payload ----
typedef struct {
    const uint8_t *stage1, *stage2, *kernel;
    uint32_t kernel_size;
    uint32_t kernel_crc;
} payload_t;

// Validate the copies stage1/stage2 left behind. Returns 0 and fills
// `p` on success, or a reason string.
static const char *payload_check(payload_t *p) {
    p->stage1 = (const uint8_t *)(uintptr_t)MEM_STAGE1;
    p->stage2 = (const uint8_t *)(uintptr_t)MEM_STAGE2;
    p->kernel = (const uint8_t *)(uintptr_t)MEM_KERNEL;
    if (p->stage1[510] != 0x55 || p->stage1[511] != 0xAA)
        return "the boot sector copy in memory has no 0x55AA signature";
    if (memcmp(p->kernel, KH_MAGIC, 8) != 0)
        return "no SMOLKERN header at the kernel load buffer (0x10000)";
    uint32_t size, crc;
    memcpy(&size, p->kernel + KH_IMAGE_SIZE, 4);
    memcpy(&crc,  p->kernel + KH_CHECKSUM, 4);
    if (size < 64 || size > LAY_KERNEL_MAX)
        return "kernel header reports an impossible image size";
    // CRC over the image with the checksum field zeroed.
    static const uint8_t zero4[4] = {0, 0, 0, 0};
    uint32_t c = 0;
    c = crc32_update(c, p->kernel, KH_CHECKSUM);
    c = crc32_update(c, zero4, 4);
    c = crc32_update(c, p->kernel + KH_CHECKSUM + 4, size - KH_CHECKSUM - 4);
    if (c != crc)
        return "kernel image in memory fails its CRC32 (memory corrupted?)";
    p->kernel_size = size;
    p->kernel_crc  = crc;
    return 0;
}

// ---- disk probing ----
typedef struct {
    int      present;
    uint32_t sectors;
    char     model[41];
    int      has_smolfs;     // a SmolOS volume (FAT32 boot sector labelled SMOLOS) at LAY_PART1_LBA
    int      has_boot;       // SMOLKERN header at the kernel LBA
} disk_t;

// v5.5: sysdisk_read_sectors() returns the number of sectors read, and this
// probe took only 0 for success: Setup never saw an installed system (no
// start from the disk with the CD left in, no Repair, no warning before
// formatting a disk with files). The Pi-hole edition is frozen (the
// owner's decision) and keeps the old test.
#ifdef PIHOLE_BUILD
#define PROBE_READ_OK(r) ((r) == 0)
#else
#define PROBE_READ_OK(r) ((r) >= 0)
#endif
static void probe_disk(disk_t *d) {
    memset(d, 0, sizeof(*d));
    if (!sysdisk_present()) return;
    d->present = 1;
    d->sectors = sysdisk_total_sectors();
    strncpy(d->model, sysdisk_model(), sizeof(d->model) - 1);
    uint8_t buf[512];
    if (d->sectors > LAY_PART1_LBA && PROBE_READ_OK(sysdisk_read_sectors(LAY_PART1_LBA, 1, buf))) {
        d->has_smolfs = buf[510] == 0x55 && buf[511] == 0xAA && !memcmp(buf + 82, "FAT32   ", 8);
#ifdef SERVER_BUILD
        if (buf[510] == 0x55 && buf[511] == 0xAA && !memcmp(buf + 3, "EXFAT   ", 8)) d->has_smolfs = 1;   // v5.7: C: as exFAT
#endif
    }
    if (d->sectors > LAY_KERNEL_LBA && PROBE_READ_OK(sysdisk_read_sectors(LAY_KERNEL_LBA, 1, buf)))
        d->has_boot = memcmp(buf, KH_MAGIC, 8) == 0;
}

// ---- writing ----
// Write `bytes` from `src` starting at `lba`, 512 B per sector, then
// read every sector back and compare. Progress callback per 8 sectors.
static int write_verify(uint32_t lba, const uint8_t *src, uint32_t bytes,
                        const char *title, int row) {
    uint32_t sectors = (bytes + 511) / 512;
    uint8_t sec[512];
    for (uint32_t i = 0; i < sectors; i++) {
        uint32_t off = i * 512, n = bytes - off < 512 ? bytes - off : 512;
        memset(sec, 0, 512);
        memcpy(sec, src + off, n);
        if (sysdisk_write_sectors(lba + i, 1, sec) < 0) return -1;
        if ((i & 7) == 0 || i + 1 == sectors)
            progress_box(row, title, (int)((i + 1) * 50 / sectors));
    }
    for (uint32_t i = 0; i < sectors; i++) {
        uint32_t off = i * 512, n = bytes - off < 512 ? bytes - off : 512;
        if (sysdisk_read_sectors(lba + i, 1, sec) < 0) return -2;
        if (memcmp(sec, src + off, n) != 0) return -3;
        if ((i & 7) == 0 || i + 1 == sectors)
            progress_box(row, title, 50 + (int)((i + 1) * 50 / sectors));
    }
    return 0;
}

static int write_mbr(const payload_t *p, uint32_t disk_sectors, int row) {
    uint8_t mbr[512];
    memcpy(mbr, p->stage1, 512);
    // Offsets 8..63 hold the El Torito boot info table on the CD copy;
    // on a disk stage1 ignores it. Zero it so the MBR is byte-identical
    // to build/boot.bin.
    memset(mbr + 8, 0, 56);
    // Partition 1: LBA 2048 .. end of disk (LBA28-capped), type 0xDA
    // "non-FS data", not bootable (BIOS runs the MBR code, not the
    // partition). Same entry scripts/write_mbr_part.py writes.
#ifdef SERVER_BUILD
    // v5.7: 48-bit disk addresses and exFAT (type 0x07): C: may reach
    // 2 TiB, the partition table's limit (do_install sets the type and
    // length again if C: had to be FAT32)
    uint32_t end = disk_sectors;
#else
    uint32_t end = disk_sectors < 0x0FFFFFFFu ? disk_sectors : 0x0FFFFFFFu;
#endif
    uint32_t len = end - LAY_PART1_LBA;
    uint8_t *e = mbr + 446;
    memset(e, 0, 64);
    e[0] = 0x00; e[1] = 0x00; e[2] = 0x02; e[3] = 0x00;
    e[4] = 0x0C; e[5] = 0xFE; e[6] = 0xFF; e[7] = 0xFF;     // 0x0C = FAT32 (LBA)
#ifdef SERVER_BUILD
    e[4] = 0x07;                                            // exFAT
#endif
    uint32_t lba = LAY_PART1_LBA;
    memcpy(e + 8, &lba, 4);
    memcpy(e + 12, &len, 4);
    // v4.0: app pack location (offsets 438/442) — where write_pack() puts it.
    uint32_t pack_bytes = 0;
    pak_image(&pack_bytes);
    uint32_t pack_off = pack_bytes ? LAY_PACK_LBA * 512u : 0;
    memcpy(mbr + 438, &pack_off, 4);
    memcpy(mbr + 442, &pack_bytes, 4);
    mbr[510] = 0x55; mbr[511] = 0xAA;
    return write_verify(LAY_STAGE1_LBA, mbr, 512, "Writing the master boot record", row);
}

// v4.0: the user programs. Written after the kernel (and in repair mode,
// where the MBR's pack fields are refreshed too).
static int write_pack(uint32_t disk_sectors, int row) {
    uint32_t bytes = 0;
    const void *img = pak_image(&bytes);
    if (!img || !bytes) return 0;                      // no pack on this medium: nothing to do
    uint32_t sectors = (bytes + 511) / 512;
    if ((uint64_t)LAY_PACK_LBA + sectors > disk_sectors) return -1;
    return write_verify(LAY_PACK_LBA, (const uint8_t *)img, bytes, "Copying the programs", row);
}

// ---- seed files ----
typedef struct { const char *name; const char *text; } setup_doc_t;
// Provided by asset_setupdocs.c (desktop flavour, generated from
// iso_root/*.TXT). Weak so the Pi-hole kernel links without it.
extern const setup_doc_t setup_docs[] __attribute__((weak));
extern const int setup_docs_count __attribute__((weak));

void web_ensure_files(void) __attribute__((weak));
static int seed_write(const char *path, const void *data, uint32_t n) { return vfs_write_file(path, data, n) < 0 ? -1 : 0; }
static int seed_files(int row) {
#ifdef SERVER_BUILD
    vfs_init();                                       // v5.7: C: from the partition table, as at every start (exFAT or FAT32)
#else
    if (fat_mount(LAY_PART1_LBA, 0) != 0) return -1;
    vfs_init();
#endif
    if (!vfs_uses_disk()) return -1;
    vfs_mkdir_p("/Users/Public"); vfs_mkdir_p("/www"); vfs_mkdir_p("/system"); vfs_mkdir_p("/Docs");   // v5.4: homes are made by the first start
    int total = 3 + (&setup_docs_count ? setup_docs_count : 0), done = 0;
    char ver[96];
    ksnprintf(ver, sizeof(ver), "SmolOS v%s\ninstalled by Setup\nflavour: %s\n",
              SMOLOS_VERSION_STR,
#ifdef PIHOLE_BUILD
              "pihole");
#else
              "xp");
#endif
    if (seed_write("/VERSION.TXT", ver, (uint32_t)strlen(ver)) < 0) return -2;
    progress_box(row, "Copying files", ++done * 100 / total);
    const char *welcome = "Welcome to SmolOS!\nThis disk was set up by SmolOS Setup.\n"
                          "See README.TXT for the layout.\n";
    if (seed_write("/welcome.txt", welcome, (uint32_t)strlen(welcome)) < 0) return -2;
    progress_box(row, "Copying files", ++done * 100 / total);
#ifdef SERVER_BUILD
    char motd[80];
    ksnprintf(motd, sizeof(motd), "%s on the %s disk - your edits survive reboots.\n", vol_c_fs() == FS_EXFAT ? "exFAT" : "FAT32", sysdisk_bus());
#else
    const char *motd = "FAT32 on IDE disk - your edits survive reboots.\n";
#endif
    if (seed_write("/motd.txt", motd, (uint32_t)strlen(motd)) < 0) return -2;
    if (web_ensure_files) web_ensure_files();         // v5.1: C:\\www with README.txt, site.cfg, index.html, 404.html
    const char *notes = "C:\\Users\\Public\n"
                        "Everyone who uses this computer can read and change the files here.\n"
                        "Your own files go in your folder, C:\\Users\\<your name>.\n";
    if (seed_write("/Users/Public/readme.txt", notes, (uint32_t)strlen(notes)) < 0) return -2;
    progress_box(row, "Copying files", ++done * 100 / total);
    if (&setup_docs_count) {
        for (int i = 0; i < setup_docs_count; i++) {
            char path[80]; ksnprintf(path, sizeof(path), "/Docs/%s", setup_docs[i].name);
            if (seed_write(path, setup_docs[i].text, (uint32_t)strlen(setup_docs[i].text)) < 0) return -2;
            progress_box(row, "Copying files", ++done * 100 / total);
        }
    }
    // First-boot marker: the installed system's first boot runs the
    // account screen and rewrites this file.
#ifdef SERVER_BUILD
    const char *cfg = "firstboot=1\ncomputer=SmolOS\n";      // v5.5: smolos.local until the setup wizard names it
#else
    const char *cfg = "firstboot=1\ncomputer=SMOLOS-PC\n";
#endif
    if (seed_write("/system/setup.cfg", cfg, (uint32_t)strlen(cfg)) < 0) return -2;
    return 0;
}

// ---- screens ----
static void fatal(const char *why) {
    screen("ESC=Quit Setup");
    int r = para(2, 3, g_cols - 4, "Setup cannot continue.", COL_TXT);
    r = para(2, r + 1, g_cols - 4, why, COL_TXT);
    para(2, r + 1, g_cols - 4, "Press ESC to leave Setup. SmolOS will start from the CD "
                               "without installing anything.", COL_DIM);
    for (;;) if (wait_key() == KEY_ESC) return;
}

// Returns 1 = install, 2 = repair, 0 = quit.
static int screen_welcome(const disk_t *d) {
    screen("ENTER=Continue   R=Repair   ESC=Quit");
    int r = 3;
    r = para(2, r, g_cols - 4, "Welcome to Setup.", COL_TXT);
    r = para(2, r + 1, g_cols - 4,
             "This part of the Setup program prepares SmolOS to run on your computer. "
#ifdef SERVER_BUILD
             "It writes the boot code and the kernel to a hard disk (IDE or SATA), creates "
#else
             "It writes the boot code and the kernel to the first IDE hard disk, creates "
#endif
             "the " SETUP_FS " file system and copies the starter files.", COL_TXT);
    r = para(4, r + 1, g_cols - 6, "* To set up SmolOS now, press ENTER.", COL_TXT);
    r = para(4, r + 1, g_cols - 6, "* To repair an existing SmolOS installation "
             "(rewrites the boot code and kernel, keeps your files), press R.", COL_TXT);
    r = para(4, r + 1, g_cols - 6, "* To quit Setup and start SmolOS from the CD "
             "without installing, press ESC.", COL_TXT);
    if (d->present) {
        char b[96];
        ksnprintf(b, sizeof(b), "Hard disk: %s, %u MB%s", d->model, d->sectors / 2048,
                  d->has_boot ? " (SmolOS is installed)" : "");
        para(2, r + 2, g_cols - 4, b, COL_DIM);
    } else {
#ifdef SERVER_BUILD
        para(2, r + 2, g_cols - 4, "Hard disk: none found (IDE or SATA)", COL_DIM);
#else
        para(2, r + 2, g_cols - 4, "Hard disk: none found on the primary IDE channel", COL_DIM);
#endif
    }
    for (;;) {
        char c = wait_key();
        if (c == KEY_ENTER) return 1;
        if (c == 'r') return 2;
        if (c == KEY_ESC) return 0;
    }
}

static int screen_license(void) {
    screen("A=I agree   ESC=I do not agree");
    int r = para(2, 3, g_cols - 4, "SmolOS Licensing Agreement", COL_TXT);
    r = para(2, r + 1, g_cols - 4,
        "MIT License\n\n"
        "Permission is hereby granted, free of charge, to any person obtaining a copy of this "
        "software and associated documentation files (the \"Software\"), to deal in the Software "
        "without restriction, including without limitation the rights to use, copy, modify, merge, "
        "publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons "
        "to whom the Software is furnished to do so, subject to the following conditions:\n\n"
        "The above copyright notice and this permission notice shall be included in all copies or "
        "substantial portions of the Software.\n\n"
        "THE SOFTWARE IS PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, "
        "INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR "
        "PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE "
        "FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR "
        "OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER "
        "DEALINGS IN THE SOFTWARE.", COL_TXT);
    para(2, r + 1, g_cols - 4, "The wallpaper is a CC0 photo; icons are drawn by the build. "
         "SmolOS is not affiliated with Microsoft.", COL_DIM);
    for (;;) {
        char c = wait_key();
        if (c == 'a') return 1;
        if (c == KEY_ESC) return 0;
    }
}

#ifdef SERVER_BUILD
// v5.7: more than one hard disk (IDE and SATA): which one SmolOS goes on.
// Up/Down moves, ENTER takes it (it becomes the system disk: probed again
// for an installation to repair or files to warn about). One disk: no
// question. 1 = go on, 0 = back to the welcome screen.
static int screen_pick(disk_t *d) {
    bdev_t *disks[BDEV_MAX];
    int n = 0, sel = 0;
    for (int i = 0; i < bdev_count(); i++) {
        bdev_t *x = bdev_at(i);
        if (x && x->kind == BDEV_DISK && x->sector_size == 512) { if (x == bdev_system()) sel = n; disks[n++] = x; }
    }
    if (n <= 1) return 1;
    for (;;) {
        screen("UP/DOWN=Choose   ENTER=Use this disk   ESC=Back");
        int r = para(2, 3, g_cols - 4, "This computer has more than one hard disk. Choose the one to install SmolOS on. "
                     "The others are not touched; they can be used as more volumes afterwards (Storage Manager).", COL_TXT);
        r++;
        for (int i = 0; i < n; i++) {
            char b[120];
            ksnprintf(b, sizeof(b), "%-6s %-5s %-15s %8lu MB  %s", disks[i]->name, disks[i]->bus, disks[i]->where,
                      (unsigned long)(disks[i]->sectors / 2048), disks[i]->model);
            if (i == sel) tx_bg(4, r + i, b, COL_HILITE_FG, COL_HILITE_BG);
            else tx(4, r + i, b, COL_TXT);
        }
        char c = wait_key();
        if (c == KEY_UP && sel > 0) sel--;
        else if (c == KEY_DOWN && sel < n - 1) sel++;
        else if (c == KEY_ESC) return 0;
        else if (c == KEY_ENTER) {
            bdev_set_system(disks[sel]);
            probe_disk(d);
            kprintf("[setup] installing on %s (%s %s)\n", disks[sel]->name, disks[sel]->bus, disks[sel]->where);
            return 1;
        }
    }
}
#endif

// Returns 1 to proceed on this disk, 0 to quit.
static int screen_disk(const disk_t *d, int repair) {
    screen("ENTER=Install   ESC=Quit");
#ifdef SERVER_BUILD
    int r = para(2, 3, g_cols - 4,
        "The following list shows the hard disk Setup will use and what it will do with it.", COL_TXT);
    char b[120];
    bdev_t *sd = bdev_system();
    ksnprintf(b, sizeof(b), "%u MB  %s  %s %s  [%s]", d->sectors / 2048, sd ? sd->name : "?", sd ? sd->bus : "", sd ? sd->where : "", d->model);
#else
    int r = para(2, 3, g_cols - 4,
        "The following list shows the hard disk on this computer and what Setup will do with it. "
        "SmolOS installs on the first IDE disk (primary master).", COL_TXT);
    char b[120];
    ksnprintf(b, sizeof(b), "%u MB  Disk 0  IDE primary master  [%s]", d->sectors / 2048, d->model);
#endif
    tx_bg(4, r + 1, b, COL_HILITE_FG, COL_HILITE_BG);
    r += 3;
    if (d->has_smolfs) {
        ksnprintf(b, sizeof(b), "    C:  Partition1  [" SETUP_FS "]  %s", d->has_boot ? "SmolOS installed" : "files present");
        r = para(4, r, g_cols - 6, b, COL_TXT);
    } else {
        r = para(4, r, g_cols - 6, "    Unpartitioned space", COL_TXT);
    }
    r++;
    if (repair) {
#ifdef SERVER_BUILD
        r = para(2, r, g_cols - 4, "Repair: Setup will rewrite the master boot record, stage2 and "
                 "the kernel. C: and every file on it are left alone.", COL_TXT);
#else
        r = para(2, r, g_cols - 4, "Repair: Setup will rewrite the master boot record, stage2 and "
                 "the kernel. The FAT32 partition and every file on it are left alone.", COL_TXT);
#endif
    } else if (d->has_smolfs) {
        r = para(2, r, g_cols - 4, "WARNING: this disk already contains a " SETUP_FS " file system. "
                 "Setup will create a new partition table, format the partition and "
                 "ALL FILES ON IT WILL BE LOST.", COL_PROG);
        status("F=Format and install   ESC=Quit");
        for (;;) {
            char c = wait_key();
            if (c == 'f') return 1;
            if (c == KEY_ESC) return 0;
        }
    } else {
#ifdef SERVER_BUILD
        r = para(2, r, g_cols - 4, "Setup will create a partition table, write the boot code and "
                 "kernel, and format the partition with the exFAT file system "
                 "(folders, long names, big files; Windows, macOS and Linux read it too).", COL_TXT);
#else
        r = para(2, r, g_cols - 4, "Setup will create a partition table, write the boot code and "
                 "kernel, and format the partition with the FAT32 file system "
                 "(folders, long names, files of any size; readable by other systems).", COL_TXT);
#endif
    }
    for (;;) {
        char c = wait_key();
        if (c == KEY_ENTER) return 1;
        if (c == KEY_ESC) return 0;
    }
}

static const char *do_install(const payload_t *p, const disk_t *d, int repair) {
    screen("Please wait while Setup copies files to your hard disk...");
    int r = 3;
    r = para(2, r, g_cols - 4, repair ? "Setup is repairing your SmolOS installation."
                                      : "Setup is installing SmolOS on your hard disk.", COL_TXT);
    r = para(2, r + 1, g_cols - 4, "This might take a minute. Do not turn off the computer.", COL_DIM);
    int box = r + 3;
    if (!repair) {
        progress_box(box, "Creating the partition table", 0);
        if (write_mbr(p, d->sectors, box) != 0) return "writing the master boot record failed";
    } else {
        // Repair keeps the partition table on the disk; only refresh the
        // 446 bytes of boot code.
        uint8_t mbr[512];
        if (sysdisk_read_sectors(0, 1, mbr) < 0) return "reading the master boot record failed";
        memcpy(mbr, p->stage1, 438);                 // code only; pack fields + table stay
        memset(mbr + 8, 0, 56);
        mbr[510] = 0x55; mbr[511] = 0xAA;
        if (write_verify(0, mbr, 512, "Rewriting the boot code", box) != 0)
            return "writing the master boot record failed";
    }
    kprintf("[setup] MBR written\n");
    if (write_verify(LAY_STAGE2_LBA, p->stage2, LAY_STAGE2_BYTES, "Copying stage2", box) != 0)
        return "writing stage2 failed (or it did not read back identically)";
    kprintf("[setup] stage2 written (%u bytes)\n", (unsigned)LAY_STAGE2_BYTES);
    if (write_verify(LAY_KERNEL_LBA, p->kernel, p->kernel_size, "Copying the kernel", box) != 0)
        return "writing the kernel failed (or it did not read back identically)";
    kprintf("[setup] kernel written (%u bytes, crc %x)\n", (unsigned)p->kernel_size, (unsigned)p->kernel_crc);
    if (write_pack(d->sectors, box) != 0) return "writing the app pack failed (disk too small?)";
    if (repair) {
        // Refresh the MBR's pack fields; the rest of the MBR was just rewritten.
        uint8_t mbr[512];
        if (sysdisk_read_sectors(0, 1, mbr) < 0) return "reading the master boot record failed";
        uint32_t pack_bytes = 0; pak_image(&pack_bytes);
        uint32_t pack_off = pack_bytes ? LAY_PACK_LBA * 512u : 0;
        memcpy(mbr + 438, &pack_off, 4); memcpy(mbr + 442, &pack_bytes, 4);
        if (sysdisk_write_sectors(0, 1, mbr) < 0) return "writing the master boot record failed";
    }
    {
        uint32_t pb = 0; pak_image(&pb);
        kprintf("[setup] app pack written (%u bytes)\n", (unsigned)pb);
    }
    if (!repair) {
#ifdef SERVER_BUILD
        // v5.7: exFAT. FAT32 only if exFAT could not be made (then at most
        // 1 TiB, its 4 KiB clusters' limit): the partition table says which.
        progress_box(box, "Formatting the partition (exFAT)", 0);
        if (d->sectors <= LAY_PART1_LBA + 4096 || vfs_remake_volume_fs(LAY_PART1_LBA, d->sectors - LAY_PART1_LBA, FS_EXFAT) != 0)
            return "formatting the partition failed";
        {
            uint8_t mbr[512];
            uint32_t lba, len;
            if (vol_c_partition(&lba, &len) < 0 || sysdisk_read_sectors(0, 1, mbr) < 0) return "reading the master boot record failed";
            mbr[446 + 4] = vol_c_fs() == FS_EXFAT ? 0x07 : 0x0C;
            memcpy(mbr + 446 + 12, &len, 4);
            if (write_verify(0, mbr, 512, "Formatting the partition", box) != 0) return "writing the master boot record failed";
        }
        progress_box(box, "Formatting the partition (exFAT)", 100);
        kprintf("[setup] %s formatted\n", vol_c_fs() == FS_EXFAT ? "exFAT" : "FAT32");
#else
        progress_box(box, "Formatting the partition (FAT32)", 0);
        if (d->sectors <= LAY_PART1_LBA + 4096 || fat_mkfs(LAY_PART1_LBA, d->sectors - LAY_PART1_LBA, "SMOLOS") != 0)
            return "formatting the FAT32 partition failed";
        progress_box(box, "Formatting the partition (FAT32)", 100);
        kprintf("[setup] FAT32 formatted\n");
#endif
        progress_box(box, "Copying files", 0);
        int e = seed_files(box);
        if (e != 0) return "copying the starter files to the disk failed";
#ifdef SERVER_BUILD
        vfs_sync();                                  // v5.7: what the RAM cache holds goes to the disk before the restart
#endif
        kprintf("[setup] files seeded\n");
    }
    progress_box(box, "Done", 100);
    return 0;
}

static void screen_done(int repair) {
    screen("ENTER=Restart now");
    int r = para(2, 3, g_cols - 4, repair ? "Setup has repaired your SmolOS installation."
                                          : "Setup has installed SmolOS on your computer.", COL_TXT);
    r = para(2, r + 1, g_cols - 4, "Remove the CD from the drive (or set the hard disk first in the "
             "boot order) and restart. Your computer will restart automatically in 15 seconds.",
             COL_TXT);
    if (!repair)
#ifdef SERVER_BUILD
        para(2, r + 1, g_cols - 4, "On the first start the screen shows the server's address: "
             "open it in a web browser to set the server up.", COL_DIM);
#else
        para(2, r + 1, g_cols - 4, "On the first start SmolOS asks for a computer name, a user "
             "name and a password.", COL_DIM);
#endif
    kprintf("[setup] complete; rebooting\n");
    uint64_t end = pit_ticks() + 1500;
    while (pit_ticks() < end) {
        if (kbd_poll() == KEY_ENTER) break;
        __asm__ __volatile__("hlt");
    }
    power_reboot();
}

// ---- entry points --------------------------------------------------
int setup_should_run(const boot_info_t *bi) {
    if (!bi) return 0;
    if (boot_text_only()) return 0;              // needs the framebuffer
    return bi->boot_sector_size == 2048;         // booted from the El Torito CD
}

void setup_run(const boot_info_t *bi) {
    (void)bi;
    kprintf("[setup] booted from CD (drive 0x%x) — running Setup\n", (unsigned)bi->boot_drive);
    disk_t d;
    probe_disk(&d);

    // A disk that already carries SmolOS: give the user the choice XP
    // gave ("Press any key to boot from CD"), defaulting to the disk.
    if (d.present && d.has_boot && d.has_smolfs) {
#ifdef PIHOLE_BUILD
        screen("Any key=Run Setup   (starting SmolOS from the hard disk otherwise)");
#else
        screen("Any key=Run Setup   (else SmolOS starts from the hard disk)");   // v5.5: fits the bar (64 columns)
#endif
        para(2, 3, g_cols - 4, "SmolOS is already installed on this computer's hard disk.", COL_TXT);
        int r = para(2, 5, g_cols - 4, "Press any key to run Setup (reinstall or repair). Otherwise "
                     "SmolOS starts from the hard disk in 10 seconds.", COL_TXT);
        uint64_t end = pit_ticks() + 1000;
        int pressed = 0;
        while (pit_ticks() < end) {
            if (kbd_poll()) { pressed = 1; break; }
            char b[40];
            ksnprintf(b, sizeof(b), "Starting in %2u s", (unsigned)((end - pit_ticks()) / 100 + 1));
            tx(2, r + 1, b, COL_DIM);
            __asm__ __volatile__("hlt");
        }
        if (!pressed) { kprintf("[setup] skipped (booting the installed system)\n"); return; }
    }

    for (;;) {
        int mode = screen_welcome(&d);
        if (mode == 0) { kprintf("[setup] quit by user\n"); return; }
        if (!screen_license()) continue;
#ifdef SERVER_BUILD
        if (!d.present) { fatal("Setup did not find any hard disk. "
                                "Attach a disk (IDE or SATA) and start Setup again."); return; }
        if (!screen_pick(&d)) continue;                 // v5.7: several disks: which one
#else
        if (!d.present) { fatal("Setup did not find any hard disk drive on the primary IDE channel. "
                                "Attach a disk (IDE, primary master) and start Setup again."); return; }
#endif
        uint32_t pack_bytes = 0; pak_image(&pack_bytes);
        uint32_t need = LAY_MIN_SECTORS;
        if (pack_bytes) need = LAY_PACK_LBA + (pack_bytes + 511) / 512;
        if (d.sectors < need) {
            fatal("The hard disk is too small. SmolOS needs at least 16 MB."); return;
        }
        int repair = mode == 2;
        if (repair && !d.has_boot) {
            fatal("There is no SmolOS installation on the hard disk to repair. "
                  "Run Setup again and choose a full installation."); return;
        }
        if (!screen_disk(&d, repair)) continue;
        payload_t p;
        const char *why = payload_check(&p);
        if (why) { fatal(why); return; }
        why = do_install(&p, &d, repair);
        if (why) { fatal(why); return; }
        screen_done(repair);
    }
}

// ---- first boot and the computer name -------------------------------
// v5.4: the accounts live in users.c (C:\system\users.cfg). setup.cfg
// keeps the computer name and the first-boot marker; the account fields
// an older setup.cfg has are read once by users.c, to upgrade them.
#ifdef SERVER_BUILD
static char g_computer[32] = "SmolOS";      // v5.5: answers as smolos.local until setup names it
#else
static char g_computer[32] = "SMOLOS-PC";
#endif
static int  g_firstboot;
#ifndef PIHOLE_BUILD
static int  g_desktop;                      // v5.5 Server edition: 1 = the desktop on the computer's own screen
#endif

static void cfg_load(void) {
    char buf[512];
    uint32_t old = cred_enter_system();
    int n = fs_read("/system/setup.cfg", buf, sizeof(buf) - 1);
    cred_leave(old);
    g_firstboot = 0;
    if (n <= 0) return;
    buf[n] = 0;
    char *save = 0;
    for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(0, "\n", &save)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        const char *v = eq + 1;
        if (!strcmp(line, "firstboot")) g_firstboot = v[0] == '1';
        else if (!strcmp(line, "computer") && v[0]) { strncpy(g_computer, v, sizeof(g_computer) - 1); g_computer[sizeof(g_computer) - 1] = 0; }
#ifndef PIHOLE_BUILD
        else if (!strcmp(line, "desktop")) g_desktop = v[0] == '1';
#endif
    }
    explicit_bzero(buf, sizeof(buf));
}

int setup_first_boot(void) { cfg_load(); return g_firstboot; }
const char *setup_computer_name(void) { return g_computer; }

#ifndef PIHOLE_BUILD
static int cfg_save(void) {
    char buf[120];
    ksnprintf(buf, sizeof(buf), "firstboot=0\ncomputer=%s\ndesktop=%d\n", g_computer, g_desktop);
    uint32_t old = cred_enter_system();
    int r = fs_write("/system/setup.cfg", buf, (uint32_t)strlen(buf));
    cred_leave(old);
    return r;
}

// v5.5: the Desktop Edition always shows its desktop; the Server edition
// only when an Administrator turned it on (web admin > Hardware & Power,
// or the Terminal's `desktop on`).
int setup_desktop_on(void) {
#ifdef SERVER_BUILD
    return g_desktop;
#else
    return 1;
#endif
}
int setup_set_desktop(int on) {
    if (!users_caller_is_admin()) return USERS_EDENIED;
    g_desktop = on ? 1 : 0;
    return cfg_save() < 0 ? USERS_ESAVE : 0;
}

// v5.5: 1-15 letters, digits and '-' (a NetBIOS-sized name that is also a
// valid host name), not starting or ending with '-'.
int setup_name_valid(const char *n) {
    int l = (int)strlen(n);
    if (l < 1 || l > 15 || n[0] == '-' || n[l - 1] == '-') return 0;
    for (int i = 0; i < l; i++) {
        char c = n[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-')) return 0;
    }
    return 1;
}
int setup_set_computer_name(const char *name) {
    if (!users_caller_is_admin()) return USERS_EDENIED;
    if (!name || !setup_name_valid(name)) return USERS_EINVAL;
    strncpy(g_computer, name, sizeof(g_computer) - 1);
    g_computer[sizeof(g_computer) - 1] = 0;
    g_firstboot = 0;
    if (cfg_save() < 0) return USERS_ESAVE;
    kprintf("[setup] computer name is now '%s'\n", g_computer);
    extern void mdns_name_changed(void);
    mdns_name_changed();
    return 0;
}

// Three fields, Tab/Enter to move on, Enter on the last one finishes.
static void oobe_draw(int W, int H, const char *f0, const char *f1, const char *m2, const char *m3, int field, const char *err) {
    gfx_gradient_v(0, 0, W, H, COL_XP_WELCOME_A, COL_XP_WELCOME_B);
    gfx_fill(0, 0, W, 90, COL_XP_WELCOME_BAND);
    gfx_fill(0, 90, W, 2, COL_XP_WELCOME_LINE);
    gfx_fill(0, H - 70, W, 70, COL_XP_WELCOME_BAND);
    gfx_fill(0, H - 70, W, 2, COL_XP_WELCOME_LINE);
    gfx_text_bold(40, 36, "Welcome to " SMOLOS_NAME, COL_WHITE, 2);
    int x = W / 2 - 260, y = 150;
    gfx_text_bold(x, y, "Let's spend a few minutes setting up your computer.", COL_WHITE, 1);
    y += 30;
    gfx_text_t(x, y, "Setup needs a name for this computer and for you. Your account is the", 0xDCE6FA, 1);
    gfx_text_t(x, y + 12, "computer's first Administrator. The password is optional; leave both", 0xDCE6FA, 1);
    gfx_text_t(x, y + 24, "password boxes empty to log on without one.", 0xDCE6FA, 1);
    const char *labels[4] = { "Computer name:", "Your name:", "Password:", "Confirm password:" };
    const char *vals[4] = { f0, f1, m2, m3 };
    y += 50;
    for (int i = 0; i < 4; i++) {
        gfx_text_t(x, y + 6, labels[i], COL_WHITE, 1);
        gfx_fill(x + 170, y, 300, 24, COL_WHITE);
        gfx_rect(x + 170, y, 300, 24, field == i ? 0xF0A030 : 0x7F9DB9);
        gfx_text(x + 176, y + 8, vals[i], COL_BLACK, COL_WHITE, 1);
        if (field == i) gfx_fill(x + 176 + (int)strlen(vals[i]) * 8, y + 5, 2, 14, COL_BLACK);
        y += 40;
    }
    if (err) gfx_text_t(x, y + 4, err, 0xFFD060, 1);
    gfx_text_t(x, H - 70 + 31, "Tab = next field    Enter = finish    (the password is kept only as a PBKDF2 record)", 0xC8D8F8, 1);
}

void setup_oobe(char *user_out, int user_max) {
    int W = (int)gfx_w(), H = (int)gfx_h();
    char f[4][64] = { "SMOLOS-PC", "", "", "" };
    char mask[2][64] = { "", "" };
    int len[4] = { 9, 0, 0, 0 };
    int field = 0;
    const char *err = 0;
    for (;;) {
        oobe_draw(W, H, f[0], f[1], mask[0], mask[1], field, err);
        char c = kbd_getc();
        if (c == KEY_ENTER || c == KEY_TAB || c == KEY_DOWN) {
            if (c == KEY_ENTER && field == 3) {
                if (len[1] == 0) { err = "Please type your name."; field = 1; continue; }
                if (!acc_name_valid(f[1])) { err = "Use 1 to 20 letters, digits, '.', '_' or '-' for your name."; field = 1; continue; }
                if (strcmp(f[2], f[3]) != 0) { err = "The passwords do not match."; field = 2; continue; }
                break;
            }
            field = (field + 1) % 4; err = 0; continue;
        }
        if (c == KEY_UP) { field = (field + 3) % 4; continue; }
        if (c == KEY_BACKSPACE) {
            if (len[field] > 0) { f[field][--len[field]] = 0; if (field >= 2) mask[field - 2][len[field]] = 0; }
        } else if (c >= 0x20 && c <= 0x7E && c != '=' && c != '\n') {
            int max = field == 0 ? 15 : field == 1 ? 20 : 40;
            if (len[field] < max) {
                f[field][len[field]] = c; f[field][len[field] + 1] = 0;
                if (field >= 2) { mask[field - 2][len[field]] = '*'; mask[field - 2][len[field] + 1] = 0; }
                len[field]++;
            }
        }
    }
    strncpy(g_computer, f[0], sizeof(g_computer) - 1);
    g_computer[sizeof(g_computer) - 1] = 0;
    int uid = users_first_account(f[1], f[2]);
    explicit_bzero(f[2], sizeof(f[2])); explicit_bzero(f[3], sizeof(f[3]));
    g_firstboot = 0;
    if (cfg_save() < 0) kprintf("[setup] WARN: could not save setup.cfg\n");
    if (uid < 0) kprintf("[setup] WARN: could not make the account '%s': %s\n", f[1], users_strerror(uid));
    else kprintf("[setup] first boot: computer='%s' user='%s' (Administrator) password=%s\n",
                 g_computer, f[1], len[2] ? "set" : "none");
    int n = (int)strlen(f[1]);
    if (n > user_max - 1) n = user_max - 1;
    memcpy(user_out, f[1], (size_t)n);
    user_out[n] = 0;
}
#endif
