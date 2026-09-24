// Host-side test for ksnprintf (src/kernel/printf.c), v5.5; and v5.6's
// kprintf pieces (at the end).
//
// Before v5.5 a ksnprintf whose output did not fit its buffer never
// advanced its format pointer once the buffer was full and spun for
// billions of rounds (the shell froze on a long unknown command). This
// test runs the real ksnprintf under AddressSanitizer + UBSan:
//
//   1. fixed cases, compared with the C library's snprintf where the
//      formats mean the same;
//   2. every buffer size from 1 to past the full length for random
//      formats: the output must be the prefix of the untruncated one, the
//      return value its length, and nothing may be written past the end
//      (the buffer sits at the end of a malloc for ASan);
//   3. an alarm fails the test if any call takes more than a few seconds.
//
//   gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
//       -Isrc/kernel -Iinclude tools/test_printf.c -o build/test_printf
//   build/test_printf [rounds] [seed]
//
// Not part of the kernel build.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <signal.h>
#include <unistd.h>

// v5.6: kprintf builds its text in a buffer and writes whole pieces
// (serial_write): caught here to check them
static char g_kout[8192];
static int g_koutn, g_kpieces, g_kmax;
void serial_write(const char *s, int n) {
    if (g_koutn + n <= (int)sizeof(g_kout)) { memcpy(g_kout + g_koutn, s, (size_t)n); g_koutn += n; }
    g_kpieces++;
    if (n > g_kmax) g_kmax = n;
}
void serial_putc(char c) { serial_write(&c, 1); }
void serial_puts(const char *s) { while (*s) serial_putc(*s++); }
static void kout_reset(void) { g_koutn = g_kpieces = g_kmax = 0; memset(g_kout, 0, sizeof(g_kout)); }

#include "../src/kernel/printf.c"

static int g_fail, g_checks;
static void expect(int ok, const char *what, const char *detail) {
    g_checks++;
    if (!ok) { g_fail++; fprintf(stderr, "FAIL %s: %s\n", what, detail ? detail : ""); }
}

static void on_alarm(int sig) {
    (void)sig;
    static const char m[] = "FAIL ksnprintf did not return (a truncated format spins)\n";
    if (write(2, m, sizeof(m) - 1) < 0) _exit(2);
    _exit(1);
}

// ksnprintf into a buffer of exactly cap bytes at the end of a malloc
// (the bytes are copied raw: a %c of 0 puts a NUL inside, as in C)
#define CALL(cap_, ...) ({                                          \
    size_t c_ = (cap_);                                             \
    char *m_ = malloc(c_ ? c_ : 1);                                 \
    int r_ = ksnprintf(m_, c_, __VA_ARGS__);                        \
    char *s_ = calloc(1, c_ + 1);                                   \
    if (c_) memcpy(s_, m_, c_);                                     \
    free(m_);                                                       \
    last_ret = r_;                                                  \
    s_; })
static int last_ret;

static uint64_t g_seed = 1;
static uint32_t rnd(void) { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 7; g_seed ^= g_seed << 17; return (uint32_t)g_seed; }

