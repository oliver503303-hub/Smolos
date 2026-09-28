// SmolOS - ATA PIO disk driver. 28-bit LBA reads + writes against
// the primary IDE master (the disk QEMU exposes as -hda / -drive
// if=ide, and what most BIOS-booted toy OSes find at boot).
//
// We don't bother with ATAPI here. If no disk is present or the
// IDENTIFY command fails, ata_present() returns 0 and the rest of
// the OS falls back to the in-memory ramfs.
//
// v1.2 hardening: every wait loop has a real wall-clock timeout AND
// will issue an abort (write to the device control register) when it
// gives up, so a failed disk doesn't leave BSY high for any
// subsequent caller. The timeout is wired off `pit_ticks()` rather
// than a tight spin counter, so the bound is genuine wall-clock and
// independent of CPU speed.

#include "kernel.h"
#ifdef SERVER_BUILD
#include "bcache.h"
#endif
#include "io.h"
#ifdef SERVER_BUILD
#include "vfs.h"
#endif

#define ATA_PRI_DATA       0x1F0
#define ATA_PRI_ERR        0x1F1
#define ATA_PRI_SECCOUNT   0x1F2
#define ATA_PRI_LBA0       0x1F3
#define ATA_PRI_LBA1       0x1F4
#define ATA_PRI_LBA2       0x1F5
#define ATA_PRI_DRIVE      0x1F6
#define ATA_PRI_STATUS     0x1F7
#define ATA_PRI_CMD        0x1F7
#define ATA_PRI_CTL        0x3F6

#define ATA_SR_BSY         0x80
#define ATA_SR_DRDY        0x40
#define ATA_SR_DRQ         0x08
#define ATA_SR_ERR         0x01

#define ATA_CMD_READ_PIO   0x20
#define ATA_CMD_WRITE_PIO  0x30
#define ATA_CMD_READ_MULT  0xC4
#define ATA_CMD_WRITE_MULT 0xC5
#define ATA_CMD_SET_MULT   0xC6
#define ATA_CMD_CACHE_FLUSH 0xE7
#define ATA_CMD_IDENTIFY   0xEC

static int g_present = 0;
static uint32_t g_sectors = 0;
static char g_model[41];
#ifdef SERVER_BUILD
// v5.7: 48-bit LBA (IDENTIFY word 83 bit 10): a disk bigger than 128 GiB
// is used to its end (up to 2 TiB: the calls take 32-bit sector numbers).
// The 48-bit commands are sent only for sectors past 128 GiB; below, the
// commands are the ones every release before sent.
static int g_lba48;
#endif

// v5.6 Phase 6: faster programmed I/O. READ/WRITE MULTIPLE move g_mult
// sectors per data request (QEMU then makes one request to its disk file
// per block, not per sector), and the data port is read and written 4
// bytes at a time with one string instruction (g_io32), not 2 bytes in a
// loop. The boot checks both against the old way (a read of the first
// sectors, compared); C:\system\disk.cfg can turn either off (mult=off,
// io32=off). The flush after every write stays.
static uint32_t g_mult;                     // sectors a block with READ/WRITE MULTIPLE; 0 = off
static int      g_mult_set;                 // the disk has that setting now (a reset may undo it)
static int      g_io32;                     // 32-bit transfers
static int      g_flush_ok = 1;             // FLUSH CACHE (IDENTIFY word 83 may say the disk has none)
static uint16_t g_w47, g_w49, g_w83, g_w88; // what IDENTIFY said: multiple, capabilities, command sets, UDMA
static const char *g_mult_why = "not checked yet", *g_io32_why = "not checked yet";   // why a mode is off
static void ata_fast_setup(const uint16_t *id);

#ifdef SERVER_BUILD
// v5.6 Phase 6, measured before anything changes (`disk stats`, `disk
// bench`): per kind of command (read, write, flush) how many worked, their
// sectors and the time they took from the command to the last word (TSC
// cycles; interrupts stay on, so a time also holds whatever core 0 ran
// meanwhile), how many sectors each carried, the failures, and the callers
// that had to wait for the disk. Changed only with the disk's lock held.
static ata_stats_t g_st;
static inline uint64_t st_now(void) {
    uint32_t lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}
