// SmolOS — virtual file system (v5.0, roadmap item 4). See vfs.h.
//
// One volume, two possible backends (FAT32 on the disk, ramfs in
// memory). Paths are normalised to "/a/b" before they reach a backend.
// All operations run under one task lock: the backends keep no locks of
// their own, and every call here is short (no blocking on anything but
// the disk).

#include "kernel.h"
#ifdef SERVER_BUILD
#include "bcache.h"
#include "srv_bdev.h"
#endif
#include "io.h"
#include "vfs.h"
#include "fat32.h"
#include "ramfs.h"
#include "acc.h"

// v5.7: the Server Edition has several volumes (srv_vol.c: C: and the
// drives under C:\Volumes, FAT32 or exFAT); the other editions have C:
// alone, on FAT32. The calls below are the same in both.
#ifdef SERVER_BUILD
#include "srv_vol.h"
typedef vent_t fsent_t;
#define FS_LOOKUP(p, e)       vol_lookup((p), (e))
#define FS_CREATE(p, d, e)    vol_create((p), (d), (e))
#define FS_UNLINK(p)          vol_unlink(p)
#define FS_RENAME(a, b)       vol_rename((a), (b))
#define FS_READ(e, o, b, n)   vol_read((e), (o), (b), (n))
#define FS_WRITE(e, o, b, n)  vol_write((e), (o), (b), (n))
#define FS_TRUNCATE(e, n)     vol_truncate((e), (n))
#define FS_SET_MTIME(p, t)    vol_set_mtime((p), (t))
#define FS_IS_DIR(e)          vol_is_dir(e)
#define FS_SIZE(e)            vol_size(e)
#define FS_MTIME(e)           vol_mtime(e)
#define FS_READONLY(e)        vol_readonly(e)
#define FS_SAME(a, b)         vol_same_file((a), (b))
#define FS_FOLLOW(d, s)       vol_follow((d), (s))
#define FS_MAX(e)             vol_max_file(e)
#else
typedef fat_ent_t fsent_t;
#define FS_LOOKUP(p, e)       fat_lookup((p), (e))
#define FS_CREATE(p, d, e)    fat_create((p), (d), (e))
#define FS_UNLINK(p)          fat_unlink(p)
#define FS_RENAME(a, b)       fat_rename((a), (b))
#define FS_READ(e, o, b, n)   fat_read((e), (o), (b), (n))
#define FS_WRITE(e, o, b, n)  fat_write((e), (o), (b), (n))
#define FS_TRUNCATE(e, n)     fat_truncate((e), (n))
#define FS_SET_MTIME(p, t)    fat_set_mtime((p), (t))
#define FS_IS_DIR(e)          (((e)->attr & 0x10) != 0)
#define FS_SIZE(e)            ((e)->size)
#define FS_MTIME(e)           ((e)->mtime)
#define FS_READONLY(e)        (((e)->attr & 1) != 0)
#define FS_SAME(a, b)         ((a)->dir_first == (b)->dir_first && (a)->slot == (b)->slot)
#define FS_FOLLOW(d, s)       do { (d)->size = (s)->size; (d)->first = (s)->first; (d)->mtime = (s)->mtime; \
                                   (d)->cur_clus = 0; (d)->cur_idx = 0; } while (0)
#define FS_MAX(e)             VFS_MAX_FILE
#endif

#define MAX_HANDLES 256         // v5.4: 64 before; the file servers alone could hold that many

typedef struct {
    int       used;
    int       refs;
    int       flags;
    uint64_t  pos;
    int       on_disk;      // 1 = on a disk volume (fe), 0 = ramfs node
    fsent_t   fe;
    rfs_node_t *rn;
    char      canon[VFS_PATH_MAX];
} handle_t;

static handle_t g_h[MAX_HANDLES];
static int g_uses_disk;
static uint32_t g_part_lba, g_part_len;

// ---- lock: a plain task mutex (the disk driver polls, so no cli) ----
static volatile int g_locked;
static void vlock(void) {
    for (;;) {
        uint64_t fl = irq_save_cli();
        if (!g_locked) { g_locked = 1; irq_restore(fl); return; }
        irq_restore(fl);
        sched_yield();
    }
}
static void vunlock(void) { g_locked = 0; }

// ---- v5.4: access rules ----
// Every path operation asks acc.c (through users.c, which knows the
// accounts) whether the running task's user may do it. Kernel tasks act
// as SYSTEM and pass; the window manager acts as the logged-on user; a
// program as its user. Kernel code that must touch system files on
// behalf of a user wraps the call in cred_enter_system()/cred_leave().
// The check reads no disk, so it may run inside the lock.
#ifndef PIHOLE_BUILD
int users_acc_check(uint32_t uid, const char *canon, int op);
static uint64_t g_deny_tick;
static int      g_deny_lines;
static int acc(const char *canon, int op) {
    uint32_t uid = cred_current();
    if (uid == ACC_UID_SYSTEM) return 0;
    if (users_acc_check(uid, canon, op) == 0) return 0;
    uint64_t now = pit_ticks();
    if (now - g_deny_tick > 1000) { g_deny_tick = now; g_deny_lines = 0; }
    if (g_deny_lines++ < 20) kprintf("[acc] access denied: user %u may not %s %s\n", (unsigned)uid, acc_op_name(op), canon);
    return -VFS_EACCES;
}
#else
static int acc(const char *canon, int op) { (void)canon; (void)op; return 0; }
#endif

