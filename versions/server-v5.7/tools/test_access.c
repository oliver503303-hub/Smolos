// SmolOS v5.4 — host tests for the file access rules (src/kernel/acc.c).
//
//   gcc -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all
//       -Isrc/kernel tools/test_access.c src/kernel/acc.c -o build/test_access
//   build/test_access [fuzz-iterations] [seed]
//
// 1. A table of decisions written out by hand: every area, every
//    operation, each kind of account, case and trailing-dot tricks,
//    8.3-looking names, "..", empty names, backslashes.
// 2. A differential fuzz: random paths built from a list of awkward
//    names (and random bytes) are judged by acc_check() and by an oracle
//    written independently here (lower-case the path, strip trailing
//    dots/spaces, compare strings); they must agree on every one.
// 3. Invariants that must hold whatever the rules say in detail: a
//    Standard user never reaches C:\system (except to read the public
//    certificates), nobody but SYSTEM touches a password file, no one
//    reads a private key, nobody but SYSTEM deletes or renames the
//    folders that hold the structure, non-canonical paths are refused.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "acc.h"

static int g_checks, g_fail;
#define A ACC_UID_FIRST

static const char *const HOMES[] = { "Oliver", "bob", "alice", "Eve.Test" };
static acc_policy_t g_pol = { 0, HOMES, 4 };

static acc_who_t SYS   = { ACC_UID_SYSTEM, 1, 0 };
static acc_who_t NOB   = { ACC_UID_NOBODY, 0, 0 };
static acc_who_t ADMIN = { A, 1, "Oliver" };
static acc_who_t BOB   = { A + 1, 0, "bob" };
static acc_who_t ALICE = { A + 2, 0, "alice" };

static const char *who_name(const acc_who_t *w) {
    if (w->uid == ACC_UID_SYSTEM) return "SYSTEM";
    if (w->uid == ACC_UID_NOBODY) return "nobody";
    return w->name;
}

static void expect(const acc_who_t *w, int op, const char *path, int allowed) {
    g_checks++;
    int r = acc_check(w, &g_pol, path, op);
    if ((r == 0) != allowed) {
        g_fail++;
        printf("FAIL: %s %s \"%s\": got %s, want %s\n", who_name(w), acc_op_name(op), path,
               r == 0 ? "allowed" : "denied", allowed ? "allowed" : "denied");
    }
}
static void expect_all(const acc_who_t *w, const char *path, int read, int look, int write, int del, int ren) {
    expect(w, ACC_READ, path, read);
    expect(w, ACC_LOOK, path, look);
    expect(w, ACC_WRITE, path, write);
    expect(w, ACC_DELETE, path, del);
    expect(w, ACC_RENAME, path, ren);
}