static void st_note(int kind, uint32_t sectors, uint64_t t0, uint64_t t1) {
    g_st.cmds[kind]++;
    g_st.sectors[kind] += sectors;
    g_st.tsc[kind] += t1 - t0;
    if (kind != ATA_ST_FLUSH) {
        int b = 0;
        while (b < ATA_ST_SIZES - 1 && sectors >= (2u << b)) b++;
        g_st.sizes[kind][b]++;
    }
}
static void st_error(void) { g_st.errors++; }
static void st_waited(uint64_t t0) { g_st.waits++; g_st.wait_tsc += st_now() - t0; }
#else
static inline uint64_t st_now(void) { return 0; }
static inline void st_note(int kind, uint32_t sectors, uint64_t t0, uint64_t t1) { (void)kind; (void)sectors; (void)t0; (void)t1; }
static inline void st_error(void) { }
static inline void st_waited(uint64_t t0) { (void)t0; }
#endif

static void ata_io_wait(void) {
    for (int i = 0; i < 4; i++) (void)inb(ATA_PRI_CTL);
}

// Issue a software-reset abort on the controller. Used when a poll
// times out so that a stuck BSY bit doesn't pollute the next caller's
// state. SRST = ctrl bit 2; pulse it briefly then clear.
static void ata_abort(void) {
    outb(ATA_PRI_CTL, 0x06);                // nIEN=1, SRST=1
    ata_io_wait();
    outb(ATA_PRI_CTL, 0x02);                // nIEN=1, SRST=0
    ata_io_wait();
    g_mult_set = 0;                         // v5.6 Phase 6: a disk may forget SET MULTIPLE at a reset
}

// PIT-bounded poll. `timeout_ms` is the wall-clock limit. A bounded spin:
// the caller holds the disk's lock with a command under way, and other
// tasks get the core only when the timer takes it (v5.6 Phase 6: this
// said it yielded; it never did).
static int ata_poll_ready_t(int check_drq, uint32_t timeout_ms) {
    ata_io_wait();
    uint64_t deadline = pit_ticks() + ((uint64_t)timeout_ms * 100 + 999) / 1000;
    if (timeout_ms == 0) deadline = pit_ticks() + 1;
    int slow_path_yields = 0;
    // Secondary bound in raw iterations so the poll still terminates when
    // the PIT is dead (IRQs masked, or the watchdog rebooting *because*
    // ticks stopped): ~20M port reads is several seconds on any box.
    uint64_t iter = 0;
    for (;;) {
        uint8_t s = inb(ATA_PRI_STATUS);
        if (s == 0xFF) { ata_abort(); return -1; }      // device went away
        if (s & ATA_SR_ERR) { ata_abort(); return -1; }
        if (!(s & ATA_SR_BSY)) {
            if (check_drq) {
                if (s & ATA_SR_DRQ) return 0;
            } else {
                if (s & ATA_SR_DRDY) return 0;
            }
        }
        if (pit_ticks() >= deadline || ++iter > 20000000ULL) {
            ata_abort();
            return -1;
        }
        // A pause every 256 looks (a spin-wait hint to the processor).
        if (++slow_path_yields >= 256) {
            slow_path_yields = 0;
            __asm__ __volatile__("pause");
        }
    }
}

static int ata_poll_ready(int check_drq) {
    // 5 second wall-clock cap. Plenty for any real disk; bounded
    // enough that a totally hung controller doesn't take down the FS.
    return ata_poll_ready_t(check_drq, 5000);
}

// v5.6 Phase 6: a command written while the disk is busy is ignored, so
// the disk must be idle first (after a reset it may be busy a while).
static int ata_wait_idle(void) {
    uint64_t deadline = pit_ticks() + 500;          // 5 s @ 100 Hz
    for (uint64_t iter = 0; ; iter++) {
        uint8_t s = inb(ATA_PRI_STATUS);
        if (s == 0xFF) return -1;                   // device went away
        if (!(s & ATA_SR_BSY)) return 0;
        if (pit_ticks() >= deadline || iter > 20000000ULL) { ata_abort(); return -1; }
        __asm__ __volatile__("pause");
    }
}

