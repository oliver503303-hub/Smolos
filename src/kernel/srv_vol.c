// SmolOS Server — volumes (v5.7). See srv_vol.h.
//
// The owner, 2026-09-25: "be able to add different drives ... make it
// exfat". C: is the first partition of the system disk (srv_bdev.c), as
// always; every other disk with a FAT32 or exFAT volume (in its first MBR
// partition of that kind, or on the whole disk) is mounted at
// C:\Volumes\<name>, the name being the volume's label (or the disk's
// name when it has none). Storage Manager (`volume ...`) makes a volume on
// an empty disk (exFAT, unless asked for FAT32), ejects, mounts, renames,
// checks and erases them.
//
// Everything here runs under vfs.c's lock, like fat32.c: the FAT32 calls
// act on the context fat_use() chose, and choosing it is the first thing
// each call does. exFAT volumes each have their own state (srv_exfat.c).
// Times: FAT32 keeps local time (as the clock does); exFAT keeps UTC, which
// other systems expect, so its times are turned into local ones here.
#include "kernel.h"
#include "srv_vol.h"
#include "srv_bdev.h"
#include "bcache.h"
#include "cmdshell.h"

// ---- until the exFAT driver is linked in (srv_exfat.c defines these)
#define WEAK __attribute__((weak))
WEAK int  exfat_probe(const uint8_t s[512]) { (void)s; return 0; }
WEAK int  exfat_mount(const exfat_io_t *io, uint64_t l, uint64_t n, exfat_vol_t **o, int *d) { (void)io; (void)l; (void)n; (void)o; (void)d; return -1; }
WEAK void exfat_unmount(exfat_vol_t *v) { (void)v; }
WEAK int  exfat_mkfs(const exfat_io_t *io, uint64_t l, uint64_t n, const char *lb) { (void)io; (void)l; (void)n; (void)lb; return -1; }
WEAK int  exfat_lookup(exfat_vol_t *v, const char *p, exfat_ent_t *o) { (void)v; (void)p; (void)o; return -1; }
WEAK int  exfat_readdir(exfat_vol_t *v, const char *p, uint32_t i, exfat_dirent_t *o) { (void)v; (void)p; (void)i; (void)o; return -1; }
WEAK int  exfat_create(exfat_vol_t *v, const char *p, int d, exfat_ent_t *o) { (void)v; (void)p; (void)d; (void)o; return -1; }
WEAK int  exfat_unlink(exfat_vol_t *v, const char *p) { (void)v; (void)p; return -1; }
WEAK int  exfat_rename(exfat_vol_t *v, const char *a, const char *b) { (void)v; (void)a; (void)b; return -1; }
WEAK int64_t exfat_read(exfat_vol_t *v, exfat_ent_t *e, uint64_t o, void *b, uint32_t n) { (void)v; (void)e; (void)o; (void)b; (void)n; return -1; }
WEAK int64_t exfat_write(exfat_vol_t *v, exfat_ent_t *e, uint64_t o, const void *b, uint32_t n) { (void)v; (void)e; (void)o; (void)b; (void)n; return -1; }
WEAK int  exfat_truncate(exfat_vol_t *v, exfat_ent_t *e, uint64_t s) { (void)v; (void)e; (void)s; return -1; }
WEAK int  exfat_set_mtime(exfat_vol_t *v, const char *p, uint32_t t) { (void)v; (void)p; (void)t; return -1; }
WEAK uint64_t exfat_total_bytes(exfat_vol_t *v) { (void)v; return 0; }
WEAK uint64_t exfat_free_bytes(exfat_vol_t *v) { (void)v; return 0; }
WEAK const char *exfat_label(exfat_vol_t *v) { (void)v; return ""; }
WEAK int  exfat_set_label(exfat_vol_t *v, const char *l) { (void)v; (void)l; return -1; }
WEAK int  exfat_prealloc(exfat_vol_t *v, exfat_ent_t *e, uint64_t b) { (void)v; (void)e; (void)b; return -1; }
WEAK int  exfat_extents(exfat_vol_t *v, exfat_ent_t *e, exfat_extent_t *o, int m) { (void)v; (void)e; (void)o; (void)m; return -1; }
WEAK int  exfat_put_away(exfat_vol_t *v) { (void)v; return -1; }
WEAK void exfat_synced(exfat_vol_t *v) { (void)v; }
WEAK int  exfat_check(exfat_vol_t *v, int r, char *rep, int cap) { (void)v; (void)r; if (cap > 0) rep[0] = 0; return -1; }

typedef struct {
    int         used;
    char        name[VOL_NAME];      // "" for C:
    int         fs;
    bdev_t     *dev;
    uint64_t    lba, sectors;        // where on the disk
    int         part;                // its MBR partition (1-4), 0 = the whole disk
    fat_vol_t  *fat;
    exfat_vol_t *ex;
    exfat_io_t  io;
} vol_t;
static vol_t g_vol[VOL_MAX];         // [0] = C:

static int tz_secs(void) { extern int ntp_tz(void); return ntp_tz() * 60; }

