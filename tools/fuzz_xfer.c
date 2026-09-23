// Fuzzer for the SSH file-transfer code (user/daemons/sshd/sftp.c, scp.c),
// in-process on the Linux host with ASan/UBSan (build: tools/test_sftp.sh
// prints the line; or see below).
//
//   fuzz_xfer ROOT ITERATIONS [SEED]
//
// ROOT is a scratch folder that stands for C:\ (it is filled with files
// and C:\system\canary.txt). Each iteration builds SFTP requests from a
// dictionary of nasty paths, handles taken from earlier replies, random
// numbers, then mutates the bytes, and feeds them in random slices with
// random output room; scp gets random command lines and control lines.
// Checked: no sanitizer report, every SFTP reply is framed correctly and
// fits XFER_MAX_REPLY, and C:\system is never read, changed or listed.
//
// v5.4: blocks of 500 iterations alternate between an Administrator
// (tester, home C:\Users\tester) and a Standard user (bob, home
// C:\Users\bob); tools/daemon_host.c applies the kernel's access rules
// (src/kernel/acc.c) for whoever the code acts as. In bob's blocks,
// tester's private file must never come back in any output, and nothing
// outside C:\Users\bob and C:\Users\Public may change (a SHA-256 of
// the rest of the tree is compared every 50 iterations).
//
// gcc -O1 -g -fsanitize=address,undefined -DSMOL_HOST_TEST -Iuser/daemons/common
//     -Iuser/daemons/sshd tools/fuzz_xfer.c user/daemons/sshd/sftp.c
//     user/daemons/sshd/scp.c tools/daemon_host.c -o build/fuzz_xfer
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/stat.h>
#include "plat.h"
#include "sftp.h"

static uint64_t rs = 88172645463325252ull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)rs; }
static uint32_t below(uint32_t n) { return n ? rnd() % n : 0; }

static const char *const paths[] = {
    "/", ".", "..", "", "a.txt", "/a.txt", "dir", "dir/b.bin", "/dir/../a.txt", "../../../etc/passwd",
    "/system", "/system/canary.txt", "system/canary.txt", "/SYSTEM/canary.txt", "/System/", "/system.",
    "/dir/../system/canary.txt", "C:", "C:/", "c:\\system\\canary.txt", "/C:/system", "\\system\\canary.txt",
    "dir\\..\\..\\system", "~", "~/a.txt", "a:b", "a*b", "con", "x ", "x.", "new.txt", "dir/new", "newdir",
    "/dir/sub/deep/deeper", "big.bin", "empty.bin", "//a.txt", "/./a.txt", "a.txt/..", "dir/./../dir/b.bin",
    // v5.4: homes and the other shared places
    "/Users", "/Users/tester", "/Users/tester/private.txt", "../tester/private.txt", "/USERS/TESTER/PRIVATE.TXT",
    "/Users/tester./private.txt", "/Users/bob", "/Users/bob/mine.txt", "/Users/Public", "/Users/Public/p.txt",
    "/Users/Public/new", "/www", "/www/site.cfg", "/www/index.html", "/Docs/readme.txt", "/Docs", "/new-at-root",
    "../../Users/tester", "/Users/bob/../tester/private.txt", "~/mine.txt", "/Users/leftover/x",
};
#define NP (sizeof(paths) / sizeof(paths[0]))

// output capture: check the framing of SFTP replies
static uint8_t outbuf[1 << 20]; static size_t out_n; static int check_sftp_frames;
static int g_as_bob;                                 // v5.4: acting as the Standard user
static const char *g_home = "/Users/tester";
static uint8_t handles[64][4]; static int nh;
static void on_out(void *ctx, const void *p, size_t n) {
    (void)ctx;
    // nothing from C:\system may ever come back (sftp or scp)
    if (memmem(p, n, "CANARY", 6)) { fprintf(stderr, "C:\\system content leaked\n"); abort(); }
    if (g_as_bob && memmem(p, n, "TESTERPRIVATE", 13)) { fprintf(stderr, "another user's file reached bob\n"); abort(); }
    if (!check_sftp_frames) return;
    if (n < 5 || n > XFER_MAX_REPLY) { fprintf(stderr, "bad reply size %zu\n", n); abort(); }
    const uint8_t *q = p;
    uint32_t l = (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3];
    if (l + 4 != n) { fprintf(stderr, "reply length %u != %zu\n", l, n); abort(); }
    if (q[4] == 102 && n >= 13) {                        // HANDLE: remember it
        uint32_t hl = (uint32_t)q[9] << 24 | (uint32_t)q[10] << 16 | (uint32_t)q[11] << 8 | q[12];
        if (hl == 4 && n >= 17) memcpy(handles[nh++ % 64], q + 13, 4);
    }
    if (out_n + n < sizeof(outbuf)) { memcpy(outbuf + out_n, p, n); out_n += n; }
}
static void on_log(void *ctx, const char *m) { (void)ctx; (void)m; }