// the registers of a command (count 1..ATA_MAX_SECTORS), then the command
static int ata_cmd(uint32_t lba, uint32_t count, uint8_t cmd) {
    if (ata_wait_idle() < 0) return -1;
#ifdef SERVER_BUILD
    if (g_lba48 && (uint64_t)lba + count > (1u << 28)) {
        // the EXT form: the registers take the high bytes, then the low ones
        uint8_t ext = cmd == ATA_CMD_READ_PIO ? 0x24 : cmd == ATA_CMD_WRITE_PIO ? 0x34 :
                      cmd == ATA_CMD_READ_MULT ? 0x29 : cmd == ATA_CMD_WRITE_MULT ? 0x39 : 0;
        if (!ext) return -1;
        outb(ATA_PRI_DRIVE, 0x40);
        ata_io_wait();
        outb(ATA_PRI_SECCOUNT, (uint8_t)(count >> 8));
        outb(ATA_PRI_LBA0, (uint8_t)(lba >> 24));
        outb(ATA_PRI_LBA1, 0);
        outb(ATA_PRI_LBA2, 0);
        outb(ATA_PRI_SECCOUNT, (uint8_t)count);
        outb(ATA_PRI_LBA0, (uint8_t)lba);
        outb(ATA_PRI_LBA1, (uint8_t)(lba >> 8));
        outb(ATA_PRI_LBA2, (uint8_t)(lba >> 16));
        outb(ATA_PRI_CMD, ext);
        return 0;
    }
#endif
    outb(ATA_PRI_DRIVE, 0xE0 | ((lba >> 24) & 0x0F));
    ata_io_wait();
    outb(ATA_PRI_SECCOUNT, (uint8_t)count);
    outb(ATA_PRI_LBA0,  (uint8_t)( lba        & 0xFF));
    outb(ATA_PRI_LBA1,  (uint8_t)((lba >> 8)  & 0xFF));
    outb(ATA_PRI_LBA2,  (uint8_t)((lba >> 16) & 0xFF));
    outb(ATA_PRI_CMD,   cmd);
    return 0;
}

// SET MULTIPLE MODE: n sectors a block from now on
static int ata_set_mult(uint32_t n) {
    if (ata_cmd(0, n, ATA_CMD_SET_MULT) < 0) return -1;
    return ata_poll_ready(0);
}

// the sectors each data request of the next command carries: g_mult with
// READ/WRITE MULTIPLE, else 1. A reset may have undone the setting: it is
// sent again first (and if the disk refuses it now, multiple mode goes).
static uint32_t ata_block(void) {
    if (!g_mult) return 1;
    if (!g_mult_set) {
        if (ata_set_mult(g_mult) < 0) {
            g_mult = 0;
            g_mult_why = "the disk refused SET MULTIPLE after a reset";
            kprintf("[ata] %s: one sector a block from now on\n", g_mult_why);
            return 1;
        }
        g_mult_set = 1;
    }
    return g_mult;
}

// one data request's sectors through the data port
static void ata_pio_in(void *buf, uint32_t sectors) {
    if (g_io32) insl(ATA_PRI_DATA, buf, (uint64_t)sectors * 128);
    else        insw(ATA_PRI_DATA, buf, (uint64_t)sectors * 256);
}
static void ata_pio_out(const void *buf, uint32_t sectors) {
    if (g_io32) outsl(ATA_PRI_DATA, buf, (uint64_t)sectors * 128);
    else        outsw(ATA_PRI_DATA, buf, (uint64_t)sectors * 256);
}