#ifdef SERVER_BUILD
// ---- v5.6 Phase 6: C:\system\swapfile belongs to the swap (srv_swap.c):
// nobody opens, deletes or renames it, not even SYSTEM or an Administrator
// (its clusters were never cleared: what was in them before stays there)
static int ci_eq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        char x = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a, y = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
        if (x != y) return 0;
    }
    return *a == *b;
}
static int swap_path(const char *canon) { return canon && ci_eq(canon, "/system/swapfile"); }
// ---- VM Station (srv_vm.c): the disk files of running VMs. A VM reads
// and writes their sectors itself (vfs_vm_disk gives it their runs), so
// while it runs nobody opens them for writing, deletes or renames them:
// their clusters must stay where they are. (Under vlock.)
#define PINNED_MAX 16
static char g_pinned[PINNED_MAX][VFS_PATH_MAX];
static int pinned_path(const char *canon) {
    for (int i = 0; canon && i < PINNED_MAX; i++) if (g_pinned[i][0] && ci_eq(g_pinned[i], canon)) return 1;
    return 0;
}
#else
#define swap_path(c) 0
#define pinned_path(c) 0
#endif

// ---- mount ----
static int read_partition(uint32_t *lba, uint32_t *len) {
    uint8_t mbr[512];
    if (!sysdisk_present() || sysdisk_read_sectors(0, 1, mbr) < 0) return -1;
    if (mbr[510] != 0x55 || mbr[511] != 0xAA) return -1;
    const uint8_t *e = mbr + 446;
    uint32_t l, n; memcpy(&l, e + 8, 4); memcpy(&n, e + 12, 4);
    if (e[4] == 0 || l == 0 || n == 0) return -1;
    *lba = l; *len = n;
    return 0;
}

void vfs_init(void) {
    memset(g_h, 0, sizeof(g_h));
    g_uses_disk = 0;
    rfs_init();
#ifdef SERVER_BUILD
    (void)read_partition;
    if (vol_mount_c() == 0) {
        vol_c_partition(&g_part_lba, &g_part_len);
        g_uses_disk = 1;
        kprintf("[vfs] C: is %s on the %s disk (%lu MiB, %lu MiB free)\n", vol_c_fs() == FS_EXFAT ? "exFAT" : "FAT32", sysdisk_bus(),
                (unsigned long)(vol_total_bytes("/") >> 20), (unsigned long)(vol_free_bytes("/") >> 20));
        vol_mount_others();                 // v5.7: the other disks' volumes, under C:\Volumes
    } else {
        kprintf("[vfs] no FAT32 or exFAT volume: C: is a RAM disk (changes are lost at power off)\n");
    }
    return;
#endif
    if (read_partition(&g_part_lba, &g_part_len) == 0 && fat_mount(g_part_lba, g_part_len) == 0) {
        g_uses_disk = 1;
#ifdef SERVER_BUILD
        kprintf("[vfs] C: is FAT32 on the %s disk (%lu MiB, %lu MiB free)\n", sysdisk_bus(),
                (unsigned long)(fat_total_bytes() >> 20), (unsigned long)(fat_free_bytes() >> 20));
#else
        kprintf("[vfs] C: is FAT32 on the IDE disk (%lu MiB, %lu MiB free)\n",
                (unsigned long)(fat_total_bytes() >> 20), (unsigned long)(fat_free_bytes() >> 20));
#endif
    } else {
        kprintf("[vfs] no FAT32 volume: C: is a RAM disk (changes are lost at power off)\n");
    }
}

int vfs_uses_disk(void) { return g_uses_disk; }

