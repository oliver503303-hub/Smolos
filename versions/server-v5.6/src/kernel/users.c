// SmolOS — user accounts (v5.4, roadmap item 4).
//
// Up to 16 accounts, each an Administrator or a Standard user, kept in
// C:\system\users.cfg (users_db.c has the format). The kernel is the only
// reader and writer of that file: it is "SYSTEM only" in the access rules
// (acc.c), so even an Administrator's programs cannot open it. Passwords
// are PBKDF2-SHA256 records with a random salt, as in v5.1; the file
// sharing (SMB) password is a separate password per account whose NT hash
// (what NTLM logons need) is kept next to it.
//
// Saving is crash-safe: the new list is written to users.new and read
// back, users.cfg becomes users.bak and users.new becomes users.cfg. At
// boot the first of users.cfg / users.new / users.bak that is complete
// (checksum line) wins. If files exist but none of them can be read the
// computer does NOT fall back to "no accounts": nobody can log on.
//
// Upgrades: a disk from v5.3 or older has its one account in setup.cfg.
// The first boot of v5.4 makes it the first Administrator (uid 1000, same
// password record; the pre-v5.1 FNV record is upgraded to PBKDF2 at the
// next good logon), moves C:\Documents and C:\Downloads into its home
// C:\Users\<name>, its SSH keys from C:\system\ssh\authorized_keys to
// C:\Users\<name>\.ssh\authorized_keys, and the sharing password hash
// from C:\system\smb\smb.cfg into its account. A disk that never had an
// account (the plain build image) runs in "demo" mode: one Administrator
// called "user" without a password, written to users.cfg the first time
// anything about accounts changes.
//
// Every change checks who is asking (cred_current(): the task's user):
// Administrators manage everyone; a Standard user can change only their
// own password and sharing password. The last Administrator can be
// neither removed nor made Standard, and nobody removes their own account.

#include "kernel.h"
#include "io.h"
#include "vfs.h"
#include "users.h"
#include "pbkdf2.h"
#include "md4.h"

#define CFG        "/system/users.cfg"
#define CFG_NEW    "/system/users.new"
#define CFG_BAK    "/system/users.bak"
#define SETUP_CFG  "/system/setup.cfg"
#define SMB_CFG    "/system/smb/smb.cfg"

#define PW_PREFIX   "pbkdf2-sha256$"
#define PW_ITER     50000        // ~0.2 s under QEMU TCG, a few ms on hardware
#define PW_ITER_MAX 2000000      // a record cannot stall a logon for hours
#define PW_MAX      60

enum { S_DEMO = 0, S_LOADED, S_DAMAGED };

static users_db_t g_db;          // published table: readers copy it under cli
static int        g_state = S_DEMO;
static char       g_buf[8192];   // users.cfg text (under the lock)
static char       g_chk[8192];
static users_db_t g_work, g_tmp; // working copies (under the lock)

// ---- the lock for changes (a task mutex; readers use cli) ----
static volatile int g_busy;
static void ulock(void) {
    for (;;) {
        uint64_t fl = irq_save_cli();
        if (!g_busy) { g_busy = 1; irq_restore(fl); return; }
        irq_restore(fl);
        sched_yield();
    }
}
static void uunlock(void) { g_busy = 0; }

static void snapshot(users_db_t *out) { uint64_t fl = irq_save_cli(); memcpy(out, &g_db, sizeof(*out)); irq_restore(fl); }
static void publish(const users_db_t *db) { uint64_t fl = irq_save_cli(); memcpy(&g_db, db, sizeof(g_db)); irq_restore(fl); }

static int find_idx(const users_db_t *db, uint32_t uid) {
    for (int i = 0; i < db->n; i++) if (db->u[i].uid == uid) return i;
    return -1;
}
static int find_name(const users_db_t *db, const char *name) {
    for (int i = 0; i < db->n; i++) if (acc_ieq(db->u[i].name, name)) return i;
    return -1;
}
static int count_admins(const users_db_t *db) {
    int n = 0;
    for (int i = 0; i < db->n; i++) if (db->u[i].admin) n++;
    return n;
}

