// SmolOS v5.4 — host test for the account list parser (src/kernel/users_db.c).
//
//   gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Isrc/kernel \
//       tools/test_users.c -lz -o build/test_users
//   build/test_users [ITERATIONS] [SEED]
//
// 1. Tables: good files load, every kind of damage is refused, password
//    record shapes, users_db_format() never writes past `cap`.
// 2. Round trips: random valid account lists survive format -> parse.
// 3. Differential fuzzing: formatted files are mutated (bytes flipped,
//    inserted, deleted, lines swapped, doubled or cut) and most of the
//    time given a correct checksum again, so the mutations reach the
//    line parser; users_db_parse() must agree with an independent
//    reference parser written from the file format description (strtoul,
//    zlib's crc32) on accept/refuse and on every field, and whatever it
//    accepts must obey the invariants and format back to the same list.
// Every buffer handed to the parser is a malloc'd copy of exactly the
// input length, so AddressSanitizer catches a read past the end.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <zlib.h>
#include "acc.h"
#include "users_db.h"
#include "../src/kernel/acc.c"
#include "../src/kernel/users_db.c"

static long g_checks, g_fail;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static uint64_t g_rng = 88172645463325252ull;
static uint32_t rnd(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return (uint32_t)(g_rng >> 16); }
static uint32_t rn(uint32_t n) { return n ? rnd() % n : 0; }

// parse a copy of exactly n bytes (ASan sees any over-read)
static int parse_exact(const char *text, size_t n, users_db_t *db) {
    char *c = malloc(n ? n : 1);
    memcpy(c, text, n);
    int r = users_db_parse(c, n, db);
    free(c);
    return r;
}

// ---------------------------------------------------------------- reference parser
// Written from the format comment at the top of users_db.c, not from its code.
typedef struct { int ok; users_db_t db; } ref_t;

