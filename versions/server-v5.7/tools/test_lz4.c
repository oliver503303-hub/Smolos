// Host test of the Server Edition's LZ4 unpacker (src/kernel/srv_lz4.c),
// which pak.c uses to unpack the app pack's programs at boot.
//
//   gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all
//       -Isrc/kernel tools/test_lz4.c src/kernel/srv_lz4.c -o build-server/test_lz4
//   build-server/test_lz4 build-server [rounds (300)]
//
// The folder is a Server build's: its apps.pak, kernel.bin and kernel.raw.
//
//   1. What the build compressed: every program in the app pack (tools/
//      mkpak.py --lz4, with scripts/lz4k.py's compressor) unpacks to
//      exactly its size and the CRC-32 kept in front of its block, the
//      check pak.c makes; kernel.bin (scripts/lz4k.py) unpacks to
//      kernel.raw byte for byte.
//   2. Blocks written here a sequence at a time (literal runs and matches
//      of every length around the 15 and 15+255 steps, offsets from 1 to
//      65535, copies that overlap what they write) unpack to the output
//      worked out while writing them, also with more room than needed;
//      with one byte less room they are refused; cut short they are
//      refused, or (cut right after a sequence's literals) give the start
//      of the output.
//   3. Damaged programs: every way to cut a small program's block short
//      (2048 ways and the last 64 bytes in a big one), and `rounds` random
//      damages to every program's block (bits flipped, bytes changed, put
//      in or taken out, junk at the end, and changes aimed at its tokens,
//      offsets and length bytes). The unpacker refuses or stays within its
//      room; with pak.c's size and CRC-32 checks no damaged program passes
//      unless it unpacks to the very same bytes.
//   4. Random bytes as blocks, and blocks made by hand: empty, a match
//      before the output's start, offset 0, a length running past the end,
//      a block ending after a match, output one byte too big for the room.
//
// Every input sits in a malloc of exactly its size and every output in a
// malloc of exactly the room given, so ASan reports a read or a write one
// byte past either end. Not part of the kernel build.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include "srv_lz4.h"

static int g_fail, g_checks;
static void expect(int ok, const char *what) {
    g_checks++;
    if (!ok) {
        g_fail++;
        if (g_fail <= 50) fprintf(stderr, "FAIL %s\n", what);
    }
}

