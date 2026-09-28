// SmolOS — ATAPI (IDE CD-ROM) PIO reader, v4.0.
//
// Just enough to read 2048-byte sectors from the installer CD: the app
// pack lives on the CD and Setup / the desktop need it when booted from
// there. Probes both IDE channels for a device that answers IDENTIFY
// PACKET DEVICE (0xA1); reads use the PACKET command (0xA0) with a
// READ(12) CDB. PIO only, polling only, bounded by the PIT.
//
// The primary channel's hard disk driver (ata.c) owns ports
// 0x1F0..0x1F7; an ATAPI device on that channel would share them, so
// we take the same busy flag through ata_lock_external() when we talk
// to the primary channel.

#include "kernel.h"
#include "io.h"

typedef struct { uint16_t io, ctl; uint8_t drive; } atapi_dev_t;

static atapi_dev_t g_dev;
static int g_present;

static void atapi_delay(uint16_t ctl) { for (int i = 0; i < 4; i++) (void)inb(ctl); }

static int wait_status(uint16_t io, uint8_t want_set, uint8_t want_clear, uint32_t ms) {
    uint64_t deadline = pit_ticks() + (ms + 9) / 10 + 1;
    uint64_t iter = 0;
    for (;;) {
        uint8_t s = inb(io + 7);
        if (s == 0xFF) return -1;
        if (s & 0x01) return -1;                          // ERR
        if (!(s & 0x80) && (s & want_set) == want_set && !(s & want_clear)) return 0;
        if (pit_ticks() >= deadline || ++iter > 20000000ULL) return -1;
        if ((iter & 255) == 0) __asm__ __volatile__("pause");
    }
}

static int probe(uint16_t io, uint16_t ctl, uint8_t drive) {
    outb(io + 6, drive);                                  // 0xA0 master / 0xB0 slave
    atapi_delay(ctl);
    if (inb(io + 7) == 0xFF) return 0;
    // ATAPI signature after a soft reset: LBA1=0x14, LBA2=0xEB.
    outb(ctl, 0x04); atapi_delay(ctl); outb(ctl, 0x00); atapi_delay(ctl);
    uint64_t deadline = pit_ticks() + 50;
    while ((inb(io + 7) & 0x80) && pit_ticks() < deadline) __asm__ __volatile__("pause");
    outb(io + 6, drive);
    atapi_delay(ctl);
    if (inb(io + 4) != 0x14 || inb(io + 5) != 0xEB) return 0;
    // IDENTIFY PACKET DEVICE
    outb(io + 7, 0xA1);
    if (wait_status(io, 0x08, 0, 500) < 0) return 0;
    uint16_t id[256];
    for (int i = 0; i < 256; i++) id[i] = inw(io);
    char model[41];
    for (int i = 0; i < 20; i++) { model[i * 2] = (char)(id[27 + i] >> 8); model[i * 2 + 1] = (char)id[27 + i]; }
    model[40] = 0;
    int n = 40; while (n > 0 && model[n - 1] == ' ') model[--n] = 0;
    kprintf("[atapi] %s channel %s: '%s'\n", io == 0x1F0 ? "primary" : "secondary",
            drive == 0xA0 ? "master" : "slave", model);
    return 1;
}

void atapi_init(void) {
    g_present = 0;
    static const atapi_dev_t cands[4] = {
        { 0x170, 0x376, 0xA0 }, { 0x170, 0x376, 0xB0 },
        { 0x1F0, 0x3F6, 0xB0 }, { 0x1F0, 0x3F6, 0xA0 },
    };
    for (int i = 0; i < 4 && !g_present; i++) {
        if (cands[i].io == 0x1F0) ata_lock_external();
        if (probe(cands[i].io, cands[i].ctl, cands[i].drive)) { g_dev = cands[i]; g_present = 1; }
#ifdef SERVER_BUILD
        if (cands[i].io == 0x1F0) ata_reset_by_other();       // (the probe reset the hard disk too)
#endif
        if (cands[i].io == 0x1F0) ata_unlock_external();
    }
    if (!g_present) kprintf("[atapi] no CD-ROM drive found\n");
}

#ifdef SERVER_BUILD
// v5.7: a machine without IDE ports (q35) has its CD drive on the SATA
// adapter (srv_ahci.c): that one then, for the pack on the installer CD
int ahci_cd_present(void);
int ahci_cd_read(uint32_t lba, uint32_t count, void *buf);
int atapi_present(void) { return g_present || ahci_cd_present(); }
#else
int atapi_present(void) { return g_present; }
#endif

static int read_one(uint32_t lba, uint8_t *buf) {
    uint16_t io = g_dev.io, ctl = g_dev.ctl;
    outb(io + 6, g_dev.drive);
    atapi_delay(ctl);
    if (wait_status(io, 0, 0x08, 1000) < 0) return -1;   // not busy, no stale DRQ
    outb(io + 1, 0);                                      // PIO, no DMA
    outb(io + 4, 2048 & 0xFF);                            // byte count limit
    outb(io + 5, 2048 >> 8);
    outb(io + 7, 0xA0);                                   // PACKET
    if (wait_status(io, 0x08, 0, 1000) < 0) return -1;    // DRQ: send the CDB
    uint8_t cdb[12] = { 0xA8, 0, (uint8_t)(lba >> 24), (uint8_t)(lba >> 16), (uint8_t)(lba >> 8), (uint8_t)lba,
                        0, 0, 0, 1, 0, 0 };               // READ(12), one sector
    for (int i = 0; i < 12; i += 2) outw(io, (uint16_t)(cdb[i] | (cdb[i + 1] << 8)));
    if (wait_status(io, 0x08, 0, 3000) < 0) return -1;    // data ready
    uint32_t bytes = inb(io + 4) | ((uint32_t)inb(io + 5) << 8);
    if (bytes > 2048) bytes = 2048;
    uint16_t *w = (uint16_t *)buf;
    for (uint32_t i = 0; i < bytes / 2; i++) w[i] = inw(io);
    for (uint32_t i = bytes; i < 2048; i++) buf[i] = 0;
    // Wait for the command to complete (BSY and DRQ clear).
    if (wait_status(io, 0, 0x08, 1000) < 0) return -1;
    return 0;
}

int atapi_read(uint32_t lba, uint32_t count, void *buf) {
#ifdef SERVER_BUILD
    if (!g_present && buf) return ahci_cd_read(lba, count, buf);
#endif
    if (!g_present || !buf) return -1;
    uint8_t *p = (uint8_t *)buf;
    if (g_dev.io == 0x1F0) ata_lock_external();
    int r = 0;
    for (uint32_t i = 0; i < count && r == 0; i++)
        if (read_one(lba + i, p + (uint64_t)i * 2048) < 0) r = -1;
    if (g_dev.io == 0x1F0) ata_unlock_external();
    return r;
}