int main(int argc, char **argv) {
    int rounds = argc > 1 ? atoi(argv[1]) : 3000;
    g_seed = argc > 2 ? strtoull(argv[2], 0, 10) : 12345;
    signal(SIGALRM, on_alarm);
    alarm(60);

    // --- 1. fixed cases (formats that mean what the C library means) ---
    struct { const char *fmt; int kind; long long v; const char *s; } fx[] = {
        { "plain text", 0, 0, 0 },
        { "%s|%s", 1, 0, "hello" },
        { "[%10s]", 1, 0, "right" },
        { "[%-10s]", 1, 0, "left" },
        { "%d", 2, -12345, 0 },
        { "%05d", 2, -42, 0 },
        { "%u", 3, 4000000000LL, 0 },
        { "%x", 3, 0xdeadbeef, 0 },
        { "%08X", 3, 0xbeef, 0 },
        { "%lu", 4, 18446744073709551615ULL, 0 },
        { "%ld", 5, -9223372036854775807LL - 1, 0 },
        { "%lx", 4, 0x0123456789abcdefLL, 0 },
        { "100%%", 0, 0, 0 },
        { "%c%c", 6, 'A', 0 },
    };
    for (size_t i = 0; i < sizeof(fx) / sizeof(fx[0]); i++) {
        char want[256], *got;
        switch (fx[i].kind) {
            case 0: snprintf(want, sizeof(want), "%s", !strcmp(fx[i].fmt, "100%%") ? "100%" : fx[i].fmt); got = CALL(256, fx[i].fmt); break;
            case 1: snprintf(want, sizeof(want), fx[i].fmt, fx[i].s, fx[i].s); got = CALL(256, fx[i].fmt, fx[i].s, fx[i].s); break;
            case 2: snprintf(want, sizeof(want), fx[i].fmt, (int)fx[i].v); got = CALL(256, fx[i].fmt, (int)fx[i].v); break;
            case 3: snprintf(want, sizeof(want), fx[i].fmt, (unsigned)fx[i].v); got = CALL(256, fx[i].fmt, (unsigned)fx[i].v); break;
            case 4: snprintf(want, sizeof(want), fx[i].fmt, (unsigned long)fx[i].v); got = CALL(256, fx[i].fmt, (unsigned long)fx[i].v); break;
            case 5: snprintf(want, sizeof(want), fx[i].fmt, (long)fx[i].v); got = CALL(256, fx[i].fmt, (long)fx[i].v); break;
            default: snprintf(want, sizeof(want), fx[i].fmt, (int)fx[i].v, (int)fx[i].v + 1); got = CALL(256, fx[i].fmt, (int)fx[i].v, (int)fx[i].v + 1); break;
        }
        char d[600]; snprintf(d, sizeof(d), "fmt %s: got '%s' want '%s'", fx[i].fmt, got, want);
        expect(!strcmp(got, want) && last_ret == (int)strlen(want), "fixed case", d);
        free(got);
    }
    { char *g = CALL(8, "%p", (void *)0x1234); expect(!strcmp(g, "0x00000"), "%p truncated", g); free(g); }
    { char *g = CALL(64, "%p", (void *)0x1234); expect(!strcmp(g, "0x0000000000001234"), "%p", g); free(g); }
    { char *g = CALL(1, "anything %s", "at all"); expect(!strcmp(g, "") && last_ret == 0, "cap 1", g); free(g); }
    { char *g = CALL(32, "50%"); expect(!strcmp(g, "50%") && last_ret == 3, "a lone % at the end", g); free(g); }
    { char *g = CALL(0, "anything"); expect(last_ret == 0, "cap 0", g); free(g); }
    // the case that froze the shell
    {
        char a0[301]; memset(a0, 'y', 300); a0[300] = 0;
        char *g = CALL(80, "unknown command: %s (try 'help')", a0);
        expect(strlen(g) == 79 && !strncmp(g, "unknown command: yyy", 20) && last_ret == 79, "long unknown command", g);
        free(g);
    }

    // --- 2. random formats at every buffer size ---
    static const char *const pieces[] = { "%s", "%d", "%u", "%x", "%X", "%ld", "%lu", "%lx", "%c", "%%", "%5d", "%-8s", "%08x",
                                          "%12s", "%-3d", "%p", "ab", "text ", "'q'", " (x)", "%z", "%", "%lld" };
    static const char *const strs[] = { "", "a", "hello world", "a much longer string that will not fit in small buffers at all", "(null)" };
    for (int r = 0; r < rounds; r++) {
        char fmt[128] = "";
        int np = 1 + (int)(rnd() % 6);
        for (int k = 0; k < np; k++) {
            const char *p = pieces[rnd() % (sizeof(pieces) / sizeof(pieces[0]))];
            if (strlen(fmt) + strlen(p) + 1 < sizeof(fmt)) strcat(fmt, p);
        }
        // up to 6 arguments of the right kinds do not matter for these
        // checks: every conversion reads a 64-bit slot, so pass 64-bit
        // values and strings where %s/%p could be
        const char *s = strs[rnd() % 5];
        uint64_t v = ((uint64_t)rnd() << 32) | rnd();
        // formats with %s read a pointer: give pointers in every slot that
        // a %s might use, and numbers are read from the same slots (their
        // printed values do not matter, only consistency between sizes)
        #define ARGS s, s, s, s, s, s, s, s
        (void)v;
        char *full = CALL(4096, fmt, ARGS);
        int flen = last_ret;
        expect(flen >= 0 && flen < 4096 && full[flen] == 0, "the output ends at the returned length", fmt);
        for (int cap = 1; cap <= flen + 2; cap++) {
            char *g = CALL((size_t)cap, fmt, ARGS);
            int want = flen < cap - 1 ? flen : cap - 1;
            char d[300]; snprintf(d, sizeof(d), "fmt '%s' cap %d: '%s' vs '%s'", fmt, cap, g, full);
            expect(!memcmp(g, full, (size_t)want) && g[want] == 0 && last_ret == want, "prefix of the full output", d);
            free(g);
        }
        free(full);
    }
    // v5.6: kprintf writes a line in one piece (so what two cores print at
    // once does not mix in it), a long one in 256-byte pieces, the text
    // exactly as before
    kout_reset();
    kprintf("[smp] core %d started (APIC id %u) %s %lx %p\n", 3, 6u, "ok", 0xbeefUL, (void *)0x1000);
    expect(g_kpieces == 1 && !strcmp(g_kout, "[smp] core 3 started (APIC id 6) ok beef 0x0000000000001000\n"),
           "kprintf: a line is one piece, its text exact", g_kout);
    kout_reset();
    char big[601]; for (int i = 0; i < 600; i++) big[i] = (char)('a' + i % 26); big[600] = 0;
    kprintf("<%s>\n", big);
    int ok = g_koutn == 603 && g_kout[0] == '<' && !memcmp(g_kout + 1, big, 600) && !strcmp(g_kout + 601, ">\n");
    expect(ok && g_kpieces == 3 && g_kmax == 256, "kprintf: a 603-byte line in 256-byte pieces, text exact", g_kout);
    kout_reset();
    kprintf("name %s\n", "a\nb\x1b[2Jc");
    expect(!strcmp(g_kout, "name a?b?[2Jc\n"), "kprintf: a line break or escape in an argument shows as '?'", g_kout);
    kout_reset();
    kprintf("");
    expect(g_kpieces == 0, "kprintf: nothing to print writes nothing", "");
    printf("test_printf: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