// ---- password records ----
static void hex_out(const uint8_t *b, int n, char *out) {
    static const char d[] = "0123456789abcdef";
    for (int i = 0; i < n; i++) { out[2 * i] = d[b[i] >> 4]; out[2 * i + 1] = d[b[i] & 15]; }
    out[2 * n] = 0;
}
static int hex_in(const char *s, uint8_t *b, int n) {
    for (int i = 0; i < 2 * n; i++) {
        char c = s[i];
        int v = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (v < 0) return -1;
        if (i & 1) b[i / 2] = (uint8_t)(b[i / 2] | v); else b[i / 2] = (uint8_t)(v << 4);
    }
    return 0;
}
// v5.6 Phase 3: a password hash is pure computation on its own buffers
// (about a second): it runs on another core, if there is one, and core 0
// goes on with everything else meanwhile. The caller holds no lock that
// turns interrupts off (login copies the record out first; changes hold
// ulock, a task mutex).
static void pbkdf2_away(const char *pw, const uint8_t *salt, size_t saltlen, uint32_t iter, uint8_t *out, size_t outlen) {
    static int said;
    int back = task_offload_begin();
    int where = cpu_id();
    pbkdf2_sha256(pw, strlen(pw), salt, saltlen, iter, out, outlen);
    task_offload_end(back);
    if (!said) { said = 1; kprintf("[users] password hashes run on core %d\n", where); }
}

static void pw_make(const char *pw, char *rec, int cap) {
    if (!pw[0]) { rec[0] = 0; return; }
    uint8_t salt[16], dk[32];
    char sh[33], kh[65];
    rand_bytes(salt, sizeof(salt));
    uint64_t t0 = pit_ticks();
    pbkdf2_away(pw, salt, sizeof(salt), PW_ITER, dk, sizeof(dk));
    hex_out(salt, 16, sh); hex_out(dk, 32, kh);
    ksnprintf(rec, cap, PW_PREFIX "%u$%s$%s", (unsigned)PW_ITER, sh, kh);
    kprintf("[users] password record: PBKDF2-SHA256, %u iterations (%lu ms)\n",
            (unsigned)PW_ITER, (unsigned long)((pit_ticks() - t0) * 10));
    explicit_bzero(dk, sizeof(dk));
}
// Before v5.1: FNV-1a 64 with a fixed salt. Only read (and then upgraded).
static uint64_t fnv_hash(const char *s) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (const char *p = "smolos-setup-v1|"; *p; p++) { h ^= (uint8_t)*p; h *= 0x100000001B3ull; }
    for (; *s; s++) { h ^= (uint8_t)*s; h *= 0x100000001B3ull; }
    return h;
}
// 1 = the password matches the record. "" matches only the empty
// password; "!" matches nothing.
static int pw_verify(const char *rec, const char *pw) {
    if (!rec[0]) return pw[0] == 0;
    if (!strncmp(rec, "fnv1a$", 6)) {
        uint8_t want[8];
        if (hex_in(rec + 6, want, 8) < 0) return 0;
        uint64_t h = fnv_hash(pw);
        uint8_t got[8];
        for (int i = 0; i < 8; i++) got[i] = (uint8_t)(h >> (56 - 8 * i));
        return timingsafe_bcmp(got, want, 8) == 0;
    }
    if (strncmp(rec, PW_PREFIX, strlen(PW_PREFIX)) != 0) return 0;
    const char *p = rec + strlen(PW_PREFIX);
    uint32_t iter = 0;
    while (*p >= '0' && *p <= '9') { iter = iter * 10 + (uint32_t)(*p - '0'); if (iter > PW_ITER_MAX) return 0; p++; }
    if (*p++ != '$' || iter == 0) return 0;
    uint8_t salt[16], want[32], got[32];
    if (hex_in(p, salt, 16) < 0 || p[32] != '$' || hex_in(p + 33, want, 32) < 0) return 0;
    pbkdf2_away(pw, salt, sizeof(salt), iter, got, sizeof(got));
    int ok = timingsafe_bcmp(got, want, sizeof(got)) == 0;
    explicit_bzero(got, sizeof(got));
    return ok;
}
// NT hash = MD4 of the password as UTF-16LE, in hex
static void nt_hash_hex(const char *pw, char out[33]) {
    uint8_t u16[2 * PW_MAX + 2], h[16];
    size_t n = strlen(pw);
    if (n > PW_MAX) n = PW_MAX;
    for (size_t i = 0; i < n; i++) { u16[2 * i] = (uint8_t)pw[i]; u16[2 * i + 1] = 0; }
    md4(u16, 2 * n, h);
    hex_out(h, 16, out);
    explicit_bzero(u16, sizeof(u16)); explicit_bzero(h, sizeof(h));
}

// ---- files (always as SYSTEM) ----
// 0 = parsed, 1 = no such file, -1 = present but unreadable
static int load_one(const char *path, users_db_t *out) {
    int64_t n = vfs_read_file(path, g_buf, sizeof(g_buf));
    if (n == -VFS_ENOENT) return 1;
    if (n <= 0) return -1;
    return users_db_parse(g_buf, (size_t)n, out) == 0 ? 0 : -1;
}