#ifndef PIHOLE_BUILD
// v5.5: the QEMU guest agent's fsfreeze (qga.c): wait for the file
// operation in progress, then hold every other one off until vfs_thaw(),
// while the hypervisor snapshots the disk for a backup. The lock has no
// owner, so the shutdown path may thaw too.
static volatile int g_frozen;
#ifdef SERVER_BUILD
// v5.7: the RAM cache's dirty blocks go to the disk before the snapshot
int  vfs_freeze(void) { if (g_frozen) return 0; vlock(); bcache_sync(-1); g_frozen = 1; return 1; }
#else
int  vfs_freeze(void) { if (g_frozen) return 0; vlock(); g_frozen = 1; return 1; }
#endif
// test and clear at once: the agent's thaw and the shutdown's must not both unlock
int  vfs_thaw(void) {
    uint64_t fl = irq_save_cli();
    int was = g_frozen;
    g_frozen = 0;
    irq_restore(fl);
    if (was) vunlock();
    return was;
}
int  vfs_frozen(void) { return g_frozen; }
// v5.5: where C: is on the disk (vfs_grow.c)
void vfs_partition(uint32_t *lba, uint32_t *len) { *lba = g_uses_disk ? g_part_lba : 0; *len = g_uses_disk ? g_part_len : 0; }
// v5.5: make C: again over [lba, lba+len): format and mount (vfs_grow.c,
// at boot, before anything else uses the disk; no file may be open)
int vfs_remake_volume(uint32_t lba, uint32_t len) {
#ifdef SERVER_BUILD
    return vfs_remake_volume_fs(lba, len, vol_c_fs() == FS_EXFAT ? FS_EXFAT : FS_FAT32);
#else
    vlock();
    fat_unmount();
    int r = fat_mkfs(lba, len, "SMOLOS");
    if (r == 0) r = fat_mount(lba, len);
    g_uses_disk = r == 0;
    if (r == 0) { g_part_lba = lba; g_part_len = len; }
    memset(g_h, 0, sizeof(g_h));
    vunlock();
    return r;
#endif
}
#ifdef SERVER_BUILD
// v5.7: the same, as FAT32 or exFAT (vfs_grow.c: converting C:; Setup).
// C:'s place afterwards from the volume layer: a FAT32 made instead of an
// exFAT that failed may be shorter (vfs_partition tells the caller).
int vfs_remake_volume_fs(uint32_t lba, uint32_t len, int fs) {
    vlock();
    int r = vol_remake_c(lba, len, fs);
    g_uses_disk = r == 0;
    if (r == 0) vol_c_partition(&g_part_lba, &g_part_len);
    memset(g_h, 0, sizeof(g_h));
    vunlock();
    return r;
}
// v5.7: what the RAM cache holds to the disk, every volume marked clean
// (Setup, before it restarts the computer; the file calls go on after)
void vfs_sync(void) {
    vlock();
    bcache_sync(-1);
    if (g_uses_disk) vol_put_away_all();
    bcache_sync(-1);
    vunlock();
}
#endif
// v5.5: set a file's or folder's modification time (canonical path)
int vfs_set_mtime(const char *canon, uint32_t unix_time) {
    if (!g_uses_disk) return -VFS_EINVAL;
    vlock();
    int r = FS_SET_MTIME(canon, unix_time);
    vunlock();
    return r < 0 ? -VFS_EIO : 0;
}
#endif
// v5.5: before the power goes off: wait for the file operation in progress
// (if any) and let no other start. Never returns the lock.
void vfs_quiesce(void) {
    vlock();
#ifdef SERVER_BUILD
    // v5.7: what the RAM cache holds, then every volume's "clean" mark
    // (itself a write), then that too
    bcache_sync(-1);
    if (g_uses_disk) vol_put_away_all();
    bcache_sync(-1);
#elif !defined(PIHOLE_BUILD)
    if (g_uses_disk) fat_put_away();      // v5.5: the free count for the next start
#endif
}
#ifdef SERVER_BUILD
const char *vfs_volume_name(void) {
    static char n[32];
    if (!g_uses_disk) return "RAM disk (no disk found)";
    ksnprintf(n, sizeof(n), "%s on %s disk", vol_c_fs() == FS_EXFAT ? "exFAT" : "FAT32", sysdisk_bus());   // v5.7: exFAT too
    return n;
}
#else
const char *vfs_volume_name(void) { return g_uses_disk ? "FAT32 on IDE disk" : "RAM disk (no disk found)"; }
#endif
// v5.3: under the lock like everything else. The first fat_free_bytes()
// after boot reads the whole FAT through the sector cache; unlocked, it
// could replace a cached sector that another task was halfway through
// changing (the disk driver yields while it waits), and that task then
// wrote another sector's data back: a lost folder entry and lost cluster
// allocations. Seen as "sshd: cannot save the host key" about once in
// twenty boots, when sshd started (libsmol's fs_uses_disk() asks for the
// disk size) while the Terminal was saving services.cfg.
#ifdef SERVER_BUILD
uint64_t vfs_total_bytes(void) { vlock(); uint64_t n = g_uses_disk ? vol_total_bytes("/") : rfs_total_bytes(); vunlock(); return n; }
uint64_t vfs_free_bytes(void)  { vlock(); uint64_t n = g_uses_disk ? vol_free_bytes("/")  : rfs_free_bytes(); vunlock(); return n; }
// v5.7: of the volume a canonical path is on (C: or under C:\Volumes)
int vfs_space_at(const char *canon, uint64_t *total, uint64_t *free) {
    vlock();
    if (g_uses_disk) { *total = vol_total_bytes(canon); *free = vol_free_bytes(canon); }
    else { *total = rfs_total_bytes(); *free = rfs_free_bytes(); }
    vunlock();
    return *total ? 0 : -1;
}
#else
uint64_t vfs_total_bytes(void) { vlock(); uint64_t n = g_uses_disk ? fat_total_bytes() : rfs_total_bytes(); vunlock(); return n; }
uint64_t vfs_free_bytes(void)  { vlock(); uint64_t n = g_uses_disk ? fat_free_bytes()  : rfs_free_bytes(); vunlock(); return n; }
#endif

// ---- paths ----
int vfs_normalize(const char *cwd, const char *path, char *out, int cap) {
    if (!path || cap < 2) return -VFS_EINVAL;
    char tmp[VFS_PATH_MAX * 2];
    const char *p = path;
    // drive letter
    if ((p[0] == 'C' || p[0] == 'c') && p[1] == ':') p += 2;
    else if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':') return -VFS_ENOENT;   // no such drive
    int n = 0;
    if (p[0] == '/' || p[0] == '\\') { tmp[n++] = '/'; }
    else {
        const char *c = cwd ? cwd : "/";
        if ((c[0] == 'C' || c[0] == 'c') && c[1] == ':') c += 2;
        while (*c && n < (int)sizeof(tmp) - 2) tmp[n++] = (*c == '\\') ? '/' : *c, c++;
        if (n == 0 || tmp[n - 1] != '/') tmp[n++] = '/';
    }
    while (*p && n < (int)sizeof(tmp) - 2) { tmp[n++] = (*p == '\\') ? '/' : *p; p++; }
    if (*p) return -VFS_ENAMETOOLONG;
    tmp[n] = 0;
    // resolve . and .. (v5.4: the components are slices of tmp; the old
    // copy of each one took 16 KiB of the 32 KiB kernel stack)
    int cs[64], cl[64], nc = 0;
    int q = 0;
    while (tmp[q]) {
        while (tmp[q] == '/') q++;
        if (!tmp[q]) break;
        int st = q, l = 0;
        while (tmp[q] && tmp[q] != '/') { if (l >= VFS_NAME_MAX) return -VFS_ENAMETOOLONG; q++; l++; }
        while (l > 0 && tmp[st + l - 1] == ' ') l--;              // trailing spaces are not part of a name
        if (l == 0 || (l == 1 && tmp[st] == '.')) continue;
        if (l == 2 && tmp[st] == '.' && tmp[st + 1] == '.') { if (nc > 0) nc--; continue; }
        if (nc >= 64) return -VFS_ENAMETOOLONG;
        cs[nc] = st; cl[nc] = l; nc++;
    }
    int o = 0;
    out[o++] = '/';
    for (int i = 0; i < nc; i++) {
        int l = cl[i];
        if (o + l + 1 >= cap) return -VFS_ENAMETOOLONG;
        if (i > 0) out[o++] = '/';
        memcpy(out + o, tmp + cs[i], (size_t)l); o += l;
    }
    out[o] = 0;
    return 0;
}