static int ref_digits(const char *s, size_t n, long *out) {       // 1..9 decimal digits
    if (n < 1 || n > 9) return 0;
    char b[16]; memcpy(b, s, n); b[n] = 0;
    for (size_t i = 0; i < n; i++) if (!isdigit((unsigned char)b[i])) return 0;
    *out = strtol(b, 0, 10);
    return 1;
}
static int ref_lowhex(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) if (!strchr("0123456789abcdef", s[i]) || !s[i]) return 0;
    return 1;
}
static int ref_rec(const char *r) {
    size_t n = strlen(r);
    if (n == 0 || !strcmp(r, "!")) return 1;
    if (n >= USER_REC_MAX) return 0;
    if (!strncmp(r, "fnv1a$", 6)) return n == 22 && ref_lowhex(r + 6, 16);
    if (strncmp(r, "pbkdf2-sha256$", 14)) return 0;
    const char *it = r + 14, *d1 = strchr(it, '$');
    if (!d1) return 0;
    long iter;
    if (!ref_digits(it, (size_t)(d1 - it), &iter) || iter < 1 || iter > 2000000) return 0;
    const char *salt = d1 + 1, *d2 = strchr(salt, '$');
    if (!d2 || d2 - salt != 32 || !ref_lowhex(salt, 32)) return 0;
    return strlen(d2 + 1) == 64 && ref_lowhex(d2 + 1, 64);
}
static int ref_user(const char *v, size_t n, users_rec_t *u) {
    char b[400];
    if (n >= sizeof(b)) return 0;                  // longer than any valid line
    memcpy(b, v, n); b[n] = 0;
    if (strlen(b) != n) return 0;                  // a NUL inside
    for (size_t i = 0; i < n; i++) if ((unsigned char)b[i] < 0x21 || (unsigned char)b[i] > 0x7E) return 0;
    char *f[5]; int k = 0; char *p = b;
    f[k++] = p;
    while ((p = strchr(p, ':'))) { if (k == 5) return 0; *p++ = 0; f[k++] = p; }
    if (k != 5) return 0;
    long uid;
    if (!ref_digits(f[0], strlen(f[0]), &uid) || uid < 1000 || uid > 0xFFFFFF) return 0;
    if (strlen(f[1]) >= USER_NAME_MAX || !acc_name_valid(f[1])) return 0;
    int admin;
    if (!strcmp(f[2], "admin")) admin = 1; else if (!strcmp(f[2], "standard")) admin = 0; else return 0;
    if (!ref_rec(f[3])) return 0;
    if (strlen(f[4]) != 0 && (strlen(f[4]) != 32 || !ref_lowhex(f[4], 32))) return 0;
    memset(u, 0, sizeof(*u));
    u->uid = (uint32_t)uid; strcpy(u->name, f[1]); u->admin = admin; strcpy(u->rec, f[3]); strcpy(u->nthash, f[4]);
    return 1;
}
static void ref_parse(const char *t, size_t len, ref_t *r) {
    memset(r, 0, sizeof(*r));
    if (len == 0 || len > 65536) return;
    size_t L = len;
    if (t[L - 1] == '\n') L--;                     // at most one newline after the checksum line
    if (L < 12) return;
    size_t endpos = L - 12;
    if (endpos > 0 && t[endpos - 1] != '\n') return;
    if (memcmp(t + endpos, "end=", 4) || !ref_lowhex(t + endpos + 4, 8)) return;
    char hx[9]; memcpy(hx, t + endpos + 4, 8); hx[8] = 0;
    if ((uint32_t)strtoul(hx, 0, 16) != (uint32_t)crc32(0L, (const Bytef *)t, (uInt)endpos)) return;
    users_db_t d; memset(&d, 0, sizeof(d));
    int ver = 0, next = 0;
    size_t pos = 0;
    while (pos < endpos) {
        const char *nl = memchr(t + pos, '\n', endpos - pos);
        if (!nl) return;
        size_t ll = (size_t)(nl - (t + pos));
        const char *line = t + pos;
        pos += ll + 1;
        if (ll && line[ll - 1] == '\r') ll--;
        if (ll == 0 || line[0] == '#') continue;
        const char *eq = memchr(line, '=', ll);
        if (!eq) return;
        size_t kl = (size_t)(eq - line), vl = ll - kl - 1;
        long v;
        if (kl == 7 && !memcmp(line, "version", 7)) {
            if (!ref_digits(eq + 1, vl, &v) || v != 1) return;
            ver = 1;
        } else if (kl == 8 && !memcmp(line, "next_uid", 8)) {
            if (!ref_digits(eq + 1, vl, &v) || v < 1000 || v > 0x1000000) return;
            d.next_uid = (uint32_t)v; next = 1;
        } else if (kl == 11 && !memcmp(line, "www_editors", 11)) {
            if (!ref_digits(eq + 1, vl, &v) || v > 1) return;
            d.www_editors = (int)v;
        } else if (kl == 4 && !memcmp(line, "user", 4)) {
            if (d.n == USERS_MAX || !ref_user(eq + 1, vl, &d.u[d.n])) return;
            d.n++;
        }
    }
    if (!ver || !next || d.n == 0) return;
    int admins = 0;
    for (int i = 0; i < d.n; i++) {
        admins += d.u[i].admin;
        if (d.u[i].uid >= d.next_uid) return;
        for (int j = 0; j < i; j++) {
            if (d.u[i].uid == d.u[j].uid || !strcasecmp(d.u[i].name, d.u[j].name)) return;
        }
    }
    if (!admins) return;
    r->ok = 1; r->db = d;
}

