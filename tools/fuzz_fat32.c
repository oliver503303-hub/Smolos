// SmolOS — host fuzz harness for the FAT32 driver (src/kernel/fat32.c):
// crafted and damaged volumes (a disk image from elsewhere, and in v5.5
// USB sticks) must never crash, corrupt memory or hang the kernel.
//
//   gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude -Isrc/kernel
//       tools/fuzz_fat32.c -o build/fuzz_fat32
//   build/fuzz_fat32 [ITERATIONS] [SEED]
//
// A 4 MiB volume is made with fat_mkfs() and filled through the driver
// (folders, long names, files of several sizes, a deep path). Each round
// takes that image, damages it (random bytes in the boot sector, the FAT,
// directory clusters and anywhere else; cluster numbers pointed at
// themselves or at other chains; directory chains made into loops; sizes
// and lengths set to extremes), mounts it and walks it: lists every
// folder, reads every file, looks up paths, and creates, writes, renames
// and deletes a few things. The disk layer counts sector reads and writes:
// a round that needs more than IO_LIMIT of them is reported as a hang.
// Every sector access is checked against the image size by the stub.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/time.h>
#include <time.h>

#define IMG_SECTORS (8 * 1024)             // 4 MiB
#define IO_LIMIT    2000000L

static uint8_t *g_img;
static long g_io;
static sigjmp_buf g_hang;
static long g_hangs;
// The sector cache means a loop can spin without touching the "disk":
// a timer catches a round that takes more than 2 seconds.
static volatile int g_in_round;
static void on_alarm(int sig) { (void)sig; if (g_in_round) siglongjmp(g_hang, 1); }

int ata_read_sectors(uint32_t lba, uint32_t count, void *buf);
int ata_write_sectors(uint32_t lba, uint32_t count, const void *buf);
int ata_read_sectors(uint32_t lba, uint32_t count, void *buf) {
    g_io += count;
    if (g_io > IO_LIMIT) siglongjmp(g_hang, 1);
    if ((uint64_t)lba + count > IMG_SECTORS) return -1;
    memcpy(buf, g_img + (uint64_t)lba * 512, (size_t)count * 512);
    return 0;
}
int ata_write_sectors(uint32_t lba, uint32_t count, const void *buf) {
    g_io += count;
    if (g_io > IO_LIMIT) siglongjmp(g_hang, 1);
    if ((uint64_t)lba + count > IMG_SECTORS) return -1;
    memcpy(g_img + (uint64_t)lba * 512, buf, (size_t)count * 512);
    return 0;
}

#include "../src/kernel/fat32.c"

void rtc_read(rtc_time_t *t) { memset(t, 0, sizeof(*t)); t->year = 2026; t->month = 9; t->day = 23; t->hour = 12; }
void kprintf(const char *fmt, ...) { (void)fmt; }
int ksnprintf(char *out, size_t cap, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(out, cap, fmt, ap);
    va_end(ap);
    return n < 0 ? 0 : (n >= (int)cap ? (int)cap - 1 : n);
}

static uint64_t g_rng = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return (uint32_t)(g_rng >> 11); }
static uint32_t rn(uint32_t n) { return n ? rnd() % n : 0; }

static void put_file(const char *path, uint32_t size) {
    fat_ent_t e;
    if (fat_create(path, 0, &e) < 0) { printf("seed: cannot create %s\n", path); exit(2); }
    uint8_t buf[4096];
    for (uint32_t off = 0; off < size; ) {
        uint32_t k = size - off < sizeof(buf) ? size - off : (uint32_t)sizeof(buf);
        for (uint32_t i = 0; i < k; i++) buf[i] = (uint8_t)(off + i);
        if (fat_write(&e, off, buf, k) != (int64_t)k) { printf("seed: write %s failed\n", path); exit(2); }
        off += k;
    }
}
static void put_dir(const char *path) {
    fat_ent_t e;
    if (fat_create(path, 1, &e) < 0) { printf("seed: cannot mkdir %s\n", path); exit(2); }
}