void vfs_display(const char *canon, char *out, int cap) {
    int o = 0;
    if (cap < 4) { if (cap) out[0] = 0; return; }
    out[o++] = 'C'; out[o++] = ':';
    for (const char *p = canon; *p && o < cap - 1; p++) out[o++] = (*p == '/') ? '\\' : *p;
    if (o == 2 && cap > 3) out[o++] = '\\';
    out[o] = 0;
}

// ---- handles ----
static int handle_alloc(void) {
    for (int i = 0; i < MAX_HANDLES; i++) if (!g_h[i].used) { memset(&g_h[i], 0, sizeof(g_h[i])); g_h[i].used = 1; g_h[i].refs = 1; return i; }
    return -1;
}
static handle_t *H(int h) { return (h >= 0 && h < MAX_HANDLES && g_h[h].used) ? &g_h[h] : 0; }

// After a write through one handle, other handles on the same file must
// see the new size / first cluster.
static void sync_siblings(handle_t *src) {
    for (int i = 0; i < MAX_HANDLES; i++) {
        handle_t *o = &g_h[i];
        if (!o->used || o == src || o->on_disk != src->on_disk) continue;
        if (src->on_disk) {
            if (FS_SAME(&o->fe, &src->fe)) FS_FOLLOW(&o->fe, &src->fe);
        }
    }
}

// v5.6 (under vlock): the folder a new file of this path would go into
// exists (else the create failed for that, not for want of space)
static int parent_is_dir(const char *canon) {
    char par[VFS_PATH_MAX];
    strncpy(par, canon, sizeof(par) - 1);
    par[sizeof(par) - 1] = 0;
    int last = -1;
    for (int i = 0; par[i]; i++) if (par[i] == '/') last = i;
    if (last <= 0) return 1;                        // in the root
    par[last] = 0;
    fsent_t fe;
    return FS_LOOKUP(par, &fe) == 0 && FS_IS_DIR(&fe);
}

int vfs_open(const char *canon, int flags) {
    // v5.4: reading needs READ; any open at all needs to see the path
    // (checked before the lookup, so "no such file" never leaks from a
    // place the user may not look into); changing an existing file needs
    // WRITE, and so does creating one. O_TRUNC / O_APPEND count as writes
    // whatever the access mode says.
    int want_r = (flags & 3) != VFS_O_WRONLY;
    int want_w = (flags & 3) != VFS_O_RDONLY || (flags & (VFS_O_TRUNC | VFS_O_APPEND));
    if (swap_path(canon)) return -VFS_EACCES;
    int a = acc(canon, want_r ? ACC_READ : ACC_LOOK);
    if (a < 0) return a;
    vlock();
    if (want_w && pinned_path(canon)) { vunlock(); return -VFS_EBUSY; }   // (a running VM's disk)
    int h = handle_alloc();
    if (h < 0) { vunlock(); return -VFS_EMFILE; }
    handle_t *x = &g_h[h];
    x->flags = flags; x->on_disk = g_uses_disk;
    strncpy(x->canon, canon, VFS_PATH_MAX - 1);
    int rc = 0;
    if (g_uses_disk) {
        int r = FS_LOOKUP(canon, &x->fe);
        if (r < 0) {
            if (!(flags & VFS_O_CREAT)) rc = -VFS_ENOENT;
            else if ((rc = acc(canon, ACC_WRITE)) == 0) {
                r = FS_CREATE(canon, 0, &x->fe);
                // v5.6: a missing folder said "disk full" too
                if (r < 0) rc = parent_is_dir(canon) ? -VFS_ENOSPC : -VFS_ENOENT;
            }
        } else if ((flags & VFS_O_CREAT) && (flags & VFS_O_EXCL)) rc = -VFS_EEXIST;
        else if (want_w) rc = acc(canon, ACC_WRITE);
        if (rc == 0) {
            int is_dir = FS_IS_DIR(&x->fe);
            if ((flags & VFS_O_DIRECTORY) && !is_dir) rc = -VFS_ENOTDIR;
            else if (is_dir && (flags & (VFS_O_WRONLY | VFS_O_RDWR))) rc = -VFS_EISDIR;
            else if ((flags & VFS_O_TRUNC) && !is_dir && FS_SIZE(&x->fe)) { if (FS_TRUNCATE(&x->fe, 0) < 0) rc = -VFS_EIO; else sync_siblings(x); }
        }
    } else {
        rfs_node_t *n = rfs_lookup(canon);
        if (!n) {
            if (!(flags & VFS_O_CREAT)) rc = -VFS_ENOENT;
            else if ((rc = acc(canon, ACC_WRITE)) == 0) { n = rfs_create(canon, 0); if (!n) rc = -VFS_ENOSPC; }
        } else if ((flags & VFS_O_CREAT) && (flags & VFS_O_EXCL)) rc = -VFS_EEXIST;
        else if (want_w) rc = acc(canon, ACC_WRITE);
        if (rc == 0) {
            if ((flags & VFS_O_DIRECTORY) && !n->is_dir) rc = -VFS_ENOTDIR;
            else if (n->is_dir && (flags & (VFS_O_WRONLY | VFS_O_RDWR))) rc = -VFS_EISDIR;
            else if ((flags & VFS_O_TRUNC) && !n->is_dir) rfs_truncate(n, 0);
        }
        x->rn = n;
    }
    if (rc < 0) { x->used = 0; vunlock(); return rc; }
    if (flags & VFS_O_APPEND) x->pos = g_uses_disk ? FS_SIZE(&x->fe) : x->rn->size;
    vunlock();
    return h;
}

