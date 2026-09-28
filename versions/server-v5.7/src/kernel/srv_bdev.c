// SmolOS Server — block devices (v5.7). See srv_bdev.h.
//
// The table of disks and CD drives the drivers found (ata.c: the IDE
// primary master; srv_ahci.c: SATA ports), the system disk among them,
// and the calls the rest of the kernel makes on a device: split into
// commands the device takes, counted, and (for writes the disk cache did
// not make) followed by the cache forgetting those sectors.
//
// Which disk is the system disk: the BIOS read its first sector to 0x7C00
// and stage1 left that copy there; the disk whose sector 0 has the same
// partition table and app pack fields is the one the machine started from.
// On a CD boot (Setup) it is the first hard disk, until Setup installs
// onto one (bdev_set_system).
#include "kernel.h"
#include "io.h"
#include "srv_bdev.h"
#include "bcache.h"

static bdev_t *g_dev[BDEV_MAX];
static int     g_ndev;
static bdev_t *g_sys;

int bdev_register(bdev_t *d) {
    if (!d || g_ndev >= BDEV_MAX) { kprintf("[disk] too many disks: %s is not used\n", d ? d->name : "?"); return -1; }
    d->id = g_ndev;
    g_dev[g_ndev++] = d;
    if (d->kind == BDEV_CD)
        kprintf("[disk] %s: %s CD drive (%s), '%s'\n", d->name, d->bus, d->where, d->model);
    else
        kprintf("[disk] %s: %s disk (%s), '%s', %lu MiB\n", d->name, d->bus, d->where, d->model,
                (unsigned long)(d->sectors * d->sector_size >> 20));
    return d->id;
}
int bdev_count(void) { return g_ndev; }
bdev_t *bdev_at(int i) { return i >= 0 && i < g_ndev ? g_dev[i] : 0; }
bdev_t *bdev_named(const char *name) {
    for (int i = 0; name && i < g_ndev; i++) if (!strcmp(g_dev[i]->name, name)) return g_dev[i];
    return 0;
}
bdev_t *bdev_system(void) { return g_sys; }

static int is_disk(const bdev_t *d) { return d && d->kind == BDEV_DISK && d->sector_size == 512 && d->sectors; }

void bdev_pick_system(const boot_info_t *bi) {
    g_sys = 0;
    int from_cd = bi && bi->boot_sector_size == 2048;
    const uint8_t *mbr = (const uint8_t *)0x7C00;
    uint8_t *s = from_cd ? 0 : (uint8_t *)kmalloc(512);
    // the partition table, the app pack's place (438..445) and the 55 AA:
    // stage1 never changes those in its copy
    for (int i = 0; s && i < g_ndev && !g_sys; i++)
        if (is_disk(g_dev[i]) && bdev_read(g_dev[i], 0, 1, s) == 1 && !memcmp(s + 438, mbr + 438, 512 - 438)) g_sys = g_dev[i];
    if (s) kfree(s);
    for (int i = 0; i < g_ndev && !g_sys; i++) if (is_disk(g_dev[i])) g_sys = g_dev[i];
    if (g_sys) kprintf("[disk] the system disk is %s (%s, %s)%s\n", g_sys->name, g_sys->bus, g_sys->where,
                       from_cd ? " (started from the CD)" : "");
    else kprintf("[disk] no disk to start from or to install onto\n");
}
void bdev_set_system(bdev_t *d) {
    if (is_disk(d) && d != g_sys) { g_sys = d; kprintf("[disk] the system disk is now %s\n", d->name); }
}

// ---------------------------------------------------------------- calls
static int rw(bdev_t *d, uint64_t lba, uint32_t n, void *buf, int write, int flush, int forget) {
    if (!d || !d->ops || !buf) return -1;
    if (lba >= d->sectors || n > d->sectors - lba) return -1;
    if (write && d->kind == BDEV_CD) return -1;
    uint32_t max = d->max_sectors ? d->max_sectors : 128;
    uint8_t *p = (uint8_t *)buf;
    for (uint32_t done = 0; done < n; ) {
        uint32_t k = n - done < max ? n - done : max;
        int r = write ? d->ops->write(d, lba + done, k, p + (uint64_t)done * d->sector_size)
                      : d->ops->read(d, lba + done, k, p + (uint64_t)done * d->sector_size);
        if (r != (int)k) {
            // a write that failed half way: what the disk holds is not known
            if (write && forget && d->kind == BDEV_DISK) bcache_forget_dev(d->id, lba, n);
            return -1;
        }
        done += k;
    }
    if (write && flush && d->ops->flush(d) < 0) return -1;
    if (write && forget && d->kind == BDEV_DISK) bcache_forget_dev(d->id, lba, n);
    return (int)n;
}
int bdev_read(bdev_t *d, uint64_t lba, uint32_t n, void *buf) { return rw(d, lba, n, buf, 0, 0, 0); }
int bdev_write(bdev_t *d, uint64_t lba, uint32_t n, const void *buf, int flush) { return rw(d, lba, n, (void *)buf, 1, flush, 1); }
int bdev_write_keep(bdev_t *d, uint64_t lba, uint32_t n, const void *buf, int flush) { return rw(d, lba, n, (void *)buf, 1, flush, 0); }
int bdev_flush(bdev_t *d) { return d && d->ops && d->kind == BDEV_DISK ? d->ops->flush(d) : -1; }
int bdev_flush_all(void) {
    int bad = 0;
    for (int i = 0; i < g_ndev; i++) if (g_dev[i]->kind == BDEV_DISK && bdev_flush(g_dev[i]) < 0) bad = -1;
    return bad;
}