static void table(void) {
    // SYSTEM: everything, even odd paths; nobody: nothing
    expect_all(&SYS, "/system/users.cfg", 1, 1, 1, 1, 1);
    expect_all(&SYS, "/", 1, 1, 1, 1, 1);
    expect_all(&NOB, "/", 0, 0, 0, 0, 0);
    expect_all(&NOB, "/Docs/readme.txt", 0, 0, 0, 0, 0);
    expect_all(&NOB, "/Users/Public/x", 0, 0, 0, 0, 0);

    // the root
    for (int i = 0; i < 3; i++) {
        const acc_who_t *w = i == 0 ? &ADMIN : i == 1 ? &BOB : &ALICE;
        expect_all(w, "/", 1, 1, 0, 0, 0);
    }
    expect_all(&ADMIN, "/Docs", 1, 1, 1, 1, 1);
    expect_all(&ADMIN, "/Docs/readme.txt", 1, 1, 1, 1, 1);
    expect_all(&ADMIN, "/new.txt", 1, 1, 1, 1, 1);
    expect_all(&BOB, "/Docs", 1, 1, 0, 0, 0);
    expect_all(&BOB, "/Docs/readme.txt", 1, 1, 0, 0, 0);
    expect_all(&BOB, "/new.txt", 1, 1, 0, 0, 0);
    expect_all(&BOB, "/SYSTEM~1", 1, 1, 0, 0, 0);            // just another name at the root
    expect_all(&ADMIN, "/SYSTEM~1", 1, 1, 1, 1, 1);

    // C:\system
    const char *sysvariants[] = { "/system", "/SYSTEM", "/System", "/system.", "/system ", "/SyStEm. . .", 0 };
    for (int i = 0; sysvariants[i]; i++) {
        expect_all(&ADMIN, sysvariants[i], 1, 1, 0, 0, 0);
        expect_all(&BOB, sysvariants[i], 0, 0, 0, 0, 0);
    }
    expect_all(&ADMIN, "/system/services.cfg", 1, 1, 1, 1, 0);
    expect_all(&ADMIN, "/system/ssh/sshd.cfg", 1, 1, 1, 1, 0);
    expect_all(&ADMIN, "/system/ssh/sshd.log", 1, 1, 1, 1, 0);
    expect_all(&ADMIN, "/system/ssh", 1, 1, 1, 1, 0);
    expect_all(&ADMIN, "/system/new/deep/file", 1, 1, 1, 1, 0);
    expect_all(&BOB, "/system/services.cfg", 0, 0, 0, 0, 0);
    expect_all(&BOB, "/system/ssh/sshd.log", 0, 0, 0, 0, 0);
    expect_all(&BOB, "/system/new", 0, 0, 0, 0, 0);
    // password records: SYSTEM only
    const char *secrets[] = { "/system/users.cfg", "/SYSTEM/USERS.CFG", "/system/Users.Cfg.", "/system/users.cfg ",
                              "/system/users.new", "/system/users.bak", "/system/setup.cfg", "/system/SETUP.CFG..",
                              "/system/smb/smbpasswd", "/system/SMB/SmbPasswd", "/system/smb/smbpasswd.new",
                              "/system/smb/smbpasswd.bak", "/system./smb./smbpasswd.", 0 };
    for (int i = 0; secrets[i]; i++) {
        expect_all(&ADMIN, secrets[i], 0, 0, 0, 0, 0);
        expect_all(&BOB, secrets[i], 0, 0, 0, 0, 0);
        expect_all(&SYS, secrets[i], 1, 1, 1, 1, 1);
    }
    // not secrets: similar names elsewhere
    expect_all(&ADMIN, "/system/smb/smb.cfg", 1, 1, 1, 1, 0);
    expect_all(&ADMIN, "/system/users.cfg.txt", 1, 1, 1, 1, 0);
    expect_all(&ADMIN, "/users.cfg", 1, 1, 1, 1, 1);
    expect_all(&BOB, "/users.cfg", 1, 1, 0, 0, 0);
    expect_all(&ADMIN, "/system/ssh/setup.cfg", 1, 1, 1, 1, 0);
    // private keys: an Administrator may replace or delete, never read or move
    const char *keys[] = { "/system/ssh/ssh_host_ed25519_key", "/SYSTEM/SSH/SSH_HOST_ED25519_KEY.", "/system/https/key.pem",
                           "/system/HTTPS/Key.Pem ", 0 };
    for (int i = 0; keys[i]; i++) {
        expect_all(&ADMIN, keys[i], 0, 1, 1, 1, 0);
        expect_all(&BOB, keys[i], 0, 0, 0, 0, 0);
    }
    expect_all(&ADMIN, "/system/ssh/ssh_host_ed25519_key.pub", 1, 1, 1, 1, 0);
    expect_all(&ADMIN, "/system/https/cert.pem", 1, 1, 1, 1, 0);
    // trusted certificates: readable by all
    expect_all(&BOB, "/system/certs", 1, 1, 0, 0, 0);
    expect_all(&BOB, "/system/certs/testca.pem", 1, 1, 0, 0, 0);
    expect_all(&ADMIN, "/system/certs/testca.pem", 1, 1, 1, 1, 0);
    expect_all(&BOB, "/system/certsx", 0, 0, 0, 0, 0);

    // C:\Users
    expect_all(&BOB, "/Users", 1, 1, 0, 0, 0);
    expect_all(&ADMIN, "/Users", 1, 1, 0, 0, 0);
    expect_all(&BOB, "/Users/bob", 1, 1, 0, 0, 0);
    expect_all(&BOB, "/users/BOB", 1, 1, 0, 0, 0);
    expect_all(&BOB, "/Users/bob.", 1, 1, 0, 0, 0);
    expect_all(&BOB, "/Users/bob/Documents", 1, 1, 1, 1, 1);
    expect_all(&BOB, "/Users/bob/Documents/a.txt", 1, 1, 1, 1, 1);
    expect_all(&BOB, "/USERS/Bob/DOCUMENTS/A.TXT", 1, 1, 1, 1, 1);
    expect_all(&BOB, "/Users/alice", 0, 0, 0, 0, 0);
    expect_all(&BOB, "/Users/alice/Documents/a.txt", 0, 0, 0, 0, 0);
    expect_all(&BOB, "/Users/ALICE./x", 0, 0, 0, 0, 0);
    expect_all(&BOB, "/Users/Oliver/x", 0, 0, 0, 0, 0);
    expect_all(&BOB, "/Users/bobby/x", 0, 0, 0, 0, 0);          // prefix of the name is not the name
    expect_all(&BOB, "/Users/bo/x", 0, 0, 0, 0, 0);
    expect_all(&ALICE, "/Users/alice/x", 1, 1, 1, 1, 1);
    expect_all(&ALICE, "/Users/bob/x", 0, 0, 0, 0, 0);
    expect_all(&ADMIN, "/Users/bob/x", 1, 1, 1, 1, 1);
    expect_all(&ADMIN, "/Users/bob", 1, 1, 0, 0, 0);            // homes are structural
    expect_all(&ADMIN, "/Users/Oliver", 1, 1, 0, 0, 0);
    expect_all(&ADMIN, "/Users/eve.test", 1, 1, 0, 0, 0);
    expect_all(&ADMIN, "/Users/leftover", 1, 1, 1, 1, 1);       // no account owns it
    expect_all(&BOB, "/Users/leftover", 0, 0, 0, 0, 0);
    expect_all(&BOB, "/Users/desktop.ini", 0, 0, 0, 0, 0);
    expect_all(&BOB, "/Users/Public", 1, 1, 0, 0, 0);
    expect_all(&ADMIN, "/Users/Public", 1, 1, 0, 0, 0);
    expect_all(&BOB, "/Users/Public/shared.txt", 1, 1, 1, 1, 1);
    expect_all(&ALICE, "/Users/PUBLIC./shared.txt", 1, 1, 1, 1, 1);
    expect_all(&BOB, "/Users/Public/a/b/c", 1, 1, 1, 1, 1);

    // C:\www
    expect_all(&BOB, "/www", 1, 1, 0, 0, 0);
    expect_all(&ADMIN, "/www", 1, 1, 0, 0, 0);
    expect_all(&BOB, "/www/index.html", 1, 1, 0, 0, 0);
    expect_all(&ADMIN, "/www/index.html", 1, 1, 1, 1, 1);
    expect_all(&BOB, "/www/site.cfg", 1, 1, 0, 0, 0);
    expect_all(&ADMIN, "/www/SITE.CFG.", 1, 1, 1, 1, 1);
    g_pol.www_editors = 1;
    expect_all(&BOB, "/www/index.html", 1, 1, 1, 1, 1);
    expect_all(&BOB, "/www/img/a.png", 1, 1, 1, 1, 1);
    expect_all(&BOB, "/www/site.cfg", 1, 1, 0, 0, 0);
    expect_all(&BOB, "/WWW/Site.Cfg ", 1, 1, 0, 0, 0);
    expect_all(&BOB, "/www/sub/site.cfg", 1, 1, 1, 1, 1);        // only the top-level settings file
    expect_all(&BOB, "/www", 1, 1, 0, 0, 0);
    g_pol.www_editors = 0;

    // not canonical: refused (SYSTEM is not checked)
    const char *bad[] = { "", "system", "C:/system", "/system/../Users", "/Users/bob/../alice", "/./system",
                          "/Users//bob", "/Users/bob/", "//", "/Users/bob/..", "/Users/bob/.", "/a\\b",
                          "/Users/bob/a:b", "/Users/bob/a*b", "/Users/bob/a?b", "/Users/bob/\x01", "/...", "/ ",
                          "/Users/bob/<x>", "/Users/bob/\"x\"", "/Users/bob/a|b", 0 };
    for (int i = 0; bad[i]; i++) {
        expect_all(&BOB, bad[i], 0, 0, 0, 0, 0);
        expect_all(&ADMIN, bad[i], 0, 0, 0, 0, 0);
    }
    expect(&BOB, 0, "/Users/bob/x", 0);                            // no operation
    expect(&BOB, ACC_READ | ACC_WRITE, "/Users/bob/x", 0);         // one at a time
    expect(&BOB, 99, "/Users/bob/x", 0);
    {   // a very long path
        char p[1024] = "/Users/bob";
        while (strlen(p) < 900) strcat(p, "/abcdefghij");
        expect(&BOB, ACC_READ, p, 0);
    }
    acc_who_t nameless = { A + 7, 0, 0 };                          // an account with no name: only public places
    expect_all(&nameless, "/Users/Public/x", 1, 1, 1, 1, 1);
    expect_all(&nameless, "/Users/bob/x", 0, 0, 0, 0, 0);
    acc_who_t emptyname = { A + 7, 0, "" };
    expect_all(&emptyname, "/Users/x", 0, 0, 0, 0, 0);
    acc_who_t lowuid = { 5, 1, "Oliver" };                         // uids below 1000 are not accounts
    expect_all(&lowuid, "/Users/Oliver/x", 0, 0, 0, 0, 0);
    expect(&BOB, ACC_READ, 0, 0);                                  // NULL path
    expect(0, ACC_READ, "/Docs", 0);                               // NULL subject

    // account names
    const char *good[] = { "bob", "Oliver", "a", "Eve.Test", "x_y-z", "ABCDEFGHIJKLMNOPQRST", "user1", 0 };
    const char *badn[] = { "", "Public", "PUBLIC", "system", "Default", "nobody", "con", ".bob", "-bob", "bob.",
                           "b ob", "b/ob", "b\\ob", "b:ob", "ABCDEFGHIJKLMNOPQRSTU", "é", "bob\n", 0 };
    for (int i = 0; good[i]; i++) { g_checks++; if (!acc_name_valid(good[i])) { g_fail++; printf("FAIL: name '%s' should be valid\n", good[i]); } }
    for (int i = 0; badn[i]; i++) { g_checks++; if (acc_name_valid(badn[i])) { g_fail++; printf("FAIL: name '%s' should be invalid\n", badn[i]); } }
    g_checks++; if (acc_name_valid(0)) { g_fail++; printf("FAIL: NULL name valid\n"); }
}