int vfs_dup(int h) { vlock(); handle_t *x = H(h); if (x) x->refs++; vunlock(); return x ? 0 : -VFS_EBADF; }

int vfs_close(int h) {
    vlock();
    handle_t *x = H(h);
    if (!x) { vunlock(); return -VFS_EBADF; }
    if (--x->refs <= 0) x->used = 0;
    vunlock();
    return 0;
}

int64_t vfs_read(int h, void *buf, uint64_t n) {
    vlock();
    handle_t *x = H(h);
    if (!x) { vunlock(); return -VFS_EBADF; }
    if ((x->flags & 3) == VFS_O_WRONLY) { vunlock(); return -VFS_EBADF; }
    int64_t r;
    if (n > 0x7FFFFFFF) n = 0x7FFFFFFF;
    if (x->on_disk) r = FS_READ(&x->fe, x->pos, buf, (uint32_t)n);
    else r = rfs_read(x->rn, x->pos, buf, n);
    if (r > 0) x->pos += (uint64_t)r;
    vunlock();
    return r < 0 ? -VFS_EIO : r;
}

int64_t vfs_write(int h, const void *buf, uint64_t n) {
    vlock();
    handle_t *x = H(h);
    if (!x) { vunlock(); return -VFS_EBADF; }
    if ((x->flags & 3) == VFS_O_RDONLY) { vunlock(); return -VFS_EBADF; }
    if (n == 0) { vunlock(); return 0; }
    if (n > 0x7FFFFFFF) n = 0x7FFFFFFF;
    if (x->flags & VFS_O_APPEND) x->pos = x->on_disk ? FS_SIZE(&x->fe) : x->rn->size;
    int64_t r;
    if (x->on_disk) r = FS_WRITE(&x->fe, x->pos, buf, (uint32_t)n);
    else r = rfs_write(x->rn, x->pos, buf, n);
    if (r > 0) { x->pos += (uint64_t)r; sync_siblings(x); }
    vunlock();
    return r < 0 ? -VFS_ENOSPC : r;
}

int64_t vfs_lseek(int h, int64_t off, int whence) {
    vlock();
    handle_t *x = H(h);
    if (!x) { vunlock(); return -VFS_EBADF; }
    uint64_t size = x->on_disk ? FS_SIZE(&x->fe) : x->rn->size;
    uint64_t maxf = x->on_disk ? FS_MAX(&x->fe) : VFS_MAX_FILE;   // v5.7: exFAT's files go past 4 GiB
    if (off > (int64_t)maxf || off < -(int64_t)maxf) { vunlock(); return -VFS_EINVAL; }   // no overflow below
    int64_t np;
    if (whence == VFS_SEEK_SET) np = off;
    else if (whence == VFS_SEEK_CUR) np = (int64_t)x->pos + off;
    else if (whence == VFS_SEEK_END) np = (int64_t)size + off;
    else { vunlock(); return -VFS_EINVAL; }
    if (np < 0 || np > (int64_t)maxf) { vunlock(); return -VFS_EINVAL; }   // FAT32 files end at 4 GiB - 1
    x->pos = (uint64_t)np;
    vunlock();
    return np;
}

int vfs_fstat(int h, vfs_stat_t *st) {
    vlock();
    handle_t *x = H(h);
    if (!x) { vunlock(); return -VFS_EBADF; }
    memset(st, 0, sizeof(*st));
    if (x->on_disk) { st->size = FS_SIZE(&x->fe); st->mtime = FS_MTIME(&x->fe); st->is_dir = FS_IS_DIR(&x->fe); st->readonly = FS_READONLY(&x->fe); }
    else { st->size = x->rn->size; st->mtime = x->rn->mtime; st->is_dir = x->rn->is_dir; }
    vunlock();
    return 0;
}

int vfs_ftruncate(int h, uint64_t size) {
    vlock();
    handle_t *x = H(h);
    if (!x) { vunlock(); return -VFS_EBADF; }
    if ((x->flags & 3) == VFS_O_RDONLY) { vunlock(); return -VFS_EBADF; }   // v5.4: only a handle open for writing
    if (size > (x->on_disk ? FS_MAX(&x->fe) : VFS_MAX_FILE)) { vunlock(); return -VFS_EINVAL; }
    int r;
    if (x->on_disk) { r = FS_TRUNCATE(&x->fe, size); if (r == 0) sync_siblings(x); }
    else r = rfs_truncate(x->rn, size);
    vunlock();
    return r < 0 ? -VFS_EIO : 0;
}