static int save_db(const users_db_t *db) {
    int n = users_db_format(db, g_buf, sizeof(g_buf));
    if (n < 0) return USERS_ESAVE;
    uint32_t old = cred_enter_system();
    int rc = USERS_ESAVE;
    vfs_mkdir_p("/system");
    if (vfs_write_file(CFG_NEW, g_buf, (uint64_t)n) == 0) {
        int64_t r = vfs_read_file(CFG_NEW, g_chk, sizeof(g_chk));
        if (r == n && users_db_parse(g_chk, (size_t)r, &g_tmp) == 0) {
            vfs_stat_t st;
            vfs_unlink(CFG_BAK);
            if (vfs_stat(CFG, &st) == 0) vfs_rename(CFG, CFG_BAK);
            if (vfs_rename(CFG_NEW, CFG) == 0) rc = 0;
        }
    }
    cred_leave(old);
    explicit_bzero(g_buf, sizeof(g_buf));
    explicit_bzero(g_chk, sizeof(g_chk));
    if (rc < 0) kprintf("[users] ERROR: could not save C:\\system\\users.cfg\n");
    return rc;
}

// Commit a changed copy: save it, then make it the live table.
static int commit(const users_db_t *db) {
    int r = save_db(db);
    if (r < 0) return r;
    publish(db);
    g_state = S_LOADED;
    return 0;
}

// ---- homes ----
int users_home(uint32_t uid, char *out, int cap) {
    user_info_t u;
    if (users_get(uid, &u) < 0) { if (cap) out[0] = 0; return -1; }
    ksnprintf(out, cap, "/Users/%s", u.name);
    return 0;
}

static void ensure_home_named(const char *name) {
    char p[VFS_PATH_MAX];
    uint32_t old = cred_enter_system();
    vfs_mkdir_p("/Users/Public");
    static const char *const sub[] = { "", "/Documents", "/Desktop", "/Downloads" };
    for (int i = 0; i < 4; i++) { ksnprintf(p, sizeof(p), "/Users/%s%s", name, sub[i]); vfs_mkdir_p(p); }
    cred_leave(old);
}
int users_ensure_home(uint32_t uid) {
    user_info_t u;
    if (users_get(uid, &u) < 0) return -1;
    ensure_home_named(u.name);
    return 0;
}
void users_default_dir(uint32_t uid, char *out, int cap) {
    char h[VFS_PATH_MAX], d[VFS_PATH_MAX];
    strcpy(out, "/");
    if (users_home(uid, h, sizeof(h)) < 0) return;
    ksnprintf(d, sizeof(d), "%s/Documents", h);
    uint32_t old = cred_enter_system();
    vfs_stat_t st;
    if (vfs_stat(d, &st) == 0 && st.is_dir) strncpy(out, d, (size_t)cap - 1);
    else if (vfs_stat(h, &st) == 0 && st.is_dir) strncpy(out, h, (size_t)cap - 1);
    out[cap - 1] = 0;
    cred_leave(old);
}

// Delete a folder and everything in it (removing an account with its
// files). Iterative: one path buffer, no recursion on the kernel stack.
static int rm_tree(const char *root) {
    static char cur[VFS_PATH_MAX], child[VFS_PATH_MAX];
    vfs_dirent_t d;
    strncpy(cur, root, sizeof(cur) - 1); cur[sizeof(cur) - 1] = 0;
    size_t rl = strlen(root);
    for (int steps = 0; steps < 200000; steps++) {
        int r = vfs_readdir(cur, 0, &d);
        if (r == 0) {
            int l = ksnprintf(child, sizeof(child), "%s/%s", cur, d.name);
            if (l <= 0 || l >= (int)sizeof(child) - 1) return -1;
            if (d.is_dir) { strcpy(cur, child); continue; }
            if (vfs_unlink(child) < 0) return -1;
            continue;
        }
        if (r < 0) return -1;
        if (vfs_rmdir(cur) < 0) return -1;
        if (strlen(cur) <= rl) return 0;               // that was the root
        char *slash = 0;
        for (char *q = cur; *q; q++) if (*q == '/') slash = q;
        if (!slash || slash == cur) return -1;
        *slash = 0;
    }
    return -1;
}

// ---- upgrade from setup.cfg (v3.3 .. v5.3) ----
// Rewrite a key=value file without the given keys (as SYSTEM).
static void drop_keys(const char *path, const char *k1, const char *k2) {
    static char in[2048], out[2048];
    int64_t n = vfs_read_file(path, in, sizeof(in) - 1);
    if (n <= 0) return;
    in[n] = 0;
    int o = 0, dropped = 0;
    for (char *line = in; *line; ) {
        char *nl = strchr(line, '\n');
        int len = nl ? (int)(nl - line) + 1 : (int)strlen(line);
        int kl1 = (int)strlen(k1), kl2 = k2 ? (int)strlen(k2) : 0;
        int drop = (!strncmp(line, k1, (size_t)kl1) && line[kl1] == '=') || (k2 && !strncmp(line, k2, (size_t)kl2) && line[kl2] == '=');
        if (drop) dropped = 1;
        else if (o + len < (int)sizeof(out)) { memcpy(out + o, line, (size_t)len); o += len; }
        line += len;
    }
    if (dropped) vfs_write_file(path, out, (uint64_t)o);
    explicit_bzero(in, sizeof(in)); explicit_bzero(out, sizeof(out));
}