// ------------------------------------------------------------------ oracle
// Written independently of acc.c: normalise the whole path into one
// lower-case string with trailing dots/spaces removed from each name, and
// decide by comparing strings.
static int oracle_norm(const char *path, char *out, int cap, int *ncomp) {
    if (!path || path[0] != '/') return -1;
    if (strlen(path) > 260) return -1;
    int o = 0, n = 0;
    const char *p = path;
    if (!strcmp(path, "/")) { strcpy(out, "/"); *ncomp = 0; return 0; }
    while (*p) {
        if (*p != '/') return -1;
        p++;
        const char *s = p;
        while (*p && *p != '/') p++;
        int len = (int)(p - s);
        if (len == 0) return -1;
        char name[300];
        memcpy(name, s, (size_t)len); name[len] = 0;
        if (!strcmp(name, ".") || !strcmp(name, "..")) return -1;
        for (int i = 0; i < len; i++) {
            unsigned char ch = (unsigned char)name[i];
            if (ch < 32 || ch == 127 || strchr("\\:*?\"<>|", ch)) return -1;
        }
        while (len > 0 && (name[len - 1] == '.' || name[len - 1] == ' ')) name[--len] = 0;
        if (len == 0) return -1;
        if (o + len + 2 >= cap) return -1;
        out[o++] = '/';
        for (int i = 0; i < len; i++) out[o++] = (char)tolower((unsigned char)name[i]);
        n++;
    }
    out[o] = 0;
    if (n > 64) return -1;
    *ncomp = n;
    return 0;
}
static int starts(const char *s, const char *pfx) { return !strncmp(s, pfx, strlen(pfx)); }
static int under(const char *p, const char *dir) {          // p is dir or inside it
    size_t l = strlen(dir);
    return !strncmp(p, dir, l) && (p[l] == 0 || p[l] == '/');
}
static void lower_copy(char *d, const char *s) { while (*s) *d++ = (char)tolower((unsigned char)*s++); *d = 0; }
static int ncomp(const char *p) { int n = 0; for (; *p; p++) if (*p == '/' && p[1]) n++; return n; }   // "/a/b" -> 2

