// SmolOS Server — SATA disks and CD drives on AHCI controllers (v5.7).
//
// The owner, 2026-09-25: "make it bootable with sata, and be able to add
// different drives". Proxmox's SATA bus, and every disk of the q35 machine
// type, sit on an AHCI host bus adapter (Intel ICH9 in QEMU): a PCI device
// of class 01:06:01 whose registers are memory (BAR 5, "ABAR"). Each
// port holds one device: a disk (signature 0x101) or a CD drive (ATAPI,
// 0xEB140101). The BIOS reads the boot disk through the same adapter, so
// the machine starts from a SATA disk as from an IDE one; from here on
// the kernel reads it itself.
//
// Kept simple, like ata.c: one command at a time on a port (slot 0 of its
// command list), DMA through a buffer of the port's own (64 KiB, in the
// low zone: its physical address is its address), and the answer polled:
// a waiting caller lets the other tasks run between looks. 48-bit LBA
// (READ/WRITE DMA EXT); a write reaches the medium at FLUSH CACHE EXT, which
// the block layer sends when a write must be safe (srv_bdev.c).
//
// What the adapter reads from memory (the command list, the received-FIS
// area, the command table) is one zeroed frame a port. The BIOS used the
// adapter before us: the adapter is reset first, so nothing points into
// the BIOS's memory any more.
#include "kernel.h"
#include "io.h"
#include "srv_bdev.h"

// ---- generic host control
#define HBA_CAP    0x00
#define HBA_GHC    0x04
#define HBA_IS     0x08
#define HBA_PI     0x0C
#define HBA_VS     0x10
#define HBA_CAP2   0x24
#define HBA_BOHC   0x28
#define GHC_HR     (1u << 0)
#define GHC_IE     (1u << 1)
#define GHC_AE     (1u << 31)
#define CAP_SSS    (1u << 27)          // staggered spin-up
#define CAP2_BOH   (1u << 0)           // BIOS/OS handoff
#define BOHC_BOS   (1u << 0)
#define BOHC_OOS   (1u << 1)
#define BOHC_BB    (1u << 4)
// ---- a port's registers: 0x100 + port * 0x80
#define PX_CLB     0x00
#define PX_CLBU    0x04
#define PX_FB      0x08
#define PX_FBU     0x0C
#define PX_IS      0x10
#define PX_IE      0x14
#define PX_CMD     0x18
#define PX_TFD     0x20
#define PX_SIG     0x24
#define PX_SSTS    0x28
#define PX_SCTL    0x2C
#define PX_SERR    0x30
#define PX_CI      0x38
#define CMD_ST     (1u << 0)
#define CMD_SUD    (1u << 1)
#define CMD_POD    (1u << 2)
#define CMD_FRE    (1u << 4)
#define CMD_FR     (1u << 14)
#define CMD_CR     (1u << 15)
#define IS_TFES    (1u << 30)
#define IS_ERRORS  0x7D800010u         // task file, host bus, interface and overflow errors
#define TFD_ERR    0x01
#define TFD_DRQ    0x08
#define TFD_BSY    0x80
#define SIG_ATA    0x00000101u
#define SIG_ATAPI  0xEB140101u
// ---- ATA commands
#define C_READ_DMA      0xC8
#define C_WRITE_DMA     0xCA
#define C_READ_DMA_EXT  0x25
#define C_WRITE_DMA_EXT 0x35
#define C_FLUSH         0xE7
#define C_FLUSH_EXT     0xEA
#define C_IDENTIFY      0xEC
#define C_PACKET        0xA0
#define C_IDENTIFY_PKT  0xA1

#define BOUNCE    (64 * 1024)
#define MAX_PORTS 12