// A folder listed in order (fat_readdir resumes where the last call
// stopped) must give the same names as asking for each index alone,
// last to first (every call a full scan).
static long g_listing_diffs;
static void check_listing(const char *path) {
    static fat_dirent_t fwd[600];
    uint32_t n = 0;
    while (n < 600 && fat_readdir(path, n, &fwd[n]) == 0) n++;
    for (uint32_t i = n; i-- > 0; ) {
        fat_dirent_t d;
        if (fat_readdir(path, i, &d) != 0 || strcmp(d.name, fwd[i].name) || d.size != fwd[i].size) {
            if (g_listing_diffs++ < 5) printf("FAIL: listing of %s differs at %u: '%s' vs '%s'\n", path, i, fwd[i].name, d.name);
            return;
        }
    }
}

// Walk a folder: list it, read its files, go into its folders (depth-bounded).
static long g_files, g_dirs, g_bytes;
static void walk_dir(const char *path, int depth) {
    if (depth > 8) return;
    g_dirs++;
    fat_dirent_t d;
    for (uint32_t i = 0; i < 400; i++) {
        if (fat_readdir(path, i, &d) != 0) break;
        if (!strcmp(d.name, ".") || !strcmp(d.name, "..")) continue;
        char sub[1024];
        snprintf(sub, sizeof(sub), "%s/%s", strcmp(path, "/") ? path : "", d.name);
        if (strlen(sub) >= 250) continue;
        if (d.is_dir) { walk_dir(sub, depth + 1); continue; }
        fat_ent_t e;
        if (fat_lookup(sub, &e) != 0) continue;
        g_files++;
        uint8_t buf[8192];
        uint64_t size = e.size > (64u << 10) ? (64u << 10) : e.size;  // the first 64 KiB of each file
        for (uint64_t off = 0; off < size; ) {
            int64_t r = fat_read(&e, off, buf, sizeof(buf));
            if (r <= 0) break;
            off += (uint64_t)r; g_bytes += r;
        }
    }
}

static void damage(uint8_t *img, const uint8_t *seed) {
    memcpy(img, seed, (size_t)IMG_SECTORS * 512);
    // where things are (from the seed's boot sector)
    uint16_t reserved; memcpy(&reserved, seed + 14, 2);
    uint32_t fatsz; memcpy(&fatsz, seed + 36, 4);
    uint32_t fat_off = reserved * 512u, data_off = fat_off + 2 * fatsz * 512u;
    int k = 1 + (int)rn(6);
    while (k--) {
        switch (rn(10)) {
            case 0: img[rn(512)] = (uint8_t)rnd(); break;                              // boot sector byte
            case 1: {                                                                  // boot sector field to an extreme
                static const int offs[] = { 11, 13, 14, 16, 19, 22, 32, 36, 44 };
                int o = offs[rn(9)];
                uint32_t v = rn(2) ? 0xFFFFFFFFu : rn(4) ? rnd() : 0;
                memcpy(img + o, &v, o == 13 || o == 16 ? 1 : (o == 11 || o == 14 || o == 19 || o == 22) ? 2 : 4);
                break;
            }
            case 2: case 3: {                                                          // a FAT entry
                uint32_t c = 2 + rn(600);
                uint32_t v;
                switch (rn(6)) {
                    case 0: v = c; break;                                              // points at itself
                    case 1: v = 2 + rn(600); break;                                    // into another chain (loops, joins)
                    case 2: v = 0; break;
                    case 3: v = 0x0FFFFFF7; break;                                     // bad cluster
                    case 4: v = 1; break;
                    default: v = rnd(); break;
                }
                memcpy(img + fat_off + c * 4, &v, 4);
                break;
            }
            case 4: case 5: {                                                          // a directory entry field
                uint32_t slot = rn(64);
                uint32_t off = data_off + slot * 32;                                   // root folder (cluster 2) and after
                switch (rn(6)) {
                    case 0: img[off] = (uint8_t)rnd(); break;                          // name / deleted / end marker
                    case 1: img[off + 11] = (uint8_t)rnd(); break;                     // attributes (LFN, dir, volume)
                    case 2: { uint16_t v = (uint16_t)rnd(); memcpy(img + off + 20, &v, 2); break; }   // cluster high
                    case 3: { uint16_t v = (uint16_t)rnd(); memcpy(img + off + 26, &v, 2); break; }   // cluster low
                    case 4: { uint32_t v = rn(2) ? 0xFFFFFFFFu : rnd(); memcpy(img + off + 28, &v, 4); break; }   // size
                    default: img[off + 13] = (uint8_t)rnd(); break;                    // LFN checksum
                }
                break;
            }
            case 6: {                                                                  // a loop in the root folder's chain
                uint32_t v = 2;
                memcpy(img + fat_off + 2 * 4, &v, 4);
                break;
            }
            case 7: {                                                                  // a run of random bytes somewhere
                uint32_t off = rn((uint32_t)IMG_SECTORS * 512 - 64);
                for (int i = 0; i < 32; i++) img[off + i] = (uint8_t)rnd();
                break;
            }
            case 8: {                                                                  // an LFN entry with an odd sequence
                uint32_t off = data_off + rn(64) * 32;
                img[off + 11] = 0x0F; img[off] = (uint8_t)(rn(2) ? 0x40 | rn(32) : rn(64));
                break;
            }
            default: {                                                                 // a directory cluster filled with entries, no end
                uint32_t off = data_off + rn(40) * 512;
                for (int s = 0; s < 16; s++) { memset(img + off + s * 32, 'A' + s, 11); img[off + s * 32 + 11] = 0x20; }
                break;
            }
        }
    }
}