static int oracle(const acc_who_t *w, const acc_policy_t *pol, const char *path, int op) {
    if (!w) return 0;
    if (w->uid == ACC_UID_SYSTEM) return 1;
    if (w->uid < ACC_UID_FIRST) return 0;
    if (op != ACC_READ && op != ACC_LOOK && op != ACC_WRITE && op != ACC_DELETE && op != ACC_RENAME) return 0;
    char p[600]; int n;
    if (oracle_norm(path, p, sizeof(p), &n) < 0) return 0;
    int rd = op == ACC_READ || op == ACC_LOOK;
    int adm = w->admin;
    if (!strcmp(p, "/")) return rd;
    if (under(p, "/system")) {
        if (!strcmp(p, "/system")) return adm && rd;
#ifdef SERVER_BUILD
        if (op == ACC_RENAME && under(p, "/system/vms") && ncomp(p) >= 4) return adm;   // v5.7: a VM's own files
#endif
        if (op == ACC_RENAME) return 0;
        static const char *const sa[] = { "/system/users.cfg", "/system/users.new", "/system/users.bak", "/system/setup.cfg",
                                          "/system/smb/smbpasswd", "/system/smb/smbpasswd.new", "/system/smb/smbpasswd.bak", 0 };
        for (int i = 0; sa[i]; i++) if (!strcmp(p, sa[i])) return 0;
        if (!strcmp(p, "/system/ssh/ssh_host_ed25519_key") || !strcmp(p, "/system/https/key.pem")) return adm && op != ACC_READ;
        if (under(p, "/system/certs") && rd) return 1;
        return adm;
    }
    if (under(p, "/users")) {
        if (!strcmp(p, "/users")) return rd;
        const char *rest = p + 7;                  // after "/users/"
        char first[300]; int k = 0;
        while (rest[k] && rest[k] != '/') { first[k] = rest[k]; k++; }
        first[k] = 0;
        int deeper = rest[k] == '/';
        char me[64] = "";
        if (w->name) lower_copy(me, w->name);
        int pub = !strcmp(first, "public");
        int own = me[0] && !strcmp(first, me);
        int acct = pub || own;
        for (int i = 0; pol && i < pol->nhomes; i++) { char h[64]; lower_copy(h, pol->homes[i]); if (!strcmp(h, first)) acct = 1; }
        if (!deeper) {
            if (rd) return pub || own || adm;
            if (acct) return 0;
            return adm;
        }
        return pub || own || adm;
    }
    if (under(p, "/www")) {
        if (rd) return 1;
        if (!strcmp(p, "/www")) return 0;
        if (!strcmp(p, "/www/site.cfg")) return adm;
        return adm || (pol && pol->www_editors);
    }
#ifdef SERVER_BUILD
    if (under(p, "/volumes")) {                  // v5.7: the volumes (made by Storage Manager); inside one, C:'s top-level rule
        if (ncomp(p) <= 2) return rd;
        return rd || adm;
    }
#endif
    (void)starts;
    return rd || adm;
}