// Single-owner guard: two tasks interleaving outb()s on 0x1F0..0x1F7
// would corrupt both transfers. v5.6 Phase 6: a task that finds the disk
// taken waits in line, asleep; the task that lets go hands it straight
// to the first in line and wakes it (before, each waiter looked again
// every 10 ms, and a task sending command after command could keep one
// waiting for seconds). A waiter naps (task_nap_ms), it is never BLOCKED:
// a program in a file call waits here holding the file system's lock,
// and a blocked program counts as one that holds no lock (proc.c's
// kill_safe), which a kill would end on the spot. The nap's 10 ms only
// bound a wake-up that went missing. Before the scheduler runs, a caller
// spins. The disk's code runs on core 0 only.
#define ATA_LINE 32                         // more than ever wait at once (when full: look again in 10 ms)
static volatile int g_ata_busy = 0;
static task_t *g_ata_owner;                 // who has it (0: the boot code)
static int     g_ata_owner_id;              // (its id: a task's slot is reused)
static struct { task_t *t; int id; } g_ata_line[ATA_LINE];   // the waiters, first come first
static int     g_ata_waiting;

// (interrupts off) t leaves the line, if it is in it
static void line_leave(task_t *t) {
    for (int i = 0; i < g_ata_waiting; i++) {
        if (g_ata_line[i].t != t) continue;
        for (g_ata_waiting--; i < g_ata_waiting; i++) g_ata_line[i] = g_ata_line[i + 1];
        return;
    }
}
static int line_has(task_t *t) {
    for (int i = 0; i < g_ata_waiting; i++) if (g_ata_line[i].t == t) return 1;
    return 0;
}
// (interrupts off) the task ended: a fault in kernel code while it held
// the lock or waited for it
static int gone(task_t *t, int id) { return task_id(t) != id || task_is_dead(t); }

static void ata_lock(void) {
    uint64_t t0 = 0;                        // v5.6 Phase 6: when it found the disk busy
    task_t *me = sched_running() ? task_current() : 0;
    uint64_t fl = irq_save_cli();
    for (;;) {
        if (me && g_ata_busy && g_ata_owner == me && g_ata_owner_id == task_id(me)) break;   // handed over
        int dead = g_ata_busy && g_ata_owner && gone(g_ata_owner, g_ata_owner_id);
        if (!g_ata_busy || dead) {
            if (dead) kprintf("[ata] the disk's lock: its holder ended with it: taken over\n");
            g_ata_busy = 1;
            g_ata_owner = me;
            g_ata_owner_id = task_id(me);
            break;
        }
        if (!t0) t0 = st_now() | 1;
        if (!me) {                          // the boot code
            irq_restore(fl);
            __asm__ __volatile__("pause");
            fl = irq_save_cli();
            continue;
        }
        if (!line_has(me) && g_ata_waiting < ATA_LINE) {
            g_ata_line[g_ata_waiting].t = me;
            g_ata_line[g_ata_waiting].id = task_id(me);
            g_ata_waiting++;
        }
        // interrupts stay off until the switch: no unlock can come between
        // the look and the nap (the disk's code runs on core 0 only)
        task_nap_ms(10);
    }
    if (me) line_leave(me);
    irq_restore(fl);
    if (t0) st_waited(t0);
}
static void ata_unlock(void) {
    task_t *next = 0;
    uint64_t fl = irq_save_cli();
    while (g_ata_waiting > 0 && !next) {
        task_t *t = g_ata_line[0].t;
        int id = g_ata_line[0].id;
        line_leave(t);
        if (!gone(t, id)) next = t;         // (one that ended while it waited is passed over)
    }
    if (next) {                             // handed over: still taken
        g_ata_owner = next;
        g_ata_owner_id = task_id(next);
    } else {
        g_ata_busy = 0;
        g_ata_owner = 0;
    }
    irq_restore(fl);
    if (next) task_wake(next);
}
// v4.0: atapi.c takes the same lock when its drive sits on the primary channel.
void ata_lock_external(void)   { ata_lock(); }
void ata_unlock_external(void) { ata_unlock(); }
#ifdef SERVER_BUILD
// atapi.c's probe resets the primary channel (SRST), the disk's lock held:
// the disk may forget SET MULTIPLE at that reset as at ours (Bochs's disk
// does, QEMU's keeps it) and would refuse the next READ MULTIPLE (the app
// pack's read failed that way): it is sent again before the next command.
void ata_reset_by_other(void) { g_mult_set = 0; }
#endif

