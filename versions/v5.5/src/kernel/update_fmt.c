// SmolOS — checking an update file (v5.5).
//
// An update file (tools/mkupdate.py) carries what sits in a SmolOS
// disk's boot area: the MBR's boot code, stage2, the kernel and the app
// pack, after a 256-byte header with a SHA-256 of itself and one of the
// payload (layout in update_fmt.h). Before anything is written the
// whole file is checked the way the boot itself would check it:
//
//   - the header: magic, size, format, its SHA-256, zeros where nothing
//     is defined yet, printable names;
//   - the sizes: each part within its place on the disk, and the file
//     exactly as long as the header says;
//   - the payload's SHA-256;
//   - the edition: a Server update only on a Server, and so on;
//   - the boot code's 0x55AA; the kernel's own header (magic "SMOLKERN",
//     load address, size, the CRC-32 stage2 checks); the app pack's
//     header, bounds and CRC-32s (what pak.c checks at boot).
//
// The SHA-256 finds a damaged, cut or altered file; it does not prove
// who made it: update files are not signed. Only Administrators can
// install one, as they can install any program.
//
// Every read is bounded by `len`; sizes are added in 64 bits.
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "includes.h"
#include "update_fmt.h"

#define KH_MAGIC   "SMOLKERN"
#define KH_BYTES   36u                 // magic, version, load, entry, size, bss_s, bss_e, crc
#define KH_LOAD    0x100000u
#define PAK_MAGIC  "SMOLPAK1"
#define PAK_MAX_ENTRIES 128u

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

// CRC-32 (zlib's), a byte at a time from a table made on first use
static uint32_t crc_table[256];
static int crc_ready;
static uint32_t crc32_upd(uint32_t crc, const uint8_t *p, uint32_t n) {
    if (!crc_ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
            crc_table[i] = c;
        }
        crc_ready = 1;
    }
    crc = ~crc;
    for (uint32_t i = 0; i < n; i++) crc = crc_table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

static void sha256_upd(const uint8_t *p, uint32_t n, uint8_t out[32]) {
    SHA2_CTX c;
    SHA256Init(&c);
    SHA256Update(&c, p, n);
    SHA256Final(out, &c);
}

// (also for the kernel's other users of SHA-256: vfs_grow.c)
void upd_sha256(const void *p, uint32_t n, uint8_t out[32]) { sha256_upd((const uint8_t *)p, n, out); }

static void say(char *err, int cap, const char *text) {
    if (!err || cap <= 0) return;
    int i = 0;
    for (; text[i] && i < cap - 1; i++) err[i] = text[i];
    err[i] = 0;
}

// a NUL-terminated, printable name in a fixed field; copied out
static int name_field(const uint8_t *f, uint32_t cap, char *out, int need) {
    uint32_t n = 0;
    while (n < cap && f[n]) {
        if (f[n] < 0x20 || f[n] > 0x7E) return -1;
        n++;
    }
    if (n == cap || (need && n == 0)) return -1;        // no NUL inside the field / empty
    for (uint32_t i = n; i < cap; i++) if (f[i]) return -1;   // padding must be zeros
    memcpy(out, f, n + 1);
    return 0;
}

static int kernel_ok(const uint8_t *k, uint32_t n) {
    if (n < KH_BYTES || memcmp(k, KH_MAGIC, 8)) return 0;
    if (rd32(k + 12) != KH_LOAD || rd32(k + 20) != n) return 0;
    uint32_t want = rd32(k + 32);
    static const uint8_t zero4[4];
    uint32_t crc = crc32_upd(0, k, 32);
    crc = crc32_upd(crc, zero4, 4);
    crc = crc32_upd(crc, k + 36, n - 36);
    return crc == want;
}