// the value of key in a key=value file ("" if absent)
static void cfg_value(const char *path, const char *key, char *out, int cap) {
    static char text[2048];
    out[0] = 0;
    int64_t n = vfs_read_file(path, text, sizeof(text) - 1);
    if (n <= 0) return;
    text[n] = 0;
    int kl = (int)strlen(key);
    for (char *line = text; *line; ) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        if (!strncmp(line, key, (size_t)kl) && line[kl] == '=') {
            int i = 0;
            for (const char *v = line + kl + 1; *v && *v != '\r' && i < cap - 1; v++) out[i++] = *v;
            out[i] = 0;
        }
        if (!nl) break;
        line = nl + 1;
    }
    explicit_bzero(text, sizeof(text));
}

static void move_if(const char *from, const char *to) {
    vfs_stat_t st;
    if (vfs_stat(from, &st) < 0 || vfs_stat(to, &st) == 0) return;
    int r = vfs_rename(from, to);
    char a[VFS_PATH_MAX + 4], b[VFS_PATH_MAX + 4];
    vfs_display(from, a, sizeof(a)); vfs_display(to, b, sizeof(b));
    kprintf("[users] moved %s to %s%s\n", a, b, r < 0 ? " FAILED" : "");
}

// A legacy name (v5.3 took any 23 printable characters but '=') made
// into a valid account name.
static void legacy_name(const char *in, char out[USER_NAME_MAX]) {
    int n = 0;
    for (const char *p = in; *p && n < USER_NAME_MAX - 1; p++) {
        char c = *p;
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        out[n++] = ok ? c : '_';
    }
    out[n] = 0;
    while (n > 0 && out[n - 1] == '.') out[--n] = 0;
    while (out[0] == '.' || out[0] == '-') { memmove(out, out + 1, strlen(out)); }
    if (!acc_name_valid(out)) strcpy(out, "user");
}

// 1 = an account was upgraded
static int migrate_setup_cfg(users_db_t *d) {
    char user[64], pw[180];
    cfg_value(SETUP_CFG, "user", user, sizeof(user));
    if (!user[0]) return 0;
    cfg_value(SETUP_CFG, "pwhash", pw, sizeof(pw));
    memset(d, 0, sizeof(*d));
    users_rec_t *u = &d->u[0];
    u->uid = ACC_UID_FIRST; u->admin = 1;
    legacy_name(user, u->name);
    if (!pw[0]) u->rec[0] = 0;
    else if (!strncmp(pw, PW_PREFIX, strlen(PW_PREFIX))) {
        if (users_rec_valid(pw)) strcpy(u->rec, pw);
        else { strcpy(u->rec, "!"); kprintf("[users] WARN: the old password record was damaged: the account is locked until an Administrator sets a password\n"); }
    } else {
        // pre-v5.1 FNV-1a: hex digits; 0 meant "no password"
        uint64_t v = 0; int ok = 1;
        for (const char *p = pw; *p; p++) {
            int x = (*p >= '0' && *p <= '9') ? *p - '0' : (*p >= 'a' && *p <= 'f') ? *p - 'a' + 10 : (*p >= 'A' && *p <= 'F') ? *p - 'A' + 10 : -1;
            if (x < 0) { ok = 0; break; }
            v = (v << 4) | (uint64_t)x;
        }
        if (!ok) strcpy(u->rec, "!");
        else if (v == 0) u->rec[0] = 0;
        else {
            uint8_t b[8];
            for (int i = 0; i < 8; i++) b[i] = (uint8_t)(v >> (56 - 8 * i));
            strcpy(u->rec, "fnv1a$");
            hex_out(b, 8, u->rec + 6);
        }
    }
    explicit_bzero(pw, sizeof(pw));
    d->n = 1; d->next_uid = ACC_UID_FIRST + 1;
    if (strcmp(user, u->name)) kprintf("[users] the old account name '%s' is now '%s'\n", user, u->name);
    return 1;
}

