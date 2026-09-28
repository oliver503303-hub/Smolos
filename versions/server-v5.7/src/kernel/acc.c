// SmolOS — who may do what with which file (v5.4). See acc.h.
//
// FAT32 has no owners or permissions, so the rules are about paths and
// live here, in one small function the kernel runs for every file
// operation (vfs.c) and the host tests run millions of times
// (tools/test_access.c):
//
//   SYSTEM (the kernel, the network services)   everything
//   nobody (no one logged on)                    nothing
//   C:\                                          everyone may look and read; only
//                                                Administrators create, change,
//                                                delete or rename things there
//   C:\system                                    Administrators only. Password
//                                                records (users.cfg, setup.cfg,
//                                                smb\smbpasswd) are for SYSTEM
//                                                alone; private keys can be
//                                                replaced or deleted by an
//                                                Administrator but never read.
//                                                Nothing in C:\system can be
//                                                renamed or moved (that would
//                                                carry a protected file to a
//                                                name the rules do not know).
//                                                C:\system\certs (trusted
//                                                certificates) is readable by all.
//   C:\Users\<name>                              that account's home: its owner
//                                                and Administrators only
//   C:\Users\Public                              everyone, read and write
//   C:\www                                       everyone reads; Administrators
//                                                write (and Standard users too
//                                                when Web Hosting allows it);
//                                                site.cfg is Administrators only
//
// The folders that hold the structure (C:\system, C:\Users, C:\www,
// C:\Users\Public and every account's home) cannot be deleted or
// renamed by anyone but SYSTEM: User Accounts makes and removes homes.
//
// Names compare without case, and trailing dots and spaces are ignored
// (FAT, like Windows, does not keep them), so "C:\SYSTEM.\users.cfg "
// is the same file as "C:\system\users.cfg" here. A path that is not in
// the canonical form vfs_normalize() produces ("." or ".." left in it,
// empty names, backslashes, wildcards, control characters) is refused
// outright. The FAT driver looks files up by their long name when they
// have one, so an 8.3 alias such as SYSTEM~1 is never another way in.

#include "acc.h"

#define DENY       (-ACC_EACCES)
#define MAX_COMP   64
#define MAX_PATH   260

typedef struct { const char *s; int n; } comp_t;

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

