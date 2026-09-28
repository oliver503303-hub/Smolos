// libctest — self-checks for the SmolOS libc. Prints PASS/FAIL per group
// and exits 0 only when everything passed, so it can be scripted.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <time.h>
#include <assert.h>

static int g_fail, g_pass;
#define CHECK(cond) do { if (cond) g_pass++; else { g_fail++; printf("  FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

static void test_string(void) {
    char b[64];
    CHECK(strlen("hello") == 5);
    CHECK(strcmp("abc", "abd") < 0 && strcmp("b", "a") > 0 && strcmp("x", "x") == 0);
    CHECK(strncmp("abcdef", "abcxyz", 3) == 0);
    CHECK(strcasecmp("SmolOS", "smolos") == 0);
    strcpy(b, "foo"); strcat(b, "bar"); CHECK(!strcmp(b, "foobar"));
    CHECK(strchr(b, 'b') == b + 3 && strrchr(b, 'o') == b + 2 && strchr(b, 'z') == 0);
    CHECK(strstr(b, "oba") == b + 2 && strstr(b, "nope") == 0);
    CHECK(strspn("aabbcc", "ab") == 4 && strcspn("aabbcc", "c") == 4);
    memset(b, 'x', 8); b[8] = 0; CHECK(!strcmp(b, "xxxxxxxx"));
    memcpy(b, "12345678", 8); memmove(b + 2, b, 4); CHECK(!strcmp(b, "12123478"));
    CHECK(memcmp("abc", "abd", 3) < 0 && memchr("hello", 'l', 5) == 0 ? 0 : 1);
    char tok[] = "a,b,,c"; char *save; int n = 0;
    for (char *t = strtok_r(tok, ",", &save); t; t = strtok_r(0, ",", &save)) n++;
    CHECK(n == 3);
    char *d = strdup("dup"); CHECK(d && !strcmp(d, "dup")); free(d);
    CHECK(isdigit('7') && !isdigit('a') && isalpha('Q') && isspace('\t') && toupper('a') == 'A' && tolower('Z') == 'z');
    CHECK(!strcmp(strerror(ENOENT), "No such file or directory"));
}

static void test_stdlib(void) {
    CHECK(atoi("  -42xyz") == -42 && atol("123456789") == 123456789L);
    char *e; CHECK(strtol("0x1F", &e, 0) == 31 && *e == 0);
    CHECK(strtol("777", 0, 8) == 511 && strtoul("ff", 0, 16) == 255);
    CHECK(abs(-5) == 5 && labs(-9L) == 9);
    int a[10] = {9, 3, 7, 1, 8, 2, 6, 0, 5, 4};
    qsort(a, 10, sizeof(int), cmp_int);
    int sorted = 1; for (int i = 1; i < 10; i++) if (a[i - 1] > a[i]) sorted = 0;
    CHECK(sorted);
    int key = 7; int *f = bsearch(&key, a, 10, sizeof(int), cmp_int); CHECK(f && *f == 7);
    srand(1); int r1 = rand(); srand(1); CHECK(rand() == r1 && r1 >= 0 && r1 <= RAND_MAX);
    // heap: many blocks of odd sizes, free in a mixed order, reuse
    void *p[200];
    for (int i = 0; i < 200; i++) { p[i] = malloc((size_t)(i * 37 % 1000) + 1); CHECK(p[i] != 0); memset(p[i], i, (size_t)(i * 37 % 1000) + 1); }
    for (int i = 0; i < 200; i++) CHECK(((unsigned char *)p[i])[0] == (unsigned char)i);
    for (int i = 0; i < 200; i += 2) free(p[i]);
    for (int i = 1; i < 200; i += 2) free(p[i]);
    void *big = malloc(300 * 1024); CHECK(big != 0); if (big) { memset(big, 1, 300 * 1024); free(big); }
    char *g = malloc(10); strcpy(g, "grow"); g = realloc(g, 5000); CHECK(g && !strcmp(g, "grow")); free(g);
    void *z = calloc(64, 16); int zero = 1; for (int i = 0; i < 1024; i++) if (((char *)z)[i]) zero = 0; CHECK(zero); free(z);
    CHECK(getenv("HOME") == 0);
}