static int pack_ok(const uint8_t *p, uint32_t n) {
    if (n < 24 || memcmp(p, PAK_MAGIC, 8)) return 0;
    uint32_t count = rd32(p + 8), total = rd32(p + 12), crc = rd32(p + 16);
    if (count == 0 || count > PAK_MAX_ENTRIES || total != n) return 0;
    if (24 + (uint64_t)count * 48 > n) return 0;
    if (crc32_upd(0, p + 24, n - 24) != crc) return 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = p + 24 + (uint64_t)i * 48;       // name[32], offset, size, crc, pad
        uint32_t off = rd32(e + 32), size = rd32(e + 36), ecrc = rd32(e + 40);
        if ((uint64_t)off + size > n) return 0;
        int named = 0;
        for (int k = 0; k < 32; k++) { if (!e[k]) { named = k > 0; break; } }
        if (!named) return 0;
        if (crc32_upd(0, p + off, size) != ecrc) return 0;
    }
    return 1;
}

int upd_verify(const uint8_t *file, uint32_t len, const char *edition,
               upd_info_t *out, char *err, int errcap) {
    upd_info_t info;
    memset(&info, 0, sizeof(info));
    if (out) memset(out, 0, sizeof(*out));
    if (!file || len < UPD_HEADER || memcmp(file, UPD_MAGIC, 8)) {
        say(err, errcap, "This is not a SmolOS update file.");
        return -1;
    }
    if (rd32(file + 8) != UPD_HEADER) { say(err, errcap, "This is not a SmolOS update file."); return -1; }
    if (rd32(file + 12) != UPD_FORMAT) {
        say(err, errcap, "This update file is in a newer format: install the updates in between first.");
        return -2;
    }
    uint8_t h[32];
    sha256_upd(file, 224, h);
    if (memcmp(h, file + 224, 32)) { say(err, errcap, "The update file is damaged (its header does not match its checksum)."); return -3; }
    for (uint32_t i = 128; i < 224; i++) if (file[i]) { say(err, errcap, "This update file is in a newer format: install the updates in between first."); return -2; }
    if (name_field(file + 16, 16, info.edition, 1) || name_field(file + 32, 16, info.version, 1) || name_field(file + 48, 32, info.build, 0)) {
        say(err, errcap, "The update file is damaged (its names are not readable).");
        return -3;
    }
    uint32_t s1 = rd32(file + 80), s2 = rd32(file + 84), kb = rd32(file + 88), pb = rd32(file + 92);
    if (s1 != UPD_STAGE1 || s2 == 0 || s2 > UPD_STAGE2_MAX || kb < KH_BYTES || kb > UPD_KERNEL_MAX || pb < 24 || pb > UPD_PACK_MAX) {
        say(err, errcap, "The update file is damaged (a part has an impossible size).");
        return -4;
    }
    uint64_t total = (uint64_t)UPD_HEADER + s1 + s2 + kb + pb;
    if (total != len) { say(err, errcap, "The update file is incomplete or damaged (its size is wrong). Upload it again."); return -4; }
    sha256_upd(file + UPD_HEADER, len - UPD_HEADER, h);
    if (memcmp(h, file + 96, 32)) { say(err, errcap, "The update file is damaged (its contents do not match its checksum). Upload it again."); return -5; }
    if (!edition || strlen(edition) != strlen(info.edition) || memcmp(edition, info.edition, strlen(edition))) {
        say(err, errcap, "This update file is for another edition of SmolOS.");
        return -6;
    }
    info.stage1 = file + UPD_HEADER;
    info.stage2 = info.stage1 + s1;
    info.kernel = info.stage2 + s2;
    info.pack = info.kernel + kb;
    info.stage2_bytes = s2; info.kernel_bytes = kb; info.pack_bytes = pb;
    if (info.stage1[510] != 0x55 || info.stage1[511] != 0xAA) { say(err, errcap, "The boot code in the update file is not valid."); return -7; }
    if (!kernel_ok(info.kernel, kb)) { say(err, errcap, "The kernel in the update file is not valid."); return -7; }
    if (!pack_ok(info.pack, pb)) { say(err, errcap, "The programs in the update file are not valid."); return -7; }
    if (out) *out = info;
    say(err, errcap, "");
    return 0;
}