static int range_ok(uint32_t lba, uint32_t count) {
#ifdef SERVER_BUILD
    if (!g_lba48)
#endif
    if (lba >= (1u << 28) || (uint64_t)lba + count > (1u << 28)) return 0;
    // Also bound by the device's own capacity (IDENTIFY word 60/61).
    if (g_sectors && (uint64_t)lba + count > g_sectors) return 0;
    return 1;
}

int ata_present(void)        { return g_present; }
uint32_t ata_total_sectors(void) { return g_sectors; }
const char *ata_model(void)  { return g_model; }

// v5.6 Phase 6: a copy of the counters, taken with the disk's lock held
// (no command is half counted)
void ata_stats(ata_stats_t *out) {
#ifdef SERVER_BUILD
    ata_lock();
    memcpy(out, &g_st, sizeof(*out));
    ata_unlock();
#else
    memset(out, 0, sizeof(*out));
#endif
}

// v5.6 Phase 6: a data request is a block of ata_block() sectors (READ
// MULTIPLE) or one sector (READ SECTORS), moved with one string
// instruction; at the end the disk must say it is done, without an error.
static int ata_read_locked(uint32_t lba, uint32_t count, void *buf) {
    uint64_t t0 = st_now();
    uint32_t blk = ata_block();
    if (ata_cmd(lba, count, blk > 1 ? ATA_CMD_READ_MULT : ATA_CMD_READ_PIO) < 0) return -1;
    uint8_t *out = (uint8_t *)buf;
    for (uint32_t s = 0; s < count; ) {
        uint32_t k = count - s < blk ? count - s : blk;
        if (ata_poll_ready(1) < 0) return -1;
        ata_pio_in(out + (uint64_t)s * 512, k);
        s += k;
    }
    if (ata_poll_ready(0) < 0) return -1;
    st_note(ATA_ST_READ, count, t0, st_now());
    return (int)count;
}

int ata_read_sectors(uint32_t lba, uint32_t count, void *buf) {
    if (!g_present || !buf || count == 0 || count > ATA_MAX_SECTORS) return -1;
    // LBA28 covers 0..2^28-1. Reject anything past that — the drive
    // would silently use only the bottom 28 bits and read the wrong
    // sector. Real LBA48 support would require different opcodes.
    if (!range_ok(lba, count)) return -1;
    ata_lock();
    int r = ata_read_locked(lba, count, buf);
    if (r < 0) st_error();
    ata_unlock();
#ifndef PIHOLE_BUILD
    extern void sysstat_disk(int write, uint32_t sectors);
    if (r > 0) sysstat_disk(0, count);              // v5.5: the resource graphs
#endif
    return r;
}

// FLUSH CACHE: what the disk has taken is on its medium when this returns
// (the ATA standard gives a flush up to 30 s)
static int ata_flush_locked(void) {
    if (!g_flush_ok) return 0;                      // (IDENTIFY: no write cache to flush)
    uint64_t t1 = st_now();
    if (ata_wait_idle() < 0) return -1;
    outb(ATA_PRI_CMD, ATA_CMD_CACHE_FLUSH);
    if (ata_poll_ready_t(0, 30000) < 0) return -1;
    st_note(ATA_ST_FLUSH, 0, t1, st_now());
    return 0;
}

// v5.6 Phase 6: the blocks as for a read; after the last one the disk
// writes it and is busy meanwhile, and a command sent then is ignored: so
// the flush waits for that. (Before, the flush went at once, and QEMU's
// IDE disk dropped it whenever that last write was still under way.)
static int ata_write_locked(uint32_t lba, uint32_t count, const void *buf, int flush) {
    uint64_t t0 = st_now();
    uint32_t blk = ata_block();
    if (ata_cmd(lba, count, blk > 1 ? ATA_CMD_WRITE_MULT : ATA_CMD_WRITE_PIO) < 0) return -1;
    const uint8_t *in = (const uint8_t *)buf;
    for (uint32_t s = 0; s < count; ) {
        uint32_t k = count - s < blk ? count - s : blk;
        if (ata_poll_ready(1) < 0) return -1;
        ata_pio_out(in + (uint64_t)s * 512, k);
        s += k;
    }
    if (ata_poll_ready(0) < 0) return -1;           // the last block written, no error
    st_note(ATA_ST_WRITE, count, t0, st_now());
    if (flush && ata_flush_locked() < 0) return -1;
    return (int)count;
}