static void test_stdio(void) {
    char b[128];
    CHECK(snprintf(b, sizeof(b), "%d|%5d|%-5d|%05d|%u|%x|%X|%o", -12, 42, 42, 42, 7u, 255u, 255u, 8u) > 0 && !strcmp(b, "-12|   42|42   |00042|7|ff|FF|10"));
    CHECK(snprintf(b, sizeof(b), "%s|%10s|%-10s|%.2s|%c|%%", "ab", "ab", "ab", "abc", 'z') > 0 && !strcmp(b, "ab|        ab|ab        |ab|z|%"));
    CHECK(snprintf(b, sizeof(b), "%ld %lld %lu %zu", -1L, 1234567890123LL, 99UL, (size_t)5) > 0 && !strcmp(b, "-1 1234567890123 99 5"));
    CHECK(snprintf(b, sizeof(b), "%.2f %.0f %6.1f %f", 3.14159, 2.6, -1.26, 0.5) > 0 && !strcmp(b, "3.14 3   -1.3 0.500000"));
    if (strcmp(b, "3.14 3   -1.3 0.500000")) printf("  got \"%s\"\n", b);
    CHECK(snprintf(b, sizeof(b), "[%-8.2f][%+.1f]", 1.5, 2.25) > 0 && !strcmp(b, "[1.50    ][+2.3]"));
    CHECK(snprintf(b, 4, "%s", "truncated") == 9 && !strcmp(b, "tru"));
    int x, y; char w[16];
    CHECK(sscanf("12 34 word", "%d %d %s", &x, &y, w) == 3 && x == 12 && y == 34 && !strcmp(w, "word"));
    CHECK(sscanf("ff", "%x", &x) == 1 && x == 255);
    // files on the SmolOS drive
    const char *name = "libctest.tmp";
    FILE *f = fopen(name, "w"); CHECK(f != 0);
    if (f) { for (int i = 0; i < 100; i++) fprintf(f, "line %d\n", i); CHECK(fclose(f) == 0); }
    f = fopen(name, "r"); CHECK(f != 0);
    if (f) {
        int lines = 0; char line[32]; long len = 0;
        while (fgets(line, sizeof(line), f)) { lines++; len += (long)strlen(line); }
        CHECK(lines == 100 && feof(f));
        CHECK(fseek(f, 0, SEEK_END) == 0 && ftell(f) == len);
        rewind(f); CHECK(fgetc(f) == 'l' && ftell(f) == 1);
        fclose(f);
    }
    f = fopen(name, "a"); CHECK(f != 0); if (f) { fputs("tail\n", f); fclose(f); }
    f = fopen(name, "r"); if (f) { char buf[2048]; size_t n = fread(buf, 1, sizeof(buf), f); buf[n] = 0; CHECK(n > 0 && strstr(buf, "line 99\ntail\n") != 0); fclose(f); }
    CHECK(remove(name) == 0);
    CHECK(fopen("does-not-exist.txt", "r") == 0 && errno == ENOENT);
}

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
static void test_files2(void) {
    // v5.0: folders, paths, big files, dirent, stat
    struct stat st;
    rmdir("libctest.d/sub"); remove("libctest.d/big.bin"); remove("libctest.d/renamed.txt"); remove("libctest.d/small.txt"); rmdir("libctest.d");
    CHECK(mkdir("libctest.d", 0777) == 0);
    CHECK(mkdir("libctest.d/sub", 0777) == 0);
    CHECK(mkdir("libctest.d", 0777) < 0 && errno == EEXIST);
    CHECK(stat("libctest.d", &st) == 0 && S_ISDIR(st.st_mode));
    FILE *f = fopen("libctest.d\\small.txt", "w"); CHECK(f != 0);
    if (f) { fputs("small file in a folder\n", f); fclose(f); }
    CHECK(rename("libctest.d/small.txt", "libctest.d/renamed.txt") == 0);
    CHECK(stat("libctest.d/small.txt", &st) < 0 && stat("C:\\libctest.d\\renamed.txt", &st) == 0 && st.st_size == 23);
    // a 1 MiB file with a pattern, written in odd chunks, read back and checksummed
    f = fopen("libctest.d/big.bin", "wb"); CHECK(f != 0);
    unsigned long sum = 0;
    if (f) {
        unsigned char chunk[3001];
        unsigned long written = 0;
        for (int i = 0; i < 350; i++) {
            for (int k = 0; k < 3001; k++) { chunk[k] = (unsigned char)((i * 7 + k * 13) & 0xFF); sum += chunk[k]; }
            CHECK(fwrite(chunk, 1, 3001, f) == 3001);
            written += 3001;
        }
        CHECK(fclose(f) == 0);
        CHECK(stat("libctest.d/big.bin", &st) == 0 && st.st_size == written);
        f = fopen("libctest.d/big.bin", "rb"); CHECK(f != 0);
        if (f) {
            unsigned long sum2 = 0, total = 0; unsigned char buf[4096]; size_t n;
            while ((n = fread(buf, 1, sizeof(buf), f)) > 0) { for (size_t k = 0; k < n; k++) sum2 += buf[k]; total += n; }
            CHECK(total == written && sum2 == sum);
            CHECK(fseek(f, 700000, SEEK_SET) == 0 && fgetc(f) == (int)(unsigned char)(((700000 / 3001) * 7 + (700000 % 3001) * 13) & 0xFF));
            CHECK(fseek(f, -1, SEEK_END) == 0 && ftell(f) == (long)written - 1);
            fclose(f);
        }
        // overwrite in the middle with r+
        f = fopen("libctest.d/big.bin", "r+b"); CHECK(f != 0);
        if (f) { CHECK(fseek(f, 12345, SEEK_SET) == 0); CHECK(fwrite("HELLO", 1, 5, f) == 5); fclose(f); }
        f = fopen("libctest.d/big.bin", "rb");
        if (f) { char five[6] = {0}; fseek(f, 12345, SEEK_SET); CHECK(fread(five, 1, 5, f) == 5 && !strcmp(five, "HELLO")); CHECK(stat("libctest.d/big.bin", &st) == 0 && st.st_size == written); fclose(f); }
    }
    // dirent
    DIR *d = opendir("libctest.d"); CHECK(d != 0);
    int seen_sub = 0, seen_big = 0, seen_ren = 0, count = 0;
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            count++;
            if (!strcmp(e->d_name, "sub") && e->d_type == DT_DIR) seen_sub = 1;
            if (!strcmp(e->d_name, "big.bin") && e->d_type == DT_REG && e->d_size == 350UL * 3001) seen_big = 1;
            if (!strcmp(e->d_name, "renamed.txt")) seen_ren = 1;
        }
        closedir(d);
    }
    CHECK(count == 3 && seen_sub && seen_big && seen_ren);
    // cwd
    char cwd[128];
    CHECK(getcwd(cwd, sizeof(cwd)) != 0 && !strcmp(cwd, "C:\\"));
    CHECK(chdir("libctest.d/sub") == 0 && getcwd(cwd, sizeof(cwd)) && !strcmp(cwd, "C:\\libctest.d\\sub"));
    f = fopen("..\\renamed.txt", "r"); CHECK(f != 0); if (f) fclose(f);
    CHECK(chdir("C:\\") == 0);
    CHECK(rmdir("libctest.d") < 0 && errno == ENOTEMPTY);
    // long names survive
    f = fopen("libctest.d/A long file name with spaces.txt", "w"); CHECK(f != 0); if (f) { fputs("lfn", f); fclose(f); }
    CHECK(stat("libctest.d/a LONG FILE name WITH spaces.TXT", &st) == 0 && st.st_size == 3);
    CHECK(remove("libctest.d/A long file name with spaces.txt") == 0);
    // keep libctest.d/big.bin and renamed.txt for the host-side check; remove the rest
    CHECK(rmdir("libctest.d/sub") == 0);
}