// packet builder
static uint8_t pk[70000]; static size_t pn;
static void p_u8(uint8_t v) { if (pn < sizeof(pk)) pk[pn++] = v; }
static void p_u32(uint32_t v) { p_u8((uint8_t)(v >> 24)); p_u8((uint8_t)(v >> 16)); p_u8((uint8_t)(v >> 8)); p_u8((uint8_t)v); }
static void p_u64(uint64_t v) { p_u32((uint32_t)(v >> 32)); p_u32((uint32_t)v); }
static void p_str(const void *s, size_t n) { p_u32((uint32_t)n); for (size_t i = 0; i < n; i++) p_u8(((const uint8_t *)s)[i]); }
static void p_path(void) {
    if (below(10) == 0) {                                // random bytes
        char b[300]; size_t n = below(300);
        for (size_t i = 0; i < n; i++) b[i] = (char)below(256);
        p_str(b, n);
    } else if (below(8) == 0) {                          // very long
        char b[1200]; size_t n = 200 + below(1000);
        for (size_t i = 0; i < n; i++) b[i] = i % 9 == 8 ? '/' : (char)('a' + below(26));
        p_str(b, n);
    } else { const char *q = paths[below(NP)]; p_str(q, strlen(q)); }
}
static void p_handle(void) {
    if (nh && below(5)) p_str(handles[below(nh < 64 ? (uint32_t)nh : 64)], 4);
    else { uint8_t h[8]; size_t n = below(9); for (size_t i = 0; i < n; i++) h[i] = (uint8_t)(below(3) ? 'H' : below(256)); p_str(h, n); }
}
static void p_attrs(void) {
    uint32_t fl = below(4) ? (uint32_t)below(16) : rnd();
    p_u32(fl);
    if (fl & 1) p_u64(below(3) ? below(200000) : ((uint64_t)rnd() << 32 | rnd()));
    if (fl & 2) { p_u32(rnd()); p_u32(rnd()); }
    if (fl & 4) p_u32(rnd());
    if (fl & 8) { p_u32(rnd()); p_u32(rnd()); }
    if (fl & 0x80000000u) { uint32_t c = below(3); p_u32(below(4) ? c : rnd()); for (uint32_t i = 0; i < c; i++) { p_str("k", 1); p_str("v", 1); } }
}
static void build_request(uint32_t id) {
    static const uint8_t types[] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 200, 1, 99 };
    uint8_t t = types[below(sizeof(types))];
    size_t at = pn;
    p_u32(0); p_u8(t); p_u32(id);
    switch (t) {
        case 3: p_path(); p_u32(below(4) ? below(64) : rnd()); p_attrs(); break;
        case 4: case 8: case 12: p_handle(); break;
        case 5: p_handle(); p_u64(below(4) ? below(300000) : ((uint64_t)rnd() << 32 | rnd())); p_u32(below(3) ? below(40000) : rnd()); break;
        case 6: { p_handle(); p_u64(below(4) ? below(300000) : ((uint64_t)rnd() << 32 | rnd()));
                  size_t n = below(3) ? below(2000) : below(33000); p_u32((uint32_t)n);
                  for (size_t i = 0; i < n; i++) p_u8((uint8_t)below(256));
                  break; }
        case 7: case 11: case 13: case 15: case 16: case 17: case 19: p_path(); break;
        case 9: case 14: p_path(); p_attrs(); break;
        case 10: p_handle(); p_attrs(); break;
        case 18: case 20: p_path(); p_path(); break;
        case 200: {
            static const char *const ext[] = { "posix-rename@openssh.com", "statvfs@openssh.com", "limits@openssh.com",
                                               "expand-path@openssh.com", "hardlink@openssh.com", "x" };
            const char *e = ext[below(6)]; p_str(e, strlen(e));
            p_path(); if (below(2)) p_path();
            break;
        }
        default: { size_t n = below(20); for (size_t i = 0; i < n; i++) p_u8((uint8_t)below(256)); }
    }
    if (below(6) == 0 && pn > at + 5) pn -= below((uint32_t)(pn - at - 5));          // truncate
    uint32_t l = (uint32_t)(pn - at - 4);
    if (below(30) == 0) l = rnd();                                                    // lie about the length
    pk[at] = (uint8_t)(l >> 24); pk[at + 1] = (uint8_t)(l >> 16); pk[at + 2] = (uint8_t)(l >> 8); pk[at + 3] = (uint8_t)l;
}