int acc_ieq(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (lower((unsigned char)*a) != lower((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == 0 && *b == 0;
}

// Split a canonical path into its names. Returns the count (0 for "/"),
// or -1 if the path is not canonical. Each name is trimmed of trailing
// dots and spaces.
static int split(const char *path, comp_t *c, int max) {
    if (!path || path[0] != '/') return -1;
    const char *p = path + 1;
    if (!*p) return 0;
    int nc = 0;
    for (;;) {
        const char *s = p;
        while (*p && *p != '/') {
            unsigned char ch = (unsigned char)*p;
            if (ch < 0x20 || ch == 0x7F || ch == '\\' || ch == ':' || ch == '*' || ch == '?' ||
                ch == '"' || ch == '<' || ch == '>' || ch == '|') return -1;
            p++;
            if (p - path > MAX_PATH) return -1;
        }
        int n = (int)(p - s);
        if (n == 0) return -1;                                       // "//"
        if ((n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.')) return -1;
        int t = n;
        while (t > 0 && (s[t - 1] == '.' || s[t - 1] == ' ')) t--;
        if (t == 0) return -1;                                       // "...", " "
        if (nc >= max) return -1;
        c[nc].s = s; c[nc].n = t; nc++;
        if (!*p) break;
        p++;                                                         // the '/'
        if (!*p) return -1;                                          // trailing '/'
    }
    return nc;
}

static int is(const comp_t *c, const char *lit) {
    int i = 0;
    for (; i < c->n && lit[i]; i++)
        if (lower((unsigned char)c->s[i]) != lower((unsigned char)lit[i])) return 0;
    return i == c->n && lit[i] == 0;
}

static int in_homes(const acc_policy_t *pol, const comp_t *c) {
    if (!pol || !pol->homes) return 0;
    for (int i = 0; i < pol->nhomes; i++)
        if (pol->homes[i] && is(c, pol->homes[i])) return 1;
    return 0;
}

// Password records: nobody but SYSTEM, not even to look.
static int secret_all(const comp_t *c, int n) {
    if (n == 2)
        return is(&c[1], "users.cfg") || is(&c[1], "users.new") || is(&c[1], "users.bak") || is(&c[1], "setup.cfg");
    if (n == 3 && is(&c[1], "smb"))
        return is(&c[2], "smbpasswd") || is(&c[2], "smbpasswd.new") || is(&c[2], "smbpasswd.bak");
    return 0;
}
// Private keys: an Administrator may replace or delete them, not read them.
static int secret_key(const comp_t *c, int n) {
    if (n != 3) return 0;
    return (is(&c[1], "ssh") && is(&c[2], "ssh_host_ed25519_key")) ||
           (is(&c[1], "https") && is(&c[2], "key.pem"));
}

int acc_check(const acc_who_t *who, const acc_policy_t *pol, const char *path, int op) {
    if (who && who->uid == ACC_UID_SYSTEM) return 0;
    if (!who || who->uid < ACC_UID_FIRST) return DENY;              // nobody (and anything unknown)
    if (op != ACC_READ && op != ACC_LOOK && op != ACC_WRITE && op != ACC_DELETE && op != ACC_RENAME) return DENY;
    comp_t c[MAX_COMP];
    int n = split(path, c, MAX_COMP);
    if (n < 0) return DENY;
    int admin = who->admin != 0;
    int looking = op == ACC_READ || op == ACC_LOOK;

    if (n == 0) return looking ? 0 : DENY;                           // C:\ itself

    // ---- C:\system: Administrators only ----
    if (is(&c[0], "system")) {
        if (n == 1) return (admin && looking) ? 0 : DENY;
#ifdef SERVER_BUILD
        // v5.7: VM Station's folders hold a VM's own files: fetch downloads
        // into NAME.part and renames it to NAME when all of it came
        if (op == ACC_RENAME && n >= 4 && is(&c[1], "vms")) return admin ? 0 : DENY;
#endif
        if (op == ACC_RENAME) return DENY;
        if (secret_all(c, n)) return DENY;
        if (secret_key(c, n)) return (admin && op != ACC_READ) ? 0 : DENY;
        if (is(&c[1], "certs") && looking) return 0;                 // trusted certificates: public
        return admin ? 0 : DENY;
    }

    // ---- C:\Users: one private home per account, plus Public ----
    if (is(&c[0], "users")) {
        if (n == 1) return looking ? 0 : DENY;
        int pub  = is(&c[1], "public");
        int own  = who->name && who->name[0] && is(&c[1], who->name);
        int acct = pub || own || in_homes(pol, &c[1]);
        if (n == 2) {                                                // the home folder itself
            if (looking) return (pub || own || admin) ? 0 : DENY;
            if (acct) return DENY;                                   // made and removed by User Accounts only
            return admin ? 0 : DENY;                                 // a folder no account owns (left over)
        }
        return (pub || own || admin) ? 0 : DENY;
    }

    // ---- C:\www: the web site ----
    if (is(&c[0], "www")) {
        if (looking) return 0;
        if (n == 1) return DENY;
        if (n == 2 && is(&c[1], "site.cfg")) return admin ? 0 : DENY;
        return (admin || (pol && pol->www_editors)) ? 0 : DENY;
    }

#ifdef SERVER_BUILD
    // ---- v5.7: C:\Volumes\<name>, the drives an Administrator added. The
    // folder and the volumes in it are made and removed by Storage Manager
    // only (SYSTEM); what is on a volume follows the rule of C:'s top level
    if (is(&c[0], "volumes")) {
        if (n <= 2) return looking ? 0 : DENY;
        return (looking || admin) ? 0 : DENY;
    }
#endif

    // ---- everything else on C: ----
    if (looking) return 0;
    return admin ? 0 : DENY;
}

int acc_name_valid(const char *name) {
    if (!name) return 0;
    int n = 0;
    for (const char *p = name; *p; p++, n++) {
        char ch = *p;
        int ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                 ch == '.' || ch == '_' || ch == '-';
        if (!ok || n >= 20) return 0;
    }
    if (n == 0 || name[0] == '.' || name[0] == '-' || name[n - 1] == '.') return 0;
    static const char *const reserved[] = { "public", "default", "system", "nobody",
                                            "con", "prn", "aux", "nul", 0 };
    for (int i = 0; reserved[i]; i++) if (acc_ieq(name, reserved[i])) return 0;
    return 1;
}

const char *acc_op_name(int op) {
    switch (op) {
        case ACC_READ: return "read";
        case ACC_LOOK: return "look";
        case ACC_WRITE: return "write";
        case ACC_DELETE: return "delete";
        case ACC_RENAME: return "rename";
        default: return "?";
    }
}