typedef struct __attribute__((packed)) {
    uint16_t flags;                    // CFL (dwords of the command FIS), A (ATAPI, 5), W (write, 6)
    uint16_t prdtl;                    // entries in the table's region list
    volatile uint32_t prdbc;           // bytes moved (the adapter writes it)
    uint32_t ctba, ctbau;              // the command table
    uint32_t rsv[4];
} cmd_hdr_t;
typedef struct __attribute__((packed)) {
    uint32_t dba, dbau, rsv, dbc;      // dbc: bytes - 1
} prd_t;
typedef struct __attribute__((packed)) {
    uint8_t cfis[64];                  // the command FIS
    uint8_t acmd[16];                  // an ATAPI command (the CDB)
    uint8_t rsv[48];
    prd_t   prd[1];
} cmd_tbl_t;
_Static_assert(sizeof(cmd_hdr_t) == 32, "an AHCI command header is 32 bytes");
_Static_assert(sizeof(cmd_tbl_t) == 144, "command table: 128 bytes + one region");

typedef struct {
    volatile uint8_t *abar;
    int      hba, port;
    int      atapi, lba48, flush_ok;
    uint8_t *mem;                      // one frame: command list (0), FIS area (1024), table (1280)
    uint8_t *bounce;
    dlock_t  lock;
    ata_stats_t st;
    int      warned;
    bdev_t   dev;
} aport_t;

static aport_t *g_port[MAX_PORTS];
static int g_nport, g_ndisk, g_ncd;
static aport_t *g_cd;                  // the first CD drive (the installer's)

