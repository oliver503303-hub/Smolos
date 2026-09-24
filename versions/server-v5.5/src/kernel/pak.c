// SmolOS — the app pack (v4.0).
//
// User programs ship in one archive, build/apps.pak (tools/mkpak.py):
//
//   header  "SMOLPAK1" u32 count u32 total_bytes u32 crc32(entries+blobs) u32 pad
//   entries count x { char name[32]; u32 offset; u32 size; u32 crc32; u32 pad }
//   blobs   16-byte aligned
//
// Where it lives: the MBR carries {u32 byte_offset, u32 bytes} at
// offsets 438/442 (scripts/write_mbr_part.py --pack, and Setup). On a
// disk the pack sits at LBA 18561, right after the SmolFS data area;
// on the installer CD it sits inside setup.img after the kernel, so
// its CD LBA is boot_lba_base + offset/2048. pak_load() reads it into
// a kernel buffer once at boot — from the IDE disk on a disk boot,
// through the ATAPI driver on a CD boot — and verifies the CRCs. The
// desktop and Setup both use that in-memory copy.

#include "kernel.h"

#define PAK_MAGIC       "SMOLPAK1"
#define PAK_MAX_BYTES   (8u << 20)
#define PAK_MAX_ENTRIES 128
#define MBR_PACK_OFF    438
#define MBR_PACK_LEN    442

typedef struct { char name[32]; uint32_t offset, size, crc, pad; } pak_entry_t;

static uint8_t     *g_pak;
static uint32_t     g_pak_bytes;
static uint32_t     g_count;
static const pak_entry_t *g_entries;

static uint32_t crc32_buf(const uint8_t *p, size_t n) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

static int pak_validate(void) {
    if (g_pak_bytes < 24 || memcmp(g_pak, PAK_MAGIC, 8) != 0) return -1;
    uint32_t count, total, crc;
    memcpy(&count, g_pak + 8, 4); memcpy(&total, g_pak + 12, 4); memcpy(&crc, g_pak + 16, 4);
    if (count == 0 || count > PAK_MAX_ENTRIES || total != g_pak_bytes) return -1;
    if (24 + (uint64_t)count * sizeof(pak_entry_t) > g_pak_bytes) return -1;
    if (crc32_buf(g_pak + 24, g_pak_bytes - 24) != crc) return -1;
    g_entries = (const pak_entry_t *)(g_pak + 24);
    g_count = count;
    for (uint32_t i = 0; i < count; i++) {
        const pak_entry_t *e = &g_entries[i];
        if ((uint64_t)e->offset + e->size > g_pak_bytes) return -1;
        if (crc32_buf(g_pak + e->offset, e->size) != e->crc) return -1;
    }
    return 0;
}

int pak_load(const boot_info_t *bi) {
    g_pak = 0; g_pak_bytes = 0; g_count = 0; g_entries = 0;
    // The MBR copy stage1 left at 0x7C00 carries the pack location.
    const uint8_t *mbr = (const uint8_t *)0x7C00;
    uint32_t off, len;
    memcpy(&off, mbr + MBR_PACK_OFF, 4);
    memcpy(&len, mbr + MBR_PACK_LEN, 4);
    if (len == 0) { kprintf("[pak] no app pack on the boot medium\n"); return -1; }
    if (len > PAK_MAX_BYTES) { kprintf("[pak] pack too large (%u bytes)\n", len); return -1; }

    int from_cd = bi && bi->boot_sector_size == 2048;
    uint32_t ss = from_cd ? 2048 : 512;
    if (off % ss) { kprintf("[pak] pack offset %u not sector aligned\n", off); return -1; }
    uint32_t sectors = (len + ss - 1) / ss;
    uint8_t *buf = (uint8_t *)kmalloc((uint64_t)sectors * ss);
    if (!buf) { kprintf("[pak] out of memory for %u bytes\n", len); return -1; }

    int ok = 0;
    if (from_cd) {
        uint32_t lba = bi->boot_lba_base + off / 2048;
        ok = atapi_present() && atapi_read(lba, sectors, buf) == 0;
        if (!ok) kprintf("[pak] ATAPI read of %u sectors at CD LBA %u failed\n", sectors, lba);
    } else {
        uint32_t lba = off / 512;
        ok = 1;
        for (uint32_t s = 0; s < sectors && ok; s += 128) {
            uint32_t n = sectors - s < 128 ? sectors - s : 128;
            if (ata_read_sectors(lba + s, n, buf + (uint64_t)s * 512) < 0) ok = 0;
        }
        if (!ok) kprintf("[pak] disk read of %u sectors at LBA %u failed\n", sectors, lba);
    }
    if (!ok) { kfree(buf); return -1; }
    g_pak = buf; g_pak_bytes = len;
    if (pak_validate() < 0) {
        kprintf("[pak] pack at offset %u is corrupt (bad magic/CRC)\n", off);
        kfree(buf); g_pak = 0; g_pak_bytes = 0;
        return -1;
    }
    kprintf("[pak] %u programs, %u KiB, from %s\n", g_count, len >> 10, from_cd ? "CD" : "disk");
    return 0;
}

int pak_find(const char *name, const uint8_t **data, uint32_t *size) {
    if (!g_pak || !name) return -1;
    for (uint32_t i = 0; i < g_count; i++) {
        if (strncmp(g_entries[i].name, name, 32) == 0) {
            *data = g_pak + g_entries[i].offset;
            *size = g_entries[i].size;
            return 0;
        }
    }
    return -1;
}

int pak_count(void) { return (int)g_count; }
const char *pak_name_at(int i) { return (i >= 0 && (uint32_t)i < g_count) ? g_entries[i].name : 0; }
const void *pak_image(uint32_t *bytes) { if (bytes) *bytes = g_pak_bytes; return g_pak; }
