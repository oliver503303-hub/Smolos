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
#include "io.h"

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
#define ATA_CMD_CACHE_FLUSH 0xE7
#define ATA_CMD_IDENTIFY   0xEC

static int g_present = 0;
static uint32_t g_sectors = 0;
static char g_model[41];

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

static int range_ok(uint32_t lba, uint32_t count) {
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

static int ata_read_locked(uint32_t lba, uint32_t count, void *buf) {
    uint64_t t0 = st_now();
    outb(ATA_PRI_DRIVE, 0xE0 | ((lba >> 24) & 0x0F));
    ata_io_wait();
    outb(ATA_PRI_SECCOUNT, (uint8_t)count);
    outb(ATA_PRI_LBA0,  (uint8_t)( lba        & 0xFF));
    outb(ATA_PRI_LBA1,  (uint8_t)((lba >> 8)  & 0xFF));
    outb(ATA_PRI_LBA2,  (uint8_t)((lba >> 16) & 0xFF));
    outb(ATA_PRI_CMD,   ATA_CMD_READ_PIO);

    uint16_t *out = (uint16_t *)buf;
    for (uint32_t s = 0; s < count; s++) {
        if (ata_poll_ready(1) < 0) return -1;
        for (int i = 0; i < 256; i++) out[s * 256 + i] = inw(ATA_PRI_DATA);
    }
    st_note(ATA_ST_READ, count, t0, st_now());
    return (int)count;
}

int ata_read_sectors(uint32_t lba, uint32_t count, void *buf) {
    if (!g_present || !buf || count == 0 || count > 255) return -1;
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

static int ata_write_locked(uint32_t lba, uint32_t count, const void *buf) {
    uint64_t t0 = st_now();
    outb(ATA_PRI_DRIVE, 0xE0 | ((lba >> 24) & 0x0F));
    ata_io_wait();
    outb(ATA_PRI_SECCOUNT, (uint8_t)count);
    outb(ATA_PRI_LBA0,  (uint8_t)( lba        & 0xFF));
    outb(ATA_PRI_LBA1,  (uint8_t)((lba >> 8)  & 0xFF));
    outb(ATA_PRI_LBA2,  (uint8_t)((lba >> 16) & 0xFF));
    outb(ATA_PRI_CMD,   ATA_CMD_WRITE_PIO);

    const uint16_t *in = (const uint16_t *)buf;
    for (uint32_t s = 0; s < count; s++) {
        if (ata_poll_ready(1) < 0) return -1;
        for (int i = 0; i < 256; i++) {
            outw(ATA_PRI_DATA, in[s * 256 + i]);
            // ATA spec: short pause between writes
            __asm__ __volatile__("nop");
        }
    }
    uint64_t t1 = st_now();
    st_note(ATA_ST_WRITE, count, t0, t1);
    outb(ATA_PRI_CMD, ATA_CMD_CACHE_FLUSH);
    if (ata_poll_ready(0) < 0) return -1;
    st_note(ATA_ST_FLUSH, 0, t1, st_now());
    return (int)count;
}

int ata_write_sectors(uint32_t lba, uint32_t count, const void *buf) {
    if (!g_present || !buf || count == 0 || count > 255) return -1;
    if (!range_ok(lba, count)) return -1;
    ata_lock();
    int r = ata_write_locked(lba, count, buf);
    if (r < 0) st_error();
    ata_unlock();
#ifndef PIHOLE_BUILD
    extern void sysstat_disk(int write, uint32_t sectors);
    if (r > 0) sysstat_disk(1, count);
#endif
    return r;
}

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
}