static inline uint32_t rd(volatile uint8_t *b, uint32_t off) { return *(volatile uint32_t *)(b + off); }
static inline void wr(volatile uint8_t *b, uint32_t off, uint32_t v) { *(volatile uint32_t *)(b + off) = v; }
static inline uint32_t prd(aport_t *p, uint32_t r) { return rd(p->abar, 0x100 + (uint32_t)p->port * 0x80 + r); }
static inline void pwr(aport_t *p, uint32_t r, uint32_t v) { wr(p->abar, 0x100 + (uint32_t)p->port * 0x80 + r, v); }
static inline uint64_t tsc(void) {
    uint32_t lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static void pci_cfg_write32(const pci_dev_t *d, uint8_t off, uint32_t v) {
    outl(0xCF8, 0x80000000u | ((uint32_t)d->bus << 16) | ((uint32_t)d->slot << 11) | ((uint32_t)d->fn << 8) | off);
    outl(0xCFC, v);
}

// wait up to ms for (reg & mask) == want; the boot code spins, a task lets
// the others run between looks
static int wait_reg(aport_t *p, uint32_t reg, uint32_t mask, uint32_t want, uint32_t ms) {
    uint64_t deadline = pit_ticks() + ms / 10 + 2;
    for (uint32_t n = 0; ; n++) {
        if ((prd(p, reg) & mask) == want) return 0;
        if (pit_ticks() >= deadline) return -1;
        if (sched_running() && (n & 63) == 63) sched_yield();
        else __asm__ __volatile__("pause");
    }
}

// ---------------------------------------------------------------- ports
static int port_stop(aport_t *p) {
    pwr(p, PX_CMD, prd(p, PX_CMD) & ~CMD_ST);
    if (wait_reg(p, PX_CMD, CMD_CR, 0, 500) < 0) return -1;
    pwr(p, PX_CMD, prd(p, PX_CMD) & ~CMD_FRE);
    return wait_reg(p, PX_CMD, CMD_FR, 0, 500);
}
static int port_start(aport_t *p) {
    uint64_t pa = (uint64_t)(uintptr_t)p->mem;           // (low zone: identity mapped)
    pwr(p, PX_CLB, (uint32_t)pa); pwr(p, PX_CLBU, (uint32_t)(pa >> 32));
    pwr(p, PX_FB, (uint32_t)(pa + 1024)); pwr(p, PX_FBU, (uint32_t)((pa + 1024) >> 32));
    pwr(p, PX_SERR, 0xFFFFFFFFu);
    pwr(p, PX_IS, 0xFFFFFFFFu);
    pwr(p, PX_IE, 0);                                     // answers are polled
    pwr(p, PX_CMD, prd(p, PX_CMD) | CMD_FRE);
    if (wait_reg(p, PX_TFD, TFD_BSY | TFD_DRQ, 0, 3000) < 0) return -1;
    pwr(p, PX_CMD, prd(p, PX_CMD) | CMD_ST);
    return 0;
}
// after an error or a timeout: the port stopped, its errors cleared, the
// link reset if the device still looks busy, and started again
static int port_recover(aport_t *p) {
    port_stop(p);
    pwr(p, PX_SERR, 0xFFFFFFFFu);
    pwr(p, PX_IS, 0xFFFFFFFFu);
    if (prd(p, PX_TFD) & (TFD_BSY | TFD_DRQ)) {
        pwr(p, PX_SCTL, (prd(p, PX_SCTL) & ~0xFu) | 1);  // COMRESET
        uint64_t until = pit_ticks() + 2;
        while (pit_ticks() < until) __asm__ __volatile__("pause");
        pwr(p, PX_SCTL, prd(p, PX_SCTL) & ~0xFu);
        wait_reg(p, PX_SSTS, 0xF, 3, 1000);
        pwr(p, PX_SERR, 0xFFFFFFFFu);
    }
    return port_start(p);
}

// one command in slot 0. bytes: what moves through the bounce buffer
// (write: to the device). fis: the 20-byte command FIS; cdb: an ATAPI
// command or 0.
static int issue(aport_t *p, const uint8_t fis[20], const uint8_t *cdb, uint32_t bytes, int write, uint32_t ms) {
    cmd_hdr_t *h = (cmd_hdr_t *)p->mem;
    cmd_tbl_t *t = (cmd_tbl_t *)(p->mem + 1280);
    memset(t, 0, sizeof(*t));
    memcpy(t->cfis, fis, 20);
    if (cdb) memcpy(t->acmd, cdb, 12);
    uint64_t bpa = (uint64_t)(uintptr_t)p->bounce;
    if (bytes) { t->prd[0].dba = (uint32_t)bpa; t->prd[0].dbau = (uint32_t)(bpa >> 32); t->prd[0].dbc = bytes - 1; }
    h->flags = (uint16_t)(5 | (cdb ? 1u << 5 : 0) | (write ? 1u << 6 : 0));
    h->prdtl = bytes ? 1 : 0;
    h->prdbc = 0;
    uint64_t tpa = (uint64_t)(uintptr_t)t;
    h->ctba = (uint32_t)tpa; h->ctbau = (uint32_t)(tpa >> 32);
    if (wait_reg(p, PX_TFD, TFD_BSY | TFD_DRQ, 0, 1000) < 0 && port_recover(p) < 0) return -1;
    pwr(p, PX_IS, 0xFFFFFFFFu);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);             // the table in memory before the adapter looks
    pwr(p, PX_CI, 1);
    uint64_t deadline = pit_ticks() + ms / 10 + 2;
    for (uint32_t n = 0; ; n++) {
        uint32_t is = prd(p, PX_IS);
        if (is & IS_ERRORS) break;
        if (!(prd(p, PX_CI) & 1)) {
            if (prd(p, PX_TFD) & TFD_ERR) break;
            return 0;
        }
        if (pit_ticks() >= deadline) break;
        if (sched_running() && (n & 63) == 63) sched_yield();
        else __asm__ __volatile__("pause");
    }
    // failed or timed out: say it once a port, and put the port right
    if (p->warned++ < 5)
        kprintf("[sata] %s: command %02x failed (status %02x, error %02x, interrupt status %08x)\n", p->dev.name,
                fis[2], prd(p, PX_TFD) & 0xFF, (prd(p, PX_TFD) >> 8) & 0xFF, prd(p, PX_IS));
    port_recover(p);
    return -1;
}