// ---- path operations ----
int vfs_stat(const char *canon, vfs_stat_t *st) {
    memset(st, 0, sizeof(*st));
    int a = acc(canon, ACC_LOOK);
    if (a < 0) return a;
    vlock();
    int rc = 0;
    if (g_uses_disk) {
        fsent_t e;
        if (FS_LOOKUP(canon, &e) < 0) rc = -VFS_ENOENT;
        else { st->size = FS_SIZE(&e); st->mtime = FS_MTIME(&e); st->is_dir = FS_IS_DIR(&e); st->readonly = FS_READONLY(&e); }
    } else {
        rfs_node_t *n = rfs_lookup(canon);
        if (!n) rc = -VFS_ENOENT;
        else { st->size = n->size; st->mtime = n->mtime; st->is_dir = n->is_dir; }
    }
    vunlock();
    return rc;
}

int vfs_mkdir(const char *canon) {
    // v5.4: a folder that exists is "already exists" to whoever may see it
    // (so mkdir -p through C:\Users works); making one needs WRITE.
    int a = acc(canon, ACC_LOOK);
    if (a < 0) return a;
    vlock();
    int rc;
    if (g_uses_disk) {
        fsent_t e;
        if (FS_LOOKUP(canon, &e) == 0) rc = -VFS_EEXIST;
        else if ((rc = acc(canon, ACC_WRITE)) == 0) { int r = FS_CREATE(canon, 1, 0); rc = r == 0 ? 0 : r == 1 ? -VFS_EEXIST : -VFS_ENOENT; }
    } else {
        if (rfs_lookup(canon)) rc = -VFS_EEXIST;
        else if ((rc = acc(canon, ACC_WRITE)) == 0) rc = rfs_create(canon, 1) ? 0 : -VFS_ENOENT;
    }
    vunlock();
    return rc;
}

static int is_open(const char *canon) {
    for (int i = 0; i < MAX_HANDLES; i++) if (g_h[i].used && !strcmp(g_h[i].canon, canon)) return 1;
    return 0;
}

int vfs_unlink(const char *canon) {
    if (swap_path(canon)) return -VFS_EACCES;
    int a = acc(canon, ACC_LOOK);
    if (a < 0) return a;
    vlock();
    int rc = 0;
    if (!strcmp(canon, "/")) rc = -VFS_EPERM;
    else if ((rc = acc(canon, ACC_DELETE)) < 0) {}
    else if (is_open(canon)) rc = -VFS_EBUSY;
    else if (g_uses_disk) {
        fsent_t e;
        if (FS_LOOKUP(canon, &e) < 0) rc = -VFS_ENOENT;
        else if (FS_IS_DIR(&e)) rc = -VFS_EISDIR;
        else rc = FS_UNLINK(canon) == 0 ? 0 : -VFS_EIO;
    } else {
        rfs_node_t *n = rfs_lookup(canon);
        if (!n) rc = -VFS_ENOENT; else if (n->is_dir) rc = -VFS_EISDIR; else rc = rfs_remove(canon) == 0 ? 0 : -VFS_EIO;
    }
    vunlock();
    return rc;
}

int vfs_rmdir(const char *canon) {
    int a = acc(canon, ACC_LOOK);
    if (a < 0) return a;
    vlock();
    int rc = 0;
    if (!strcmp(canon, "/")) rc = -VFS_EPERM;
    else if ((rc = acc(canon, ACC_DELETE)) < 0) {}
    else if (g_uses_disk) {
        fsent_t e;
        if (FS_LOOKUP(canon, &e) < 0) rc = -VFS_ENOENT;
        else if (!FS_IS_DIR(&e)) rc = -VFS_ENOTDIR;
        else { int r = FS_UNLINK(canon); rc = r == 0 ? 0 : r == -2 ? -VFS_ENOTEMPTY : -VFS_EIO; }
    } else {
        rfs_node_t *n = rfs_lookup(canon);
        if (!n) rc = -VFS_ENOENT; else if (!n->is_dir) rc = -VFS_ENOTDIR;
        else if (n->children) rc = -VFS_ENOTEMPTY; else rc = rfs_remove(canon) == 0 ? 0 : -VFS_EIO;
    }
    vunlock();
    return rc;
}

int vfs_rename(const char *from, const char *to) {
    if (swap_path(from) || swap_path(to)) return -VFS_EACCES;
    int a = acc(from, ACC_RENAME);
    if (a == 0) a = acc(to, ACC_RENAME);
    if (a < 0) return a;
    vlock();
    int rc = 0;
    if (!strcmp(from, "/") || !strcmp(to, "/")) rc = -VFS_EPERM;
    else if (is_open(from)) rc = -VFS_EBUSY;
#ifdef SERVER_BUILD
    else if (g_uses_disk) { int r = FS_RENAME(from, to); rc = r == 0 ? 0 : r == -3 ? -VFS_EXDEV : -VFS_EINVAL; }
#else
    else if (g_uses_disk) rc = fat_rename(from, to) == 0 ? 0 : -VFS_EINVAL;
#endif
    else rc = rfs_rename(from, to) == 0 ? 0 : -VFS_EINVAL;
    vunlock();
    return rc;
}