static uint64_t g_seed = 0x5EED2026;
static uint32_t rnd(void) { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 7; g_seed ^= g_seed << 17; return (uint32_t)g_seed; }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static uint32_t crc32(const uint8_t *p, size_t n) {
    static uint32_t tab[256];
    if (!tab[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
            tab[i] = c;
        }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = tab[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}

static uint8_t *read_file(const char *dir, const char *name, size_t *len) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *p = malloc(n > 0 ? (size_t)n : 1);
    if (n < 0 || fread(p, 1, (size_t)n, f) != (size_t)n) { perror(path); exit(2); }
    fclose(f);
    *len = (size_t)n;
    return p;
}

// lz4_unpack with the block copied into a malloc of exactly n bytes and
// the output in a malloc of exactly cap bytes (kept in *out if asked);
// an empty buffer is passed as the end of a 1-byte one, so that any
// access to it is caught too
static int64_t unpack_exact(const uint8_t *src, size_t n, size_t cap, uint8_t **out) {
    uint8_t *s = malloc(n ? n : 1), *d = malloc(cap ? cap : 1);
    if (n) memcpy(s, src, n);
    int64_t r = lz4_unpack(n ? s : s + 1, n, cap ? d : d + 1, cap);
    free(s);
    if (out) *out = d;
    else free(d);
    return r;
}

// ---------------------------------------------------------------- 1. the build's data
typedef struct {
    char name[33];
    const uint8_t *block;           // the LZ4 block (after the CRC-32)
    size_t block_len;
    uint8_t *plain;                 // the program, unpacked
    uint32_t size, crc;
} prog_t;
static prog_t g_progs[128];
static int g_nprogs;

static void test_pack(const uint8_t *pak, size_t len) {
    expect(len >= 24 && !memcmp(pak, "SMOLPAK1", 8), "apps.pak starts with SMOLPAK1");
    uint32_t count = rd32(pak + 8), total = rd32(pak + 12);
    expect(total == len && count > 0 && count <= 128 && 24 + (uint64_t)count * 48 <= len, "apps.pak: its count and size");
    expect(crc32(pak + 24, len - 24) == rd32(pak + 16), "apps.pak: its CRC-32");
    if (count > 128 || 24 + (uint64_t)count * 48 > len) return;
    uint32_t stored_plain = 0;
    uint64_t packed_bytes = 0, unpacked_bytes = 0;
    double secs = 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = pak + 24 + 48 * (size_t)i;
        uint32_t off = rd32(e + 32), size = rd32(e + 36), crc = rd32(e + 40), pad = rd32(e + 44);
        char name[33];
        memcpy(name, e, 32);
        name[32] = 0;
        char what[120];
        snprintf(what, sizeof(what), "%s: its bytes lie in the pack and match their CRC-32", name);
        expect((uint64_t)off + size <= len && crc32(pak + off, size) == crc, what);
        if ((uint64_t)off + size > len) continue;
        if (!pad) { stored_plain++; continue; }
        snprintf(what, sizeof(what), "%s: unpacks to its size (%u) and the CRC-32 in front of its block", name, pad);
        expect(size >= 4, what);
        if (size < 4) continue;
        uint8_t *d;
        clock_t t0 = clock();
        int64_t r = unpack_exact(pak + off + 4, size - 4, pad, &d);
        secs += (double)(clock() - t0) / CLOCKS_PER_SEC;
        uint32_t want = rd32(pak + off);
        expect(r == (int64_t)pad && crc32(d, pad) == want, what);
        snprintf(what, sizeof(what), "%s: is an ELF file once unpacked", name);
        expect(r == (int64_t)pad && pad >= 4 && !memcmp(d, "\x7f" "ELF", 4), what);
        snprintf(what, sizeof(what), "%s: one byte less room is refused", name);
        expect(unpack_exact(pak + off + 4, size - 4, pad - 1, 0) == -1, what);
        packed_bytes += size;
        unpacked_bytes += pad;
        prog_t *p = &g_progs[g_nprogs++];
        memcpy(p->name, name, 33);
        p->block = pak + off + 4;
        p->block_len = size - 4;
        p->plain = d;
        p->size = pad;
        p->crc = want;
    }
    printf("  apps.pak: %u programs, %d stored with LZ4 (%llu bytes, %llu unpacked; %.0f%%), %u as they are; "
           "every one unpacks to its size and CRC-32 (%.0f MB/s here, under ASan)\n",
           count, g_nprogs, (unsigned long long)packed_bytes, (unsigned long long)unpacked_bytes,
           unpacked_bytes ? 100.0 * packed_bytes / unpacked_bytes : 0.0, stored_plain,
           secs > 0 ? unpacked_bytes / secs / 1e6 : 0.0);
}

static void test_kernel(const uint8_t *kb, size_t klen, const uint8_t *raw, size_t rawlen) {
    int v2 = klen >= 40 && !memcmp(kb, "SMOLKERN", 8) && rd32(kb + 8) == 2 && rd32(kb + 20) == klen;
    expect(v2, "kernel.bin: a compressed kernel (SMOLKERN version 2) of its size");
    if (!v2) return;
    expect(rd32(kb + 36) == rawlen, "kernel.bin: its plain size is kernel.raw's");
    uint8_t *d;
    int64_t r = unpack_exact(kb + 40, klen - 40, rawlen, &d);
    expect(r == (int64_t)rawlen && !memcmp(d, raw, rawlen), "kernel.bin unpacks to kernel.raw, byte for byte");
    free(d);
    expect(unpack_exact(kb + 40, klen - 40, rawlen - 1, 0) == -1, "kernel.bin: one byte less room is refused");
    printf("  kernel.bin: %zu bytes of LZ4 unpack to kernel.raw (%zu bytes), the same bytes\n", klen - 40, rawlen);
}