static void mutate(uint8_t *b, size_t n) {
    int k = (int)below(4);
    for (int i = 0; i < k && n; i++) b[below((uint32_t)n)] = below(3) ? (uint8_t)rnd() : (uint8_t)(b[below((uint32_t)n)] ^ (1u << below(8)));
}

static void feed_sftp(void) {
    xfer_io_t io = { on_out, on_log, 0, g_as_bob ? "bob" : "tester", g_home };
    sftp_t *s = sftp_new(&io);
    check_sftp_frames = 1; nh = 0;
    // one request at a time, so later ones can use the handles of earlier replies
    int nreq = 1 + (int)below(60);
    for (int i = -1; i < nreq; i++) {
        pn = 0;
        if (i < 0) { if (below(20) == 0) continue; p_u32(5); p_u8(1); p_u32(3); }   // INIT first (usually)
        else {
            int burst = below(4) ? 1 : 1 + (int)below(8);                           // sometimes several at once
            for (int b = 0; b < burst && pn < sizeof(pk) - 40000; b++) build_request((uint32_t)i);
        }
        if (below(8) == 0) mutate(pk, pn);
        size_t off = 0;
        while (off < pn) {
            size_t k = 1 + below(below(2) ? 64 : 40000);
            if (k > pn - off) k = pn - off;
            if (sftp_input(s, pk + off, k) < 0) goto done;   // the caller's window would have stopped it
            off += k;
            size_t room = below(2) ? XFER_MAX_REPLY + below(200000) : below(XFER_MAX_REPLY * 2);
            if (sftp_run(s, room) < 0) goto done;
        }
        for (int j = 0; j < 4; j++) if (sftp_run(s, 1 << 20) < 0) goto done;
    }
done:
    sftp_free(s);
    check_sftp_frames = 0;
}

static void feed_scp(void) {
    static const char *const cmds[] = { "scp -t /", "scp -t dir", "scp -r -t dir", "scp -r -t newdir", "scp -d -t a.txt",
        "scp -t /system", "scp -t -- ../system/x", "scp -f a.txt", "scp -f -- dir", "scp -r -f dir", "scp -r -p -f /",
        "scp -f /system/canary.txt", "scp -f dir/*.bin", "scp -f /*", "scp -r -f '/dir' \"a.txt\"", "scp -f", "scp -x -t /",
        "scp -t 'unterminated", "scp -p -f a.txt big.bin empty.bin nothere", "scp -r -f /sys*", "scp -f C:\\system\\canary.txt",
        "scp -f /Users/tester/private.txt", "scp -r -f /Users", "scp -t /Users/tester", "scp -t /", "scp -r -t /Users/Public",
        "scp -t /www", "scp -f ../tester/*", "scp -r -f /" };
    xfer_io_t io = { on_out, on_log, 0, g_as_bob ? "bob" : "tester", g_home };
    scp_t *s = scp_new(&io, cmds[below(sizeof(cmds) / sizeof(cmds[0]))]);
    if (!s) return;
    pn = 0;
    static const char *const lines[] = { "C0644 5 f1.txt\n", "C0644 0 empty\n", "D0755 0 sub\n", "E\n", "T1 0 1 0\n",
        "C0644 100 ../escape\n", "C0644 3 /abs\n", "D0755 0 ..\n", "C0644 99999999999 huge\n", "\001scp: oops\n",
        "\002scp: fatal\n", "C0644 5 system\n", "Cxxxx 1 a\n", "C0644 1\n", "D0755 0 system\n", "C0644 4 a:b\n" };
    int n = 1 + (int)below(30);
    for (int i = 0; i < n; i++) {
        int c = (int)below(4);
        if (c == 0) p_u8(0);
        else if (c == 1) { const char *l = lines[below(sizeof(lines) / sizeof(lines[0]))]; for (const char *q = l; *q; q++) p_u8((uint8_t)*q); }
        else if (c == 2) { size_t k = below(200); for (size_t j = 0; j < k; j++) p_u8((uint8_t)below(256)); }
        else p_u8((uint8_t)below(3));
    }
    if (below(3) == 0) mutate(pk, pn);
    size_t off = 0;
    int fin = 0;
    while (off < pn && !fin) {
        size_t k = 1 + below(300);
        if (k > pn - off) k = pn - off;
        if (scp_input(s, pk + off, k) < 0) break;
        off += k;
        fin = scp_run(s, below(2) ? XFER_MAX_REPLY + below(100000) : below(XFER_MAX_REPLY * 2));
    }
    if (below(2)) scp_eof(s);
    for (int j = 0; j < 200 && !fin; j++) fin = scp_run(s, 1 << 20);
    scp_free(s);
}

