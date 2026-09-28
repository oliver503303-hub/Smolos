// SmolOS — host test of fat32.c's free_chain (the Server Edition frees a
// chain in runs of FAT sectors; the other editions an entry at a time):
// the same files made, written in turns (so their chains are in pieces),
// deleted, cut short and made again must leave the same disk.
//
//   gcc -O1 -g -fsanitize=address,undefined -Iinclude -Isrc/kernel tools/test_fat_free.c -o build/fat_free_one
//   gcc -O1 -g -fsanitize=address,undefined -Iinclude -Isrc/kernel -DSERVER_BUILD -DHOST_TEST tools/test_fat_free.c -o build/fat_free_runs
//   build/fat_free_one && build/fat_free_runs    (the two "image" lines must be the same)
//
// Each prints how many sector writes the deletes took, checks every file
// left reads back what was written and that FAT1 and FAT2 are the same,
// and prints a checksum of the whole image (FSInfo left out: its free
// count is a hint, and a chain that loops was counted twice before).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>

#define IMG_SECTORS (256 * 1024)            // 128 MiB: 1 KiB clusters
static uint8_t *g_img;
static long g_writes, g_write_calls;

int ata_read_sectors(uint32_t lba, uint32_t count, void *buf);
int ata_write_sectors(uint32_t lba, uint32_t count, const void *buf);
int ata_read_sectors(uint32_t lba, uint32_t count, void *buf) {
    if ((uint64_t)lba + count > IMG_SECTORS) return -1;
    memcpy(buf, g_img + (uint64_t)lba * 512, (size_t)count * 512);
    return (int)count;
}
int ata_write_sectors(uint32_t lba, uint32_t count, const void *buf) {
    if ((uint64_t)lba + count > IMG_SECTORS) return -1;
    g_writes += count; g_write_calls++;
    memcpy(g_img + (uint64_t)lba * 512, buf, (size_t)count * 512);
    return (int)count;
}

#include "../src/kernel/fat32.c"

void rtc_read(rtc_time_t *t) { memset(t, 0, sizeof(*t)); t->year = 2026; t->month = 9; t->day = 25; t->hour = 12; }
void kprintf(const char *fmt, ...) { (void)fmt; }
int ksnprintf(char *out, size_t cap, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(out, cap, fmt, ap);
    va_end(ap);
    return n < 0 ? 0 : (n >= (int)cap ? (int)cap - 1 : n);
}

static uint64_t g_rng = 0x2545F4914F6CDD1Dull;
static uint32_t rnd(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return (uint32_t)(g_rng >> 11); }
static uint8_t pat(int f, uint64_t off) { return (uint8_t)(f * 37 + off * 7 + (off >> 9)); }