int main(int argc, char **argv) {
    long iters = argc > 1 ? atol(argv[1]) : 20000;
    if (argc > 2) g_rng ^= (uint64_t)atoll(argv[2]) * 0x2545F4914F6CDD1Dull;
    setvbuf(stdout, 0, _IOLBF, 0);
    signal(SIGALRM, on_alarm);
    g_img = (uint8_t *)calloc(IMG_SECTORS, 512);
    uint8_t *seed = (uint8_t *)malloc((size_t)IMG_SECTORS * 512);
    // the seed volume, made and filled by the driver itself
    if (fat_mkfs(0, IMG_SECTORS, "FUZZ") < 0 || fat_mount(0, IMG_SECTORS) < 0) { printf("seed: mkfs/mount failed\n"); return 2; }
    put_dir("/Users"); put_dir("/Users/bob"); put_dir("/Users/bob/Documents"); put_dir("/system");
    put_file("/Users/bob/Documents/a rather long file name with spaces.txt", 3000);
    put_file("/Users/bob/small.txt", 10);
    put_file("/system/users.cfg", 700);
    put_file("/big.bin", 200000);
    put_file("/empty.txt", 0);
    char deep[300] = "";
    for (int i = 0; i < 6; i++) { size_t l = strlen(deep); snprintf(deep + l, sizeof(deep) - l, "/deep%d", i); put_dir(deep); }
    for (int i = 0; i < 40; i++) { char p[64]; snprintf(p, sizeof(p), "/Users/bob/file number %02d.dat", i); put_file(p, (uint32_t)(i * 97)); }
    fat_unmount();
    memcpy(seed, g_img, (size_t)IMG_SECTORS * 512);
    // the seed itself must walk cleanly
    g_io = 0;
    if (fat_mount(0, IMG_SECTORS) < 0) { printf("seed does not mount\n"); return 2; }
    check_listing("/"); check_listing("/Users/bob");
    walk_dir("/", 0);
    printf("seed: %ld folders, %ld files, %ld bytes read\n", g_dirs, g_files, g_bytes);
    fat_unmount();

    // v5.6: a big file written in odd chunks reads back exactly, and the
    // time to write it grows with its size, not with its square (every
    // write used to walk the cluster chain from the first cluster).
    {
        static uint8_t ref[1 << 20], back[1 << 20];
        for (uint32_t i = 0; i < sizeof(ref); i++) ref[i] = (uint8_t)(i * 31 + (i >> 9));
        double t[2]; uint32_t sizes[2] = { 1u << 18, 1u << 20 };
        for (int k = 0; k < 2; k++) {
            memcpy(g_img, seed, (size_t)IMG_SECTORS * 512);
            if (fat_mount(0, IMG_SECTORS) < 0) { printf("seed does not mount\n"); return 2; }
            fat_ent_t e;
            if (fat_create("/linear.bin", 0, &e) < 0) { printf("FAIL: linear: cannot create\n"); return 1; }
            clock_t c0 = clock();
            for (uint32_t off = 0; off < sizes[k]; ) {
                uint32_t n = 1 + (off * 7 + 1234) % 3001;
                if (n > sizes[k] - off) n = sizes[k] - off;
                if (fat_write(&e, off, ref + off, n) != (int64_t)n) { printf("FAIL: linear: write at %u\n", off); return 1; }
                off += n;
            }
            t[k] = (double)(clock() - c0) / CLOCKS_PER_SEC;
            // overwrite ranges through another lookup (its cursor starts at 0)
            fat_ent_t w;
            if (fat_lookup("/linear.bin", &w) < 0) { printf("FAIL: linear: lookup\n"); return 1; }
            for (uint32_t off = 5000; off + 700 < sizes[k]; off += 40000) {
                for (uint32_t i = 0; i < 700; i++) ref[off + i] ^= 0x5A;
                if (fat_write(&w, off, ref + off, 700) != 700) { printf("FAIL: linear: overwrite at %u\n", off); return 1; }
            }
            fat_ent_t r;
            if (fat_lookup("/linear.bin", &r) < 0 || r.size != sizes[k]) { printf("FAIL: linear: size %u\n", r.size); return 1; }
            for (uint32_t off = 0; off < sizes[k]; ) {
                uint32_t n = 4096 < sizes[k] - off ? 4096 : sizes[k] - off;
                if (fat_read(&r, off, back + off, n) != (int64_t)n) { printf("FAIL: linear: read at %u\n", off); return 1; }
                off += n;
            }
            if (memcmp(back, ref, sizes[k])) { printf("FAIL: linear: %u bytes read back differ\n", sizes[k]); return 1; }
            for (uint32_t off = 5000; off + 700 < sizes[k]; off += 40000)
                for (uint32_t i = 0; i < 700; i++) ref[off + i] ^= 0x5A;
            fat_unmount();
        }
        double ratio = t[0] > 0 ? t[1] / t[0] : 0;
        printf("linear: 256 KiB written in %.3f s, 1 MiB in %.3f s (x%.1f; 4 is linear, 16 quadratic); both read back exactly\n",
               t[0], t[1], ratio);
        if (t[0] > 0.002 && ratio > 8) { printf("FAIL: writing a file takes time growing faster than its size\n"); return 1; }
    }

    // Fixed case first: the root folder's cluster chain loops back on
    // itself and the cluster holds only entries (no end marker), so a
    // folder scan never reaches an end; looking up a missing name must
    // still return.
    {
        memcpy(g_img, seed, (size_t)IMG_SECTORS * 512);
        uint16_t reserved; memcpy(&reserved, seed + 14, 2);
        uint32_t fatsz; memcpy(&fatsz, seed + 36, 4);
        uint8_t spc = seed[13];
        uint32_t fat_off = reserved * 512u, data_off = fat_off + 2 * fatsz * 512u;
        uint32_t self = 2; memcpy(g_img + fat_off + 2 * 4, &self, 4);
        memcpy(g_img + fat_off + fatsz * 512u + 2 * 4, &self, 4);
        for (uint32_t k = 0; k < spc * 512u / 32; k++) {
            uint8_t *d = g_img + data_off + k * 32;
            memset(d, 0, 32); memset(d, 'A' + (int)(k % 26), 8); memcpy(d + 8, "TXT", 3); d[11] = 0x20;
        }
        // (65 536 entries looked up and listed: about 1 s at -O2, 6.6 s under
        // ASan on a busy machine, v5.4's code as well; an endless loop never
        // ends, so the limit only has to be far above that)
        struct itimerval tv = { {0, 0}, {30, 0} };
        if (sigsetjmp(g_hang, 1)) {
            g_in_round = 0; fat_unmount();
            printf("FAIL: a folder whose clusters loop hangs the lookup\n");
            g_hangs++;
        } else {
            g_io = 0; g_in_round = 1; setitimer(ITIMER_REAL, &tv, 0);
            fat_ent_t e;
            int m = fat_mount(0, IMG_SECTORS);
            int r = m == 0 ? fat_lookup("/no-such-file.txt", &e) : 0;
            fat_dirent_t d; uint32_t n = 0;
            while (m == 0 && n < 1000000 && fat_readdir("/", n, &d) == 0) n++;
            g_in_round = 0;
            { struct itimerval off = { {0, 0}, {0, 0} }; setitimer(ITIMER_REAL, &off, 0); }
            fat_unmount();
            printf("  ok   a folder whose clusters loop: lookup %s, listing stops after %u entries\n", r < 0 ? "fails" : "found?!", n);
        }
    }

    long mounted = 0, refused = 0;
    for (long it = 0; it < iters; it++) {
        damage(g_img, seed);
        g_io = 0;
        struct itimerval tv = { {0, 0}, {2, 0} };
        if (sigsetjmp(g_hang, 1)) {
            g_in_round = 0;
            if (g_hangs++ < 5) {
                char name[64]; snprintf(name, sizeof(name), "build/fuzz_fat32_hang_%ld.img", it);
                FILE *f = fopen(name, "wb"); if (f) { fwrite(g_img, 512, IMG_SECTORS, f); fclose(f); }
                printf("HANG: round %ld took more than 2 s or %ld sector accesses (image saved as %s)\n", it, IO_LIMIT, name);
            }
            fat_unmount();
            continue;
        }
        g_in_round = 1;
        setitimer(ITIMER_REAL, &tv, 0);
        if (fat_mount(0, IMG_SECTORS) < 0) { g_in_round = 0; refused++; continue; }
        mounted++;
        if (rn(4) == 0) { check_listing("/"); check_listing("/Users/bob"); }
        walk_dir("/", 0);
        fat_ent_t e;
        static const char *const paths[] = { "/Users/bob/small.txt", "/nope/x", "/Users/bob/Documents", "/big.bin", "/deep0/deep1/deep2" };
        fat_lookup(paths[rn(5)], &e);
        if (rn(2)) {
            char p[64]; snprintf(p, sizeof(p), "/new%u.txt", rn(1000));
            if (fat_create(p, 0, &e) == 0) {
                uint8_t buf[3000]; memset(buf, 'x', sizeof(buf));
                fat_write(&e, rn(5000), buf, 1 + rn(sizeof(buf)));
                fat_truncate(&e, rn(4000));
            }
            char q[64]; snprintf(q, sizeof(q), "/Users/bob/renamed%u", rn(100));
            fat_rename("/Users/bob/small.txt", q);
            fat_unlink("/empty.txt");
            fat_create("/Users/bob/newdir", 1, &e);
            fat_free_bytes();
        }
        g_in_round = 0;
        { struct itimerval off = { {0, 0}, {0, 0} }; setitimer(ITIMER_REAL, &off, 0); }
        fat_unmount();
        if ((it + 1) % 500 == 0) { printf("fuzz_fat32 %ld/%ld\n", it + 1, iters); fflush(stdout); }
    }
    printf("fuzz_fat32: %ld rounds: %ld mounted, %ld refused, %ld hangs; %ld folders, %ld files, %ld bytes read\n",
           iters, mounted, refused, g_hangs, g_dirs, g_files, g_bytes);
    free(seed); free(g_img);
    if (g_listing_diffs) printf("fuzz_fat32: %ld listings differed\n", g_listing_diffs);
    return g_hangs || g_listing_diffs ? 1 : 0;
}
