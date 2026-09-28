// SmolOS Server — block devices (v5.7).
//
// Every disk the server can use, on any bus (IDE through ata.c, SATA
// through srv_ahci.c), behind one small interface, and the system disk:
// the one the machine started from (its boot code, kernel and app pack,
// and C: as its first partition). Code that means "the disk" calls the
// sysdisk_* functions (kernel.h); the volume layer and Storage Manager use
// the table of devices.
//
// Like all disk code, a device's commands run on core 0 (the kernel's
// core; a system call or a VM's disk request moves there first).
#ifndef SMOLOS_SRV_BDEV_H
#define SMOLOS_SRV_BDEV_H
#include <stdint.h>
#include "kernel.h"

#define BDEV_MAX 16
enum { BDEV_DISK = 0, BDEV_CD = 1 };

typedef struct bdev bdev_t;
typedef struct {
    // n sectors (sector_size bytes each) at lba: n, or -1; n <= max_sectors
    int (*read)(bdev_t *d, uint64_t lba, uint32_t n, void *buf);
    int (*write)(bdev_t *d, uint64_t lba, uint32_t n, const void *buf);   // no flush
    int (*flush)(bdev_t *d);                                              // 0, or -1
} bdev_ops_t;

// A device's lock: one command at a time, callers served in turn (the
// algorithm of ata.c's lock, for the devices after it).
#define DLOCK_LINE 16
typedef struct {
    volatile int busy;
    task_t *owner;
    int owner_id;
    int waiting;
    struct { task_t *t; int id; } line[DLOCK_LINE];
} dlock_t;
void dlock_take(dlock_t *l, ata_stats_t *st);   // st: counts a caller that had to wait (may be 0)
void dlock_give(dlock_t *l);

struct bdev {
    char     name[8];           // "ide0", "sata0", ... (the Terminal's and Storage Manager's name)
    char     bus[8];            // "IDE", "SATA"
    char     where[24];         // on its bus: "primary master", "port 2"
    char     model[41];
    char     serial[21];
    int      kind;              // BDEV_DISK or BDEV_CD
    uint32_t sector_size;       // 512, or 2048 for a CD
    uint64_t sectors;
    uint32_t max_sectors;       // most sectors one command carries
    const bdev_ops_t *ops;
    void    *drv;               // the driver's own state
    int      id;                // its place in the table
    ata_stats_t *st;            // the driver's counters (`disk stats`), or 0
};

int     bdev_register(bdev_t *d);           // a driver found a device: its id, or -1 (table full)
int     bdev_count(void);
bdev_t *bdev_at(int i);
bdev_t *bdev_named(const char *name);
bdev_t *bdev_system(void);                  // the system disk (0: none, e.g. a CD boot on a machine without disks)
void    bdev_pick_system(const boot_info_t *bi);   // after the drivers found their devices, before pak_load
void    bdev_set_system(bdev_t *d);         // Setup installed onto this disk

// Split into commands, bounded by the device (these are what the rest of
// the kernel uses): count, or -1. Writes the cache did not make, make the
// disk cache forget those sectors (srv_bcache.c).
int     bdev_read(bdev_t *d, uint64_t lba, uint32_t n, void *buf);
int     bdev_write(bdev_t *d, uint64_t lba, uint32_t n, const void *buf, int flush);
int     bdev_write_keep(bdev_t *d, uint64_t lba, uint32_t n, const void *buf, int flush);   // the cache's own writes
int     bdev_flush(bdev_t *d);
int     bdev_flush_all(void);               // every disk (shutdown)

// the SATA driver (srv_ahci.c)
void    ahci_init(void);
int     ahci_cd_present(void);              // a CD drive on an AHCI controller (q35 machines: no IDE ports)
int     ahci_cd_read(uint32_t lba, uint32_t count, void *buf);   // 2048-byte sectors: 0, or -1
void    ahci_mode(bdev_t *d, char *out, int cap);

#endif
