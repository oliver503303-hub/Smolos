// SmolOS — the app pack (v4.0).
//
// User programs ship in one archive, build/apps.pak (tools/mkpak.py):
//
//   header  "SMOLPAK1" u32 count u32 total_bytes u32 crc32(entries+blobs) u32 pad
//   entries count x { char name[32]; u32 offset; u32 size; u32 crc32; u32 pad }
//   blobs   16-byte aligned
//
// The Server Edition's pack (mkpak.py --lz4) holds a program compressed
// when that makes it smaller: its pad is then the program's size, and its
// blob a u32 CRC-32 of the program and the program as one LZ4 block
// (unpacked by pak_share). crc32 is over the blob as stored; pad 0: the
// blob is the program.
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
            if (sysdisk_read_sectors(lba + s, n, buf + (uint64_t)s * 512) < 0) ok = 0;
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

#ifdef SERVER_BUILD
#include "srv_lz4.h"
// ----------------------------------------------------------------------
// v5.6 Phase 6 (Server Edition): shared code. pak_share (kernel.c, once
// Setup is past) copies every program to a page boundary of its own in one
// run of frames that is never freed and never written again. A running
// program's code and constants are then these very pages, mapped read-only
// into every copy of it (srv_mm.c), instead of a copy each. The pack's
// first copy is freed, unless this is a CD boot (Setup writes the pack
// out from it: pak_image).
//
// A program stored compressed is unpacked into its pages (srv_lz4.c) and
// must come out as its entry says: pad bytes with the CRC-32 kept in front
// of its block. One that does not is left out (pak_find does not find it)
// and the others run. The kept entries give each program's size and CRC
// as it runs (pak_find, `mem verify`). With no run that long free, each
// program is unpacked (or copied) into memory of its own, not shared.
// ----------------------------------------------------------------------
static uint64_t     g_share_pa;                     // the run (0: not shared)
static uint64_t     g_share_pages;
static uint32_t     g_share_off[PAK_MAX_ENTRIES];   // each program's place in it
static pak_entry_t  g_share_ent[PAK_MAX_ENTRIES];   // (the entries, kept: the first copy goes)
static const uint8_t *g_prog[PAK_MAX_ENTRIES];      // each program as it runs (0: left out)
static int          g_shared;                       // pak_share has run: g_prog holds the programs

// a program's size as it runs
static uint32_t run_size(const pak_entry_t *e) { return e->pad ? e->pad : e->size; }

// a program into dst (run_size bytes) from e, the kept copy of its entry:
// 0 when it is the program the pack holds; e then gives its size and
// CRC-32 as it runs
static int unpack(pak_entry_t *e, uint8_t *dst) {
    const uint8_t *src = g_pak + e->offset;
    uint32_t crc;
    if (!e->pad) { memcpy(dst, src, e->size); return 0; }
    if (e->size < 4) return -1;
    memcpy(&crc, src, 4);
    if (lz4_unpack(src + 4, e->size - 4, dst, e->pad) != (int64_t)e->pad || crc32_buf(dst, e->pad) != crc) return -1;
    e->size = e->pad;
    e->crc = crc;
    e->pad = 0;
    return 0;
}

