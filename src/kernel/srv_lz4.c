// SmolOS Server: unpacking an LZ4 block (the app pack's programs, pak.c).
//
// The Server Edition's app pack holds most programs compressed (tools/
// mkpak.py --lz4) as one LZ4 block each: the block format lz4 writes,
// made by scripts/lz4k.py, which also packs kernel.bin (stage2 unpacks
// that one with its own lz4_unpack). A block is a row of sequences:
//
//   token     the number of literals (high 4 bits) and the match length
//             less 4 (low 4 bits); 15 means more bytes follow that add
//             to it, each 255 meaning another one follows
//   literals  bytes copied as they are
//   offset    u16: how far back in the output the match starts (1 or more)
//   match     bytes copied from what was written already; it may overlap
//             what it writes (offset 1 repeats one byte)
//
// The last sequence ends after its literals. A block is refused when it
// would read past its end, write past the room given, copy from before
// the output's start, or end anywhere else than after a sequence's
// literals. Lengths are added in size_t (64 bits): each extra byte comes
// from the block, so they stay far below its limit.
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "srv_lz4.h"

// the extra bytes of a length that was 15 in the token
static int more_len(const uint8_t *src, size_t n, size_t *i, size_t *len) {
    uint8_t b;
    do {
        if (*i >= n) return -1;
        b = src[(*i)++];
        *len += b;
    } while (b == 255);
    return 0;
}

int64_t lz4_unpack(const uint8_t *src, size_t n, uint8_t *dst, size_t cap) {
    size_t i = 0, o = 0;
    while (i < n) {
        uint8_t t = src[i++];
        size_t lit = t >> 4;
        if (lit == 15 && more_len(src, n, &i, &lit) < 0) return -1;
        if (lit > n - i || lit > cap - o) return -1;
        if (lit) memcpy(dst + o, src + i, lit);
        i += lit;
        o += lit;
        if (i == n) return (int64_t)o;              // the last sequence
        if (n - i < 2) return -1;
        size_t off = src[i] | (size_t)src[i + 1] << 8;
        i += 2;
        if (off == 0 || off > o) return -1;
        size_t len = t & 15;
        if (len == 15 && more_len(src, n, &i, &len) < 0) return -1;
        len += 4;
        if (len > cap - o) return -1;
        if (off >= len) memcpy(dst + o, dst + o - off, len);
        else for (size_t k = 0; k < len; k++) dst[o + k] = dst[o + k - off];   // (overlapping: forwards)
        o += len;
    }
    return -1;                                      // empty, or it ended after a match
}
