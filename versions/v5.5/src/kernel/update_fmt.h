// SmolOS — the update file format (v5.5). See update_fmt.c.
//
// Pure code with no kernel dependencies: the kernel checks a file with
// it before installing it (update.c), and tools/test_update.c builds the
// very same file on Linux (ASan, UBSan) to test and fuzz it.
#ifndef SMOLOS_UPDATE_FMT_H
#define SMOLOS_UPDATE_FMT_H
#include <stdint.h>

#define UPD_MAGIC        "SMOLUPD1"
#define UPD_HEADER       256u
#define UPD_FORMAT       1u
#define UPD_STAGE1       512u                      // the MBR's boot code (only bytes 0..437 are used)
#define UPD_STAGE2_MAX   (32u * 1024)              // LBA 4..67
#define UPD_KERNEL_MAX   (574u * 1024)             // LBA 68.. (what stage2 loads at most)
#define UPD_PACK_MAX     (2u * 1024 * 1024)        // LBA 2048..6143
#define UPD_FILE_MAX     (UPD_HEADER + UPD_STAGE1 + UPD_STAGE2_MAX + UPD_KERNEL_MAX + UPD_PACK_MAX)

// header (little endian):
//     0  "SMOLUPD1"
//     8  u32 header bytes (256)      12  u32 format (1)
//    16  char edition[16]  "server", "xp"  (NUL-padded)
//    32  char version[16]  "5.5"
//    48  char build[32]    "2026-09-23"
//    80  u32 stage1, stage2, kernel, pack bytes
//    96  SHA-256 of everything after the header
//   128  96 bytes of zeros
//   224  SHA-256 of bytes 0..223
// then stage1, stage2, the kernel and the app pack, back to back.

typedef struct {
    char edition[16], version[16], build[32];
    const uint8_t *stage1, *stage2, *kernel, *pack;
    uint32_t stage2_bytes, kernel_bytes, pack_bytes;
} upd_info_t;

// 0 when the file is whole, undamaged, for `edition`, and holds a boot
// code, stage2, kernel and app pack that would start; otherwise a
// negative number and a sentence for the person in err.
int upd_verify(const uint8_t *file, uint32_t len, const char *edition,
               upd_info_t *out, char *err, int errcap);

// SHA-256 (the vendored OpenBSD code), for kernel files that cannot
// include its header next to kernel.h
void upd_sha256(const void *p, uint32_t n, uint8_t out[32]);
#endif