static void fis_lba(uint8_t f[20], uint8_t cmd, uint64_t lba, uint32_t count, int lba48) {
    memset(f, 0, 20);
    f[0] = 0x27;                                          // host to device
    f[1] = 0x80;                                          // a command
    f[2] = cmd;
    f[4] = (uint8_t)lba; f[5] = (uint8_t)(lba >> 8); f[6] = (uint8_t)(lba >> 16);
    f[7] = lba48 ? 0x40 : (uint8_t)(0x40 | ((lba >> 24) & 0x0F));
    if (lba48) { f[8] = (uint8_t)(lba >> 24); f[9] = (uint8_t)(lba >> 32); f[10] = (uint8_t)(lba >> 40); }
    f[12] = (uint8_t)count; f[13] = lba48 ? (uint8_t)(count >> 8) : 0;
}

static void note(aport_t *p, int kind, uint32_t sectors, uint64_t t0) {
    p->st.cmds[kind]++;
    p->st.sectors[kind] += sectors;
    p->st.tsc[kind] += tsc() - t0;
    if (kind != ATA_ST_FLUSH) {
        int b = 0;
        while (b < ATA_ST_SIZES - 1 && sectors >= (2u << b)) b++;
        p->st.sizes[kind][b]++;
    }
}

// ---------------------------------------------------------------- the block layer's calls
static int sata_rw(bdev_t *d, uint64_t lba, uint32_t n, void *buf, int write) {
    aport_t *p = (aport_t *)d->drv;
    if (!n || n > d->max_sectors || lba + n > d->sectors) return -1;
    if (!p->lba48 && lba + n > (1u << 28)) return -1;
    dlock_take(&p->lock, &p->st);
    uint64_t t0 = tsc();
    uint8_t f[20];
    fis_lba(f, write ? (p->lba48 ? C_WRITE_DMA_EXT : C_WRITE_DMA) : (p->lba48 ? C_READ_DMA_EXT : C_READ_DMA), lba, n, p->lba48);
    if (write) memcpy(p->bounce, buf, (uint64_t)n * 512);
    int r = issue(p, f, 0, n * 512, write, 10000);
    if (r == 0 && !write) memcpy(buf, p->bounce, (uint64_t)n * 512);
    if (r == 0) note(p, write ? ATA_ST_WRITE : ATA_ST_READ, n, t0);
    else p->st.errors++;
    dlock_give(&p->lock);
    extern void sysstat_disk(int write, uint32_t sectors);
    if (r == 0) sysstat_disk(write, n);
    return r == 0 ? (int)n : -1;
}
static int sata_read(bdev_t *d, uint64_t lba, uint32_t n, void *buf) { return sata_rw(d, lba, n, buf, 0); }
static int sata_write(bdev_t *d, uint64_t lba, uint32_t n, const void *buf) { return sata_rw(d, lba, n, (void *)buf, 1); }
static int sata_flush(bdev_t *d) {
    aport_t *p = (aport_t *)d->drv;
    if (!p->flush_ok) return 0;                          // (IDENTIFY: no write cache to flush)
    dlock_take(&p->lock, &p->st);
    uint64_t t0 = tsc();
    uint8_t f[20];
    fis_lba(f, p->lba48 ? C_FLUSH_EXT : C_FLUSH, 0, 0, 0);
    f[7] = 0;
    int r = issue(p, f, 0, 0, 0, 30000);                  // (the ATA standard gives a flush up to 30 s)
    if (r == 0) note(p, ATA_ST_FLUSH, 0, t0); else p->st.errors++;
    dlock_give(&p->lock);
    return r;
}
static const bdev_ops_t g_sata_ops = { sata_read, sata_write, sata_flush };