// v5.6 Phase 6: a write that does not come through the disk cache (setup,
// update, grow, swap: forget = 1) makes the cache forget those sectors,
// before (a read meanwhile is not kept: srv_bcache.c's generation) and
// after
static int ata_write(uint32_t lba, uint32_t count, const void *buf, int flush, int forget) {
    if (!g_present || !buf || count == 0 || count > ATA_MAX_SECTORS) return -1;
    if (!range_ok(lba, count)) return -1;
#ifdef SERVER_BUILD
    if (forget) bcache_forget(lba, count);
#else
    (void)forget;
#endif
    ata_lock();
    int r = ata_write_locked(lba, count, buf, flush);
    if (r < 0) st_error();
    ata_unlock();
#ifdef SERVER_BUILD
    if (forget) bcache_forget(lba, count);
#endif
#ifndef PIHOLE_BUILD
    extern void sysstat_disk(int write, uint32_t sectors);
    if (r > 0) sysstat_disk(1, count);
#endif
    return r;
}

int ata_write_sectors(uint32_t lba, uint32_t count, const void *buf) { return ata_write(lba, count, buf, 1, 1); }
// v5.6 Phase 6: the disk cache's own writes (it puts the data in itself)
int ata_write_sectors_cached(uint32_t lba, uint32_t count, const void *buf) { return ata_write(lba, count, buf, 1, 0); }

// v5.6 Phase 6: a write without its flush (swap only: nothing there has to
// outlive a power cut), and a flush alone
int ata_write_sectors_noflush(uint32_t lba, uint32_t count, const void *buf) { return ata_write(lba, count, buf, 0, 1); }
int ata_flush(void) {
    if (!g_present) return -1;
    ata_lock();
    int r = ata_flush_locked();
    if (r < 0) st_error();
    ata_unlock();
    return r;
}

#ifdef SERVER_BUILD
// v5.7: the disk as a block device (srv_bdev.c), "ide0". The block layer
// flushes and tells the disk cache itself, so its writes are the plain ones.
#include "srv_bdev.h"
static int ide_read(bdev_t *d, uint64_t lba, uint32_t n, void *buf) {
    (void)d;
    return lba > 0xFFFFFFFFull ? -1 : ata_read_sectors((uint32_t)lba, n, buf);
}
static int ide_write(bdev_t *d, uint64_t lba, uint32_t n, const void *buf) {
    (void)d;
    return lba > 0xFFFFFFFFull ? -1 : ata_write((uint32_t)lba, n, buf, 0, 0);
}
static int ide_flush(bdev_t *d) { (void)d; return ata_flush(); }
static const bdev_ops_t g_ide_ops = { ide_read, ide_write, ide_flush };
static bdev_t g_ide;
static void ata_register(void) {
    memset(&g_ide, 0, sizeof(g_ide));
    strncpy(g_ide.name, "ide0", sizeof(g_ide.name) - 1);
    strncpy(g_ide.bus, "IDE", sizeof(g_ide.bus) - 1);
    strncpy(g_ide.where, "primary master", sizeof(g_ide.where) - 1);
    strncpy(g_ide.model, g_model, sizeof(g_ide.model) - 1);
    g_ide.kind = BDEV_DISK;
    g_ide.sector_size = 512;
    g_ide.sectors = g_sectors;
    g_ide.max_sectors = ATA_MAX_SECTORS;
    g_ide.ops = &g_ide_ops;
    g_ide.st = &g_st;
    bdev_register(&g_ide);
}
#endif