int vfs_readdir(const char *canon, uint32_t index, vfs_dirent_t *out) {
    memset(out, 0, sizeof(*out));
    int a = acc(canon, ACC_LOOK);
    if (a < 0) return a;
    vlock();
    int rc;
    if (g_uses_disk) {
#ifdef SERVER_BUILD
        int r = vol_readdir(canon, index, out);
#else
        fat_dirent_t d;
        int r = fat_readdir(canon, index, &d);
        if (r == 0) { strncpy(out->name, d.name, 255); out->size = d.size; out->mtime = d.mtime; out->is_dir = d.is_dir; }
#endif
        rc = r == 0 ? 0 : r == 1 ? 1 : -VFS_ENOENT;
    } else {
        rfs_node_t *n = rfs_lookup(canon);
        if (!n || !n->is_dir) rc = -VFS_ENOENT;
        else {
            rfs_node_t *c = n->children; uint32_t i = 0;
            while (c && i < index) { c = c->next; i++; }
            if (!c) rc = 1;
            else { strncpy(out->name, c->name, 255); out->size = c->size; out->mtime = c->mtime; out->is_dir = c->is_dir; rc = 0; }
        }
    }
    vunlock();
    return rc;
}

// ---- helpers ----
int64_t vfs_read_file(const char *path, void *buf, uint64_t cap) {
    char canon[VFS_PATH_MAX];
    int r = vfs_normalize("/", path, canon, sizeof(canon));
    if (r < 0) return r;
    int h = vfs_open(canon, VFS_O_RDONLY);
    if (h < 0) return h;
    int64_t total = 0;
    while ((uint64_t)total < cap) {
        int64_t n = vfs_read(h, (uint8_t *)buf + total, cap - (uint64_t)total);
        if (n <= 0) { if (n < 0 && total == 0) total = n; break; }
        total += n;
    }
    vfs_close(h);
    return total;
}

int vfs_write_file(const char *path, const void *buf, uint64_t n) {
    char canon[VFS_PATH_MAX];
    int r = vfs_normalize("/", path, canon, sizeof(canon));
    if (r < 0) return r;
    int h = vfs_open(canon, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC);
    if (h < 0) return h;
    uint64_t done = 0; int rc = 0;
    while (done < n) {
        int64_t w = vfs_write(h, (const uint8_t *)buf + done, n - done);
        if (w <= 0) { rc = w < 0 ? (int)w : -VFS_EIO; break; }
        done += (uint64_t)w;
    }
    vfs_close(h);
    return rc;
}

int vfs_mkdir_p(const char *path) {
    char canon[VFS_PATH_MAX];
    int r = vfs_normalize("/", path, canon, sizeof(canon));
    if (r < 0) return r;
    char part[VFS_PATH_MAX]; int n = 0;
    for (const char *p = canon; ; p++) {
        if (*p == '/' || *p == 0) {
            if (n > 1) { part[n] = 0; int m = vfs_mkdir(part); if (m < 0 && m != -VFS_EEXIST) return m; }
            if (*p == 0) break;
        }
        part[n++] = *p;
    }
    return 0;
}

const char *vfs_strerror(int err) {
    switch (err < 0 ? -err : err) {
        case 0: return "ok";
        case VFS_EPERM: return "operation not permitted";
        case VFS_ENOENT: return "no such file or directory";
        case VFS_EIO: return "disk error";
        case VFS_EBADF: return "bad file handle";
        case VFS_ENOMEM: return "out of memory";
        case VFS_EACCES: return "access is denied";
        case VFS_EBUSY: return "file is in use";
        case VFS_EEXIST: return "already exists";
        case VFS_ENOTDIR: return "not a directory";
        case VFS_EISDIR: return "is a directory";
        case VFS_EINVAL: return "invalid argument";
        case VFS_EMFILE: return "too many open files";
        case VFS_ENOSPC: return "disk full";
        case VFS_ENOTEMPTY: return "directory not empty";
        case VFS_ENAMETOOLONG: return "name too long";
        case VFS_EXDEV: return "not on the same volume";
        default: return "error";
    }
}