// a CD: 2048-byte sectors, READ(12) through the ATAPI PACKET command
static int cd_read(bdev_t *d, uint64_t lba, uint32_t n, void *buf) {
    aport_t *p = (aport_t *)d->drv;
    if (!n || n > d->max_sectors || lba > 0xFFFFFFFFull) return -1;
    dlock_take(&p->lock, &p->st);
    uint64_t t0 = tsc();
    uint8_t f[20] = { 0x27, 0x80, C_PACKET, 1 };          // features bit 0: the data moves by DMA
    f[5] = (uint8_t)((n * 2048) >> 0); f[6] = (uint8_t)((n * 2048) >> 8);   // (byte count limit)
    uint8_t cdb[12] = { 0xA8, 0, (uint8_t)(lba >> 24), (uint8_t)(lba >> 16), (uint8_t)(lba >> 8), (uint8_t)lba,
                        (uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n, 0, 0 };
    int r = issue(p, f, cdb, n * 2048, 0, 20000);
    if (r == 0) { memcpy(buf, p->bounce, (uint64_t)n * 2048); note(p, ATA_ST_READ, n * 4, t0); }
    else p->st.errors++;
    dlock_give(&p->lock);
    return r == 0 ? (int)n : -1;
}
static int cd_write(bdev_t *d, uint64_t lba, uint32_t n, const void *buf) { (void)d; (void)lba; (void)n; (void)buf; return -1; }
static int cd_flush(bdev_t *d) { (void)d; return 0; }
static const bdev_ops_t g_cd_ops = { cd_read, cd_write, cd_flush };

int ahci_cd_present(void) { return g_cd != 0; }
int ahci_cd_read(uint32_t lba, uint32_t count, void *buf) {
    return g_cd && bdev_read(&g_cd->dev, lba, count, buf) == (int)count ? 0 : -1;
}

void ahci_mode(bdev_t *d, char *out, int cap) {
    aport_t *p = d ? (aport_t *)d->drv : 0;
    if (!p) { ksnprintf(out, cap, "no disk"); return; }
    ksnprintf(out, cap, "SATA (AHCI %d, port %d): DMA, %u sectors a command, %s LBA, %s", p->hba, p->port,
              d->max_sectors, p->lba48 ? "48-bit" : "28-bit", p->flush_ok ? "the write cache flushed on request" : "no write cache");
}

// ---------------------------------------------------------------- finding them
static void ident_string(const uint16_t *id, int word, int words, char *out) {
    for (int i = 0; i < words; i++) { out[i * 2] = (char)(id[word + i] >> 8); out[i * 2 + 1] = (char)id[word + i]; }
    int n = words * 2;
    out[n] = 0;
    while (n > 0 && out[n - 1] == ' ') out[--n] = 0;
    int s = 0;
    while (out[s] == ' ') s++;
    if (s) memmove(out, out + s, (size_t)(n - s + 1));
}

static void port_probe(volatile uint8_t *abar, int hba, int port) {
    aport_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.abar = abar; tmp.port = port; tmp.hba = hba;
    if ((prd(&tmp, PX_SSTS) & 0xF) != 3) return;          // no device, or no link
    if (g_nport >= MAX_PORTS) return;
    aport_t *p = (aport_t *)kmalloc(sizeof(aport_t));
    uint64_t mem = pmm_alloc_frame();                     // zeroed, low zone
    uint64_t bounce = pmm_alloc_contig(BOUNCE / 4096);
    if (!p || !mem || !bounce) {
        kprintf("[sata] no memory for adapter %d port %d\n", hba, port);
        if (p) kfree(p);
        if (mem) pmm_free_frame(mem);
        if (bounce) pmm_free_contig(bounce, BOUNCE / 4096);
        return;
    }
    memset(p, 0, sizeof(*p));
    p->abar = abar; p->hba = hba; p->port = port;
    p->mem = (uint8_t *)(uintptr_t)mem;
    p->bounce = (uint8_t *)(uintptr_t)bounce;
    // the device's signature comes with its first FIS, which the port takes
    // only while its FIS area is on: start the port first, then look
    if (port_stop(p) < 0 || port_start(p) < 0) {
        kprintf("[sata] adapter %d port %d does not start\n", hba, port);
        goto fail;
    }
    uint32_t sig;
    uint64_t until = pit_ticks() + 300;                  // (a disk spinning up: up to 3 s)
    while ((sig = prd(p, PX_SIG)) == 0xFFFFFFFFu && pit_ticks() < until) __asm__ __volatile__("pause");
    if (sig != SIG_ATA && sig != SIG_ATAPI) {
        kprintf("[sata] adapter %d port %d: a device we do not drive (signature %08x)\n", hba, port, sig);
        goto fail;
    }
    p->atapi = sig == SIG_ATAPI;
    // IDENTIFY (PACKET) DEVICE into the bounce buffer
    uint8_t f[20] = { 0x27, 0x80, (uint8_t)(p->atapi ? C_IDENTIFY_PKT : C_IDENTIFY) };
    if (issue(p, f, 0, 512, 0, 5000) < 0) { kprintf("[sata] adapter %d port %d: IDENTIFY failed\n", hba, port); goto fail; }
    const uint16_t *id = (const uint16_t *)p->bounce;
    bdev_t *d = &p->dev;
    ident_string(id, 27, 20, d->model);
    ident_string(id, 10, 10, d->serial);
    strncpy(d->bus, "SATA", sizeof(d->bus) - 1);
    ksnprintf(d->where, sizeof(d->where), "port %d", port);
    d->drv = p;
    if (p->atapi) {
        ksnprintf(d->name, sizeof(d->name), "cd%d", g_ncd++);
        d->kind = BDEV_CD;
        d->sector_size = 2048;
        d->max_sectors = BOUNCE / 2048;
        d->ops = &g_cd_ops;
        // the medium's size: READ CAPACITY (a drive without a CD in it: 0)
        uint8_t cf[20] = { 0x27, 0x80, C_PACKET, 1, 0, 8, 0 };
        uint8_t cdb[12] = { 0x25 };
        if (issue(p, cf, cdb, 8, 0, 5000) == 0) {
            const uint8_t *c = p->bounce;
            uint32_t last = ((uint32_t)c[0] << 24) | ((uint32_t)c[1] << 16) | ((uint32_t)c[2] << 8) | c[3];
            d->sectors = (uint64_t)last + 1;
        } else {
            d->sectors = 0xFFFFFFFFull;                   // (no answer: bound the reads by the command only)
        }
        if (!g_cd) g_cd = p;
    } else {
        // word 83 (valid when its top bits are 01): bit 10 48-bit LBA,
        // bits 12/13 FLUSH CACHE (EXT); a disk that says it has no flush
        // has no write cache to flush
        int w83 = (id[83] & 0xC000) == 0x4000;
        p->lba48 = w83 && (id[83] & (1u << 10));
        p->flush_ok = !w83 || (id[83] & (3u << 12));
        uint64_t n48 = (uint64_t)id[100] | ((uint64_t)id[101] << 16) | ((uint64_t)id[102] << 32) | ((uint64_t)id[103] << 48);
        uint64_t n28 = (uint32_t)id[60] | ((uint32_t)id[61] << 16);
        d->sectors = p->lba48 && n48 ? n48 : n28;
        ksnprintf(d->name, sizeof(d->name), "sata%d", g_ndisk++);
        d->kind = BDEV_DISK;
        d->sector_size = 512;
        d->max_sectors = BOUNCE / 512;
        d->ops = &g_sata_ops;
        if (!d->sectors) { kprintf("[sata] adapter %d port %d: the disk reports no size\n", hba, port); goto fail; }
    }
    d->st = &p->st;
    g_port[g_nport++] = p;
    bdev_register(d);
    return;
fail:
    port_stop(p);                                         // (the adapter must not use this memory any more)
    pmm_free_frame(mem);
    pmm_free_contig(bounce, BOUNCE / 4096);
    kfree(p);
}

static void hba_init(const pci_dev_t *pd, int hba) {
    uint32_t bar = pci_read32(pd->bus, pd->slot, pd->fn, 0x24);
    uint64_t pa = bar & ~0xFu;
    if (bar & 1) { kprintf("[sata] adapter %d: BAR 5 is not memory\n", hba); return; }
    if ((bar & 6) == 4) pa |= (uint64_t)pci_read32(pd->bus, pd->slot, pd->fn, 0x28) << 32;
    if (!pa || pa >= 0x100000000ull || pa < 0xC0000000ull) {
        // the kernel maps 3..4 GiB for devices (vmm.c); an adapter placed
        // elsewhere would need its own mapping: not done yet
        kprintf("[sata] adapter %d: its registers at %lx are outside 3-4 GiB: not used\n", hba, (unsigned long)pa);
        return;
    }
    // memory space and bus mastering on (the adapter reads our tables)
    uint32_t cmd = pci_read32(pd->bus, pd->slot, pd->fn, 0x04);
    pci_cfg_write32(pd, 0x04, (cmd & 0xFFFFu) | (1u << 1) | (1u << 2));
    volatile uint8_t *abar = (volatile uint8_t *)(uintptr_t)pa;
    // the BIOS gives the adapter up (if it says it may own it)
    if (rd(abar, HBA_CAP2) & CAP2_BOH) {
        wr(abar, HBA_BOHC, rd(abar, HBA_BOHC) | BOHC_OOS);
        uint64_t until = pit_ticks() + 30;
        while ((rd(abar, HBA_BOHC) & (BOHC_BOS | BOHC_BB)) && pit_ticks() < until) __asm__ __volatile__("pause");
    }
    // reset: every port stops, nothing points into the BIOS's memory
    wr(abar, HBA_GHC, rd(abar, HBA_GHC) | GHC_AE);
    wr(abar, HBA_GHC, rd(abar, HBA_GHC) | GHC_HR);
    uint64_t until = pit_ticks() + 100;
    while ((rd(abar, HBA_GHC) & GHC_HR) && pit_ticks() < until) __asm__ __volatile__("pause");
    if (rd(abar, HBA_GHC) & GHC_HR) { kprintf("[sata] adapter %d does not come out of its reset\n", hba); return; }
    wr(abar, HBA_GHC, (rd(abar, HBA_GHC) | GHC_AE) & ~GHC_IE);   // AHCI mode, no interrupts: polled
    uint32_t cap = rd(abar, HBA_CAP), pi = rd(abar, HBA_PI), vs = rd(abar, HBA_VS);
    kprintf("[sata] adapter %d at %02x:%02x.%x: AHCI %u.%u, %u ports (in use: %08x)\n", hba, pd->bus, pd->slot, pd->fn,
            vs >> 16, (vs >> 8) & 0xFF, (cap & 0x1F) + 1, pi);
    // spin the ports up, then wait (1 s at most, for all of them at once)
    // until each has either no device (DET 0) or a link (DET 3)
    for (int port = 0; port < 32; port++)
        if ((pi & (1u << port)) && (cap & CAP_SSS)) *(volatile uint32_t *)(abar + 0x100 + port * 0x80 + PX_CMD) |= CMD_SUD | CMD_POD;
    uint64_t t = pit_ticks() + 100;
    for (;;) {
        int settling = 0;
        for (int port = 0; port < 32; port++)
            if ((pi & (1u << port)) && (*(volatile uint32_t *)(abar + 0x100 + port * 0x80 + PX_SSTS) & 0xF) == 1) settling = 1;
        if (!settling || pit_ticks() >= t) break;
        __asm__ __volatile__("pause");
    }
    for (int port = 0; port < 32; port++)
        if (pi & (1u << port)) port_probe(abar, hba, port);
}

void ahci_init(void) {
    int hba = 0;
    for (int i = 0; i < pci_count(); i++) {
        const pci_dev_t *d = pci_at(i);
        if (d && d->class_ == 0x01 && d->subclass == 0x06 && d->prog_if == 0x01) hba_init(d, hba++);
    }
    if (!hba) kprintf("[sata] no AHCI adapter\n");
}