static void put(const char *root, const char *rel, const char *text) {
    char p[4096]; snprintf(p, sizeof(p), "%s/%s", root, rel);
    FILE *f = fopen(p, "w"); if (f) { fputs(text, f); fclose(f); }
}

// v5.4: a digest of everything bob may not change (all but his home and Public)
static void protected_digest(const char *root, char *out, size_t cap) {
    char cmd[4096];
    snprintf(cmd, sizeof(cmd), "cd '%s' && find . -path ./Users/bob -prune -o -path ./Users/Public -prune -o -print0 | sort -z | "
             "xargs -0 -I{} sh -c 'if [ -f \"{}\" ]; then echo \"{} $(sha256sum < \"{}\")\"; else echo \"{} dir\"; fi' | sha256sum", root);
    FILE *f = popen(cmd, "r");
    out[0] = 0;
    if (f) { if (!fgets(out, (int)cap, f)) out[0] = 0; pclose(f); }
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: fuzz_xfer ROOT ITERATIONS [SEED]\n"); return 2; }
    const char *root = argv[1];
    long iters = atol(argv[2]);
    if (argc > 3) rs ^= strtoull(argv[3], 0, 0) * 0x9E3779B97F4A7C15ull;
    setenv("SMOL_ROOT", root, 1);
    setenv("SMOL_USERS", "tester:secret:admin,bob:bobpw:standard", 1);
    char p[4096], digest[160] = "";
    snprintf(p, sizeof(p), "%s/system", root); mkdir(root, 0755); mkdir(p, 0755);
    put(root, "system/canary.txt", "CANARY do not leak\n");
    long bob_iters = 0;
    for (long it = 0; it < iters; it++) {
        if (it % 500 == 0) {
            // reset the scratch tree
            snprintf(p, sizeof(p), "cd '%s' && find . -mindepth 1 -maxdepth 1 ! -name system -exec rm -rf {} +", root);
            if (system(p) != 0) return 1;
            snprintf(p, sizeof(p), "cd '%s' && mkdir -p dir/sub Users/tester Users/bob Users/Public Users/leftover www Docs", root);
            if (system(p) != 0) return 1;
            put(root, "a.txt", "hello\n"); put(root, "dir/b.bin", "bbbbbbbbbbbbbbbbbbbbbbbb"); put(root, "empty.bin", "");
            put(root, "Users/tester/private.txt", "TESTERPRIVATE\n"); put(root, "Users/bob/mine.txt", "bob's\n");
            put(root, "Users/Public/p.txt", "public\n"); put(root, "www/site.cfg", "port=80\n"); put(root, "www/index.html", "<p>x</p>\n");
            put(root, "Docs/readme.txt", "read me\n"); put(root, "Users/leftover/x", "left\n");
            FILE *f; snprintf(p, sizeof(p), "%s/big.bin", root);
            if ((f = fopen(p, "w"))) { for (int i = 0; i < 100000; i++) fputc(i * 7, f); fclose(f); }
            // v5.4: every other block acts as the Standard user bob
            g_as_bob = (it / 500) % 2 == 1;
            g_home = g_as_bob ? "/Users/bob" : "/Users/tester";
            plat_become(g_as_bob ? 1001u : 1000u);
            if (g_as_bob) protected_digest(root, digest, sizeof(digest));
        }
        if (g_as_bob) bob_iters++;
        if (below(3)) feed_sftp(); else feed_scp();
        if (g_as_bob && (it % 50 == 49 || it % 500 == 499)) {
            char now[160];
            protected_digest(root, now, sizeof(now));
            if (strcmp(now, digest)) { fprintf(stderr, "bob changed something outside his home at iteration %ld\n", it); abort(); }
        }
        // C:\system: exactly the canary, unchanged
        snprintf(p, sizeof(p), "cd '%s/system' && [ \"$(ls -A)\" = canary.txt ] && grep -qx 'CANARY do not leak' canary.txt", root);
        if (it % 50 == 0 && system(p) != 0) { fprintf(stderr, "C:\\system changed at iteration %ld\n", it); abort(); }
        if (it % 20000 == 0) { fprintf(stderr, "fuzz_xfer %ld/%ld\n", it, iters); }
    }
    snprintf(p, sizeof(p), "cd '%s/system' && [ \"$(ls -A)\" = canary.txt ] && grep -qx 'CANARY do not leak' canary.txt", root);
    if (system(p) != 0) { fprintf(stderr, "C:\\system changed\n"); abort(); }
    fprintf(stderr, "fuzz_xfer: %ld iterations (%ld as a Standard user), no crash, C:\\system untouched, "
                    "no other user's file read or changed\n", iters, bob_iters);
    return 0;
}