// ---------------------------------------------------------------- 2. blocks written here
typedef struct { uint8_t *p; size_t n, cap; } vec_t;
static void vput(vec_t *v, uint8_t b) {
    if (v->n == v->cap) { v->cap = v->cap ? v->cap * 2 : 1024; v->p = realloc(v->p, v->cap); }
    v->p[v->n++] = b;
}
static void vlen(vec_t *v, size_t x) {                 // a length's extra bytes
    while (x >= 255) { vput(v, 255); x -= 255; }
    vput(v, (uint8_t)x);
}

// a length: small, around a step (15, 15+255, 15+510), or anything up to max
static size_t pick_len(size_t max) {
    switch (rnd() % 5) {
        case 0: return rnd() % 20;
        case 1: return 12 + rnd() % 7;
        case 2: return 15 + 255 - 3 + rnd() % 7;
        case 3: return 15 + 510 - 3 + rnd() % 7;
        default: return rnd() % (max + 1);
    }
}

// a random block of nseq sequences and a last one, and the output it
// must give; big: the first literals are 70000 bytes (far offsets)
static void make_block(vec_t *blk, vec_t *out, int nseq, int big, size_t *seq_ends, int *nends) {
    blk->n = out->n = 0;
    *nends = 0;
    for (int s = 0; s <= nseq; s++) {
        int last = s == nseq;
        size_t lit = big && s == 0 ? 70000 : pick_len(600), mlen = 0, off = 0;
        if (!last) {
            if (out->n + lit == 0) lit = 1 + rnd() % 8;         // (a match needs bytes before it)
            size_t have = out->n + lit, most = have < 65535 ? have : 65535;
            switch (rnd() % 5) {
                case 0: off = 1 + rnd() % (most < 4 ? most : 4); break;          // overlapping runs
                case 1: off = most; break;                                        // as far as it may
                case 2: off = most > 60000 ? 60000 + rnd() % (most - 59999) : most; break;
                default: off = 1 + rnd() % most; break;
            }
            mlen = 4 + pick_len(3000);
        }
        size_t ml = mlen ? mlen - 4 : 0;
        vput(blk, (uint8_t)((lit < 15 ? lit : 15) << 4 | (ml < 15 ? ml : 15)));
        if (lit >= 15) vlen(blk, lit - 15);
        for (size_t k = 0; k < lit; k++) {
            uint8_t b = rnd() % 4 ? (uint8_t)('a' + rnd() % 3) : (uint8_t)rnd();
            vput(blk, b);
            vput(out, b);
        }
        seq_ends[(*nends)++] = blk->n;                          // (the block may stop here)
        if (last) break;
        vput(blk, (uint8_t)(off & 255));
        vput(blk, (uint8_t)(off >> 8));
        if (ml >= 15) vlen(blk, ml - 15);
        for (size_t k = 0; k < mlen; k++) vput(out, out->p[out->n - off]);
    }
}

static void test_written(int rounds) {
    vec_t blk = {0}, out = {0};
    size_t ends[80];
    int nends, blocks = 0, cuts = 0, cut_ok = 0;
    uint64_t seqs = 0, bytes = 0;
    for (int r = 0; r < rounds * 10; r++) {
        int nseq = (int)(rnd() % 60), big = rnd() % 8 == 0;
        make_block(&blk, &out, nseq, big, ends, &nends);
        uint8_t *d;
        int64_t got = unpack_exact(blk.p, blk.n, out.n, &d);
        int same = got == (int64_t)out.n && !memcmp(d, out.p, out.n);
        free(d);
        expect(same, "a block written here unpacks to its output");
        got = unpack_exact(blk.p, blk.n, out.n + 1 + rnd() % 5000, &d);
        expect(got == (int64_t)out.n && !memcmp(d, out.p, out.n), "... also with more room than it needs");
        free(d);
        if (out.n) expect(unpack_exact(blk.p, blk.n, out.n - 1, 0) == -1, "... and is refused with one byte less room");
        // cut short: refused, or (right after a sequence's literals) the start of the output
        for (int c = 0; c < 6 && blk.n; c++) {
            size_t k = c == 0 ? blk.n - 1 : rnd() % blk.n;
            if (c == 1 && nends > 1) k = ends[rnd() % (nends - 1)];
            got = unpack_exact(blk.p, k, out.n, &d);
            int at_end = 0;
            for (int e = 0; e < nends; e++) at_end |= ends[e] == k;
            expect(got == -1 ? !at_end : (at_end && got < (int64_t)out.n && !memcmp(d, out.p, (size_t)got)),
                   "a block cut short is refused, or gives the start of its output");
            cut_ok += got >= 0;
            cuts++;
            free(d);
        }
        blocks++;
        seqs += (uint64_t)nseq + 1;
        bytes += out.n;
    }
    printf("  written here: %d blocks (%llu sequences, %llu bytes out) unpack right; with one byte less room refused; "
           "%d cuts: %d refused, %d at a sequence's end gave the start of the output\n",
           blocks, (unsigned long long)seqs, (unsigned long long)bytes, cuts, cuts - cut_ok, cut_ok);
    free(blk.p);
    free(out.p);
}