// ---------------------------------------------------------------- the system disk
// What code that means "the disk" calls (kernel.h), with ata.c's meaning:
// a count of sectors, or -1. C: sits in an MBR partition, so what lies
// past 2 TiB is not the system's: the count stops there.
int sysdisk_present(void) { return g_sys != 0; }
const char *sysdisk_bus(void) { return g_sys ? g_sys->bus : "no"; }
uint32_t sysdisk_total_sectors(void) { return !g_sys ? 0 : g_sys->sectors > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)g_sys->sectors; }
const char *sysdisk_model(void) { return g_sys ? g_sys->model : ""; }
int sysdisk_read_sectors(uint32_t lba, uint32_t count, void *buf) { return bdev_read(g_sys, lba, count, buf); }
int sysdisk_write_sectors(uint32_t lba, uint32_t count, const void *buf) { return bdev_write(g_sys, lba, count, buf, 1); }
int sysdisk_write_sectors_noflush(uint32_t lba, uint32_t count, const void *buf) { return bdev_write(g_sys, lba, count, buf, 0); }
int sysdisk_write_sectors_cached(uint32_t lba, uint32_t count, const void *buf) { return bdev_write_keep(g_sys, lba, count, buf, 1); }
int sysdisk_flush(void) { return g_sys ? bdev_flush(g_sys) : -1; }
void sysdisk_stats(ata_stats_t *out) {
    if (g_sys && !strcmp(g_sys->bus, "IDE")) { ata_stats(out); return; }
    memset(out, 0, sizeof(*out));
    if (g_sys && g_sys->st) memcpy(out, g_sys->st, sizeof(*out));
}
void sysdisk_mode(char *out, int cap) {
    if (!g_sys) { ksnprintf(out, cap, "no disk"); return; }
    if (!strcmp(g_sys->bus, "IDE")) ata_mode(out, cap);
    else ahci_mode(g_sys, out, cap);
}

// ---------------------------------------------------------------- the lock
// ata.c's lock, for any device: the holder runs its command; the others
// wait in a line and are handed the device in turn (a nap that the holder's
// unlock ends early). Interrupts stay off between the look and the nap, so
// no unlock falls in between: disk code runs on core 0 only.
static int gone(task_t *t, int id) { return task_id(t) != id || task_is_dead(t); }
static int line_has(dlock_t *l, task_t *t) {
    for (int i = 0; i < l->waiting; i++) if (l->line[i].t == t) return 1;
    return 0;
}
static void line_leave(dlock_t *l, task_t *t) {
    for (int i = 0; i < l->waiting; i++) {
        if (l->line[i].t != t) continue;
        for (l->waiting--; i < l->waiting; i++) l->line[i] = l->line[i + 1];
        return;
    }
}
static inline uint64_t tsc(void) {
    uint32_t lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}
void dlock_take(dlock_t *l, ata_stats_t *st) {
    uint64_t t0 = 0;
    task_t *me = sched_running() ? task_current() : 0;
    uint64_t fl = irq_save_cli();
    for (;;) {
        if (me && l->busy && l->owner == me && l->owner_id == task_id(me)) break;   // handed over
        int dead = l->busy && l->owner && gone(l->owner, l->owner_id);
        if (!l->busy || dead) {
            if (dead) kprintf("[disk] a disk's lock: its holder ended with it: taken over\n");
            l->busy = 1;
            l->owner = me;
            l->owner_id = me ? task_id(me) : 0;
            break;
        }
        if (!t0) t0 = tsc() | 1;
        if (!me) {                          // the boot code
            irq_restore(fl);
            __asm__ __volatile__("pause");
            fl = irq_save_cli();
            continue;
        }
        if (!line_has(l, me) && l->waiting < DLOCK_LINE) {
            l->line[l->waiting].t = me;
            l->line[l->waiting].id = task_id(me);
            l->waiting++;
        }
        task_nap_ms(10);
    }
    if (me) line_leave(l, me);
    irq_restore(fl);
    if (t0 && st) { st->waits++; st->wait_tsc += tsc() - t0; }
}
void dlock_give(dlock_t *l) {
    task_t *next = 0;
    uint64_t fl = irq_save_cli();
    while (l->waiting > 0 && !next) {
        task_t *t = l->line[0].t;
        int id = l->line[0].id;
        line_leave(l, t);
        if (!gone(t, id)) next = t;
    }
    if (next) { l->owner = next; l->owner_id = task_id(next); }
    else { l->busy = 0; l->owner = 0; }
    irq_restore(fl);
    if (next) task_wake(next);
}

// ---------------------------------------------------------------- `disk list`
// One line a device: its name, bus and place, model, size, and what it is
// to this server (the system disk, a CD drive). Storage Manager parses
// the key=value form (`disk list` from the web admin).
void bdev_list(void (*out)(void *ctx, const char *line), void *ctx) {
    char b[240];
    for (int i = 0; i < g_ndev; i++) {
        bdev_t *d = g_dev[i];
        ksnprintf(b, sizeof(b), "disk%d name=%s bus=%s where=%s kind=%s bytes=%lu system=%d model=%s",
                  i, d->name, d->bus, d->where, d->kind == BDEV_CD ? "cd" : "disk",
                  (unsigned long)(d->sectors * d->sector_size), d == g_sys, d->model);
        out(ctx, b);
    }
    if (!g_ndev) out(ctx, "no disks");
}