// After the account list is safe on disk: move the old single-user
// places into the first Administrator's home.
static void migrate_files(const char *name) {
    char to[VFS_PATH_MAX];
    ensure_home_named(name);
    ksnprintf(to, sizeof(to), "/Users/%s/Documents", name);
    {   // Documents was made empty by ensure_home: move the old one in its place
        vfs_stat_t st; vfs_dirent_t de;
        if (vfs_stat("/Documents", &st) == 0 && st.is_dir && vfs_readdir(to, 0, &de) == 1) vfs_rmdir(to);
        move_if("/Documents", to);
    }
    ksnprintf(to, sizeof(to), "/Users/%s/Downloads", name);
    {
        vfs_stat_t st; vfs_dirent_t de;
        if (vfs_stat("/Downloads", &st) == 0 && st.is_dir && vfs_readdir(to, 0, &de) == 1) vfs_rmdir(to);
        move_if("/Downloads", to);
    }
    vfs_stat_t st;
    if (vfs_stat("/system/ssh/authorized_keys", &st) == 0) {
        ksnprintf(to, sizeof(to), "/Users/%s/.ssh", name);
        vfs_mkdir_p(to);
        ksnprintf(to, sizeof(to), "/Users/%s/.ssh/authorized_keys", name);
        move_if("/system/ssh/authorized_keys", to);
    }
}

// v5.1 .. v5.3 kept the one sharing password in smb.cfg ("user=", "nthash=").
// It becomes the sharing password of the account with that name (or of
// the first Administrator).
static void migrate_smb_cfg(void) {
    char user[64], h[64];
    cfg_value(SMB_CFG, "nthash", h, sizeof(h));
    cfg_value(SMB_CFG, "user", user, sizeof(user));
    if (!h[0] && !user[0]) return;
    int ok = strlen(h) == 32;
    for (int i = 0; ok && i < 32; i++) {
        char c = h[i];
        if (c >= 'A' && c <= 'F') h[i] = (char)(c + 32);
        else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) ok = 0;
    }
    if (ok) {
        snapshot(&g_work);
        int i = find_name(&g_work, user);
        if (i < 0) for (int k = 0; k < g_work.n; k++) if (g_work.u[k].admin) { i = k; break; }
        if (i >= 0) {
            strcpy(g_work.u[i].nthash, h);
            if (commit(&g_work) == 0)
                kprintf("[users] the file sharing password of '%s' now belongs to account '%s'\n", user[0] ? user : "?", g_work.u[i].name);
            else return;                                  // keep smb.cfg as it is: try again next boot
        }
    }
    drop_keys(SMB_CFG, "nthash", "user");
    explicit_bzero(h, sizeof(h));
}

void users_init(void) {
    uint32_t old = cred_enter_system();
    static const char *const files[3] = { CFG, CFG_NEW, CFG_BAK };
    int got = -1, seen = 0;
    for (int i = 0; i < 3; i++) {
        int r = load_one(files[i], &g_work);
        if (r == 0) { got = i; break; }
        if (r < 0) { seen = 1; kprintf("[users] %s is damaged or incomplete\n", files[i]); }
    }
    explicit_bzero(g_buf, sizeof(g_buf));
    if (got >= 0) {
        publish(&g_work);
        g_state = S_LOADED;
        kprintf("[users] %d account(s) from C:%s\n", g_work.n, files[got]);
        if (got > 0) {                                   // put a complete users.cfg back in place
            kprintf("[users] restoring C:\\system\\users.cfg from that copy\n");
            save_db(&g_work);
        }
        drop_keys(SETUP_CFG, "user", "pwhash");          // an upgrade interrupted before this step
    } else if (seen) {
        g_state = S_DAMAGED;
        memset(&g_work, 0, sizeof(g_work));
        publish(&g_work);
        kprintf("[users] ERROR: no copy of C:\\system\\users.cfg can be read: nobody can log on\n");
    } else if (migrate_setup_cfg(&g_work)) {
        if (save_db(&g_work) == 0) {
            publish(&g_work);
            g_state = S_LOADED;
            kprintf("[users] upgraded the account '%s' from setup.cfg: it is an Administrator now\n", g_work.u[0].name);
            drop_keys(SETUP_CFG, "user", "pwhash");
            migrate_files(g_work.u[0].name);
        } else {
            // cannot write (read-only or full disk): use it from memory this time
            publish(&g_work);
            g_state = S_LOADED;
        }
    } else {
        memset(&g_work, 0, sizeof(g_work));
        g_work.n = 1; g_work.next_uid = ACC_UID_FIRST + 1;
        g_work.u[0].uid = ACC_UID_FIRST; g_work.u[0].admin = 1;
        strcpy(g_work.u[0].name, "user");
        publish(&g_work);
        g_state = S_DEMO;
        kprintf("[users] no accounts yet: 'user' (Administrator, no password)\n");
    }
    if (g_state != S_DAMAGED) migrate_smb_cfg();
    cred_leave(old);
}

// ---- queries ----
int users_demo(void) { return g_state == S_DEMO; }
int users_damaged(void) { return g_state == S_DAMAGED; }
int users_count(void) { return g_db.n; }