// ---------------------------------------------------------------- exFAT's disk
static int ex_read(void *dev, uint64_t lba, uint32_t n, void *buf) {
    bdev_t *d = (bdev_t *)dev;
    for (uint32_t done = 0; done < n; ) {                 // (the cache takes 128 sectors a call)
        uint32_t k = n - done < ATA_MAX_SECTORS ? n - done : ATA_MAX_SECTORS;
        if (bcache_read_dev(d, lba + done, k, (uint8_t *)buf + (uint64_t)done * 512) != (int)k) return -1;
        done += k;
    }
    return 0;
}
// (write-back: file data and the file system's structures told apart, so a
// flush round writes the data first; srv_bcache.c)
static int ex_write(void *dev, uint64_t lba, uint32_t n, const void *buf, int kind) {
    bdev_t *d = (bdev_t *)dev;
    int bk = kind == EXFAT_META ? BC_META : BC_DATA;
    for (uint32_t done = 0; done < n; ) {
        uint32_t k = n - done < ATA_MAX_SECTORS ? n - done : ATA_MAX_SECTORS;
        if (bcache_write_kind(d, lba + done, k, (const uint8_t *)buf + (uint64_t)done * 512, bk) != (int)k) return -1;
        done += k;
    }
    return 0;
}
// the driver's own flush (put away, the first change after a mount): the
// cache's dirty blocks of that disk first, then the disk's
static int ex_flush(void *dev) { return bcache_sync(((bdev_t *)dev)->id) < 0 ? -1 : bdev_flush((bdev_t *)dev); }
static uint32_t ex_now(void) { return (uint32_t)(rtc_unix_now() - (int64_t)tz_secs()); }
static void ex_io(exfat_io_t *io, bdev_t *d) { io->dev = d; io->read = ex_read; io->write = ex_write; io->flush = ex_flush; io->now = ex_now; }

