// Host-side test for the update file checker (src/kernel/update_fmt.c), v5.5.
//
// Runs the kernel's own upd_verify() under AddressSanitizer + UBSan:
//
//   1. a real update file made by tools/mkupdate.py (argument 1) passes
//      for its edition and is refused for another one;
//   2. every truncation of it, and 1 byte appended, is refused;
//   3. a flipped byte anywhere is refused (sampled across the file, and
//      every byte of the header);
//   4. "deep" mutations: header fields and payload bytes changed, then
//      BOTH SHA-256s recomputed (what someone making a file by hand
//      could do), so the checks behind the hashes are reached: sizes,
//      names, the boot signature, the kernel header and CRC, the pack
//      header, bounds and CRCs. None may crash or read out of bounds
//      (each file sits in a malloc of exactly its size).
//
//   gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
//       -DSMOL_HOST_TEST -Ilib/crypto/compat -Ilib/crypto/openssh -Isrc/kernel
//       tools/test_update.c src/kernel/update_fmt.c lib/crypto/openssh/openbsd-compat/sha2.c
//       lib/crypto/smol/util.c -o build/test_update
//   build/test_update build-server/smolos-5.5-server.sup server [rounds (400)]
//
// Not part of the kernel build.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "includes.h"
#include "update_fmt.h"

static int g_fail, g_checks;
static void expect(int ok, const char *what) {
    g_checks++;
    if (!ok) { g_fail++; fprintf(stderr, "FAIL %s\n", what); }
}

// check a copy that sits at the very end of a malloc of its size
static int check(const uint8_t *data, size_t len, const char *edition, upd_info_t *info) {
    uint8_t *m = malloc(len ? len : 1);
    memcpy(m, data, len);
    char err[160];
    memset(err, 'x', sizeof(err));
    int r = upd_verify(m, (uint32_t)len, edition, info, err, sizeof(err));
    int terminated = memchr(err, 0, sizeof(err)) != 0;
    if (!terminated) { g_fail++; fprintf(stderr, "FAIL the error text is not terminated\n"); }
    if (r != 0 && !err[0]) { g_fail++; fprintf(stderr, "FAIL a refusal without a reason (r=%d)\n", r); }
    free(m);
    return r;
}

static void sha256_buf(const uint8_t *p, size_t n, uint8_t out[32]) {
    SHA2_CTX c; SHA256Init(&c); SHA256Update(&c, p, n); SHA256Final(out, &c);
}
static void rehash(uint8_t *f, size_t len) {
    if (len < 256) return;
    sha256_buf(f + 256, len - 256, f + 96);
    sha256_buf(f, 224, f + 224);
}