#define NF 12
static uint64_t g_size[NF];                 // what each file holds (0 and absent: -1)
static int g_there[NF];
static int fails;
static void path(int f, char *p) { sprintf(p, "/f%02d.bin", f); }
static void grow(int f, uint32_t n) {       // n more bytes at its end
    char p[32]; fat_ent_t e; path(f, p);
    if (fat_lookup(p, &e) < 0) { printf("FAIL lookup %s\n", p); fails++; return; }
    static uint8_t b[65536];
    for (uint32_t i = 0; i < n; i++) b[i] = pat(f, g_size[f] + i);
    if (fat_write(&e, g_size[f], b, n) != (int64_t)n) { printf("FAIL write %s\n", p); fails++; return; }
    g_size[f] += n;
}
static void make(int f) { char p[32]; fat_ent_t e; path(f, p); if (fat_create(p, 0, &e) < 0) { printf("FAIL create %s\n", p); fails++; } g_there[f] = 1; g_size[f] = 0; }
static long del(int f) { char p[32]; path(f, p); long w = g_writes; if (fat_unlink(p) < 0) { printf("FAIL unlink %s\n", p); fails++; } g_there[f] = 0; return g_writes - w; }
static void cut(int f, uint64_t to) {
    char p[32]; fat_ent_t e; path(f, p);
    if (fat_lookup(p, &e) < 0 || fat_truncate(&e, to) < 0) { printf("FAIL truncate %s\n", p); fails++; return; }
    g_size[f] = to;
}
static void check(void) {
    static uint8_t b[65536];
    for (int f = 0; f < NF; f++) {
        if (!g_there[f]) continue;
        char p[32]; fat_ent_t e; path(f, p);
        if (fat_lookup(p, &e) < 0 || e.size != g_size[f]) { printf("FAIL %s: size\n", p); fails++; continue; }
        for (uint64_t off = 0; off < g_size[f]; ) {
            uint32_t n = g_size[f] - off < sizeof(b) ? (uint32_t)(g_size[f] - off) : (uint32_t)sizeof(b);
            if (fat_read(&e, off, b, n) != (int64_t)n) { printf("FAIL %s: read\n", p); fails++; break; }
            for (uint32_t i = 0; i < n; i++) if (b[i] != pat(f, off + i)) { printf("FAIL %s: byte %lu\n", p, (unsigned long)(off + i)); fails++; off = g_size[f]; break; }
            off += n;
        }
    }
    if (memcmp(g_img + (uint64_t)V.fat_lba * 512, g_img + (uint64_t)(V.fat_lba + V.fatsz) * 512, (size_t)V.fatsz * 512)) { printf("FAIL: FAT1 and FAT2 differ\n"); fails++; }
}

int main(void) {
    g_img = calloc(IMG_SECTORS, 512);
    if (!g_img || fat_mkfs(0, IMG_SECTORS, "FREE") < 0 || fat_mount(0, IMG_SECTORS) < 0) { printf("mkfs/mount failed\n"); return 2; }
    for (int f = 0; f < NF; f++) make(f);
    // written in turns: the chains are in pieces
    for (int round = 0; round < 60; round++)
        for (int f = 0; f < NF - 1; f++) grow(f, 1 + rnd() % 20000);
    // one big file in one go: its chain is (mostly) one run, more than one batch
    for (int i = 0; i < 400; i++) grow(NF - 1, 65536);
    check();
    long wbig = del(NF - 1);
    long w1 = del(3), w2 = del(7);
    cut(5, g_size[5] / 3); cut(9, 1); cut(10, 0);
    check();
    make(3); make(7);
    for (int round = 0; round < 30; round++) { grow(3, 1 + rnd() % 30000); grow(7, 1 + rnd() % 30000); grow(5, 1 + rnd() % 5000); }
    check();
    // a chain that loops (a damaged volume): the delete must end
    make(NF - 1); grow(NF - 1, 20000);
    {
        char p[32]; fat_ent_t e; path(NF - 1, p);
        fat_lookup(p, &e);
        uint32_t c = e.first, nx;
        for (int i = 0; i < 5; i++) { fat_get(c, &nx); c = nx; }
        fat_set(c, e.first);                     // its 6th cluster points back at the first
    }
    del(NF - 1);
    check();
    for (int f = 0; f < NF; f++) if (g_there[f] && f % 2) del(f);
    check();
    fat_put_away();
    // the image, without FSInfo (sector 1) and its copy (sector 7)
    uint64_t h = 1469598103934665603ull;
    for (uint64_t i = 0; i < (uint64_t)IMG_SECTORS * 512; i++) {
        if (i / 512 == 1 || i / 512 == 7) continue;
        h = (h ^ g_img[i]) * 1099511628211ull;
    }
    printf("sector writes to delete: a %lu KiB file %ld, two in pieces %ld and %ld\n", (unsigned long)(400 * 64), wbig, w1, w2);
    printf("image %016llx\n", (unsigned long long)h);
    printf("%s: %d failed\n",
#ifdef SERVER_BUILD
           "runs of FAT sectors",
#else
           "an entry at a time",
#endif
           fails);
    return fails != 0;
}