// ---------------------------------------------------------------- names
static int lc(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int ieqn(const char *a, const char *b, int n) {
    for (int i = 0; i < n; i++) if (lc((unsigned char)a[i]) != lc((unsigned char)b[i]) || !a[i]) return 0;
    return 1;
}
static int ieq(const char *a, const char *b) { int n = (int)strlen(a); return (int)strlen(b) == n && ieqn(a, b, n); }
// a volume's folder name from its label: letters, digits, - and _ (others
// become -); empty: the disk's name
static void vol_name_from(const char *label, const char *fallback, char *out) {
    int n = 0;
    for (const char *p = label; p && *p && n < VOL_NAME - 4; p++) {
        char ch = *p;
        int ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
        out[n++] = ok ? ch : '-';
    }
    while (n > 0 && out[n - 1] == '-') n--;
    out[n] = 0;
    if (!n) { strncpy(out, fallback, VOL_NAME - 4); out[VOL_NAME - 4] = 0; }
    // unique among the mounted volumes (and never "Volumes" itself)
    char base[VOL_NAME];
    strcpy(base, out);
    for (int k = 2; k < 100; k++) {
        int clash = 0;
        for (int i = 1; i < VOL_MAX; i++) if (g_vol[i].used && ieq(g_vol[i].name, out)) clash = 1;
        if (!clash) return;
        ksnprintf(out, VOL_NAME, "%s-%d", base, k);
    }
}

// which volume a canonical path is on; *rel = the path on it
static int which(const char *canon, const char **rel) {
    if (canon && ieqn(canon, "/Volumes/", 9)) {
        const char *n = canon + 9, *e = n;
        while (*e && *e != '/') e++;
        int len = (int)(e - n);
        for (int i = 1; i < VOL_MAX; i++)
            if (g_vol[i].used && (int)strlen(g_vol[i].name) == len && ieqn(g_vol[i].name, n, len)) { *rel = *e ? e : "/"; return i; }
    }
    *rel = canon;
    return 0;
}
static vol_t *V_of(int i) { return i >= 0 && i < VOL_MAX && g_vol[i].used ? &g_vol[i] : 0; }
static void use(vol_t *v) { if (v->fs == FS_FAT32) fat_use(v->fat); }
int vol_is_mount(const char *canon) {
    const char *rel;
    if (canon && ieq(canon, "/Volumes")) return 1;
    int i = which(canon, &rel);
    return i > 0 && !strcmp(rel, "/");
}

// ---------------------------------------------------------------- mounting
// probe [lba, lba+n) of d: FS_FAT32 / FS_EXFAT / FS_NONE
static int probe(bdev_t *d, uint64_t lba) {
    uint8_t s[512];
    if (bdev_read(d, lba, 1, s) != 1) return FS_NONE;
    if (exfat_probe(s)) return FS_EXFAT;
    uint16_t bps; memcpy(&bps, s + 11, 2);
    if (s[510] == 0x55 && s[511] == 0xAA && bps == 512 && !memcmp(s + 82, "FAT32   ", 8)) return FS_FAT32;
    return FS_NONE;
}
static int mount(vol_t *v, bdev_t *d, uint64_t lba, uint64_t n, int fs, int is_c) {
    memset(v, 0, sizeof(*v));
    v->dev = d; v->lba = lba; v->sectors = n; v->fs = fs;
    if (fs == FS_FAT32) {
        if (lba > 0xFFFFFFFFull || n > 0xFFFFFFFFull) return -1;
        v->fat = is_c ? fat_vol0() : fat_vol_new(d);
        if (!v->fat) return -1;
        fat_use(v->fat);
        if (fat_mount((uint32_t)lba, (uint32_t)n) < 0) { if (!is_c) fat_vol_free(v->fat); v->fat = 0; return -1; }
    } else if (fs == FS_EXFAT) {
        ex_io(&v->io, d);
        int dirty = 0;
        if (exfat_mount(&v->io, lba, n, &v->ex, &dirty) < 0) return -1;
        if (dirty) {
            // not put away cleanly (a power cut, a crash): repaired before use
            char rep[200];
            int r = exfat_check(v->ex, 1, rep, sizeof(rep));
            kprintf("[vol] %s was not put away cleanly: checked%s%s\n", is_c ? "C:" : d->name, r > 0 ? " and repaired: " : "", r > 0 ? rep : "");
        }
    } else return -1;
    v->used = 1;
    return 0;
}
static void unmount(vol_t *v) {
    if (!v->used) return;
    if (v->fs == FS_FAT32) { fat_use(v->fat); fat_put_away(); fat_unmount(); if (v != &g_vol[0]) fat_vol_free(v->fat); fat_use(0); }
    else if (v->fs == FS_EXFAT) { exfat_put_away(v->ex); exfat_unmount(v->ex); }
    if (v->dev) bcache_drop_dev(v->dev->id);             // (it writes what is still dirty first)
    v->used = 0;
}

static int mbr_part(bdev_t *d, int k, uint64_t *lba, uint64_t *n, uint8_t *type) {
    uint8_t s[512];
    if (bdev_read(d, 0, 1, s) != 1 || s[510] != 0x55 || s[511] != 0xAA) return -1;
    const uint8_t *e = s + 446 + 16 * k;
    uint32_t l, c; memcpy(&l, e + 8, 4); memcpy(&c, e + 12, 4);
    if (!e[4] || !l || !c || (uint64_t)l + c > d->sectors) return -1;
    *lba = l; *n = c; *type = e[4];
    return 0;
}

int vol_mount_c(void) {
    bdev_t *d = bdev_system();
    uint64_t lba, n; uint8_t type;
    unmount(&g_vol[0]);                                   // (Setup mounts C: again after formatting it)
    if (!d || mbr_part(d, 0, &lba, &n, &type) < 0) return -1;
    int fs = probe(d, lba);
    if (fs == FS_NONE || mount(&g_vol[0], d, lba, n, fs, 1) < 0) { g_vol[0].used = 0; return -1; }
    g_vol[0].part = 1;
    return 0;
}
int vol_c_fs(void) { return g_vol[0].used ? g_vol[0].fs : FS_NONE; }
int vol_c_partition(uint32_t *lba, uint32_t *len) {
    if (!g_vol[0].used) { *lba = *len = 0; return -1; }
    *lba = (uint32_t)g_vol[0].lba; *len = (uint32_t)g_vol[0].sectors;
    return 0;
}

// a free slot, 0 if none
static vol_t *slot(void) { for (int i = 1; i < VOL_MAX; i++) if (!g_vol[i].used) return &g_vol[i]; return 0; }
static int disk_has_volume(bdev_t *d) { for (int i = 0; i < VOL_MAX; i++) if (g_vol[i].used && g_vol[i].dev == d) return 1; return 0; }

// where disk d's volume is: on the whole disk, or its first MBR partition
// of the FAT32/exFAT kind that holds one. FS_NONE when there is none.
static int find_volume(bdev_t *d, uint64_t *lba, uint64_t *n, int *part) {
    *lba = 0; *n = d->sectors; *part = 0;
    int fs = probe(d, 0);
    for (int k = 0; k < 4 && fs == FS_NONE; k++) {
        uint64_t l, c; uint8_t t;
        if (mbr_part(d, k, &l, &c, &t) < 0 || (t != 0x07 && t != 0x0B && t != 0x0C)) continue;
        fs = probe(d, l);
        if (fs != FS_NONE) { *lba = l; *n = c; *part = k + 1; }
    }
    return fs;
}

// the volume on disk d (its first FAT32/exFAT partition, or the whole
// disk), mounted under /Volumes: 0, 1 = nothing to mount, -1 = error
static int mount_disk(bdev_t *d) {
    if (!d || d->kind != BDEV_DISK || d->sector_size != 512 || d == bdev_system() || disk_has_volume(d)) return 1;
    uint64_t lba, n; int part;
    int fs = find_volume(d, &lba, &n, &part);
    if (fs == FS_NONE) return 1;
    vol_t *v = slot();
    if (!v) { kprintf("[vol] %s: too many volumes: not mounted\n", d->name); return -1; }
    if (mount(v, d, lba, n, fs, 0) < 0) { kprintf("[vol] %s: its volume could not be mounted\n", d->name); v->used = 0; return -1; }
    v->part = part;
    const char *label = fs == FS_FAT32 ? (fat_use(v->fat), fat_label()) : exfat_label(v->ex);
    v->used = 0;                                          // (not counted while it gets its name)
    vol_name_from(label, d->name, v->name);
    v->used = 1;
    if (fs == FS_FAT32) fat_use(0);
    // C:\Volumes: the folder the volumes appear in (a real one on C:)
    if (g_vol[0].used) {
        vent_t e;
        if (vol_lookup("/Volumes", &e) < 0) { vent_t n2; vol_create("/Volumes", 1, &n2); }
    }
    kprintf("[vol] %s: %s volume '%s' at C:\\Volumes\\%s (%lu MiB)\n", d->name, fs == FS_EXFAT ? "exFAT" : "FAT32",
            label, v->name, (unsigned long)(n >> 11));
    return 0;
}
void vol_mount_others(void) {
    for (int i = 0; i < bdev_count(); i++) mount_disk(bdev_at(i));
}

int vol_remake_c(uint32_t lba, uint32_t len, int fs) {
    bdev_t *d = bdev_system();
    if (!d) return -1;
    unmount(&g_vol[0]);
    int r;
    if (fs == FS_EXFAT) {
        exfat_io_t io; ex_io(&io, d);
        r = exfat_mkfs(&io, lba, len, "SMOLOS");
    } else {
        fat_use(0);
        r = fat_mkfs(lba, len, "SMOLOS");
    }
    bcache_drop_dev(d->id);
    if (r == 0) r = mount(&g_vol[0], d, lba, len, fs, 1);
    if (r < 0 && fs == FS_EXFAT) {
        // C: must never be left without a file system: FAT32 then (the
        // files come back all the same; the conversion can be tried again),
        // ending by 1 TiB, where its 4 KiB clusters run out (vfs.c reads
        // the length back for the partition table)
        kprintf("[vol] C: could not be made exFAT: FAT32 instead\n");
        if ((uint64_t)lba + len > 0x80000000ull) len = lba < 0x80000000u ? 0x80000000u - lba : 0;
        fat_use(0);
        r = fat_mkfs(lba, len, "SMOLOS");
        bcache_drop_dev(d->id);
        if (r == 0) r = mount(&g_vol[0], d, lba, len, FS_FAT32, 1);
    }
    if (r == 0) g_vol[0].part = 1;
    else g_vol[0].used = 0;
    return r;
}

// the disk cache wrote everything dirty of disk dev (srv_bcache.c): the
// exFAT volumes on it may give out the clusters they freed before
void vol_synced(int dev) {
    for (int i = 0; i < VOL_MAX; i++)
        if (g_vol[i].used && g_vol[i].fs == FS_EXFAT && g_vol[i].dev && g_vol[i].dev->id == dev) exfat_synced(g_vol[i].ex);
}

void vol_put_away_all(void) {
    for (int i = 0; i < VOL_MAX; i++) {
        vol_t *v = &g_vol[i];
        if (!v->used) continue;
        if (v->fs == FS_FAT32) { fat_use(v->fat); fat_put_away(); }
        else exfat_put_away(v->ex);
    }
    fat_use(0);
}

// ---------------------------------------------------------------- the file calls
static void dirent_from_ex(const exfat_dirent_t *x, vfs_dirent_t *o) {
    strncpy(o->name, x->name, sizeof(o->name) - 1);
    o->size = x->size; o->mtime = x->mtime + tz_secs(); o->is_dir = x->is_dir;
}

int vol_lookup(const char *canon, vent_t *out) {
    const char *rel;
    int i = which(canon, &rel);
    vol_t *v = V_of(i);
    if (!v) return -1;
    memset(out, 0, sizeof(*out));
    out->vol = i;
    use(v);
    return v->fs == FS_FAT32 ? fat_lookup(rel, &out->u.f) : exfat_lookup(v->ex, rel, &out->u.x);
}

int vol_readdir(const char *canon, uint32_t index, vfs_dirent_t *out) {
    // C:\Volumes lists the volumes mounted there, whatever the folder holds
    if (ieq(canon, "/Volumes")) {
        uint32_t k = 0;
        for (int i = 1; i < VOL_MAX; i++) {
            if (!g_vol[i].used) continue;
            if (k++ == index) {
                memset(out, 0, sizeof(*out));
                strncpy(out->name, g_vol[i].name, sizeof(out->name) - 1);
                out->is_dir = 1;
                return 0;
            }
        }
        return 1;
    }
    const char *rel;
    vol_t *v = V_of(which(canon, &rel));
    if (!v) return -1;
    use(v);
    if (v->fs == FS_FAT32) {
        fat_dirent_t d;
        int r = fat_readdir(rel, index, &d);
        if (r == 0) { memset(out, 0, sizeof(*out)); strncpy(out->name, d.name, sizeof(out->name) - 1); out->size = d.size; out->mtime = d.mtime; out->is_dir = d.is_dir; }
        return r;
    }
    exfat_dirent_t x;
    int r = exfat_readdir(v->ex, rel, index, &x);
    if (r == 0) { memset(out, 0, sizeof(*out)); dirent_from_ex(&x, out); }
    return r;
}

int vol_create(const char *canon, int is_dir, vent_t *out) {
    if (vol_is_mount(canon) && strcmp(canon, "/Volumes")) return -1;
    const char *rel;
    int i = which(canon, &rel);
    vol_t *v = V_of(i);
    if (!v) return -1;
    vent_t tmp;
    if (!out) out = &tmp;
    memset(out, 0, sizeof(*out));
    out->vol = i;
    use(v);
    return v->fs == FS_FAT32 ? fat_create(rel, is_dir, &out->u.f) : exfat_create(v->ex, rel, is_dir, &out->u.x);
}

int vol_unlink(const char *canon) {
    if (vol_is_mount(canon)) return -1;
    const char *rel;
    vol_t *v = V_of(which(canon, &rel));
    if (!v) return -1;
    use(v);
    return v->fs == FS_FAT32 ? fat_unlink(rel) : exfat_unlink(v->ex, rel);
}

int vol_rename(const char *from, const char *to) {
    if (vol_is_mount(from) || vol_is_mount(to)) return -1;
    const char *ra, *rb;
    int a = which(from, &ra), b = which(to, &rb);
    if (a != b) return -3;                                // (a move between volumes is a copy)
    vol_t *v = V_of(a);
    if (!v) return -1;
    use(v);
    return v->fs == FS_FAT32 ? fat_rename(ra, rb) : exfat_rename(v->ex, ra, rb);
}

int64_t vol_read(vent_t *e, uint64_t off, void *buf, uint32_t n) {
    vol_t *v = V_of(e->vol);
    if (!v) return -1;
    use(v);
    return v->fs == FS_FAT32 ? fat_read(&e->u.f, off, buf, n) : exfat_read(v->ex, &e->u.x, off, buf, n);
}
int64_t vol_write(vent_t *e, uint64_t off, const void *buf, uint32_t n) {
    vol_t *v = V_of(e->vol);
    if (!v) return -1;
    use(v);
    return v->fs == FS_FAT32 ? fat_write(&e->u.f, off, buf, n) : exfat_write(v->ex, &e->u.x, off, buf, n);
}
int vol_truncate(vent_t *e, uint64_t size) {
    vol_t *v = V_of(e->vol);
    if (!v) return -1;
    use(v);
    if (v->fs == FS_FAT32) return size > 0xFFFFFFFFull ? -1 : fat_truncate(&e->u.f, size);
    return exfat_truncate(v->ex, &e->u.x, size);
}
int vol_set_mtime(const char *canon, uint32_t t) {
    const char *rel;
    vol_t *v = V_of(which(canon, &rel));
    if (!v) return -1;
    use(v);
    return v->fs == FS_FAT32 ? fat_set_mtime(rel, t) : exfat_set_mtime(v->ex, rel, (uint32_t)((int64_t)t - tz_secs()));
}
uint64_t vol_total_bytes(const char *canon) {
    const char *rel;
    vol_t *v = V_of(which(canon, &rel));
    if (!v) return 0;
    use(v);
    return v->fs == FS_FAT32 ? fat_total_bytes() : exfat_total_bytes(v->ex);
}
uint64_t vol_free_bytes(const char *canon) {
    const char *rel;
    vol_t *v = V_of(which(canon, &rel));
    if (!v) return 0;
    use(v);
    return v->fs == FS_FAT32 ? fat_free_bytes() : exfat_free_bytes(v->ex);
}

static int is_ex(const vent_t *e) { vol_t *v = V_of(e->vol); return v && v->fs == FS_EXFAT; }
uint64_t vol_size(const vent_t *e)  { return is_ex(e) ? e->u.x.size : e->u.f.size; }
uint32_t vol_mtime(const vent_t *e) { return is_ex(e) ? e->u.x.mtime + (uint32_t)tz_secs() : e->u.f.mtime; }
int vol_is_dir(const vent_t *e)     { return is_ex(e) ? (e->u.x.attr & 0x10) != 0 : (e->u.f.attr & 0x10) != 0; }
int vol_readonly(const vent_t *e)   { return is_ex(e) ? (e->u.x.attr & 0x01) != 0 : (e->u.f.attr & 0x01) != 0; }
uint64_t vol_max_file(const vent_t *e) { return is_ex(e) ? (1ull << 44) : 0xFFFFFFFFull; }   // (exFAT: 16 TiB is plenty here)
int vol_same_file(const vent_t *a, const vent_t *b) {
    if (a->vol != b->vol) return 0;
    if (is_ex(a)) return a->u.x.dir_first == b->u.x.dir_first && a->u.x.slot == b->u.x.slot;
    return a->u.f.dir_first == b->u.f.dir_first && a->u.f.slot == b->u.f.slot;
}
void vol_follow(vent_t *dst, const vent_t *src) {
    if (is_ex(src)) {
        dst->u.x.size = src->u.x.size; dst->u.x.valid = src->u.x.valid; dst->u.x.first = src->u.x.first;
        dst->u.x.nofat = src->u.x.nofat; dst->u.x.mtime = src->u.x.mtime;
        dst->u.x.cur_clus = 0; dst->u.x.cur_idx = 0;
    } else {
        dst->u.f.size = src->u.f.size; dst->u.f.first = src->u.f.first; dst->u.f.mtime = src->u.f.mtime;
        dst->u.f.cur_clus = 0; dst->u.f.cur_idx = 0;
    }
}

int vol_prealloc(vent_t *e, uint64_t bytes) {
    vol_t *v = V_of(e->vol);
    if (!v) return -1;
    use(v);
    if (v->fs == FS_FAT32) return bytes > 0xFFFFF000ull ? -1 : fat_prealloc(&e->u.f, (uint32_t)bytes);
    return exfat_prealloc(v->ex, &e->u.x, bytes);
}
int vol_extents(vent_t *e, vext_t *out, int max) {
    vol_t *v = V_of(e->vol);
    if (!v || max <= 0) return -1;
    use(v);
    if (v->fs == FS_EXFAT) return exfat_extents(v->ex, &e->u.x, (exfat_extent_t *)out, max);
    // FAT32's runs are 32-bit: made wide
    fat_extent_t *f = (fat_extent_t *)kmalloc(sizeof(fat_extent_t) * (uint64_t)max);
    if (!f) return -1;
    int n = fat_extents(&e->u.f, f, max);
    for (int i = 0; i < n; i++) { out[i].lba = f[i].lba; out[i].sectors = f[i].sectors; }
    kfree(f);
    return n;
}
_Static_assert(sizeof(exfat_extent_t) == sizeof(vext_t), "the same runs");
struct bdev *vol_disk(const vent_t *e) { vol_t *v = V_of(e->vol); return v ? v->dev : 0; }

// ---------------------------------------------------------------- `df`, `volume` (Storage Manager)
int  vfs_vol_lock(void);
void vfs_vol_unlock(void);
// `df`: one line a volume under C:\Volumes (C: itself is the caller's line)
void vol_df(cmd_ctx_t *c) {
    char b[120];
    vfs_vol_lock();
    for (int i = 1; i < VOL_MAX; i++) {
        vol_t *v = &g_vol[i];
        if (!v->used) continue;
        use(v);
        uint64_t tot = v->fs == FS_FAT32 ? fat_total_bytes() : exfat_total_bytes(v->ex);
        uint64_t fr = v->fs == FS_FAT32 ? fat_free_bytes() : exfat_free_bytes(v->ex);
        ksnprintf(b, sizeof(b), "C:\\Volumes\\%s  %s on %s  %lu MiB free of %lu MiB", v->name, v->fs == FS_EXFAT ? "exFAT" : "FAT32",
                  v->dev->name, (unsigned long)(fr >> 20), (unsigned long)(tot >> 20));
        cmd_out(c, b);
    }
    fat_use(0);
    vfs_vol_unlock();
}

int  vfs_vol_lock(void);                              // vfs.c: its lock, for mounting (0)
void vfs_vol_unlock(void);
int  vfs_vol_busy(int vol);                           // vfs.c: a handle is open on that volume
int  users_caller_is_admin(void);

static void say(struct cmd_ctx *c, const char *fmt, const char *a, const char *b) {
    char m[200];
    ksnprintf(m, sizeof(m), fmt, a ? a : "", b ? b : "");
    cmd_out((cmd_ctx_t *)c, m);
}
static vol_t *named(const char *name) {
    for (int i = 1; i < VOL_MAX; i++) if (g_vol[i].used && ieq(g_vol[i].name, name)) return &g_vol[i];
    return 0;
}
// a whole new volume on an empty disk: one MBR partition from 1 MiB to the
// end (at most 2 TiB), formatted exFAT (or FAT32), mounted
static int make_volume(bdev_t *d, const char *label, int fs, char *err, int cap) {
    uint64_t start = 2048, n = d->sectors > start ? d->sectors - start : 0;
    if (n > 0xFFFFFFFFull - start) n = 0xFFFFFFFFull - start;
    if (n < 16384) { ksnprintf(err, cap, "the disk is too small (at least 8 MiB)"); return -1; }
    if (fs == FS_FAT32 && n < 66600) { ksnprintf(err, cap, "FAT32 needs at least 33 MiB: use exFAT"); return -1; }
    uint8_t *s = (uint8_t *)kmalloc(512);
    if (!s) { ksnprintf(err, cap, "no memory"); return -1; }
    memset(s, 0, 512);
    uint8_t *e = s + 446;
    e[0] = 0; e[1] = 0xFE; e[2] = 0xFF; e[3] = 0xFF;      // (CHS: beyond reach)
    e[4] = fs == FS_EXFAT ? 0x07 : 0x0C;
    e[5] = 0xFE; e[6] = 0xFF; e[7] = 0xFF;
    uint32_t l = (uint32_t)start, c = (uint32_t)n;
    memcpy(e + 8, &l, 4); memcpy(e + 12, &c, 4);
    uint32_t sig = (uint32_t)rtc_unix_now() ^ (uint32_t)(uintptr_t)d;
    memcpy(s + 440, &sig, 4);                             // the disk's signature
    s[510] = 0x55; s[511] = 0xAA;
    int r = bdev_write(d, 0, 1, s, 1);
    kfree(s);
    if (r != 1) { ksnprintf(err, cap, "the partition table could not be written"); return -1; }
    bcache_drop_dev(d->id);
    if (fs == FS_EXFAT) {
        exfat_io_t io; ex_io(&io, d);
        r = exfat_mkfs(&io, start, n, label);
    } else {
        fat_vol_t *t = fat_vol_new(d);
        if (!t) { ksnprintf(err, cap, "no memory"); return -1; }
        fat_use(t);
        r = fat_mkfs((uint32_t)start, (uint32_t)n, label);
        fat_use(0);
        fat_vol_free(t);
    }
    if (r < 0) { ksnprintf(err, cap, "formatting failed"); return -1; }
    bcache_drop_dev(d->id);
    if (mount_disk(d) != 0) { ksnprintf(err, cap, "the new volume could not be mounted"); return -1; }
    return 0;
}

void vol_cmd(struct cmd_ctx *cx, int argc, char **argv) {
    cmd_ctx_t *c = (cmd_ctx_t *)cx;
    char b[240];
    const char *sub = argc >= 2 ? argv[1] : "list";
    if (!strcmp(sub, "list")) {
        vfs_vol_lock();
        for (int i = 0; i < VOL_MAX; i++) {
            vol_t *v = &g_vol[i];
            if (!v->used) continue;
            use(v);
            uint64_t tot = v->fs == FS_FAT32 ? fat_total_bytes() : exfat_total_bytes(v->ex);
            uint64_t fr = v->fs == FS_FAT32 ? fat_free_bytes() : exfat_free_bytes(v->ex);
            const char *label = v->fs == FS_FAT32 ? fat_label() : exfat_label(v->ex);
            ksnprintf(b, sizeof(b), "vol%d name=%s path=%s%s fs=%s disk=%s part=%d total=%lu free=%lu label=%s",
                      i, i ? v->name : "C:", i ? "C:\\Volumes\\" : "C:\\", i ? v->name : "", v->fs == FS_EXFAT ? "exFAT" : "FAT32",
                      v->dev ? v->dev->name : "-", v->part, (unsigned long)tot, (unsigned long)fr, label);
            cmd_out(c, b);
        }
        fat_use(0);
        // disks without a volume (Storage Manager offers to make one)
        for (int i = 0; i < bdev_count(); i++) {
            bdev_t *d = bdev_at(i);
            if (d->kind != BDEV_DISK || disk_has_volume(d) || d == bdev_system()) continue;
            ksnprintf(b, sizeof(b), "empty disk=%s bytes=%lu model=%s", d->name, (unsigned long)(d->sectors * 512), d->model);
            cmd_out(c, b);
        }
        // every disk: what it holds (a volume that was ejected: found=, it can be mounted again)
        for (int i = 0; i < bdev_count(); i++) {
            bdev_t *d = bdev_at(i);
            if (d->kind != BDEV_DISK) continue;
            const char *vn = "-";
            for (int k = 0; k < VOL_MAX; k++) if (g_vol[k].used && g_vol[k].dev == d) vn = k ? g_vol[k].name : "C:";
            int found = FS_NONE;
            if (!strcmp(vn, "-") && d != bdev_system() && d->sector_size == 512) {
                uint64_t l, n; int part;
                found = find_volume(d, &l, &n, &part);
            }
            char wh[sizeof(d->where)];
            strcpy(wh, d->where);
            for (char *p = wh; *p; p++) if (*p == ' ') *p = '-';
            ksnprintf(b, sizeof(b), "disk name=%s bus=%s where=%s bytes=%lu system=%d volume=%s found=%s model=%s", d->name, d->bus, wh,
                      (unsigned long)(d->sectors * d->sector_size), d == bdev_system(), vn,
                      found == FS_EXFAT ? "exFAT" : found == FS_FAT32 ? "FAT32" : "-", d->model);
            cmd_out(c, b);
        }
        vfs_vol_unlock();
        return;
    }
    if (!strcmp(sub, "c")) {                              // C:'s file system and disk (the web admin's dashboard)
        ksnprintf(b, sizeof(b), "fs=%s", vol_c_fs() == FS_EXFAT ? "exFAT" : vol_c_fs() == FS_FAT32 ? "FAT32" : "none"); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "bus=%s", sysdisk_bus()); cmd_out(c, b);
        return;
    }
    if (!users_caller_is_admin()) { cmd_out(c, "access is denied (Administrators only)"); return; }
    if (!strcmp(sub, "create") && argc >= 4) {
        // volume create DISK NAME [exfat|fat32]
        bdev_t *d = bdev_named(argv[2]);
        int fs = argc >= 5 && !strcmp(argv[4], "fat32") ? FS_FAT32 : FS_EXFAT;
        const char *label = argv[3];
        int ok = 1;
        for (const char *p = label; *p; p++)
            if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_')) ok = 0;
        if (!d || d->kind != BDEV_DISK) { say(c, "no disk called %s (volume list shows the empty ones)", argv[2], 0); return; }
        if (d == bdev_system()) { cmd_out(c, "that is the system disk (C: is on it)"); return; }
        if (!ok || !label[0] || strlen(label) > 11) { cmd_out(c, "a volume's name: 1 to 11 letters, digits, - or _"); return; }
        vfs_vol_lock();
        char err[80], got[VOL_NAME] = "";
        int r = disk_has_volume(d) ? (ksnprintf(err, sizeof(err), "that disk has a volume already (eject and erase it first)"), -1)
              : named(label) ? (ksnprintf(err, sizeof(err), "a volume of that name is mounted already"), -1)
              : make_volume(d, label, fs, err, sizeof(err));
        for (int i = 1; r == 0 && i < VOL_MAX; i++) if (g_vol[i].used && g_vol[i].dev == d) strcpy(got, g_vol[i].name);
        vfs_vol_unlock();
        if (r < 0) { say(c, "could not make the volume: %s", err, 0); return; }
        kprintf("[vol] an Administrator made the %s volume '%s' on %s\n", fs == FS_EXFAT ? "exFAT" : "FAT32", got, d->name);
        // (FAT32 keeps a volume's name in capitals: the folder is called so)
        say(c, fs == FS_FAT32 && strcmp(got, label) ? "made: C:\\Volumes\\%s (FAT32 keeps the name in capitals)" : "made: C:\\Volumes\\%s", got, 0);
        return;
    }
    if (!strcmp(sub, "eject") && argc >= 3) {
        vfs_vol_lock();
        vol_t *v = named(argv[2]);
        int busy = v && vfs_vol_busy((int)(v - g_vol));
        if (v && !busy) unmount(v);
        vfs_vol_unlock();
        if (!v) say(c, "no volume called %s", argv[2], 0);
        else if (busy) cmd_out(c, "files on it are open: close them first");
        else { kprintf("[vol] an Administrator ejected '%s'\n", argv[2]); say(c, "ejected: %s (the disk can be taken off now)", argv[2], 0); }
        return;
    }
    if (!strcmp(sub, "mount") && argc >= 3) {
        bdev_t *d = bdev_named(argv[2]);
        vfs_vol_lock();
        int r = d ? mount_disk(d) : -2;
        vfs_vol_unlock();
        cmd_out(c, r == 0 ? "mounted" : r == 1 ? "nothing to mount on that disk (no FAT32 or exFAT volume)" : r == -2 ? "no such disk" : "it could not be mounted");
        return;
    }
    if (!strcmp(sub, "rename") && argc >= 4) {
        vfs_vol_lock();
        vol_t *v = named(argv[2]);
        int r = !v ? -2 : v->fs != FS_EXFAT ? -3 : strlen(argv[3]) > 11 || named(argv[3]) ? -4 : vfs_vol_busy((int)(v - g_vol)) ? -5
              : exfat_set_label(v->ex, argv[3]);
        if (r == 0) { char was[VOL_NAME]; strcpy(was, v->name); v->used = 0; vol_name_from(argv[3], v->dev->name, v->name); v->used = 1;
                      kprintf("[vol] an Administrator renamed '%s' to '%s'\n", was, v->name); }
        vfs_vol_unlock();
        cmd_out(c, r == 0 ? "renamed" : r == -2 ? "no such volume" : r == -3 ? "only exFAT volumes can be renamed here"
                : r == -4 ? "the new name is taken or longer than 11" : r == -5 ? "files on it are open: close them first" : "renaming failed");
        return;
    }
    if (!strcmp(sub, "check") && argc >= 3) {
        vfs_vol_lock();
        vol_t *v = named(argv[2]);
        if (!v && ieq(argv[2], "C:")) v = &g_vol[0];
        char rep[200] = "";
        int r = !v ? -2 : v->fs != FS_EXFAT ? -3 : exfat_check(v->ex, argc >= 4 && !strcmp(argv[3], "repair"), rep, sizeof(rep));
        vfs_vol_unlock();
        if (r == -2) cmd_out(c, "no such volume");
        else if (r == -3) cmd_out(c, "only exFAT volumes can be checked here");
        else { cmd_out(c, r == 0 ? "clean" : r > 0 ? "problems found:" : "the volume could not be read"); if (rep[0]) cmd_out(c, rep); }
        return;
    }
    if (!strcmp(sub, "erase") && argc >= 3) {
        // the disk's partition table and first MiB (its volume must be ejected)
        bdev_t *d = bdev_named(argv[2]);
        if (!d || d->kind != BDEV_DISK) { cmd_out(c, "no such disk"); return; }
        if (d == bdev_system()) { cmd_out(c, "that is the system disk (C: is on it)"); return; }
        vfs_vol_lock();
        int r = disk_has_volume(d) ? -2 : 0;
        uint8_t *z = r ? 0 : (uint8_t *)kmalloc(128 * 512);
        if (z) {
            memset(z, 0, 128 * 512);
            for (uint64_t s = 0; s < 2048 && s < d->sectors && r == 0; s += 128)
                if (bdev_write(d, s, (uint32_t)(d->sectors - s < 128 ? d->sectors - s : 128), z, 0) < 0) r = -1;
            if (r == 0 && bdev_flush(d) < 0) r = -1;
            kfree(z);
            bcache_drop_dev(d->id);
        } else if (!r) r = -1;
        vfs_vol_unlock();
        if (r == 0) kprintf("[vol] an Administrator erased %s\n", d->name);
        cmd_out(c, r == 0 ? "erased" : r == -2 ? "its volume is mounted: eject it first" : "erasing failed");
        return;
    }
    cmd_out(c, "usage: volume [list] | volume create DISK NAME [exfat|fat32] | volume eject NAME | volume mount DISK |");
    cmd_out(c, "       volume rename NAME NEW | volume check NAME|C: [repair] | volume erase DISK");
}