// ---------------------------------------------------------------- helpers
static int db_equal(const users_db_t *a, const users_db_t *b, char *why, size_t cap) {
    if (a->n != b->n) { snprintf(why, cap, "n %d vs %d", a->n, b->n); return 0; }
    if (a->next_uid != b->next_uid) { snprintf(why, cap, "next_uid %u vs %u", a->next_uid, b->next_uid); return 0; }
    if (a->www_editors != b->www_editors) { snprintf(why, cap, "www_editors"); return 0; }
    for (int i = 0; i < a->n; i++) {
        const users_rec_t *x = &a->u[i], *y = &b->u[i];
        if (x->uid != y->uid || strcmp(x->name, y->name) || x->admin != y->admin || strcmp(x->rec, y->rec) || strcmp(x->nthash, y->nthash)) {
            snprintf(why, cap, "account %d: %u:%s:%d:%s:%s vs %u:%s:%d:%s:%s", i, x->uid, x->name, x->admin, x->rec, x->nthash,
                     y->uid, y->name, y->admin, y->rec, y->nthash);
            return 0;
        }
    }
    return 1;
}
static int invariants(const users_db_t *d, char *why, size_t cap) {
    if (d->n < 1 || d->n > USERS_MAX) { snprintf(why, cap, "n=%d", d->n); return 0; }
    if (d->next_uid < ACC_UID_FIRST) { snprintf(why, cap, "next_uid=%u", d->next_uid); return 0; }
    int admins = 0;
    for (int i = 0; i < d->n; i++) {
        const users_rec_t *u = &d->u[i];
        if (u->uid < ACC_UID_FIRST || u->uid >= d->next_uid) { snprintf(why, cap, "uid %u", u->uid); return 0; }
        if (!acc_name_valid(u->name)) { snprintf(why, cap, "name '%s'", u->name); return 0; }
        if (!users_rec_valid(u->rec) || !ref_rec(u->rec)) { snprintf(why, cap, "rec '%s'", u->rec); return 0; }
        size_t hl = strlen(u->nthash);
        if (hl != 0 && (hl != 32 || !ref_lowhex(u->nthash, 32))) { snprintf(why, cap, "nthash '%s'", u->nthash); return 0; }
        if (u->admin != 0 && u->admin != 1) { snprintf(why, cap, "admin=%d", u->admin); return 0; }
        admins += u->admin;
        for (int j = 0; j < i; j++)
            if (d->u[j].uid == u->uid || !strcasecmp(d->u[j].name, u->name)) { snprintf(why, cap, "duplicate %s", u->name); return 0; }
    }
    if (!admins) { snprintf(why, cap, "no Administrator"); return 0; }
    return 1;
}
static void randhex(char *o, int n) { for (int i = 0; i < n; i++) o[i] = "0123456789abcdef"[rn(16)]; o[n] = 0; }
static void rand_name(char *o) {
    static const char set[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-";
    do {
        int n = 1 + (int)rn(20);
        for (int i = 0; i < n; i++) o[i] = set[rn(sizeof(set) - 1)];
        o[n] = 0;
    } while (!acc_name_valid(o));
}
static void rand_rec(char *o) {
    switch (rn(4)) {
        case 0: o[0] = 0; break;
        case 1: strcpy(o, "!"); break;
        case 2: { char s[33], k[65]; randhex(s, 32); randhex(k, 64);
                  sprintf(o, "pbkdf2-sha256$%u$%s$%s", 1 + rn(2000000), s, k); break; }
        default: strcpy(o, "fnv1a$"); randhex(o + 6, 16); break;
    }
}
static void rand_db(users_db_t *d) {
    memset(d, 0, sizeof(*d));
    d->n = 1 + (int)rn(USERS_MAX);
    uint32_t uid = ACC_UID_FIRST + rn(50);
    for (int i = 0; i < d->n; i++) {
        users_rec_t *u = &d->u[i];
        u->uid = uid; uid += 1 + rn(1000);
        int dup;
        do {
            rand_name(u->name);
            dup = 0;
            for (int j = 0; j < i; j++) if (!strcasecmp(d->u[j].name, u->name)) dup = 1;
        } while (dup);
        u->admin = (int)rn(2);
        rand_rec(u->rec);
        if (rn(2)) randhex(u->nthash, 32);
    }
    d->u[rn((uint32_t)d->n)].admin = 1;
    d->next_uid = uid + rn(5);
    d->www_editors = (int)rn(2);
}
// text with a fresh checksum line for `body` (a body ending in "\n")
static size_t with_crc(const char *body, size_t bl, char *out, size_t cap) {
    if (bl + 14 > cap) return 0;
    memcpy(out, body, bl);
    uint32_t c = users_crc32(body, bl);
    sprintf(out + bl, "end=%08x\n", c);
    return bl + 13;
}

// ---------------------------------------------------------------- tables
static const char *GOOD_BODY =
    "# SmolOS user accounts\n"
    "version=1\n"
    "next_uid=1003\n"
    "www_editors=1\n"
    "user=1000:Oliver:admin:pbkdf2-sha256$50000$00112233445566778899aabbccddeeff$"
        "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f:8846f7eaee8fb117ad06bdd830b7586c\n"
    "user=1001:bob:standard::\n"
    "user=1002:old.one:standard:fnv1a$0123456789abcdef:\n";

static int parse_body(const char *body, users_db_t *db) {
    char buf[8192];
    size_t n = with_crc(body, strlen(body), buf, sizeof(buf));
    return parse_exact(buf, n, db);
}
static void expect_body(const char *what, const char *body, int want) {
    users_db_t db; ref_t r;
    char buf[8192];
    size_t n = with_crc(body, strlen(body), buf, sizeof(buf));
    int got = parse_exact(buf, n, &db);
    ref_parse(buf, n, &r);
    CHECK((got == 0) == want, "%s: parser %s", what, got == 0 ? "accepted" : "refused");
    CHECK(r.ok == want, "%s: reference %s", what, r.ok ? "accepted" : "refused");
    if (got < 0) { users_db_t z; memset(&z, 0, sizeof(z)); CHECK(!memcmp(&z, &db, sizeof(db)), "%s: db not emptied", what); }
}
// replace the first occurrence of `from` in GOOD_BODY
static void expect_edit(const char *what, const char *from, const char *to, int want) {
    char b[4096];
    const char *p = strstr(GOOD_BODY, from);
    if (!p) { g_checks++; g_fail++; printf("FAIL: test bug: '%s' not in GOOD_BODY\n", from); return; }
    size_t pre = (size_t)(p - GOOD_BODY);
    snprintf(b, sizeof(b), "%.*s%s%s", (int)pre, GOOD_BODY, to, p + strlen(from));
    expect_body(what, b, want);
}

static void tables(void) {
    users_db_t db;
    CHECK(parse_body(GOOD_BODY, &db) == 0, "good file refused");
    CHECK(db.n == 3 && db.next_uid == 1003 && db.www_editors == 1, "good file fields");
    CHECK(db.u[0].uid == 1000 && !strcmp(db.u[0].name, "Oliver") && db.u[0].admin == 1 && !strcmp(db.u[0].nthash, "8846f7eaee8fb117ad06bdd830b7586c"), "account 0");
    CHECK(db.u[1].uid == 1001 && !strcmp(db.u[1].name, "bob") && db.u[1].admin == 0 && !db.u[1].rec[0] && !db.u[1].nthash[0], "account 1");
    CHECK(!strcmp(db.u[2].rec, "fnv1a$0123456789abcdef"), "account 2");

    // the checksum line
    {
        char buf[8192]; size_t n = with_crc(GOOD_BODY, strlen(GOOD_BODY), buf, sizeof(buf));
        CHECK(parse_exact(buf, n, &db) == 0, "with final newline");
        CHECK(parse_exact(buf, n - 1, &db) == 0, "without final newline");
        CHECK(parse_exact(buf, n - 2, &db) < 0, "checksum cut short");
        CHECK(parse_exact(buf, strlen(GOOD_BODY), &db) < 0, "no checksum line (file cut before it)");
        for (size_t cut = 0; cut < n - 1; cut++) CHECK(parse_exact(buf, cut, &db) < 0, "cut at %zu accepted", cut);
        char b2[8192]; memcpy(b2, buf, n); b2[n - 2] ^= 1;
        CHECK(parse_exact(b2, n, &db) < 0, "wrong checksum");
        memcpy(b2, buf, n); b2[20] ^= 0x20;
        CHECK(parse_exact(b2, n, &db) < 0, "body changed after the checksum was made");
        memcpy(b2, buf, n); memcpy(b2 + n, "\n", 1);
        CHECK(parse_exact(b2, n + 1, &db) < 0, "two newlines after the checksum");
        memcpy(b2, buf, n); memcpy(b2 + n, "x=1\n", 4);
        CHECK(parse_exact(b2, n + 4, &db) < 0, "a line after the checksum");
        {   // the right checksum in uppercase hex digits
            memcpy(b2, buf, n);
            sprintf(b2 + n - 13, "end=%08X\n", users_crc32(buf, n - 13));
            if (memcmp(b2, buf, n)) CHECK(parse_exact(b2, n, &db) < 0, "uppercase checksum");
        }
        CHECK(parse_exact("", 0, &db) < 0, "empty file");
        CHECK(users_db_parse(NULL, 5, &db) < 0, "NULL text");
        CHECK(parse_exact("end=00000000\n", 13, &db) < 0, "only a checksum line");
        char big[70000]; memset(big, '#', sizeof(big));
        CHECK(parse_exact(big, sizeof(big), &db) < 0, "over 64 KiB");
    }
    // line endings and comments
    {
        char b[4096], *o = b;
        for (const char *p = GOOD_BODY; *p; p++) { if (*p == '\n') *o++ = '\r'; *o++ = *p; }
        *o = 0;
        expect_body("CRLF lines", b, 1);
        expect_edit("blank lines", "version=1\n", "\n\nversion=1\n\n", 1);
        expect_edit("comment in the middle", "version=1\n", "version=1\n# note: x=y:z\n", 1);
        expect_edit("unknown key ignored", "version=1\n", "version=1\ntheme=blue\n", 1);
        expect_edit("unknown key with odd bytes ignored", "version=1\n", "version=1\nx=\x01\xff\n", 1);
        expect_edit("line without =", "version=1\n", "version=1\nnonsense\n", 0);
        expect_edit("bare CR line is empty", "version=1\n", "version=1\n\r\n", 1);
        expect_edit("key with a space", "version=1\n", "version =1\n", 0);
    }
    // header keys
    expect_edit("version 2", "version=1", "version=2", 0);
    expect_edit("version with leading zeros", "version=1", "version=0001", 1);
    expect_edit("version empty", "version=1", "version=", 0);
    expect_edit("no version", "version=1\n", "", 0);
    expect_edit("no next_uid", "next_uid=1003\n", "", 0);
    expect_edit("next_uid below 1000", "next_uid=1003", "next_uid=999", 0);
    expect_edit("next_uid too large", "next_uid=1003", "next_uid=16777217", 0);
    expect_edit("next_uid 10 digits", "next_uid=1003", "next_uid=0000001003", 0);
    expect_edit("next_uid equal to a uid", "next_uid=1003", "next_uid=1002", 0);
    expect_edit("next_uid signed", "next_uid=1003", "next_uid=+1003", 0);
    expect_edit("next_uid twice (last wins)", "next_uid=1003\n", "next_uid=1000\nnext_uid=1003\n", 1);
    expect_edit("next_uid twice, last too small", "next_uid=1003\n", "next_uid=1003\nnext_uid=1001\n", 0);
    expect_edit("www_editors 2", "www_editors=1", "www_editors=2", 0);
    expect_edit("www_editors absent is 0", "www_editors=1\n", "", 1);
    expect_edit("www_editors text", "www_editors=1", "www_editors=yes", 0);
    // user lines
    expect_edit("uid below 1000", "user=1001:bob", "user=999:bob", 0);
    expect_edit("uid with a sign", "user=1001:bob", "user=+1001:bob", 0);
    expect_edit("uid empty", "user=1001:bob", "user=:bob", 0);
    expect_edit("duplicate uid", "user=1001:bob", "user=1000:bob", 0);
    expect_edit("duplicate name", "user=1001:bob", "user=1001:OLIVER", 0);
    expect_edit("reserved name", "user=1001:bob", "user=1001:Public", 0);
    expect_edit("reserved name nul", "user=1001:bob", "user=1001:NUL", 0);
    expect_edit("name with a space", "user=1001:bob", "user=1001:b ob", 0);
    expect_edit("name with a backslash", "user=1001:bob", "user=1001:b\\ob", 0);
    expect_edit("name 20 chars", "user=1001:bob", "user=1001:abcdefghijklmnopqrst", 1);
    expect_edit("name 21 chars", "user=1001:bob", "user=1001:abcdefghijklmnopqrstu", 0);
    expect_edit("name ..", "user=1001:bob", "user=1001:..", 0);
    expect_edit("name starting with -", "user=1001:bob", "user=1001:-bob", 0);
    expect_edit("name ending with .", "user=1001:bob", "user=1001:bob.", 0);
    expect_edit("empty name", "user=1001:bob", "user=1001:", 0);
    expect_edit("type Admin", ":admin:", ":Admin:", 0);
    expect_edit("type empty", ":standard::", "::::", 0);
    expect_edit("four fields", "user=1001:bob:standard::", "user=1001:bob:standard:", 0);
    expect_edit("six fields", "user=1001:bob:standard::", "user=1001:bob:standard:::", 0);
    expect_edit("tab in a user line", "user=1001:bob:standard::", "user=1001:bob:standard::\t", 0);
    expect_edit("no Administrator", ":admin:", ":standard:", 0);
    expect_edit("locked record", "user=1001:bob:standard::", "user=1001:bob:standard:!:", 1);
    expect_edit("record !!", "user=1001:bob:standard::", "user=1001:bob:standard:!!:", 0);
    expect_edit("fnv uppercase", "fnv1a$0123456789abcdef", "fnv1a$0123456789ABCDEF", 0);
    expect_edit("fnv short", "fnv1a$0123456789abcdef", "fnv1a$0123456789abcde", 0);
    expect_edit("pbkdf2 iterations 0", "$50000$", "$0$", 0);
    expect_edit("pbkdf2 iterations 2000001", "$50000$", "$2000001$", 0);
    expect_edit("pbkdf2 iterations 2000000", "$50000$", "$2000000$", 1);
    expect_edit("pbkdf2 iterations empty", "$50000$", "$$", 0);
    expect_edit("pbkdf2 salt short", "00112233445566778899aabbccddeeff$", "00112233445566778899aabbccddee$", 0);
    expect_edit("pbkdf2 salt uppercase", "00112233445566778899aabbccddeeff$", "00112233445566778899AABBCCDDEEFF$", 0);
    expect_edit("pbkdf2 key long", "1e1f:8846", "1e1f00:8846", 0);
    expect_edit("pbkdf2 other hash", "pbkdf2-sha256$", "pbkdf2-sha1$", 0);
    expect_edit("nthash uppercase", "8846f7eaee8fb117ad06bdd830b7586c", "8846F7EAEE8FB117AD06BDD830B7586C", 0);
    expect_edit("nthash short", "8846f7eaee8fb117ad06bdd830b7586c", "8846f7eaee8fb117ad06bdd830b758", 0);
    {   // 16 accounts is the most
        char b[8192]; int o = snprintf(b, sizeof(b), "version=1\nnext_uid=2000\n");
        for (int i = 0; i < USERS_MAX; i++) o += snprintf(b + o, sizeof(b) - (size_t)o, "user=%d:u%d:admin::\n", 1000 + i, i);
        expect_body("16 accounts", b, 1);
        snprintf(b + o, sizeof(b) - (size_t)o, "user=1999:u99:admin::\n");
        expect_body("17 accounts", b, 0);
    }
    // users_rec_valid
    CHECK(users_rec_valid("") && users_rec_valid("!") && !users_rec_valid(NULL) && !users_rec_valid("x"), "rec basics");
    CHECK(!users_rec_valid("pbkdf2-sha256$"), "rec prefix only");
    // users_db_format: exact size, and every smaller cap refused without writing past it
    {
        parse_body(GOOD_BODY, &db);
        char ref[8192];
        int n = users_db_format(&db, ref, sizeof(ref));
        CHECK(n > 0 && (size_t)n == strlen(ref), "format length");
        for (size_t cap = 0; cap <= (size_t)n + 1; cap++) {
            char *b = malloc(cap ? cap : 1);
            int r = users_db_format(&db, cap ? b : NULL, cap);
            if (cap >= (size_t)n + 1) CHECK(r == n && !memcmp(b, ref, (size_t)n + 1), "format with cap %zu", cap);
            else CHECK(r < 0, "format with cap %zu should fail", cap);
            free(b);
        }
        users_db_t back;
        CHECK(parse_exact(ref, (size_t)n, &back) == 0, "formatted file parses");
        char why[400];
        CHECK(db_equal(&db, &back, why, sizeof(why)), "format/parse: %s", why);
    }
}

// ---------------------------------------------------------------- fuzz
static size_t mutate(char *b, size_t n, size_t cap) {
    int k = 1 + (int)rn(4);
    static const char interesting[] = "\n\r:=$#!0189afAFz \t\x00\x7f\xff.-_";
    while (k--) {
        switch (rn(9)) {
            case 0: if (n) b[rn((uint32_t)n)] ^= (char)(1u << rn(8)); break;
            case 1: if (n) b[rn((uint32_t)n)] = interesting[rn(sizeof(interesting) - 1)]; break;
            case 2: if (n < cap) { size_t at = rn((uint32_t)n + 1); memmove(b + at + 1, b + at, n - at); b[at] = interesting[rn(sizeof(interesting) - 1)]; n++; } break;
            case 3: if (n) { size_t at = rn((uint32_t)n), len = 1 + rn(8); if (at + len > n) len = n - at; memmove(b + at, b + at + len, n - at - len); n -= len; } break;
            case 4: n = rn((uint32_t)n + 1); break;                                // cut short
            case 5: {                                                              // double a line
                if (!n) break;
                size_t s = rn((uint32_t)n); while (s > 0 && b[s - 1] != '\n') s--;
                size_t e = s; while (e < n && b[e] != '\n') e++;
                if (e < n) e++;
                size_t len = e - s;
                if (n + len <= cap) { memmove(b + e + len, b + e, n - e); memcpy(b + e, b + s, len); n += len; }
                break;
            }
            case 6: {                                                              // drop a line
                if (!n) break;
                size_t s = rn((uint32_t)n); while (s > 0 && b[s - 1] != '\n') s--;
                size_t e = s; while (e < n && b[e] != '\n') e++;
                if (e < n) e++;
                memmove(b + s, b + e, n - e); n -= e - s;
                break;
            }
            case 7: {                                                              // a number field changed
                for (int tries = 0; tries < 8 && n; tries++) {
                    size_t at = rn((uint32_t)n);
                    if (b[at] >= '0' && b[at] <= '9') { b[at] = (char)('0' + rn(10)); break; }
                }
                break;
            }
            default: {                                                             // splice in a known line
                static const char *const lines[] = { "user=1000:x:admin::\n", "next_uid=1000\n", "version=1\n", "www_editors=1\n",
                    "user=16777215:big:standard:!:\n", "user=1005:Bob:admin:fnv1a$ffffffffffffffff:\n", "#\n", "=\n", "user=\n" };
                const char *L = lines[rn(sizeof(lines) / sizeof(lines[0]))];
                size_t len = strlen(L), at = rn((uint32_t)n + 1);
                while (at > 0 && b[at - 1] != '\n') at--;
                if (n + len <= cap) { memmove(b + at + len, b + at, n - at); memcpy(b + at, L, len); n += len; }
                break;
            }
        }
    }
    return n;
}

int main(int argc, char **argv) {
    long iters = argc > 1 ? atol(argv[1]) : 200000;
    if (argc > 2) g_rng ^= (uint64_t)atoll(argv[2]) * 0x9E3779B97F4A7C15ull;
    tables();
    long before = g_fail;
    printf("tables: %ld checks, %ld failed\n", g_checks, g_fail);

    long accepted = 0, refused = 0, fixed_crc = 0, mismatch = 0;
    static char text[20000], mut[20000];
    for (long it = 0; it < iters && mismatch < 20; it++) {
        users_db_t d, back; char why[400];
        rand_db(&d);
        int n = users_db_format(&d, text, sizeof(text));
        CHECK(n > 0, "format failed");
        if (n <= 0) continue;
        CHECK(parse_exact(text, (size_t)n, &back) == 0 && db_equal(&d, &back, why, sizeof(why)), "round trip %ld: %s", it, why);

        // mutate the body, usually with a new valid checksum
        size_t bl = (size_t)n - 13;                          // without "end=xxxxxxxx\n"
        memcpy(mut, text, bl);
        size_t ml = mutate(mut, bl, 12000);
        size_t tl;
        if (rn(8)) {                                          // make the checksum right again
            if (ml && mut[ml - 1] != '\n' && rn(4)) mut[ml++] = '\n';
            tl = with_crc(mut, ml, text, sizeof(text)); fixed_crc++;
        } else {                                              // as is, plus the old checksum line (mostly wrong now)
            memcpy(text, mut, ml);
            tl = ml;
            if (rn(2)) { char tail[16]; sprintf(tail, "end=%08x\n", rnd()); memcpy(text + tl, tail, 13); tl += 13; }
        }
        users_db_t got; ref_t r;
        int pr = parse_exact(text, tl, &got);
        ref_parse(text, tl, &r);
        if ((pr == 0) != r.ok) {
            mismatch++; g_checks++; g_fail++;
            printf("FAIL: iteration %ld: parser %s, reference %s\n---\n%.*s\n---\n", it, pr == 0 ? "accepted" : "refused", r.ok ? "accepted" : "refused", (int)tl, text);
            continue;
        }
        g_checks++;
        if (pr < 0) { refused++; continue; }
        accepted++;
        CHECK(db_equal(&got, &r.db, why, sizeof(why)), "iteration %ld: parser and reference differ: %s", it, why);
        CHECK(invariants(&got, why, sizeof(why)), "iteration %ld: invariant: %s", it, why);
        int n2 = users_db_format(&got, mut, sizeof(mut));
        CHECK(n2 > 0 && parse_exact(mut, (size_t)n2, &back) == 0 && db_equal(&got, &back, why, sizeof(why)), "iteration %ld: accepted file does not round-trip", it);
        if ((it + 1) % 100000 == 0) { printf("fuzz %ld/%ld\n", it + 1, iters); fflush(stdout); }
    }
    printf("fuzz: %ld files (%ld with a fixed checksum): %ld accepted, %ld refused, %ld failures\n",
           iters, fixed_crc, accepted, refused, g_fail - before);
    printf("users: %ld checks, %ld failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