static void info_of(const users_rec_t *r, user_info_t *out) {
    memset(out, 0, sizeof(*out));
    out->uid = r->uid;
    memcpy(out->name, r->name, USER_NAME_MAX);
    out->admin = r->admin;
    out->has_password = r->rec[0] != 0;
    out->has_share_password = r->nthash[0] != 0;
}
int users_at(int i, user_info_t *out) {
    int ok = 0;
    uint64_t fl = irq_save_cli();
    if (i >= 0 && i < g_db.n) { info_of(&g_db.u[i], out); ok = 1; }
    irq_restore(fl);
    return ok;
}
int users_get(uint32_t uid, user_info_t *out) {
    int ok = -1;
    uint64_t fl = irq_save_cli();
    int i = find_idx(&g_db, uid);
    if (i >= 0) { info_of(&g_db.u[i], out); ok = 0; }
    irq_restore(fl);
    return ok;
}
uint32_t users_find(const char *name) {
    uint32_t uid = 0;
    if (!name) return 0;
    uint64_t fl = irq_save_cli();
    int i = find_name(&g_db, name);
    if (i >= 0) uid = g_db.u[i].uid;
    irq_restore(fl);
    return uid;
}
int users_is_admin(uint32_t uid) {
    if (uid == ACC_UID_SYSTEM) return 1;
    user_info_t u;
    return users_get(uid, &u) == 0 && u.admin;
}
int users_admin_count(void) { uint64_t fl = irq_save_cli(); int n = count_admins(&g_db); irq_restore(fl); return n; }
int users_caller_is_admin(void) { return users_is_admin(cred_current()); }
int users_www_editors(void) { return g_db.www_editors; }

const char *users_strerror(int e) {
    switch (e) {
        case USERS_EWRONG:   return "The user name or password is incorrect.";
        case USERS_ENOPASS:  return "This account has no password, so it cannot log on from the network.";
        case USERS_EDENIED:  return "Only an Administrator can do that.";
        case USERS_EINVAL:   return "That name or password cannot be used.";
        case USERS_EEXIST:   return "There is already an account with that name.";
        case USERS_ELAST:    return "There must always be at least one Administrator.";
        case USERS_ESAVE:    return "Could not save C:\\system\\users.cfg.";
        case USERS_EFULL:    return "There are already 16 accounts.";
        case USERS_ENOUSER:  return "There is no such account.";
        case USERS_ESELF:    return "You cannot remove the account you are logged on with.";
        case USERS_EDAMAGED: return "The account list (C:\\system\\users.cfg) is damaged.";
        default:             return e >= 0 ? "Done." : "Something went wrong.";
    }
}

// ---- logins ----
// A record that never matches, so an unknown name costs the same as a known one.
static const char DUMMY_REC[] = "pbkdf2-sha256$50000$00000000000000000000000000000000$"
                                "0000000000000000000000000000000000000000000000000000000000000000";

// Upgrade a pre-v5.1 record after a good logon.
static void upgrade_record(uint32_t uid, const char *pw) {
    ulock();
    snapshot(&g_work);
    int i = find_idx(&g_work, uid);
    if (i >= 0 && !strncmp(g_work.u[i].rec, "fnv1a$", 6)) {
        pw_make(pw, g_work.u[i].rec, USER_REC_MAX);
        if (commit(&g_work) == 0) kprintf("[users] password record upgraded to PBKDF2-SHA256\n");
        else kprintf("[users] WARN: could not save the upgraded password record\n");
    }
    explicit_bzero(&g_work, sizeof(g_work));
    uunlock();
}

static int login(const char *name, const char *pw, int network) {
    if (g_state == S_DAMAGED) return USERS_EDAMAGED;
    if (!name || !pw || strlen(pw) > PW_MAX) return USERS_EWRONG;
    char rec[USER_REC_MAX];
    uint32_t uid = 0;
    uint64_t fl = irq_save_cli();
    int i = find_name(&g_db, name);
    if (i >= 0) { memcpy(rec, g_db.u[i].rec, sizeof(rec)); uid = g_db.u[i].uid; }
    irq_restore(fl);
    if (i < 0) { pw_verify(DUMMY_REC, pw); return USERS_EWRONG; }
    if (network && (!rec[0] || !strcmp(rec, "!"))) {
        int none = !rec[0];
        explicit_bzero(rec, sizeof(rec));
        return none ? USERS_ENOPASS : USERS_EWRONG;
    }
    int ok = pw_verify(rec, pw);
    int legacy = !strncmp(rec, "fnv1a$", 6);
    explicit_bzero(rec, sizeof(rec));
    if (!ok) return USERS_EWRONG;
    if (legacy) upgrade_record(uid, pw);
    return (int)uid;
}
int users_login_local(const char *name, const char *pw) { return login(name, pw, 0); }
int users_login_network(const char *name, const char *pw) { return login(name, pw, 1); }