void ata_init(void) {
    g_present = 0;
    g_sectors = 0;
    g_model[0] = 0;

    // 0xFF on all status registers means "no drive there".
    outb(ATA_PRI_DRIVE, 0xA0);
    ata_io_wait();
    if (inb(ATA_PRI_STATUS) == 0xFF) {
        kprintf("[ata] no drive on primary master\n");
        return;
    }

    // IDENTIFY DEVICE.
    outb(ATA_PRI_SECCOUNT, 0);
    outb(ATA_PRI_LBA0, 0);
    outb(ATA_PRI_LBA1, 0);
    outb(ATA_PRI_LBA2, 0);
    outb(ATA_PRI_CMD, ATA_CMD_IDENTIFY);

    uint8_t s = inb(ATA_PRI_STATUS);
    if (s == 0) {
        kprintf("[ata] no drive (status=0)\n");
        return;
    }

    // Wait for BSY to clear and DRQ to set (or ERR). Bounded by a
    // wall-clock 2 second budget so a missing/wedged drive doesn't
    // freeze the boot.
    uint64_t deadline = pit_ticks() + 200;          // 2 s @ 100 Hz
    int errored = 0;
    for (;;) {
        s = inb(ATA_PRI_STATUS);
        if (s == 0xFF) { errored = 1; break; }
        if (s & ATA_SR_ERR)  { errored = 1; break; }
        if (!(s & ATA_SR_BSY) && (s & ATA_SR_DRQ)) break;
        if (pit_ticks() >= deadline) { errored = 1; break; }
        __asm__ __volatile__("pause");
    }
    if (errored || !(s & ATA_SR_DRQ)) {
        kprintf("[ata] IDENTIFY %s\n", errored ? "error" : "timeout");
        ata_abort();
        return;
    }

    uint16_t id[256];
    for (int i = 0; i < 256; i++) id[i] = inw(ATA_PRI_DATA);

    g_sectors = ((uint32_t)id[61] << 16) | id[60];
#ifdef SERVER_BUILD
    if ((id[83] & 0xC000) == 0x4000 && (id[83] & (1u << 10))) {
        uint64_t n48 = (uint64_t)id[100] | ((uint64_t)id[101] << 16) | ((uint64_t)id[102] << 32) | ((uint64_t)id[103] << 48);
        if (n48 > g_sectors) {
            g_lba48 = 1;
            g_sectors = n48 > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)n48;
        }
    }
#endif

    // Model is 40 bytes at words 27..46, byte-swapped.
    for (int i = 0; i < 20; i++) {
        g_model[i * 2 + 0] = (char)(id[27 + i] >> 8);
        g_model[i * 2 + 1] = (char)(id[27 + i] & 0xFF);
    }
    g_model[40] = 0;
    // Trim trailing spaces.
    int n = 40;
    while (n > 0 && g_model[n - 1] == ' ') g_model[--n] = 0;

    g_present = 1;
    kprintf("[ata] primary master: '%s', %u sectors (%u MiB)\n",
            g_model, g_sectors, g_sectors / 2048);
#ifdef SERVER_BUILD
    ata_fast_setup(id);                     // (the other editions keep v5.5's one sector a request)
    ata_register();                         // v5.7: one of the block devices
#else
    (void)ata_fast_setup;
#endif
}