// ---------------------------------------------------------------- 3. damaged programs
typedef struct { size_t token, off, len_at; } seq_t;  // where a sequence's parts are in its block
static size_t parse(const uint8_t *b, size_t n, seq_t *seqs, size_t cap) {    // (a valid block)
    size_t i = 0, ns = 0;
    while (i < n && ns < cap) {
        seq_t s = { i, 0, 0 };
        uint8_t t = b[i++], x = 255;
        size_t lit = t >> 4;
        if (lit == 15) { s.len_at = i; while (x == 255 && i < n) { x = b[i++]; lit += x; } }
        i += lit;
        if (i >= n) { seqs[ns++] = s; break; }
        s.off = i;
        i += 2;
        if ((t & 15) == 15) { s.len_at = i; x = 255; while (x == 255 && i < n) x = b[i++]; }
        seqs[ns++] = s;
    }
    return ns;
}

static struct { uint64_t refused, size, crc, same, wrong; } g_dmg;

// a damaged block of program p: what pak.c would make of it
static void try_damaged(const prog_t *p, const uint8_t *m, size_t n, size_t cap) {
    uint8_t *d;
    int64_t r = unpack_exact(m, n, cap, &d);
    expect(r >= -1 && r <= (int64_t)cap, "a damaged block: refused, or no more output than its room");
    if (r < 0) g_dmg.refused++;
    else if (r != (int64_t)p->size) g_dmg.size++;
    else if (crc32(d, p->size) != p->crc) g_dmg.crc++;
    else if (!memcmp(d, p->plain, p->size)) g_dmg.same++;
    else g_dmg.wrong++;
    free(d);
}