// ------------------------------------------------------------------ fuzz
static uint64_t g_rng;
static uint32_t rnd(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return (uint32_t)(g_rng >> 16); }

static const char *const PARTS[] = {
    "system", "SYSTEM", "System", "system.", "system ", "sYsTeM..", "SYSTEM~1", "syst", "systemx",
    "Users", "users", "USERS", "Users.", "Public", "PUBLIC", "public.", "Oliver", "OLIVER", "bob", "Bob", "BOB.",
    "alice", "ALICE", "eve.test", "Eve.Test.", "leftover", "bobby", "bo",
    "www", "WWW", "www.", "site.cfg", "SITE.CFG", "site.cfg.", "site.cfg ", "index.html",
    "users.cfg", "USERS.CFG", "users.new", "users.bak", "setup.cfg", "Setup.Cfg.", "smb", "SMB", "smbpasswd", "SMBPASSWD.",
    "smbpasswd.new", "smbpasswd.bak", "smb.cfg", "ssh", "SSH", "ssh_host_ed25519_key", "SSH_HOST_ED25519_KEY", "ssh_host_ed25519_key.pub",
    "https", "key.pem", "KEY.PEM.", "cert.pem", "certs", "CERTS", "certs.",
    "Docs", "Documents", "Downloads", "x", "a b", "a.b", "..", ".", "", "...", " ", "a\\b", "c:", "C:", "*", "?", "a\x01",
    "\xE9t\xE9", "\xFF", "very-long-name-very-long-name-very-long-name-very-long-name",
    "vms", "VMS", "vms.", "containers", "vmlinuz-virt", "vmlinuz-virt.part",          // (v5.7, Server Edition: VM Station)
    "Volumes", "volumes", "VOLUMES.", "data", "DATA",                                   //  and the volumes
};
#define NPARTS ((int)(sizeof(PARTS) / sizeof(PARTS[0])))

