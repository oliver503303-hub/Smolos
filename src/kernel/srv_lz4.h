// SmolOS Server: unpacking an LZ4 block (srv_lz4.c).
//
// Pure code with no kernel dependencies: pak.c unpacks the app pack's
// programs with it, and tools/test_lz4.c builds the very same file on
// Linux (ASan, UBSan) to test it with real programs and damaged blocks.
#ifndef SMOLOS_SRV_LZ4_H
#define SMOLOS_SRV_LZ4_H
#include <stdint.h>
#include <stddef.h>

// The LZ4 block src[0..n) unpacked into dst[0..cap): how many bytes it
// wrote, or -1 when the block is not valid. Nothing is read outside src
// or written outside dst, whatever the block holds.
int64_t lz4_unpack(const uint8_t *src, size_t n, uint8_t *dst, size_t cap);
#endif