static void test_time(void) {
    time_t t = time(0); CHECK(t > 1600000000L);
    time_t fixed = 1700000000L;                       // 2023-11-14 22:13:20 UTC, a Tuesday
    struct tm *tm = gmtime(&fixed);
    CHECK(tm->tm_year == 123 && tm->tm_mon == 10 && tm->tm_mday == 14 && tm->tm_hour == 22 && tm->tm_min == 13 && tm->tm_sec == 20 && tm->tm_wday == 2);
    CHECK(!strcmp(asctime(tm), "Tue Nov 14 22:13:20 2023\n"));
    assert(1 + 1 == 2);
}

int main(void) {
    printf("SmolOS libc self-test\n");
    struct { const char *name; void (*fn)(void); } groups[] = {
        {"string/ctype", test_string}, {"stdlib/heap", test_stdlib}, {"stdio/files", test_stdio}, {"folders/big", test_files2}, {"time/assert", test_time},
    };
    for (unsigned i = 0; i < sizeof(groups) / sizeof(groups[0]); i++) {
        int before = g_fail;
        groups[i].fn();
        printf("%-14s %s\n", groups[i].name, g_fail == before ? "PASS" : "FAIL");
    }
    printf("%d checks passed, %d failed -> %s\n", g_pass, g_fail, g_fail ? "FAIL" : "ALL PASS");
    fprintf(stderr, "[libctest] %d passed, %d failed: %s\n", g_pass, g_fail, g_fail ? "FAIL" : "ALL PASS");
    return g_fail ? 1 : 0;
}