int pak_share(int keep_first_copy) {
    if (!g_pak || g_shared) return -1;
    uint64_t pages = 0, packed_bytes = 0;
    uint32_t packed = 0, left_out = 0;
    for (uint32_t i = 0; i < g_count; i++)
        if (run_size(&g_entries[i]) <= PAK_MAX_BYTES) pages += (run_size(&g_entries[i]) + 4095) / 4096;
#ifndef PAK_TEST_NO_RUN
    uint64_t pa = pmm_alloc_contig_user(pages);     // (zeroed: the ends of the last pages stay zero)
#else
    uint64_t pa = 0;                                // (a test build, KDEFS: as if no run that long were free)
#endif
    if (!pa)
        kprintf("[pak] no room for shared code (%lu KiB in one run): each program gets its own copy\n",
                (unsigned long)(pages * 4));
    uint64_t off = 0;
    for (uint32_t i = 0; i < g_count; i++) {
        uint32_t n = run_size(&g_entries[i]);
        uint8_t *dst = 0;
        if (n <= PAK_MAX_BYTES) dst = pa ? (uint8_t *)pmm_p2v(pa + off) : (uint8_t *)kmalloc(n ? n : 1);
        g_share_ent[i] = g_entries[i];
        g_share_ent[i].name[31] = 0;                // (a name ends inside its field: the log prints it)
        g_share_off[i] = (uint32_t)off;
        if (dst && unpack(&g_share_ent[i], dst) == 0) {
            g_prog[i] = dst;
            if (g_entries[i].pad) { packed++; packed_bytes += g_entries[i].size; }
        } else {
            kprintf(n <= PAK_MAX_BYTES && !dst ? "[pak] no memory for '%s': left out\n"
                    : "[pak] '%s' is corrupt (it does not unpack as the pack says): left out\n", g_share_ent[i].name);
            if (dst && !pa) kfree(dst);
            left_out++;
        }
        if (n <= PAK_MAX_BYTES) off += (uint64_t)(n + 4095) / 4096 * 4096;
    }
    g_entries = g_share_ent;
    g_share_pa = pa;
    g_share_pages = pa ? pages : 0;
    g_shared = 1;
    if (!keep_first_copy) { kfree(g_pak); g_pak = 0; }
    char lz[64] = "";
    if (packed) ksnprintf(lz, sizeof(lz), ", %u of them unpacked from %lu KiB (LZ4)", packed, (unsigned long)(packed_bytes >> 10));
    if (pa)
        kprintf("[pak] shared code: %u programs on page boundaries, %lu KiB%s%s\n", g_count - left_out, (unsigned long)(pages * 4),
                lz, keep_first_copy ? " (the pack stays too: a CD boot)" : "");
    else
        kprintf("[pak] %u programs in memory of their own%s\n", g_count - left_out, lz);
    return pa ? 0 : -1;
}

// where the bytes pak_find gave are in the shared run (page-aligned), 0 if not there
uint64_t pak_shared_pa(const uint8_t *data) {
    if (!g_share_pa || !data) return 0;
    for (uint32_t i = 0; i < g_count; i++)
        if (data == (const uint8_t *)pmm_p2v(g_share_pa + g_share_off[i])) return g_share_pa + g_share_off[i];
    return 0;
}

// `mem verify`: every shared program still as the pack said (its CRC,
// unpacked). How many are not; -1: no shared code.
int pak_verify(void) {
    if (!g_share_pa) return -1;
    int bad = 0;
    for (uint32_t i = 0; i < g_count; i++)
        if (g_prog[i] && crc32_buf(g_prog[i], g_entries[i].size) != g_entries[i].crc) {
            kprintf("[pak] shared code of '%s' changed!\n", g_entries[i].name);
            bad++;
        }
    return bad;
}
uint64_t pak_shared_kib(void) { return g_share_pages * 4; }
#endif

int pak_find(const char *name, const uint8_t **data, uint32_t *size) {
    if (!name || !g_entries) return -1;
#ifdef SERVER_BUILD
    if (!g_pak && !g_shared) return -1;
#else
    if (!g_pak) return -1;
#endif
    for (uint32_t i = 0; i < g_count; i++) {
        if (strncmp(g_entries[i].name, name, 32) == 0) {
#ifdef SERVER_BUILD
            // (before pak_share only a program stored as it is)
            if (g_shared) { if (!g_prog[i]) return -1; *data = g_prog[i]; }
            else if (g_entries[i].pad) return -1;
            else
#endif
            *data = g_pak + g_entries[i].offset;
            *size = g_entries[i].size;
            return 0;
        }
    }
    return -1;
}

int pak_count(void) { return (int)g_count; }
const char *pak_name_at(int i) { return (i >= 0 && (uint32_t)i < g_count) ? g_entries[i].name : 0; }
const void *pak_image(uint32_t *bytes) { if (bytes) *bytes = g_pak ? g_pak_bytes : 0; return g_pak; }