#ifdef SERVER_BUILD
// ----------------------------------------------------------------------
// v5.6 Phase 6 (srv_swap.c): the swap file, C:\system\swapfile, `bytes`
// long, in at most `max` runs of disk sectors. The one there is used again
// when it has that size and fits; otherwise it is made anew, its clusters
// not written (fat_prealloc). The disk cache forgets its sectors: from now
// on the swap reads and writes them itself. 0 (*n runs in ext), or -errno.
// ----------------------------------------------------------------------
// v5.7: through the volume layer (C: may be exFAT); the runs asked for are
// the system disk's, in 32-bit LBAs (C: is in an MBR partition)
static int runs32(fsent_t *e, fat_extent_t *ext, int max) {
    if (vol_disk(e) != bdev_system()) return -1;
    vext_t *w = (vext_t *)kmalloc(sizeof(vext_t) * (uint64_t)max);
    if (!w) return -1;
    int k = vol_extents(e, w, max);
    for (int i = 0; i < k; i++) {
        if (w[i].lba > 0xFFFFFFFFull) { k = -1; break; }
        ext[i].lba = (uint32_t)w[i].lba; ext[i].sectors = w[i].sectors;
    }
    kfree(w);
    return k;
}
// (the caller holds the lock: what the cache holds dirty goes to the disk
// first, so nothing of it lands on these sectors later)
static void forget_runs(const fat_extent_t *ext, int k) {
    bcache_sync(-1);
    for (int i = 0; ext && i < k; i++)
        for (uint32_t d = 0; d < ext[i].sectors; d += 128)
            bcache_forget(ext[i].lba + d, ext[i].sectors - d < 128 ? ext[i].sectors - d : 128);
}
int vfs_swap_prepare(uint64_t bytes, fat_extent_t *ext, int max, int *n) {
    if (!g_uses_disk) return -VFS_EINVAL;
    if (bytes > 0xFFFFF000ull) return -VFS_EINVAL;
    const char *path = "/system/swapfile";
    vlock();
    fsent_t e;
    int rc = 0, k = -1;
    if (FS_LOOKUP(path, &e) == 0 && !FS_IS_DIR(&e) && FS_SIZE(&e) == bytes) k = runs32(&e, ext, max);
    if (k < 0) {
        if (FS_LOOKUP(path, &e) == 0 && FS_UNLINK(path) != 0) rc = -VFS_EIO;
        else if (FS_CREATE(path, 0, &e) != 0) rc = -VFS_ENOSPC;
        else if (vol_prealloc(&e, bytes) < 0) { FS_UNLINK(path); rc = -VFS_ENOSPC; }
        else if ((k = runs32(&e, ext, max)) < 0) { FS_UNLINK(path); rc = -VFS_ENOSPC; }
    }
    vunlock();
    if (rc < 0) return rc;
    forget_runs(ext, k);
    *n = k;
    return 0;
}
// VM Station (srv_vm.c): a new disk file of a virtual machine, `bytes` long,
// in C:\system\vms, its clusters taken but not written (the caller writes
// zeros over the runs of sectors it gets, straight to the disk: through the
// file system that was one flushed write per FAT sector, 0.3 MB/s). It must
// not exist yet. 0 (*n runs in ext), or -errno. (v5.7: on an exFAT C: a
// disk may be bigger than 4 GiB; the caller still asks for less.)
int vfs_prealloc_new(const char *canon, uint64_t bytes, fat_extent_t *ext, int max, int *n) {
    if (!g_uses_disk) return -VFS_EINVAL;
    if (bytes > (vol_c_fs() == FS_EXFAT ? (64ull << 30) : 0xFFFFF000ull) || strncmp(canon, "/system/vms/", 12)) return -VFS_EINVAL;   // (canonical: no ".."; v5.7: exFAT)
    vlock();
    fsent_t e;
    int rc = 0, k = -1;
    if (FS_LOOKUP(canon, &e) == 0) rc = -VFS_EEXIST;
    else if (FS_CREATE(canon, 0, &e) != 0) rc = -VFS_ENOSPC;
    else if (vol_prealloc(&e, bytes) < 0) { FS_UNLINK(canon); rc = -VFS_ENOSPC; }
    else if ((k = runs32(&e, ext, max)) < 0) { FS_UNLINK(canon); rc = -VFS_ENOSPC; }
    vunlock();
    if (rc < 0) return rc;
    forget_runs(ext, k);
    *n = k;
    return 0;
}
// VM Station (srv_vm.c): a running VM's disk file. on: its runs of disk
// sectors (at most max, covering its size) and the file pinned: nobody
// opens it for writing until it is let go (deleting or renaming it is
// refused anyway while the VM has it open). The disk cache forgets those
// sectors: the VM reads and writes them itself. off: let go, and the cache
// forgets them again. 0, or -errno (-VFS_ENOSPC: more runs than max, or
// not on the system disk; then the VM goes through the file system,
// nothing pinned).
int vfs_vm_disk(const char *canon, int on, fat_extent_t *ext, int max, int *n) {
    if (!g_uses_disk) return -VFS_EINVAL;
    vlock();
    int rc = 0, k = 0;
    if (!on) {
        for (int i = 0; i < PINNED_MAX; i++) if (g_pinned[i][0] && ci_eq(g_pinned[i], canon)) { g_pinned[i][0] = 0; break; }
        vunlock();
        k = ext && n ? *n : 0;                               // (the runs it had)
    } else {
        fsent_t e;
        int slot = -1;
        for (int i = 0; i < PINNED_MAX && slot < 0; i++) if (!g_pinned[i][0]) slot = i;
        if (strlen(canon) >= VFS_PATH_MAX || pinned_path(canon)) rc = -VFS_EBUSY;
        else if (slot < 0) rc = -VFS_EMFILE;
        else if (FS_LOOKUP(canon, &e) != 0 || FS_IS_DIR(&e)) rc = -VFS_ENOENT;
        else if ((k = runs32(&e, ext, max)) < 0) rc = -VFS_ENOSPC;
        else strcpy(g_pinned[slot], canon);
        vunlock();
        if (rc < 0) return rc;
        *n = k;
    }
    forget_runs(ext, k);
    return rc;
}
// `swap off --remove`: the file goes (swap is off)
int vfs_swap_remove(void) {
    if (!g_uses_disk) return -VFS_EINVAL;
    vlock();
    fsent_t e;
    int rc = FS_LOOKUP("/system/swapfile", &e) == 0 ? (FS_UNLINK("/system/swapfile") == 0 ? 0 : -VFS_EIO) : -VFS_ENOENT;
    vunlock();
    return rc;
}
// v5.7 (srv_vol.c): the lock, for mounting and ejecting volumes; and
// whether a handle is open on a volume (it cannot be ejected then)
int  vfs_vol_lock(void) { vlock(); return 0; }
void vfs_vol_unlock(void) { vunlock(); }
int  vfs_vol_busy(int vol) {
    for (int i = 0; i < MAX_HANDLES; i++) if (g_h[i].used && g_h[i].on_disk && g_h[i].fe.vol == vol) return 1;
    return 0;
}
#endif