static void random_path(char *out, int cap) {
    int o = 0;
    int n = (int)(rnd() % 6);
    if (rnd() % 50 == 0) { out[o++] = (char)(rnd() % 3 == 0 ? 'C' : 'x'); }
    if (n == 0 || rnd() % 30 != 0) out[o++] = '/';
    for (int i = 0; i < n && o < cap - 80; i++) {
        const char *part;
        char buf[16];
        if (rnd() % 20 == 0) {
            int l = 1 + (int)(rnd() % 8);
            for (int k = 0; k < l; k++) buf[k] = (char)(1 + rnd() % 255);
            buf[l] = 0;
            part = buf;
        } else part = PARTS[rnd() % NPARTS];
        size_t pl = strlen(part);
        memcpy(out + o, part, pl); o += (int)pl;
        if (i + 1 < n) {
            out[o++] = '/';
            if (rnd() % 40 == 0) out[o++] = '/';
        } else if (rnd() % 40 == 0) out[o++] = '/';
    }
    out[o] = 0;
}

static int is_nocase_under_system(const char *canon_lower) { return under(canon_lower, "/system"); }

static void fuzz(long iters) {
    acc_who_t whos[] = { SYS, NOB, ADMIN, BOB, ALICE, { A + 3, 0, "Eve.Test" }, { A + 4, 1, "admin2" } };
    int nw = (int)(sizeof(whos) / sizeof(whos[0]));
    int ops[] = { ACC_READ, ACC_LOOK, ACC_WRITE, ACC_DELETE, ACC_RENAME, 0, 3, 32 };
    long mism = 0, allowed = 0;
    for (long it = 0; it < iters; it++) {
        char path[512];
        random_path(path, sizeof(path));
        const acc_who_t *w = &whos[rnd() % nw];
        int op = ops[rnd() % 8];
        acc_policy_t pol = { (int)(rnd() & 1), HOMES, 4 };
        int got = acc_check(w, &pol, path, op) == 0;
        int want = oracle(w, &pol, path, op);
        allowed += got;
        if (got != want) {
            if (mism++ < 20) printf("FAIL (fuzz): %s op=%d \"%s\" editors=%d: acc=%d oracle=%d\n", who_name(w), op, path, pol.www_editors, got, want);
            g_fail++;
        }
        // invariants (independent of the oracle's details)
        char lc[600]; int nc;
        int canon = oracle_norm(path, lc, sizeof(lc), &nc) == 0;
        if (w->uid != ACC_UID_SYSTEM && got) {
            int bad = 0;
            if (!canon) bad = 1;
            if (w->uid == ACC_UID_NOBODY) bad = 2;
            if (canon && !w->admin && is_nocase_under_system(lc) && !(under(lc, "/system/certs") && (op == ACC_READ || op == ACC_LOOK))) bad = 3;
            if (canon && (!strcmp(lc, "/system/users.cfg") || !strcmp(lc, "/system/setup.cfg") || !strcmp(lc, "/system/smb/smbpasswd") ||
                          !strcmp(lc, "/system/users.new") || !strcmp(lc, "/system/users.bak"))) bad = 4;
            if (canon && op == ACC_READ && (!strcmp(lc, "/system/ssh/ssh_host_ed25519_key") || !strcmp(lc, "/system/https/key.pem"))) bad = 5;
            if (canon && op != ACC_READ && op != ACC_LOOK &&
                (!strcmp(lc, "/") || !strcmp(lc, "/system") || !strcmp(lc, "/users") || !strcmp(lc, "/www") || !strcmp(lc, "/users/public") ||
                 !strcmp(lc, "/users/oliver") || !strcmp(lc, "/users/bob") || !strcmp(lc, "/users/alice") || !strcmp(lc, "/users/eve.test"))) bad = 6;
            if (canon && op == ACC_RENAME && under(lc, "/system")
#ifdef SERVER_BUILD
                && !(w->admin && under(lc, "/system/vms") && ncomp(lc) >= 4)
#endif
               ) bad = 7;
            if (canon && !w->admin && under(lc, "/users") && strcmp(lc, "/users") &&
                !under(lc, "/users/public")) {
                char me[64]; lower_copy(me, w->name ? w->name : "");
                char mine[80]; snprintf(mine, sizeof(mine), "/users/%s", me);
                if (!me[0] || !under(lc, mine)) bad = 8;
            }
            if (canon && !w->admin && op != ACC_READ && op != ACC_LOOK && !under(lc, "/users") &&
                !(pol.www_editors && under(lc, "/www") && strcmp(lc, "/www") && strcmp(lc, "/www/site.cfg"))) bad = 9;
            if (bad) { g_fail++; if (mism++ < 40) printf("FAIL (invariant %d): %s op=%d \"%s\"\n", bad, who_name(w), op, path); }
        }
        g_checks += 2;
    }
    printf("fuzz: %ld paths, %ld allowed, %ld mismatches\n", iters, allowed, mism);
}

int main(int argc, char **argv) {
    long iters = argc > 1 ? atol(argv[1]) : 1000000;
    g_rng = argc > 2 ? strtoull(argv[2], 0, 10) : 0x9E3779B97F4A7C15ULL;
    if (!g_rng) g_rng = 1;
    table();
    printf("table: %d checks, %d failed\n", g_checks, g_fail);
    int before = g_fail;
    fuzz(iters);
    printf("test_access: %d checks, %d failed%s\n", g_checks, g_fail, g_fail ? "" : " - ALL PASS");
    (void)before;
    return g_fail ? 1 : 0;
}