static void test_damaged(int rounds) {
    static seq_t seqs[200000];
    uint64_t cuts = 0, damages = 0;
    for (int k = 0; k < g_nprogs; k++) {
        const prog_t *p = &g_progs[k];
        size_t L = p->block_len;
        // every cut (a big block: 2048 of them and the last 64 bytes)
        size_t step = L <= 16384 ? 1 : L / 2048;
        for (size_t c = 0; c < L; c += (c + 64 >= L ? 1 : step)) {
            uint8_t *d;
            int64_t r = unpack_exact(p->block, c, p->size, &d);
            expect(r < (int64_t)p->size && (r < 0 || !memcmp(d, p->plain, (size_t)r)),
                   "a program's block cut short is refused (or gives less than the program)");
            if (r < 0) g_dmg.refused++;
            else g_dmg.size++;
            free(d);
            cuts++;
        }
        size_t ns = parse(p->block, L, seqs, sizeof(seqs) / sizeof(seqs[0]));
        uint8_t *m = malloc(L + 64);
        for (int r = 0; r < rounds; r++) {
            size_t n = L, at = rnd() % L;
            memcpy(m, p->block, L);
            const seq_t *s = &seqs[rnd() % ns];
            switch (rnd() % 10) {
                case 0: m[at] ^= (uint8_t)(1u << (rnd() % 8)); break;                        // a bit
                case 1: m[at] = (uint8_t)rnd(); break;                                     // a byte
                case 2: for (int j = 0; j < 8; j++) m[rnd() % L] = (uint8_t)rnd(); break;  // bytes
                case 3: {                                                                  // put in
                    size_t k2 = 1 + rnd() % 16;
                    memmove(m + at + k2, m + at, L - at);
                    for (size_t j = 0; j < k2; j++) m[at + j] = (uint8_t)rnd();
                    n = L + k2;
                    break;
                }
                case 4: {                                                                  // taken out
                    size_t k2 = 1 + rnd() % 16;
                    if (k2 > L - at) k2 = L - at;
                    memmove(m + at, m + at + k2, L - at - k2);
                    n = L - k2;
                    break;
                }
                case 5: {                                                                  // junk at the end
                    size_t k2 = 1 + rnd() % 64;
                    for (size_t j = 0; j < k2; j++) m[n++] = (uint8_t)rnd();
                    break;
                }
                case 6: m[s->token] = (uint8_t)rnd(); break;                               // a token
                case 7: if (s->off) { m[s->off] = (uint8_t)rnd(); m[s->off + 1] = (uint8_t)(rnd() % 3 ? 0 : rnd()); } break;  // an offset
                case 8: if (s->len_at) m[s->len_at] = (uint8_t)(rnd() % 2 ? 255 : rnd()); break;             // a length byte
                default: if (s->off) { m[s->off] = 0; m[s->off + 1] = 0; } break;          // offset 0
            }
            // the room: the program's size, a little more, or less
            size_t cap = rnd() % 4 ? p->size : rnd() % 2 ? p->size + rnd() % 4096 : rnd() % (p->size + 1);
            try_damaged(p, m, n, cap);
            damages++;
        }
        free(m);
    }
    expect(g_dmg.wrong == 0, "no damaged block passes pak.c's size and CRC-32 checks as another program");
    printf("  damaged programs: %llu cuts and %llu random damages: the unpacker refused %llu, gave another size %llu, "
           "the CRC-32 caught %llu; %llu unpacked to the very same bytes (harmless); %llu passed as other bytes\n",
           (unsigned long long)cuts, (unsigned long long)damages, (unsigned long long)g_dmg.refused,
           (unsigned long long)g_dmg.size, (unsigned long long)g_dmg.crc, (unsigned long long)g_dmg.same,
           (unsigned long long)g_dmg.wrong);
}

// ---------------------------------------------------------------- 4. random bytes, blocks made by hand
static void test_garbage(int rounds) {
    int valid = 0;
    for (int r = 0; r < rounds * 100; r++) {
        size_t n = rnd() % 4096, cap = rnd() % 3 ? rnd() % 70000 : rnd() % 64;
        uint8_t *b = malloc(n ? n : 1);
        int low = rnd() % 2;                            // small tokens and offsets: the unpacker goes further
        for (size_t i = 0; i < n; i++) b[i] = low ? (uint8_t)(rnd() % 3 ? rnd() % 0x44 : 1) : (uint8_t)rnd();
        int64_t got = unpack_exact(b, n, cap, 0);
        expect(got >= -1 && got <= (int64_t)cap, "random bytes: refused, or no more output than the room");
        valid += got >= 0;
        free(b);
    }
    printf("  random bytes: %d blocks, %d of them valid LZ4 by chance, none read or wrote outside\n", rounds * 100, valid);
}

typedef struct { const char *what; const char *b; size_t n, cap; int64_t want; const char *out; } hand_t;