// ---- changes ----
static int pw_ok(const char *pw) { return pw && strlen(pw) <= PW_MAX; }

int users_first_account(const char *name, const char *pw) {
    if (!users_caller_is_admin()) return USERS_EDENIED;
    if (!acc_name_valid(name) || !pw_ok(pw)) return USERS_EINVAL;
    ulock();
    int r;
    if (g_state != S_DEMO) r = USERS_EEXIST;
    else {
        memset(&g_work, 0, sizeof(g_work));
        g_work.n = 1; g_work.next_uid = ACC_UID_FIRST + 1;
        g_work.u[0].uid = ACC_UID_FIRST; g_work.u[0].admin = 1;
        strcpy(g_work.u[0].name, name);
        pw_make(pw, g_work.u[0].rec, USER_REC_MAX);
        r = commit(&g_work);
        if (r == 0) { r = (int)ACC_UID_FIRST; kprintf("[users] first account '%s' (Administrator)\n", name); }
    }
    explicit_bzero(&g_work, sizeof(g_work));
    uunlock();
    if (r > 0) ensure_home_named(name);
    return r;
}

int users_add(const char *name, int admin, const char *pw) {
    if (!users_caller_is_admin()) return USERS_EDENIED;
    if (!acc_name_valid(name) || !pw_ok(pw)) return USERS_EINVAL;
    ulock();
    snapshot(&g_work);
    int r;
    if (g_state == S_DAMAGED) r = USERS_EDAMAGED;
    else if (find_name(&g_work, name) >= 0) r = USERS_EEXIST;
    else if (g_work.n >= USERS_MAX) r = USERS_EFULL;
    else {
        users_rec_t *u = &g_work.u[g_work.n];
        memset(u, 0, sizeof(*u));
        u->uid = g_work.next_uid++;
        strcpy(u->name, name);
        u->admin = admin ? 1 : 0;
        pw_make(pw, u->rec, USER_REC_MAX);
        g_work.n++;
        r = commit(&g_work);
        if (r == 0) { r = (int)u->uid; kprintf("[users] added '%s' (%s, uid %d)\n", name, admin ? "Administrator" : "Standard", r); }
    }
    char nm[USER_NAME_MAX]; strncpy(nm, name, sizeof(nm) - 1); nm[sizeof(nm) - 1] = 0;
    explicit_bzero(&g_work, sizeof(g_work));
    uunlock();
    if (r > 0) ensure_home_named(nm);
    return r;
}

int users_remove(uint32_t uid, int delete_files) {
    if (!users_caller_is_admin()) return USERS_EDENIED;
    if (uid == cred_current()) return USERS_ESELF;
    ulock();
    snapshot(&g_work);
    int r = 0;
    char name[USER_NAME_MAX] = "";
    int i = find_idx(&g_work, uid);
    if (g_state == S_DAMAGED) r = USERS_EDAMAGED;
    else if (i < 0) r = USERS_ENOUSER;
    else if (g_work.u[i].admin && count_admins(&g_work) <= 1) r = USERS_ELAST;
    else {
        strcpy(name, g_work.u[i].name);
        explicit_bzero(&g_work.u[i], sizeof(g_work.u[i]));
        for (int k = i; k < g_work.n - 1; k++) g_work.u[k] = g_work.u[k + 1];
        g_work.n--;
        explicit_bzero(&g_work.u[g_work.n], sizeof(g_work.u[0]));
        r = commit(&g_work);
    }
    explicit_bzero(&g_work, sizeof(g_work));
    uunlock();
    if (r == 0) {
        kprintf("[users] removed '%s'%s\n", name, delete_files ? " and its folder" : " (its folder C:\\Users is kept)");
        if (delete_files) {
            char h[VFS_PATH_MAX];
            ksnprintf(h, sizeof(h), "/Users/%s", name);
            uint32_t old = cred_enter_system();
            if (rm_tree(h) < 0) kprintf("[users] WARN: could not delete all of %s\n", h);
            cred_leave(old);
        }
    }
    return r;
}

int users_set_admin(uint32_t uid, int admin) {
    if (!users_caller_is_admin()) return USERS_EDENIED;
    ulock();
    snapshot(&g_work);
    int r;
    int i = find_idx(&g_work, uid);
    if (g_state == S_DAMAGED) r = USERS_EDAMAGED;
    else if (i < 0) r = USERS_ENOUSER;
    else if (!admin && g_work.u[i].admin && count_admins(&g_work) <= 1) r = USERS_ELAST;
    else if ((g_work.u[i].admin != 0) == (admin != 0)) r = 0;
    else {
        g_work.u[i].admin = admin ? 1 : 0;
        r = commit(&g_work);
        if (r == 0) kprintf("[users] '%s' is now %s\n", g_work.u[i].name, admin ? "an Administrator" : "a Standard user");
    }
    explicit_bzero(&g_work, sizeof(g_work));
    uunlock();
    return r;
}