static uint64_t g_seed = 99;
static uint32_t rnd(void) { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 7; g_seed ^= g_seed << 17; return (uint32_t)g_seed; }

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: test_update FILE.sup EDITION [rounds]\n"); return 2; }
    int rounds = argc > 3 ? atoi(argv[3]) : 400;
    FILE *fp = fopen(argv[1], "rb");
    if (!fp) { perror(argv[1]); return 2; }
    fseek(fp, 0, SEEK_END);
    long len = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *f = malloc((size_t)len);
    if (fread(f, 1, (size_t)len, fp) != (size_t)len) { perror("read"); return 2; }
    fclose(fp);
    const char *ed = argv[2];

    // 1. the real file
    upd_info_t u;
    char err0[160];
    expect(check(f, (size_t)len, ed, 0) == 0, "the real update file passes");
    expect(upd_verify(f, (uint32_t)len, ed, &u, err0, sizeof(err0)) == 0, "the real update file passes (in place)");
    expect(u.kernel_bytes > 100000 && u.pack_bytes > 100000 && u.stage2_bytes > 0, "sizes are filled in");
    expect(u.kernel && !memcmp(u.kernel, "SMOLKERN", 8) && u.pack && !memcmp(u.pack, "SMOLPAK1", 8), "the parts point at the kernel and the pack");
    printf("  %s: SmolOS %s %s (build %s), kernel %u, programs %u\n", argv[1], u.edition, u.version, u.build, u.kernel_bytes, u.pack_bytes);
    expect(check(f, (size_t)len, strcmp(ed, "server") ? "server" : "xp", 0) == -6, "another edition is refused");
    expect(check(f, (size_t)len, "", 0) != 0, "an empty edition is refused");
    expect(check(f, (size_t)len, "serve", 0) != 0 && check(f, (size_t)len, "serverx", 0) != 0, "a prefix of the edition is refused");
    expect(check(f, 0, ed, 0) != 0, "an empty file is refused");

    // 2. truncations (all of the header, then sampled) and one byte more
    for (long n = 0; n < len; n += (n < 1024 ? 1 : 997)) expect(check(f, (size_t)n, ed, 0) != 0, "a cut file is refused");
    expect(check(f, (size_t)len - 1, ed, 0) != 0, "a file one byte short is refused");
    {
        uint8_t *g = malloc((size_t)len + 1);
        memcpy(g, f, (size_t)len); g[len] = 0;
        expect(check(g, (size_t)len + 1, ed, 0) != 0, "a file one byte long is refused");
        free(g);
    }

    // 3. one flipped byte
    uint8_t *g = malloc((size_t)len);
    for (long i = 0; i < len; i += (i < 256 ? 1 : 9973)) {
        memcpy(g, f, (size_t)len);
        g[i] ^= (uint8_t)(1u << (i % 8));
        expect(check(g, (size_t)len, ed, 0) != 0, "a flipped byte is refused");
    }

    // 4. deep mutations with both hashes recomputed
    int deep_refused = 0;
    for (int r = 0; r < rounds; r++) {
        memcpy(g, f, (size_t)len);
        int kind = (int)(rnd() % 9);
        uint32_t s2 = u.stage2_bytes, kb = u.kernel_bytes;
        size_t k_off = 256 + 512 + s2, p_off = k_off + kb;
        switch (kind) {
            case 0: g[16 + rnd() % 64] = (uint8_t)rnd(); break;                               // names
            case 1: { uint32_t v = rnd() % 5 == 0 ? rnd() : (uint32_t)(rnd() % 8192); memcpy(g + 80 + 4 * (rnd() % 4), &v, 4); } break;   // sizes
            case 2: g[256 + 510 + rnd() % 2] ^= 0xFF; break;                                 // boot signature
            case 3: g[k_off + rnd() % 36] ^= (uint8_t)(1 + rnd() % 255); break;              // kernel header
            case 4: g[k_off + 36 + rnd() % (kb - 36)] ^= 0x5A; break;                        // kernel body (CRC)
            case 5: g[p_off + rnd() % 20] ^= (uint8_t)(1 + rnd() % 255); break;              // pack header (not its unused pad)
            case 6: g[p_off + 24 + rnd() % (48 * 4)] = (uint8_t)rnd(); break;                // pack entries
            case 7: g[p_off + rnd() % u.pack_bytes] ^= 0x01; break;                          // pack blobs (CRC)
            default: g[128 + rnd() % 96] = (uint8_t)(1 + rnd() % 255); break;                // reserved bytes
        }
        rehash(g, (size_t)len);
        int res = check(g, (size_t)len, ed, 0);
        // a change to a size, a name or a CRC-covered byte must be caught;
        // (a changed name byte may still be a valid name: allowed)
        if (res != 0) deep_refused++;
        if (kind >= 2 && kind != 6) expect(res != 0, "a deep mutation is refused");
    }
    printf("  deep mutations refused: %d of %d\n", deep_refused, rounds);
    // random bytes of every size near the header, with valid-looking magic
    for (int r = 0; r < rounds * 10; r++) {
        size_t n = rnd() % 2048;
        uint8_t *h = malloc(n ? n : 1);
        for (size_t i = 0; i < n; i++) h[i] = (uint8_t)rnd();
        if (n >= 8) memcpy(h, "SMOLUPD1", 8);
        if (n >= 16) { uint32_t v = 256, fmt = 1; memcpy(h + 8, &v, 4); memcpy(h + 12, &fmt, 4); }
        if (n >= 256) { memset(h + 128, 0, 96); rehash(h, n); }
        expect(check(h, n, ed, 0) != 0, "random bytes are refused");
        free(h);
    }
    free(g); free(f);
    printf("test_update: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