static void test_by_hand(void) {
    static const hand_t H[] = {
        { "an empty block", "", 0, 16, -1, 0 },
        { "one empty sequence (nothing to unpack)", "\x00", 1, 16, 0, "" },
        { "one literal", "\x10" "a", 2, 16, 1, "a" },
        { "one literal, no room", "\x10" "a", 2, 0, -1, 0 },
        { "a literal count past the block's end", "\x20" "a", 2, 16, -1, 0 },
        { "15 literals and no length byte", "\xF0", 1, 64, -1, 0 },
        { "15 literals, a length byte of 255 and nothing after", "\xF0\xFF", 2, 600, -1, 0 },
        { "15 literals (length byte 0)", "\xF0\x00" "abcdefghijklmno", 17, 64, 15, "abcdefghijklmno" },
        { "a match at the start (nothing to copy from)", "\x00\x01\x00\x00", 4, 64, -1, 0 },
        { "offset 0", "\x10" "a" "\x00\x00" "\x00", 5, 64, -1, 0 },
        { "an offset before the output's start", "\x10" "a" "\x02\x00" "\x00", 5, 64, -1, 0 },
        { "offset 1: a run (a, then 4 more a's)", "\x10" "a" "\x01\x00" "\x00", 5, 64, 5, "aaaaa" },
        { "a run one byte too long for the room", "\x10" "a" "\x01\x00" "\x00", 5, 4, -1, 0 },
        { "a block that ends after a match", "\x10" "a" "\x01\x00", 4, 64, -1, 0 },
        { "a block that ends inside an offset", "\x10" "a" "\x01", 3, 64, -1, 0 },
        { "a match length byte missing", "\x1F" "a" "\x01\x00", 4, 600, -1, 0 },
        { "an overlapping copy (offset 2)", "\x21" "ab" "\x02\x00" "\x10" "c", 7, 64, 8, "abababac" },
        { "the match reaches the first byte exactly", "\x30" "abc" "\x03\x00" "\x00", 7, 64, 7, "abcabca" },
        { "one byte further is refused", "\x30" "abc" "\x04\x00" "\x00", 7, 64, -1, 0 },
    };
    for (size_t i = 0; i < sizeof(H) / sizeof(H[0]); i++) {
        uint8_t *d;
        int64_t got = unpack_exact((const uint8_t *)H[i].b, H[i].n, H[i].cap, &d);
        expect(got == H[i].want && (got < 0 || !memcmp(d, H[i].out, (size_t)got)), H[i].what);
        free(d);
    }
    // a long run: 'a', then 4+15+255+255+5 more by offset 1, then an empty last sequence
    static const uint8_t run[] = { 0x1F, 'a', 0x01, 0x00, 0xFF, 0xFF, 0x05, 0x00 };
    uint8_t *d;
    int64_t got = unpack_exact(run, sizeof(run), 535, &d);
    int all_a = got == 535;
    for (int64_t k = 0; k < got && all_a; k++) all_a = d[k] == 'a';
    expect(all_a, "a run of 535 bytes from two length bytes of 255");
    free(d);
    expect(unpack_exact(run, sizeof(run), 534, 0) == -1, "... refused with one byte less room");
    // a length of a million 255s and no end: refused
    size_t n = 1u << 20;
    uint8_t *ff = malloc(n);
    memset(ff, 0xFF, n);
    ff[0] = 0xF0;
    expect(unpack_exact(ff, n, 1u << 24, 0) == -1, "a length of a million bytes of 255 that never ends");
    free(ff);
    printf("  by hand: %zu blocks and 3 long lengths as expected\n", sizeof(H) / sizeof(H[0]));
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: test_lz4 SERVER-BUILD-DIR [rounds]\n"); return 2; }
    int rounds = argc > 2 ? atoi(argv[2]) : 300;
    size_t plen, klen, rlen;
    uint8_t *pak = read_file(argv[1], "apps.pak", &plen);
    uint8_t *kb = read_file(argv[1], "kernel.bin", &klen);
    uint8_t *raw = read_file(argv[1], "kernel.raw", &rlen);
    test_pack(pak, plen);
    expect(g_nprogs > 0, "the pack holds programs stored with LZ4 (a Server build)");
    test_kernel(kb, klen, raw, rlen);
    test_written(rounds);
    test_damaged(rounds);
    test_garbage(rounds);
    test_by_hand();
    for (int k = 0; k < g_nprogs; k++) free(g_progs[k].plain);
    free(pak); free(kb); free(raw);
    printf("test_lz4: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