int users_set_password(uint32_t uid, const char *old_pw, const char *new_pw) {
    uint32_t me = cred_current();
    int admin = users_is_admin(me);
    if (me != uid && !admin) return USERS_EDENIED;
    if (!pw_ok(new_pw)) return USERS_EINVAL;
    ulock();
    snapshot(&g_work);
    int r = 0;
    int i = find_idx(&g_work, uid);
    if (g_state == S_DAMAGED) r = USERS_EDAMAGED;
    else if (i < 0) r = USERS_ENOUSER;
    else if (me == uid && g_work.u[i].rec[0] && !pw_verify(g_work.u[i].rec, old_pw ? old_pw : "")) r = USERS_EWRONG;
    else {
        pw_make(new_pw, g_work.u[i].rec, USER_REC_MAX);
        r = commit(&g_work);
        if (r == 0) kprintf("[users] account '%s': password %s\n", g_work.u[i].name, new_pw[0] ? "changed" : "removed");
    }
    explicit_bzero(&g_work, sizeof(g_work));
    uunlock();
    return r;
}

int users_set_share_password(uint32_t uid, const char *pw) {
    uint32_t me = cred_current();
    if (me != uid && !users_is_admin(me)) return USERS_EDENIED;
    if (!pw || (pw[0] && (strlen(pw) < 8 || strlen(pw) > PW_MAX))) return USERS_EINVAL;
    ulock();
    snapshot(&g_work);
    int r;
    int i = find_idx(&g_work, uid);
    if (g_state == S_DAMAGED) r = USERS_EDAMAGED;
    else if (i < 0) r = USERS_ENOUSER;
    else {
        if (pw[0]) nt_hash_hex(pw, g_work.u[i].nthash); else g_work.u[i].nthash[0] = 0;
        r = commit(&g_work);
        if (r == 0) kprintf("[users] account '%s': sharing password %s\n", g_work.u[i].name, pw[0] ? "set" : "removed");
    }
    explicit_bzero(&g_work, sizeof(g_work));
    uunlock();
    return r;
}

int users_share_hash(const char *name, uint8_t hash[16], uint32_t *uid) {
    char h[33] = "";
    uint32_t id = 0;
    uint64_t fl = irq_save_cli();
    int i = g_state == S_DAMAGED ? -1 : find_name(&g_db, name);
    if (i >= 0) { memcpy(h, g_db.u[i].nthash, sizeof(h)); id = g_db.u[i].uid; }
    irq_restore(fl);
    int r = (i >= 0 && strlen(h) == 32 && hex_in(h, hash, 16) == 0) ? 0 : -1;
    explicit_bzero(h, sizeof(h));
    if (r == 0 && uid) *uid = id;
    return r;
}

int users_set_www_editors(int on) {
    if (!users_caller_is_admin()) return USERS_EDENIED;
    ulock();
    snapshot(&g_work);
    int r = g_state == S_DAMAGED ? USERS_EDAMAGED : 0;
    if (r == 0 && g_work.www_editors != (on ? 1 : 0)) {
        g_work.www_editors = on ? 1 : 0;
        r = commit(&g_work);
    }
    explicit_bzero(&g_work, sizeof(g_work));
    uunlock();
    return r;
}

// ---- the check vfs.c runs for every file operation ----
int users_acc_check(uint32_t uid, const char *canon, int op) {
    if (uid == ACC_UID_SYSTEM) return 0;
    char names[USERS_MAX][USER_NAME_MAX];
    const char *homes[USERS_MAX];
    char me[USER_NAME_MAX];
    int n = 0, found = 0, admin = 0, editors;
    uint64_t fl = irq_save_cli();
    editors = g_db.www_editors;
    if (g_state != S_DAMAGED) {
        for (int i = 0; i < g_db.n && i < USERS_MAX; i++) {
            memcpy(names[n], g_db.u[i].name, USER_NAME_MAX);
            homes[n] = names[n];
            if (g_db.u[i].uid == uid) { found = 1; admin = g_db.u[i].admin; memcpy(me, g_db.u[i].name, USER_NAME_MAX); }
            n++;
        }
    }
    irq_restore(fl);
    if (!found) return -ACC_EACCES;                      // nobody, or an account that was removed
    acc_who_t who = { uid, admin, me };
    acc_policy_t pol = { editors, homes, n };
    return acc_check(&who, &pol, canon, op);
}