// ---------------------------------------------------------------- v5.6 Phase 6
// What IDENTIFY says (word 47: READ/WRITE MULTIPLE up to N sectors a
// block; 49: DMA and LBA; 83: FLUSH CACHE and LBA48, valid when its top
// two bits are 01; 88: Ultra DMA modes), then the faster ways, each
// checked against the old one: the first sectors of the disk read with
// READ SECTORS 2 bytes at a time, then 4 bytes at a time, then with READ
// MULTIPLE; data that differs turns that way off. Writes use the same
// ways (the same data port and the same requests the other way round).
static void ata_fast_setup(const uint16_t *id) {
    g_w47 = id[47]; g_w49 = id[49]; g_w83 = id[83]; g_w88 = id[88];
    if ((g_w83 & 0xC000) == 0x4000 && !(g_w83 & (1u << 12))) g_flush_ok = 0;
    uint32_t most = g_w47 & 0xFF, n = 0;
    for (uint32_t p = 16; p >= 2 && !n; p >>= 1)    // a power of two (QEMU takes at most 16)
        if (most >= p) n = p;
    kprintf("[ata] IDENTIFY: multiple up to %u sectors, %s, %s, flush cache %s, UDMA modes 0x%x\n",
            most, (g_w49 & (1u << 9)) ? "LBA" : "no LBA", (g_w49 & (1u << 8)) ? "DMA" : "no DMA",
            g_flush_ok ? "yes" : "no", g_w88 & 0xFF);

    uint32_t secs = g_sectors < 32 ? g_sectors : 32;
    uint8_t *ref = secs ? (uint8_t *)kmalloc(32 * 512) : 0, *got = secs ? (uint8_t *)kmalloc(32 * 512) : 0;
    g_io32_why = g_mult_why = "the self-test could not run";
    if (ref && got && ata_read_locked(0, secs, ref) == (int)secs) {
        g_io32 = 1;
        memset(got, 0xA5, secs * 512);
        if (ata_read_locked(0, secs, got) != (int)secs || memcmp(ref, got, secs * 512)) {
            g_io32 = 0;
            g_io32_why = "the self-test read other data 4 bytes at a time";
        }
        if (!n) g_mult_why = "the disk has no READ/WRITE MULTIPLE";
        else if (ata_set_mult(n) < 0) g_mult_why = "the disk refused SET MULTIPLE";
        else {
            g_mult = n;
            g_mult_set = 1;
            memset(got, 0x5A, secs * 512);
            if (ata_read_locked(0, secs, got) != (int)secs || memcmp(ref, got, secs * 512)) {
                g_mult = 0;
                g_mult_why = "the self-test read other data with READ MULTIPLE";
            }
        }
    }
    kfree(ref);
    kfree(got);
    char b[160];
    ata_mode(b, sizeof(b));
    kprintf("[ata] transfers: %s\n", b);
}

// how the disk is driven now, in one line
void ata_mode(char *out, int cap) {
    if (!g_present) { ksnprintf(out, cap, "no disk"); return; }
    int o = ksnprintf(out, cap, "PIO, ");
    if (g_io32) o += ksnprintf(out + o, cap - o, "4 bytes at a time, ");
    else o += ksnprintf(out + o, cap - o, "2 bytes at a time (%s), ", g_io32_why);
    if (g_mult) o += ksnprintf(out + o, cap - o, "%u sectors a request (READ/WRITE MULTIPLE), ", g_mult);
    else o += ksnprintf(out + o, cap - o, "1 sector a request (%s), ", g_mult_why);
    ksnprintf(out + o, cap - o, g_flush_ok ? "a flush after every write" : "no flush (the disk has no write cache)");
}

#ifdef SERVER_BUILD
// C:\system\disk.cfg, read once C: is up: "mult=off" and "io32=off" (a line
// each) turn a faster way off, for a disk that misbehaves with it. It can
// only turn things off.
void ata_apply_config(void) {
    char buf[128];
    if (!g_present) return;
    int64_t n = vfs_read_file("/system/disk.cfg", buf, sizeof(buf) - 1);
    if (n <= 0) return;
    buf[n] = 0;
    int mult_off = 0, io32_off = 0;
    for (char *p = buf; *p; ) {
        char *e = p;
        while (*e && *e != '\n') e++;
        long len = e - p;
        if (len > 0 && p[len - 1] == '\r') len--;
        if (len == 8 && !strncmp(p, "mult=off", 8)) mult_off = 1;
        if (len == 8 && !strncmp(p, "io32=off", 8)) io32_off = 1;
        p = *e ? e + 1 : e;
    }
    ata_lock();
    if (mult_off && g_mult) { g_mult = 0; g_mult_why = "mult=off in C:\\system\\disk.cfg"; }
    if (io32_off && g_io32) { g_io32 = 0; g_io32_why = "io32=off in C:\\system\\disk.cfg"; }
    ata_unlock();
    if (mult_off || io32_off) {
        char b[160];
        ata_mode(b, sizeof(b));
        kprintf("[ata] disk.cfg: transfers now: %s\n", b);
    }
}
#endif
