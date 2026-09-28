// SmolOS — file sharing server, SMB2 (v5.1): Control Panel > File Sharing.
//
// A user process started by Network Services when "smb" is switched on
// (off by default). It shares drive C: as \\<computer>\C with Windows,
// macOS and Linux clients over SMB 2.0.2 / 2.1 (MS-SMB2) on TCP port 445.
//
// Safety rules, all enforced here:
//   * Logons are NTLMv2 only (ntlm.c). v5.4: every account can log on with
//     its own sharing password (set in Control Panel > File Sharing or User
//     Accounts; the kernel keeps its NT hash and hands it only to SYSTEM
//     programs); it is not the account password. No guest, no anonymous,
//     no LM or NTLMv1. 3 failed logons end a connection; an address with 6
//     failures in 10 minutes is refused for 10 minutes.
//   * A session has its account's rights: every request is handled while
//     this program acts as that user (plat_become), so the kernel checks
//     each file call (other users' folders, C:\system, the read-only
//     places). The checks below are a second layer.
//   * Every message is signed (HMAC-SHA256 with the NTLM session key) and
//     unsigned requests are refused, unless the settings say otherwise.
//   * C:\system (passwords, keys, settings) is never visible or reachable
//     over the share, whatever the path looks like. Paths with "..",
//     streams (":") or wildcards are refused.
//   * The share can be made read-only.
//
// No SMB1 (only its "please speak SMB2" negotiate), no SMB3 encryption,
// no oplocks or leases, no change notification. One process serves every
// connection with poll().

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include "plat.h"
#include "smb.h"
#include "hmac.h"

int timingsafe_bcmp(const void *a, const void *b, size_t n);
void explicit_bzero(void *p, size_t n);

#define SMB_DIR      "/system/smb"
#define CFG_PATH     SMB_DIR "/smb.cfg"
#define LOG_PATH     SMB_DIR "/smbd.log"

#define MAX_CONN     8
#define MAX_SESS     4
#define MAX_FILES    64           // open handles per connection (folders and pipes included)
#define FD_PER_CONN  16           // v5.4: of those, files holding one of the process's handles
#define FD_TOTAL     48           // ... and for the whole server: one user cannot take them all
#define MAX_RW       65536
#define IN_CAP       (MAX_RW + 4096)
#define OUT_MAX      (1024 * 1024)
#define GRACE_MS     30000
#define IDLE_MS      (15 * 60 * 1000)
#define FAIL_DELAY_MS 2000
#define MAX_FAILS    3
#define PREAUTH_PER_IP 3         // v5.4: connections from one address still logging on
#define PENALTY_FAILS 6
#define PENALTY_MS   (10 * 60 * 1000)

// commands
enum { C_NEGOTIATE = 0, C_SESSION_SETUP, C_LOGOFF, C_TREE_CONNECT, C_TREE_DISCONNECT, C_CREATE, C_CLOSE, C_FLUSH,
       C_READ, C_WRITE, C_LOCK, C_IOCTL, C_CANCEL, C_ECHO, C_QUERY_DIRECTORY, C_CHANGE_NOTIFY, C_QUERY_INFO, C_SET_INFO,
       C_OPLOCK_BREAK };
// status codes
#define ST_OK                 0x00000000u
#define ST_BUFFER_OVERFLOW    0x80000005u
#define ST_NO_MORE_FILES      0x80000006u
#define ST_INVALID_INFO_CLASS 0xC0000003u
#define ST_INFO_LENGTH_MISMATCH 0xC0000004u
#define ST_INVALID_HANDLE     0xC0000008u
#define ST_INVALID_PARAMETER  0xC000000Du
#define ST_NO_SUCH_FILE       0xC000000Fu
#define ST_INVALID_DEVICE_REQ 0xC0000010u
#define ST_END_OF_FILE        0xC0000011u
#define ST_MORE_PROCESSING    0xC0000016u
#define ST_ACCESS_DENIED      0xC0000022u
#define ST_BUFFER_TOO_SMALL   0xC0000023u
#define ST_NAME_INVALID       0xC0000033u
#define ST_NAME_NOT_FOUND     0xC0000034u
#define ST_NAME_COLLISION     0xC0000035u
#define ST_PATH_NOT_FOUND     0xC000003Au
#define ST_DELETE_PENDING     0xC0000056u
#define ST_LOGON_FAILURE      0xC000006Du
#define ST_DISK_FULL          0xC000007Fu
#define ST_INSUFF_RESOURCES   0xC000009Au
#define ST_TOO_MANY_OPENED    0xC000011Fu
#define ST_FILE_IS_A_DIRECTORY 0xC00000BAu
#define ST_NOT_SUPPORTED      0xC00000BBu
#define ST_BAD_NETWORK_NAME   0xC00000CCu
#define ST_DIRECTORY_NOT_EMPTY 0xC0000101u
#define ST_NOT_A_DIRECTORY    0xC0000103u
#define ST_FS_DRIVER_REQUIRED 0xC000019Cu
#define ST_USER_SESSION_DELETED 0xC0000203u
#define ST_NETWORK_NAME_DELETED 0xC00000C9u
#define ST_REQUEST_NOT_ACCEPTED 0xC00000D0u

#define FL_RESPONSE 0x1
#define FL_RELATED  0x4
#define FL_SIGNED   0x8

#define A_READ_DATA 0x1
#define A_WRITE_DATA 0x2
#define A_APPEND 0x4
#define A_WRITE_EA 0x10
#define A_WRITE_ATTR 0x100
#define A_DELETE 0x10000
#define A_MAX_ALLOWED 0x02000000
#define A_GENERIC_ALL 0x10000000
#define A_GENERIC_WRITE 0x40000000
#define A_GENERIC_READ 0x80000000
#define A_WRITES (A_WRITE_DATA | A_APPEND | A_WRITE_EA | A_WRITE_ATTR | A_DELETE | A_GENERIC_WRITE | A_GENERIC_ALL)

#define ATTR_READONLY 0x01
#define ATTR_DIRECTORY 0x10
#define ATTR_ARCHIVE 0x20

// ------------------------------------------------------------------ settings
static struct {
    char     share[16];
    int      read_only;
    int      signing_required;
    unsigned port;
    int      max_conn;
} g_cfg;

static plat_identity_t g_id;
static char g_netbios[16];
static uint8_t g_server_guid[16];
static uint64_t g_start;

// ------------------------------------------------------------------ state
typedef struct {
    int      used, valid, signing;
    uint64_t id;
    ntlm_t   ntlm;
    uint8_t  key[16];
    char     user[64];
    uint32_t uid;                      // v5.4: the account
    uint32_t trees;                    // bit 1 = disk share, bit 2 = IPC$
} sess_t;

typedef struct {
    int      used;
    uint64_t pid, vid;
    uint64_t sess; uint32_t tree;
    char     path[264];                // SmolOS path "/a/b" ("/" = share root)
    int      is_dir, is_pipe, fd, delete_on_close;
    uint32_t uid;                      // v5.4: who opened it (delete-on-close runs as them)
    uint32_t access;
    uint32_t dir_index; int dots, dir_done; char pattern[128];
    buf_t    pipe_out;
} ofile_t;

typedef struct {
    int      used, fd;
    uint32_t ip; uint16_t port;
    uint64_t start, last, closing_since, delay_until;
    int      closing, negotiated, fails, client_requires_signing;
    uint16_t dialect;
    uint8_t *in; uint32_t in_n;
    buf_t    out, delayed;
    sess_t   sess[MAX_SESS];
    ofile_t *files;
} conn_t;

static conn_t g_c[MAX_CONN];

// ------------------------------------------------------------------ helpers
static uint64_t filetime(uint32_t unix_s) { return unix_s ? ((uint64_t)unix_s + 11644473600ULL) * 10000000ULL : 0; }
static uint64_t now_ft(void) { return filetime(plat_unix_time()); }

static void ip_str(uint32_t ip, char *out, size_t cap) { snprintf(out, cap, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255); }

static void logf_(uint32_t ip, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void logf_(uint32_t ip, const char *fmt, ...) {
    char msg[200], line[260], ts[24], ips[20];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    // v5.5: names from the network may hold line breaks: one message, one line
    for (char *q = msg; *q; q++) if ((unsigned char)*q < 0x20 || *q == 0x7F) *q = '?';
    ip_str(ip, ips, sizeof(ips));
    plat_log("%s %s", ip ? ips : "-", msg);
    plat_time_str(ts, sizeof(ts));
    snprintf(line, sizeof(line), "%s  %-15s  %s\r\n", ts, ip ? ips : "-", msg);
    uint32_t old = plat_become(PLAT_UID_SYSTEM);          // v5.4: the log is ours, not the user's
    plat_append_file(LOG_PATH, line, 128 * 1024);
    plat_become(old);
}

static int ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'a' && x <= 'z') x = (char)(x - 32);
        if (y >= 'a' && y <= 'z') y = (char)(y - 32);
        if (x != y) return 0;
    }
    return !*a && !*b;
}

static uint64_t path_id(const char *p) {
    uint64_t h = 0xcbf29ce484222325ULL;
    for (; *p; p++) { char c = *p; if (c >= 'A' && c <= 'Z') c = (char)(c + 32); h ^= (uint8_t)c; h *= 0x100000001b3ULL; }
    return h ? h : 1;
}

// Is this SmolOS path inside C:\system (never shared)?
static int hidden(const char *path) {
    const char *p = path;
    while (*p == '/') p++;
    const char *e = strchr(p, '/');
    size_t n = e ? (size_t)(e - p) : strlen(p);
    char first[16];
    if (n == 0 || n >= sizeof(first)) return 0;
    memcpy(first, p, n); first[n] = 0;
    return ieq(first, "system");
}

// A path from the client (UTF-16, relative to the share, "\" separated)
// to a SmolOS path. 0 ok, else an NT status.
static uint32_t map_path(const uint8_t *u, size_t bytes, char *out, size_t cap) {
    char a[260];
    if (bytes == 0) { strcpy(out, "/"); return ST_OK; }
    if (utf16_to_ascii(u, bytes, a, sizeof(a)) < 0) return ST_NAME_INVALID;
    size_t o = 0;
    out[o++] = '/';
    const char *p = a;
    while (*p == '\\' || *p == '/') p++;
    while (*p) {
        const char *s = p;
        while (*p && *p != '\\' && *p != '/') p++;
        size_t n = (size_t)(p - s);
        while (*p == '\\' || *p == '/') p++;
        if (n == 0) continue;
        if ((n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.')) return ST_NAME_INVALID;
        for (size_t i = 0; i < n; i++) if (strchr("\"*?<>|:", s[i])) return ST_NAME_INVALID;
        if (o > 1) out[o++] = '/';
        if (o + n + 1 >= cap) return ST_NAME_INVALID;
        memcpy(out + o, s, n);
        o += n;
    }
    out[o] = 0;
    if (hidden(out)) return ST_ACCESS_DENIED;
    return ST_OK;
}

static void parent_of(const char *path, char *out, size_t cap) {
    snprintf(out, cap, "%s", path);
    char *b = strrchr(out, '/');
    if (!b || b == out) strcpy(out, "/"); else *b = 0;
}

// DOS/Windows wildcard match, without case: * ? and the DOS forms < > "
// ("<" is taken as "*", ">" as "?"; "?" or ">" at the end of the name
// match nothing; '"' matches a dot or the end). v5.4: the set of name
// positions the pattern can have reached is carried along, so the time
// grows with pattern x name length, never exponentially (the recursive
// version froze the server on "*a*a*a*a*b" against a long name).
static int wild(const char *pat, const char *s) {
    size_t n = strlen(s);
    uint8_t at[1025], nx[1025];
    if (n > 1024) return 0;
    memset(at, 0, n + 1);
    at[0] = 1;
    for (; *pat; pat++) {
        char p = *pat;
        memset(nx, 0, n + 1);
        int any = 0;
        if (p == '*' || p == '<') {
            size_t i = 0;
            while (i <= n && !at[i]) i++;
            for (; i <= n; i++) nx[i] = 1, any = 1;
        } else {
            for (size_t i = 0; i <= n; i++) {
                if (!at[i]) continue;
                if (p == '?' || p == '>') {
                    if (i < n) { nx[i + 1] = 1; any = 1; }
                    else if (strspn(pat + 1, "?>\"") == strlen(pat + 1)) return 1;   // at the end: the rest may match nothing
                } else if (p == '"') {
                    if (i < n && s[i] == '.') { nx[i + 1] = 1; any = 1; }
                    else if (i == n) { nx[i] = 1; any = 1; }
                } else if (i < n) {
                    char x = p, y = s[i];
                    if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
                    if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
                    if (x == y) { nx[i + 1] = 1; any = 1; }
                }
            }
        }
        if (!any) return 0;
        memcpy(at, nx, n + 1);
    }
    return at[n];
}

// Time since t. Timestamps taken after `now` was read (a connection
// accepted in this round) count as 0, not as a wrapped-around 584 million years.
static uint64_t since(uint64_t now, uint64_t t) { return now > t ? now - t : 0; }

// ------------------------------------------------------------------ penalties
static struct { uint32_t ip; int fails; uint64_t first, until; } g_pen[32];
static int penalized(uint32_t ip, uint64_t now) {
    for (int i = 0; i < 32; i++) if (g_pen[i].ip == ip && g_pen[i].until > now) return 1;
    return 0;
}
static void penalty_fail(uint32_t ip, uint64_t now) {
    int slot = -1, oldest = 0;
    for (int i = 0; i < 32; i++) {
        if (g_pen[i].ip == ip) { slot = i; break; }
        if (g_pen[i].first < g_pen[oldest].first) oldest = i;
    }
    if (slot < 0) { slot = oldest; memset(&g_pen[slot], 0, sizeof(g_pen[slot])); g_pen[slot].ip = ip; }
    if (since(now, g_pen[slot].first) > PENALTY_MS) { g_pen[slot].first = now; g_pen[slot].fails = 0; }
    if (++g_pen[slot].fails >= PENALTY_FAILS) {
        g_pen[slot].until = now + PENALTY_MS;
        g_pen[slot].fails = 0;
        logf_(ip, "too many failed logons: address refused for 10 minutes");
    }
}

// ------------------------------------------------------------------ files
static int g_open_fds;                           // files open through plat_open, all connections
static int fd_open(const char *path, int mode) { int fd = plat_open(path, mode); if (fd >= 0) g_open_fds++; return fd; }
static void fd_close(int fd) { if (fd >= 0) { plat_fclose(fd); g_open_fds--; } }

static void file_close(ofile_t *f) {
    if (!f->used) return;
    if (f->fd >= 0) fd_close(f->fd);
    f->fd = -1;
    if (f->delete_on_close && !g_cfg.read_only && strcmp(f->path, "/")) {
        uint32_t old = plat_become(f->uid);            // v5.4: as the user who asked for it
        int r = f->is_dir ? plat_rmdir(f->path) : plat_unlink(f->path);
        plat_become(old);
        if (r < 0) plat_log("delete of %s failed (%d)", f->path, r);
    }
    buf_free(&f->pipe_out);
    memset(f, 0, sizeof(*f));
    f->fd = -1;
}
static void close_files(conn_t *c, uint64_t sess, uint32_t tree_mask) {
    for (int i = 0; i < MAX_FILES; i++) {
        ofile_t *f = &c->files[i];
        if (f->used && f->sess == sess && (tree_mask & (1u << f->tree))) file_close(f);
    }
}
static ofile_t *file_find(conn_t *c, uint64_t sess, uint32_t tree, uint64_t pid, uint64_t vid) {
    for (int i = 0; i < MAX_FILES; i++) {
        ofile_t *f = &c->files[i];
        if (f->used && f->pid == pid && f->vid == vid && f->sess == sess && f->tree == tree) return f;
    }
    return 0;
}

static void conn_free(conn_t *c) {
    if (c->files) {
        for (int i = 0; i < MAX_FILES; i++) file_close(&c->files[i]);
        free(c->files);
    }
    for (int i = 0; i < MAX_SESS; i++) ntlm_free(&c->sess[i].ntlm);
    if (c->fd >= 0) plat_close(c->fd);
    if (c->in) free(c->in);
    buf_free(&c->out); buf_free(&c->delayed);
    explicit_bzero(c, sizeof(*c));
    c->fd = -1;
}
static void conn_close(conn_t *c, const char *why) {
    if (c->closing) return;
    if (why) logf_(c->ip, "connection closed: %s", why);
    c->closing = 1;
    c->closing_since = plat_ms();
}

// ------------------------------------------------------------------ request context
typedef struct {
    conn_t        *c;
    const uint8_t *req; uint32_t len;      // this request: header and body
    const uint8_t *b; uint32_t blen;       // body
    buf_t         *o;                      // response being built
    size_t         rsp;                    // offset of the response header in o
    sess_t        *s;
    uint64_t       sess_id; uint32_t tree;
    uint64_t       fid_p, fid_v;           // file of the previous request (compounds)
    int            have_fid;
    uint32_t       prev_status;
    uint32_t       err_data;               // ST_BUFFER_TOO_SMALL: the size needed
    int            no_reply;
} rq_t;

static uint8_t *body_room(rq_t *r, size_t n) { return buf_room(r->o, n); }

static sess_t *sess_find(conn_t *c, uint64_t id) {
    for (int i = 0; i < MAX_SESS; i++) if (c->sess[i].used && c->sess[i].id == id) return &c->sess[i];
    return 0;
}

static void sign(const sess_t *s, uint8_t *msg, size_t n) {
    uint8_t mac[32];
    put32(msg + 16, le32(msg + 16) | FL_SIGNED);
    memset(msg + 48, 0, 16);
    hmac_sha256(s->key, 16, msg, n, mac);
    memcpy(msg + 48, mac, 16);
}
static int verify(const sess_t *s, const uint8_t *msg, size_t n) {
    uint8_t *copy = (uint8_t *)malloc(n), mac[32];
    if (!copy) return 0;
    memcpy(copy, msg, n);
    memset(copy + 48, 0, 16);
    hmac_sha256(s->key, 16, copy, n, mac);
    free(copy);
    return timingsafe_bcmp(mac, msg + 48, 16) == 0;
}

// ------------------------------------------------------------------ NEGOTIATE
static void negotiate_body(rq_t *r, uint16_t dialect) {
    buf_t blob = { 0 };
    ntlm_negotiate_blob(&blob);
    uint8_t *p = body_room(r, 64);
    if (!p) { buf_free(&blob); return; }
    put16(p, 65);
    put16(p + 2, (uint16_t)(0x01 | (g_cfg.signing_required ? 0x02 : 0)));
    put16(p + 4, dialect);
    memcpy(p + 8, g_server_guid, 16);
    put32(p + 24, 0);                       // capabilities
    put32(p + 28, MAX_RW); put32(p + 32, MAX_RW); put32(p + 36, MAX_RW);
    put64(p + 40, now_ft());
    put64(p + 48, 0);
    put16(p + 56, 128);
    put16(p + 58, (uint16_t)blob.n);
    buf_raw(r->o, blob.d, blob.n);
    buf_free(&blob);
}

static uint32_t do_negotiate(rq_t *r) {
    if (r->c->negotiated) { conn_close(r->c, "second NEGOTIATE"); r->no_reply = 1; return ST_OK; }
    if (r->blen < 36) return ST_INVALID_PARAMETER;
    uint16_t n = le16(r->b + 2);
    if (n == 0 || 36 + (size_t)n * 2 > r->blen) return ST_INVALID_PARAMETER;
    uint16_t best = 0;
    for (uint16_t i = 0; i < n; i++) {
        uint16_t d = le16(r->b + 36 + 2 * i);
        if ((d == 0x0202 || d == 0x0210) && d > best) best = d;
    }
    if (!best) { logf_(r->c->ip, "client offered no SMB 2.0/2.1 dialect"); return ST_NOT_SUPPORTED; }
    r->c->dialect = best;
    r->c->negotiated = 1;
    r->c->client_requires_signing = (le16(r->b + 4) & 0x02) != 0;
    negotiate_body(r, best);
    return ST_OK;
}

// SMB1 NEGOTIATE naming "SMB 2.???" or "SMB 2.002": answer in SMB2.
static void smb1_negotiate(conn_t *c, const uint8_t *m, uint32_t len, buf_t *o) {
    if (len < 35 || m[4] != 0x72) { conn_close(c, "SMB1 is not supported"); return; }
    uint16_t bc = le16(m + 33);
    const uint8_t *d = m + 35, *end = m + 35 + bc;
    if (35 + (size_t)bc > len) { conn_close(c, "bad SMB1 negotiate"); return; }
    int wild_ = 0, two = 0;
    while (d < end) {
        if (*d++ != 0x02) break;
        const uint8_t *z = memchr(d, 0, (size_t)(end - d));
        if (!z) break;
        if (!strcmp((const char *)d, "SMB 2.???")) wild_ = 1;
        if (!strcmp((const char *)d, "SMB 2.002")) two = 1;
        d = z + 1;
    }
    if (!wild_ && !two) { conn_close(c, "client speaks only SMB1 (not supported)"); return; }
    rq_t r;
    memset(&r, 0, sizeof(r));
    r.c = c; r.o = o; r.rsp = o->n;
    uint8_t *h = buf_room(o, 64);
    if (!h) return;
    h[0] = 0xFE; h[1] = 'S'; h[2] = 'M'; h[3] = 'B';
    put16(h + 4, 64); put16(h + 14, 1); put32(h + 16, FL_RESPONSE);
    negotiate_body(&r, wild_ ? 0x02FF : 0x0202);
    if (!wild_) { c->negotiated = 1; c->dialect = 0x0202; }
}

// ------------------------------------------------------------------ SESSION_SETUP / LOGOFF
// v5.4: the kernel keeps each account's sharing password (its NT hash)
static int share_hash(const char *user, uint8_t hash[16], uint32_t *uid) {
    int r = plat_share_hash(user, hash);
    if (r <= (int)PLAT_UID_NOBODY) return -1;
    *uid = (uint32_t)r;
    return 0;
}

static uint32_t do_session_setup(rq_t *r) {
    conn_t *c = r->c;
    if (!c->negotiated) return ST_INVALID_PARAMETER;
    if (r->blen < 24) return ST_INVALID_PARAMETER;
    size_t off = le16(r->b + 12), len = le16(r->b + 14);
    if (off < 64 + 24 || off + len > r->len) return ST_INVALID_PARAMETER;
    const uint8_t *blob = r->req + off;
    int client_req = (r->b[3] & 0x02) != 0;
    sess_t *s = 0;
    if (r->sess_id == 0) {
        for (int i = 0; i < MAX_SESS; i++) if (!c->sess[i].used) { s = &c->sess[i]; break; }
        if (!s) return ST_INSUFF_RESOURCES;
        memset(s, 0, sizeof(*s));
        s->used = 1;
        do plat_random(&s->id, sizeof(s->id)); while (s->id == 0 || s->id == ~0ULL);
    } else {
        s = sess_find(c, r->sess_id);
        if (!s) return ST_USER_SESSION_DELETED;
        if (s->valid) return ST_REQUEST_NOT_ACCEPTED;      // no re-authentication
    }
    r->sess_id = s->id;
    put64(r->o->d + r->rsp + 40, s->id);
    ntlm_server_t srv = { g_netbios, share_hash };
    buf_t tok = { 0 };
    int rc = ntlm_step(&s->ntlm, &srv, blob, len, &tok);
    if (rc == 1) {
        uint8_t *p = body_room(r, 8);
        if (p) { put16(p, 9); put16(p + 2, 0); put16(p + 4, (uint16_t)(64 + 8)); put16(p + 6, (uint16_t)tok.n); buf_raw(r->o, tok.d, tok.n); }
        buf_free(&tok);
        return ST_MORE_PROCESSING;
    }
    if (rc == 0) {
        s->valid = 1;
        memcpy(s->key, s->ntlm.session_key, 16);
        plat_user_t pu;
        if (plat_user(s->ntlm.user, &pu) < 0 || pu.uid != s->ntlm.uid) {   // removed meanwhile
            ntlm_free(&s->ntlm); memset(s, 0, sizeof(*s)); buf_free(&tok);
            return ST_LOGON_FAILURE;
        }
        s->uid = pu.uid;
        snprintf(s->user, sizeof(s->user), "%s", pu.name);
        s->signing = g_cfg.signing_required || c->client_requires_signing || client_req;
        ntlm_free(&s->ntlm);
        uint8_t *p = body_room(r, 8);
        if (p) { put16(p, 9); put16(p + 2, 0); put16(p + 4, (uint16_t)(64 + 8)); put16(p + 6, (uint16_t)tok.n); buf_raw(r->o, tok.d, tok.n); }
        buf_free(&tok);
        r->s = s;
        logf_(c->ip, "logon ok for '%s' (%s)%s", s->user, pu.admin ? "Administrator" : "Standard user", s->signing ? " (signed)" : "");
        return ST_OK;
    }
    buf_free(&tok);
    char who[64];
    snprintf(who, sizeof(who), "%s", s->ntlm.user[0] ? s->ntlm.user : "?");
    ntlm_free(&s->ntlm);
    memset(s, 0, sizeof(*s));
    if (rc == -2) return ST_INVALID_PARAMETER;
    c->fails++;
    uint64_t now = plat_ms();
    penalty_fail(c->ip, now);
    plat_user_t pu;
    int nopw = plat_user(who, &pu) == 0 && !pu.has_share_password;
    logf_(c->ip, "logon failed for '%s'%s (%d of %d)", who, nopw ? " (that account has no sharing password)" : "", c->fails, MAX_FAILS);
    c->delay_until = now + FAIL_DELAY_MS;
    if (c->fails >= MAX_FAILS) conn_close(c, "too many failed logons");
    return ST_LOGON_FAILURE;
}

static uint32_t do_logoff(rq_t *r) {
    if (!r->s) return ST_USER_SESSION_DELETED;
    close_files(r->c, r->s->id, 0xFFFFFFFFu);
    uint8_t *p = body_room(r, 4);
    if (p) put16(p, 4);
    // sign with the key before it goes (done by the caller: keep the session until then)
    r->s->valid = 2;                                  // removed after the response is signed
    return ST_OK;
}

// ------------------------------------------------------------------ TREE_CONNECT
static uint32_t do_tree_connect(rq_t *r) {
    if (!r->s) return ST_USER_SESSION_DELETED;
    if (r->blen < 8) return ST_INVALID_PARAMETER;
    size_t off = le16(r->b + 4), len = le16(r->b + 6);
    if (off < 72 || off + len > r->len) return ST_INVALID_PARAMETER;
    char path[200];
    if (utf16_to_ascii(r->req + off, len, path, sizeof(path)) < 0) return ST_BAD_NETWORK_NAME;
    const char *share = strrchr(path, '\\');
    share = share ? share + 1 : path;
    uint32_t tree;
    if (ieq(share, g_cfg.share)) tree = 1;
    else if (ieq(share, "IPC$")) tree = 2;
    else { logf_(r->c->ip, "no share named '%s'", share); return ST_BAD_NETWORK_NAME; }
    r->s->trees |= 1u << tree;
    r->tree = tree;
    put32(r->o->d + r->rsp + 36, tree);
    uint8_t *p = body_room(r, 16);
    if (!p) return ST_INSUFF_RESOURCES;
    put16(p, 16);
    p[2] = tree == 1 ? 1 : 2;                         // disk / pipe
    put32(p + 4, 0x30);                               // no client-side caching
    put32(p + 8, 0);
    put32(p + 12, tree == 1 && g_cfg.read_only ? 0x001200A9 : 0x001F01FF);
    return ST_OK;
}

static uint32_t do_tree_disconnect(rq_t *r) {
    if (!r->s) return ST_USER_SESSION_DELETED;
    if (!(r->s->trees & (1u << r->tree))) return ST_NETWORK_NAME_DELETED;
    close_files(r->c, r->s->id, 1u << r->tree);
    r->s->trees &= ~(1u << r->tree);
    uint8_t *p = body_room(r, 4);
    if (p) put16(p, 4);
    return ST_OK;
}

// ------------------------------------------------------------------ CREATE / CLOSE
static void put_times(uint8_t *p, uint32_t mtime) {
    uint64_t t = filetime(mtime ? mtime : (uint32_t)g_start);
    put64(p, t); put64(p + 8, t); put64(p + 16, t); put64(p + 24, t);
}
static uint64_t alloc_size(uint64_t n) { return (n + 4095) & ~4095ULL; }
static uint32_t attrs(const plat_stat_t *st) {
    uint32_t a = st->is_dir ? ATTR_DIRECTORY : ATTR_ARCHIVE;
    if (g_cfg.read_only && !st->is_dir) a |= ATTR_READONLY;
    return a;
}
static uint32_t map_err(int e) {
    switch (-e) {
        case PLAT_ENOENT: return ST_NAME_NOT_FOUND;
        case PLAT_EEXIST: return ST_NAME_COLLISION;
        case PLAT_ENOTDIR: return ST_PATH_NOT_FOUND;
        case PLAT_EISDIR: return ST_FILE_IS_A_DIRECTORY;
        case PLAT_ENOSPC: return ST_DISK_FULL;
        case PLAT_ENOTEMPTY: return ST_DIRECTORY_NOT_EMPTY;
        case PLAT_EACCES: return ST_ACCESS_DENIED;
        default: return ST_ACCESS_DENIED;
    }
}

static ofile_t *file_new(conn_t *c, rq_t *r) {
    for (int i = 0; i < MAX_FILES; i++) {
        ofile_t *f = &c->files[i];
        if (f->used) continue;
        memset(f, 0, sizeof(*f));
        f->used = 1; f->fd = -1;
        f->pid = (uint64_t)(i + 1);
        do plat_random(&f->vid, sizeof(f->vid)); while (f->vid == 0 || f->vid == ~0ULL);
        f->sess = r->s->id; f->tree = r->tree; f->uid = r->s->uid;
        return f;
    }
    return 0;
}

static uint32_t do_create(rq_t *r) {
    conn_t *c = r->c;
    if (!r->s) return ST_USER_SESSION_DELETED;
    if (!(r->s->trees & (1u << r->tree))) return ST_NETWORK_NAME_DELETED;
    if (r->blen < 56) return ST_INVALID_PARAMETER;
    uint32_t access = le32(r->b + 24), disp = le32(r->b + 36), opts = le32(r->b + 40);
    size_t noff = le16(r->b + 44), nlen = le16(r->b + 46);
    if (nlen && (noff < 64 + 56 || noff + nlen > r->len)) return ST_INVALID_PARAMETER;
    if (disp > 5) return ST_INVALID_PARAMETER;
    if (r->tree == 2) {                                   // IPC$: only \PIPE\srvsvc
        char name[64];
        if (utf16_to_ascii(r->req + noff, nlen, name, sizeof(name)) < 0) return ST_NAME_NOT_FOUND;
        const char *n = name;
        if (!strncmp(n, "\\PIPE\\", 6) || !strncmp(n, "\\pipe\\", 6)) n += 6;
        while (*n == '\\') n++;
        if (!ieq(n, "srvsvc")) return ST_NAME_NOT_FOUND;
        ofile_t *f = file_new(c, r);
        if (!f) return ST_INSUFF_RESOURCES;
        f->is_pipe = 1;
        strcpy(f->path, "srvsvc");
        r->fid_p = f->pid; r->fid_v = f->vid; r->have_fid = 1;
        uint8_t *p = body_room(r, 88);
        if (!p) return ST_INSUFF_RESOURCES;
        put16(p, 89); put32(p + 4, 1); put32(p + 56, 0x80);
        put64(p + 64, f->pid); put64(p + 72, f->vid);
        return ST_OK;
    }
    char path[264];
    uint32_t st = map_path(r->req + noff, nlen, path, sizeof(path));
    if (st) return st;
    int wants_write = (access & A_WRITES) || disp == 0 || disp == 2 || disp == 4 || disp == 5 || (opts & 0x1000);
    int ro = g_cfg.read_only;
    plat_stat_t fs;
    int exists = plat_stat(path, &fs) == 0;
    int is_root = !strcmp(path, "/");
    if ((opts & 0x1) && exists && !fs.is_dir) return ST_NOT_A_DIRECTORY;
    if ((opts & 0x40) && exists && fs.is_dir) return ST_FILE_IS_A_DIRECTORY;
    uint32_t action;
    if (exists) {
        if (disp == 2) return ST_NAME_COLLISION;
        if (fs.is_dir && (disp == 0 || disp == 4 || disp == 5)) return ST_INVALID_PARAMETER;
        if (ro && (disp == 0 || disp == 4 || disp == 5)) return ST_ACCESS_DENIED;
        action = disp == 0 ? 0 : (disp == 4 || disp == 5) ? 3 : 1;
    } else {
        if (disp == 1 || disp == 4) {
            char par[264]; plat_stat_t ps;
            parent_of(path, par, sizeof(par));
            return (plat_stat(par, &ps) == 0 && ps.is_dir) ? ST_NAME_NOT_FOUND : ST_PATH_NOT_FOUND;
        }
        if (ro) return ST_ACCESS_DENIED;
        char par[264]; plat_stat_t ps;
        parent_of(path, par, sizeof(par));
        if (plat_stat(par, &ps) < 0 || !ps.is_dir) return ST_PATH_NOT_FOUND;
        action = 2;
    }
    if (ro && (access & (A_WRITE_DATA | A_APPEND | A_DELETE | A_GENERIC_WRITE)) && !(access & A_MAX_ALLOWED)) return ST_ACCESS_DENIED;
    if (ro && (opts & 0x1000)) return ST_ACCESS_DENIED;
    if (is_root && ((opts & 0x1000) || (access & A_DELETE))) return ST_ACCESS_DENIED;
    // v5.4: a delete happens at close; say no now if this user may not
    if ((opts & 0x1000) && exists && plat_access(path, PLAT_ACC_DELETE) < 0) return ST_ACCESS_DENIED;
    ofile_t *f = file_new(c, r);
    if (!f) return ST_INSUFF_RESOURCES;
    snprintf(f->path, sizeof(f->path), "%s", path);
    f->access = access;
    int is_dir = exists ? fs.is_dir : (opts & 0x1) != 0;
    f->is_dir = is_dir;
    if (is_dir) {
        if (!exists) {
            int e = plat_mkdir(path);
            if (e < 0) { file_close(f); return map_err(e); }
        }
    } else {
        int mode = (!ro && wants_write) ? PLAT_O_RDWR : PLAT_O_RDONLY;
        if (!exists) mode |= PLAT_O_CREAT | PLAT_O_EXCL;
        else if (action == 0 || action == 3) mode |= PLAT_O_TRUNC;
        int mine = 0;
        for (int i = 0; i < MAX_FILES; i++) if (c->files[i].used && c->files[i].fd >= 0) mine++;
        if (mine >= FD_PER_CONN || g_open_fds >= FD_TOTAL) { file_close(f); return ST_TOO_MANY_OPENED; }
        f->fd = fd_open(path, mode);
        if (f->fd < 0) { uint32_t e = map_err(f->fd); f->fd = -1; file_close(f); return e; }
    }
    if (opts & 0x1000) f->delete_on_close = 1;
    if (plat_stat(path, &fs) < 0) memset(&fs, 0, sizeof(fs));
    r->fid_p = f->pid; r->fid_v = f->vid; r->have_fid = 1;
    uint8_t *p = body_room(r, 88);
    if (!p) return ST_INSUFF_RESOURCES;
    put16(p, 89);
    put32(p + 4, action);
    put_times(p + 8, fs.mtime);
    put64(p + 40, is_dir ? 0 : alloc_size(fs.size));
    put64(p + 48, is_dir ? 0 : fs.size);
    put32(p + 56, attrs(&fs));
    put64(p + 64, f->pid); put64(p + 72, f->vid);
    return ST_OK;
}

static ofile_t *req_file(rq_t *r, const uint8_t *fid) {
    uint64_t p = le64(fid), v = le64(fid + 8);
    if (p == ~0ULL && v == ~0ULL) {
        if (!r->have_fid) return 0;
        p = r->fid_p; v = r->fid_v;
    }
    if (!r->s) return 0;
    ofile_t *f = file_find(r->c, r->s->id, r->tree, p, v);
    if (f) { r->fid_p = f->pid; r->fid_v = f->vid; r->have_fid = 1; }
    return f;
}

static uint32_t do_close(rq_t *r) {
    if (r->blen < 24) return ST_INVALID_PARAMETER;
    ofile_t *f = req_file(r, r->b + 8);
    if (!f) return ST_INVALID_HANDLE;
    int post = le16(r->b + 2) & 1;
    char path[264];
    snprintf(path, sizeof(path), "%s", f->path);
    int pipe = f->is_pipe;
    file_close(f);
    uint8_t *p = body_room(r, 60);
    if (!p) return ST_INSUFF_RESOURCES;
    put16(p, 60);
    plat_stat_t fs;
    if (post && !pipe && plat_stat(path, &fs) == 0) {
        put16(p + 2, 1);
        put_times(p + 8, fs.mtime);
        put64(p + 40, fs.is_dir ? 0 : alloc_size(fs.size));
        put64(p + 48, fs.is_dir ? 0 : fs.size);
        put32(p + 56, attrs(&fs));
    }
    return ST_OK;
}

// ------------------------------------------------------------------ READ / WRITE / FLUSH / LOCK
static uint32_t do_read(rq_t *r) {
    if (r->blen < 48) return ST_INVALID_PARAMETER;
    uint32_t len = le32(r->b + 4), minc = le32(r->b + 32);
    uint64_t off = le64(r->b + 8);
    ofile_t *f = req_file(r, r->b + 16);
    if (!f) return ST_INVALID_HANDLE;
    if (len > MAX_RW) return ST_INVALID_PARAMETER;
    uint8_t *p = body_room(r, 16);
    if (!p) return ST_INSUFF_RESOURCES;
    size_t hdr_at = r->o->n - 16;
    if (f->is_pipe) {
        uint32_t k = f->pipe_out.n < len ? (uint32_t)f->pipe_out.n : len;
        if (k == 0) return ST_END_OF_FILE;
        buf_raw(r->o, f->pipe_out.d, k);
        buf_consume(&f->pipe_out, k);
        uint8_t *h = r->o->d + hdr_at;
        put16(h, 17); h[2] = 80; put32(h + 4, k); put32(h + 8, (uint32_t)f->pipe_out.n);
        return ST_OK;
    }
    if (f->is_dir) return ST_INVALID_DEVICE_REQ;
    if (!(f->access & (A_READ_DATA | A_GENERIC_READ | A_GENERIC_ALL | A_MAX_ALLOWED))) return ST_ACCESS_DENIED;
    uint8_t *d = body_room(r, len);
    if (!d && len) return ST_INSUFF_RESOURCES;
    long got = len ? plat_pread(f->fd, d, len, off) : 0;
    if (got < 0) return map_err((int)got);
    r->o->n -= len - (size_t)got;
    if ((got == 0 && len > 0) || (uint32_t)got < minc) return ST_END_OF_FILE;
    uint8_t *h = r->o->d + hdr_at;
    put16(h, 17); h[2] = 80; put32(h + 4, (uint32_t)got);
    return ST_OK;
}

static uint32_t do_write(rq_t *r) {
    if (r->blen < 48) return ST_INVALID_PARAMETER;
    size_t doff = le16(r->b + 2);
    uint32_t len = le32(r->b + 4);
    uint64_t off = le64(r->b + 8);
    ofile_t *f = req_file(r, r->b + 16);
    if (!f) return ST_INVALID_HANDLE;
    if (len > MAX_RW || (len && (doff < 64 + 48 || doff + len > r->len))) return ST_INVALID_PARAMETER;
    const uint8_t *data = r->req + doff;
    if (f->is_pipe) {
        if (rpc_srvsvc(&(rpc_server_t){ g_netbios, g_cfg.share, "SmolOS drive C:" }, data, len, &f->pipe_out) < 0) return ST_INVALID_PARAMETER;
    } else {
        if (f->is_dir) return ST_INVALID_DEVICE_REQ;
        if (g_cfg.read_only || !(f->access & (A_WRITE_DATA | A_APPEND | A_GENERIC_WRITE | A_GENERIC_ALL | A_MAX_ALLOWED))) return ST_ACCESS_DENIED;
        if (off == ~0ULL) { plat_stat_t fs; off = plat_stat(f->path, &fs) == 0 ? fs.size : 0; }   // append
        long w = len ? plat_pwrite(f->fd, data, len, off) : 0;
        if (w < 0) return map_err((int)w);
        if ((uint32_t)w != len) return ST_DISK_FULL;
    }
    uint8_t *p = body_room(r, 16);
    if (!p) return ST_INSUFF_RESOURCES;
    put16(p, 17); put32(p + 4, len);
    return ST_OK;
}

static uint32_t simple_ok(rq_t *r) { uint8_t *p = body_room(r, 4); if (p) put16(p, 4); return ST_OK; }

// ------------------------------------------------------------------ QUERY_DIRECTORY
static size_t dir_entry(uint8_t cls, buf_t *o, size_t cap_left, const char *name, const plat_stat_t *st, uint64_t id) {
    size_t nl = 2 * strlen(name), fixed;
    switch (cls) {
        case 1: fixed = 64; break;    // FileDirectoryInformation
        case 2: fixed = 68; break;    // FileFullDirectoryInformation
        case 3: fixed = 94; break;    // FileBothDirectoryInformation
        case 12: fixed = 12; break;   // FileNamesInformation
        case 37: fixed = 104; break;  // FileIdBothDirectoryInformation
        case 38: fixed = 80; break;   // FileIdFullDirectoryInformation
        default: return 0;
    }
    size_t need = fixed + nl;
    if (need > cap_left) return 0;
    size_t at = o->n;
    uint8_t *p = buf_room(o, need);
    if (!p) return 0;
    if (cls == 12) {
        put32(p + 8, (uint32_t)nl);
    } else {
        put_times(p + 8, st->mtime);
        put64(p + 40, st->is_dir ? 0 : st->size);
        put64(p + 48, st->is_dir ? 0 : alloc_size(st->size));
        put32(p + 56, attrs(st));
        put32(p + 60, (uint32_t)nl);
        if (cls == 37) put64(p + 96, id);
        if (cls == 38) put64(p + 72, id);
    }
    uint8_t *np = o->d + at + fixed;
    for (size_t i = 0; name[i]; i++) put16(np + 2 * i, (uint8_t)name[i]);
    return need;
}

static uint32_t do_query_directory(rq_t *r) {
    if (r->blen < 32) return ST_INVALID_PARAMETER;
    uint8_t cls = r->b[2], flags = r->b[3];
    ofile_t *f = req_file(r, r->b + 8);
    if (!f) return ST_INVALID_HANDLE;
    if (!f->is_dir) return ST_INVALID_PARAMETER;
    size_t noff = le16(r->b + 24), nlen = le16(r->b + 26);
    uint32_t cap = le32(r->b + 28);
    if (nlen && (noff < 64 + 32 || noff + nlen > r->len)) return ST_INVALID_PARAMETER;
    if (cls != 1 && cls != 2 && cls != 3 && cls != 12 && cls != 37 && cls != 38) return ST_INVALID_INFO_CLASS;
    int first = 0;
    if ((flags & 0x11) || (!f->pattern[0])) {
        char pat[128] = "*";
        if (nlen && utf16_to_ascii(r->req + noff, nlen, pat, sizeof(pat)) < 0) return ST_NAME_INVALID;
        if (!pat[0]) strcpy(pat, "*");
        snprintf(f->pattern, sizeof(f->pattern), "%s", pat);
        f->dir_index = 0; f->dots = 0; f->dir_done = 0;
        first = 1;
    }
    if (cap > MAX_RW) cap = MAX_RW;
    uint8_t *h = body_room(r, 8);
    if (!h) return ST_INSUFF_RESOURCES;
    size_t hdr_at = r->o->n - 8;
    size_t data_at = r->o->n, last = 0;
    int count = 0;
    int single = (flags & 0x02) != 0;
    plat_stat_t self;
    if (plat_stat(f->path, &self) < 0) memset(&self, 0, sizeof(self));
    self.is_dir = 1;
    while (!f->dir_done) {
        char name[256];
        plat_stat_t st;
        uint64_t id;
        int advance_dir = 0;
        if (f->dots < 2) {
            strcpy(name, f->dots == 0 ? "." : "..");
            st = self; id = path_id(f->path) + (uint64_t)f->dots;
        } else {
            plat_dirent_t de;
            int rr = plat_readdir(f->path, f->dir_index, &de);
            if (rr != 0) { f->dir_done = 1; break; }
            advance_dir = 1;
            if (!strcmp(f->path, "/") && ieq(de.name, "system")) { f->dir_index++; continue; }   // never shown
            snprintf(name, sizeof(name), "%s", de.name);
            st.size = de.size; st.mtime = de.mtime; st.is_dir = de.is_dir; st.readonly = 0;
            char full[520];
            snprintf(full, sizeof(full), "%s/%s", strcmp(f->path, "/") ? f->path : "", de.name);
            id = path_id(full);
        }
        if (!wild(f->pattern, name)) { if (advance_dir) f->dir_index++; else f->dots++; continue; }
        // entries are 8-byte aligned; the offset of the next goes in the previous
        size_t pad = (r->o->n - data_at) % 8 ? 8 - (r->o->n - data_at) % 8 : 0;
        size_t used = r->o->n - data_at;
        if (count && used + pad >= cap) break;
        if (count) buf_room(r->o, pad);
        size_t at = r->o->n;
        size_t k = dir_entry(cls, r->o, cap - (at - data_at), name, &st, id);
        if (!k) { if (count) r->o->n -= pad; break; }
        if (count) put32(r->o->d + last, (uint32_t)(at - last));
        last = at;
        count++;
        if (advance_dir) f->dir_index++; else f->dots++;
        if (single) break;
    }
    if (count == 0) {
        r->o->n = hdr_at;
        if (first && strcmp(f->pattern, "*") && f->dir_done) return ST_NO_SUCH_FILE;
        if (f->dir_done) return ST_NO_MORE_FILES;
        return ST_INFO_LENGTH_MISMATCH;
    }
    h = r->o->d + hdr_at;
    put16(h, 9); put16(h + 2, 72); put32(h + 4, (uint32_t)(r->o->n - data_at));
    return ST_OK;
}

// ------------------------------------------------------------------ QUERY_INFO / SET_INFO
static size_t security_descriptor(uint8_t *o, uint32_t addl, int dir) {
    static const uint8_t everyone[12] = { 1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0 };
    memset(o, 0, 20);
    o[0] = 1;
    uint16_t control = 0x8000;                        // self-relative
    size_t at = 20;
    if (addl & 1) { put32(o + 4, (uint32_t)at); memcpy(o + at, everyone, 12); at += 12; }
    if (addl & 2) { put32(o + 8, (uint32_t)at); memcpy(o + at, everyone, 12); at += 12; }
    if (addl & 4) {
        control |= 0x0004;                            // DACL present
        put32(o + 16, (uint32_t)at);
        uint8_t *a = o + at;
        a[0] = 2; a[1] = 0; put16(a + 2, 8 + 20); put16(a + 4, 1); put16(a + 6, 0);
        a[8] = 0; a[9] = dir ? 0x03 : 0; put16(a + 10, 20);
        put32(a + 12, g_cfg.read_only ? 0x001200A9 : 0x001F01FF);
        memcpy(a + 16, everyone, 12);
        at += 28;
    }
    put16(o + 2, control);
    return at;
}

static uint32_t do_query_info(rq_t *r) {
    if (r->blen < 40) return ST_INVALID_PARAMETER;
    uint8_t type = r->b[2], cls = r->b[3];
    uint32_t cap = le32(r->b + 4), addl = le32(r->b + 16);
    ofile_t *f = req_file(r, r->b + 24);
    if (!f) return ST_INVALID_HANDLE;
    plat_stat_t st;
    memset(&st, 0, sizeof(st));
    if (!f->is_pipe && plat_stat(f->path, &st) < 0) return ST_NAME_NOT_FOUND;
    if (f->is_pipe) st.is_dir = 0;
    uint8_t d[512];
    size_t n = 0;
    int variable = 0;
    memset(d, 0, sizeof(d));
    uint64_t eof = st.is_dir ? 0 : st.size, alloc = st.is_dir ? 0 : alloc_size(st.size);
    const char *nm = strcmp(f->path, "/") ? f->path : "";
    if (type == 1) {
        switch (cls) {
            case 4: put_times(d, st.mtime); put32(d + 32, attrs(&st)); n = 40; break;                 // Basic
            case 5: put64(d, alloc); put64(d + 8, eof); put32(d + 16, 1); d[20] = (uint8_t)f->delete_on_close; d[21] = (uint8_t)st.is_dir; n = 24; break;
            case 6: put64(d, path_id(f->path)); n = 8; break;                                        // Internal
            case 7: n = 4; break;                                                                    // Ea
            case 8: put32(d, f->access); n = 4; break;                                               // Access
            case 14: n = 8; break;                                                                   // Position
            case 16: n = 4; break;                                                                   // Mode
            case 17: n = 4; break;                                                                   // Alignment
            case 9: case 18: {                                                                       // Name / All
                size_t at = cls == 18 ? 96 : 0;
                if (cls == 18) {
                    put_times(d, st.mtime); put32(d + 32, attrs(&st));
                    put64(d + 40, alloc); put64(d + 48, eof); put32(d + 56, 1); d[60] = (uint8_t)f->delete_on_close; d[61] = (uint8_t)st.is_dir;
                    put64(d + 64, path_id(f->path));
                    put32(d + 80, f->access);
                }
                size_t k = 0;
                for (const char *s = nm; *s && at + 4 + 2 * k + 2 <= sizeof(d); s++, k++) put16(d + at + 4 + 2 * k, *s == '/' ? '\\' : (uint8_t)*s);
                if (cls == 9 && k == 0) { put16(d + at + 4, '\\'); k = 1; }
                put32(d + at, (uint32_t)(2 * k));
                n = at + 4 + 2 * k;
                variable = 1;
                break;
            }
            case 22:                                                                                 // Stream
                if (!st.is_dir) { put32(d + 4, 14); put64(d + 8, eof); put64(d + 16, alloc); const char *s = "::$DATA"; for (int i = 0; i < 7; i++) put16(d + 24 + 2 * i, (uint8_t)s[i]); n = 38; }
                variable = 1;
                break;
            case 34: put_times(d, st.mtime); put64(d + 32, alloc); put64(d + 40, eof); put32(d + 48, attrs(&st)); n = 56; break;   // NetworkOpen
            case 35: put32(d, attrs(&st)); n = 8; break;                                             // AttributeTag
            case 21: return ST_NOT_SUPPORTED;                                                        // 8.3 names: none
            default: return ST_INVALID_INFO_CLASS;
        }
    } else if (type == 2) {
        uint64_t total, avail;
        plat_vol_space(f->is_pipe ? "/" : f->path, &total, &avail);   // v5.7: the volume the handle is on (C:\Volumes)
        total /= 4096; avail /= 4096;
        switch (cls) {
            case 1: {                                                                                // Volume
                put64(d, filetime((uint32_t)g_start)); put32(d + 8, 0x534D4F4C);
                const char *label = "SMOLOS";
                put32(d + 12, (uint32_t)(2 * strlen(label)));
                for (int i = 0; label[i]; i++) put16(d + 18 + 2 * i, (uint8_t)label[i]);
                n = 18 + 2 * strlen(label); variable = 1; break;
            }
            case 3: put64(d, total); put64(d + 8, avail); put32(d + 16, 8); put32(d + 20, 512); n = 24; break;
            case 4: put32(d, 7); put32(d + 4, 0); n = 8; break;                                     // Device: disk
            case 5: {                                                                                // Attribute
                put32(d, 0x00000006 | (g_cfg.read_only ? 0x00080000 : 0));   // case preserved, unicode (read-only volume)
                put32(d + 4, 255);
                const char *fsn = "FAT32";
                put32(d + 8, (uint32_t)(2 * strlen(fsn)));
                for (int i = 0; fsn[i]; i++) put16(d + 12 + 2 * i, (uint8_t)fsn[i]);
                n = 12 + 2 * strlen(fsn); variable = 1; break;
            }
            case 7: put64(d, total); put64(d + 8, avail); put64(d + 16, avail); put32(d + 24, 8); put32(d + 28, 512); n = 32; break;
            case 11: put32(d, 512); put32(d + 4, 512); put32(d + 8, 512); put32(d + 12, 512); put32(d + 16, 0x3); n = 28; break;
            default: return ST_INVALID_INFO_CLASS;
        }
    } else if (type == 3) {
        n = security_descriptor(d, addl ? addl : 7, st.is_dir);
        if (n > cap) { r->err_data = (uint32_t)n; return ST_BUFFER_TOO_SMALL; }
    } else {
        return ST_NOT_SUPPORTED;
    }
    uint32_t status = ST_OK;
    if (n > cap) {
        if (!variable) return ST_INFO_LENGTH_MISMATCH;
        n = cap; status = ST_BUFFER_OVERFLOW;
    }
    uint8_t *p = body_room(r, 8);
    if (!p) return ST_INSUFF_RESOURCES;
    put16(p, 9); put16(p + 2, 72); put32(p + 4, (uint32_t)n);
    buf_raw(r->o, d, n);
    return status;
}

static uint32_t do_set_info(rq_t *r) {
    if (r->blen < 32) return ST_INVALID_PARAMETER;
    uint8_t type = r->b[2], cls = r->b[3];
    uint32_t blen = le32(r->b + 4);
    size_t boff = le16(r->b + 8);
    ofile_t *f = req_file(r, r->b + 16);
    if (!f) return ST_INVALID_HANDLE;
    if (boff < 64 + 32 || boff + blen > r->len) return ST_INVALID_PARAMETER;
    const uint8_t *d = r->req + boff;
    if (f->is_pipe) return ST_NOT_SUPPORTED;
    if (type == 3) { uint8_t *p = body_room(r, 2); if (p) put16(p, 2); return ST_OK; }   // ACLs: FAT32 keeps none
    if (type != 1) return ST_NOT_SUPPORTED;
    if (g_cfg.read_only) return ST_ACCESS_DENIED;
    uint32_t st = ST_OK;
    switch (cls) {
        case 4: break;                                        // times/attributes: not kept by FAT32 here
        case 10: {                                            // rename
            if (blen < 20) return ST_INVALID_PARAMETER;
            int replace = d[0] != 0;
            uint32_t nl = le32(d + 16);
            if (20 + (size_t)nl > blen) return ST_INVALID_PARAMETER;
            char to[264];
            if ((st = map_path(d + 20, nl, to, sizeof(to))) != 0) return st;
            if (!strcmp(f->path, "/") || !strcmp(to, "/")) return ST_ACCESS_DENIED;
            plat_stat_t ts;
            if (plat_stat(to, &ts) == 0) {
                if (ieq(to, f->path)) { /* same name, other case */ }
                else if (!replace || ts.is_dir) return ST_NAME_COLLISION;
                else { int e = plat_unlink(to); if (e < 0) return map_err(e); }
            }
            int reopen = f->fd >= 0;
            if (reopen) { fd_close(f->fd); f->fd = -1; }
            int e = plat_rename(f->path, to);
            if (e == 0) snprintf(f->path, sizeof(f->path), "%s", to);
            if (reopen) f->fd = fd_open(f->path, PLAT_O_RDWR);
            if (e < 0) return map_err(e);
            break;
        }
        case 13: case 64: {                                   // disposition (Ex)
            if (blen < 1) return ST_INVALID_PARAMETER;
            int del = cls == 13 ? d[0] != 0 : (blen >= 4 && (le32(d) & 1));
            if (del && !strcmp(f->path, "/")) return ST_ACCESS_DENIED;
            if (del && plat_access(f->path, PLAT_ACC_DELETE) < 0) return ST_ACCESS_DENIED;     // v5.4
            if (del && f->is_dir) { plat_dirent_t de; if (plat_readdir(f->path, 0, &de) == 0) return ST_DIRECTORY_NOT_EMPTY; }
            f->delete_on_close = del;
            break;
        }
        case 19: case 20: {                                   // allocation / end of file
            if (blen < 8 || f->is_dir || f->fd < 0) return ST_INVALID_PARAMETER;
            uint64_t sz = le64(d);
            plat_stat_t fs;
            if (cls == 19 && (plat_stat(f->path, &fs) < 0 || sz >= fs.size)) break;
            int e = plat_ftruncate(f->fd, sz);
            if (e < 0) return map_err(e);
            break;
        }
        default: return ST_NOT_SUPPORTED;
    }
    uint8_t *p = body_room(r, 2);
    if (p) put16(p, 2);
    return ST_OK;
}

// ------------------------------------------------------------------ IOCTL
static uint32_t do_ioctl(rq_t *r) {
    if (r->blen < 56) return ST_INVALID_PARAMETER;
    uint32_t code = le32(r->b + 4);
    size_t ioff = le32(r->b + 24), icnt = le32(r->b + 28);
    uint32_t maxout = le32(r->b + 44);
    if (icnt && (ioff < 64 + 56 || ioff + icnt > r->len)) return ST_INVALID_PARAMETER;
    if (code == 0x00060194 || code == 0x000601B0) return ST_FS_DRIVER_REQUIRED;       // DFS referrals
    if (code != 0x0011C017) return ST_NOT_SUPPORTED;                                   // only pipe transceive
    ofile_t *f = req_file(r, r->b + 8);
    if (!f) return ST_INVALID_HANDLE;
    if (!f->is_pipe) return ST_INVALID_DEVICE_REQ;
    buf_t out = { 0 };
    if (rpc_srvsvc(&(rpc_server_t){ g_netbios, g_cfg.share, "SmolOS drive C:" }, r->req + ioff, icnt, &out) < 0) { buf_free(&out); return ST_INVALID_PARAMETER; }
    uint32_t k = out.n < maxout ? (uint32_t)out.n : maxout;
    uint8_t *p = body_room(r, 48);
    if (!p) { buf_free(&out); return ST_INSUFF_RESOURCES; }
    put16(p, 49); put32(p + 4, code);
    memcpy(p + 8, r->b + 8, 16);
    put32(p + 24, 112); put32(p + 28, 0);
    put32(p + 32, 112); put32(p + 36, k);
    buf_raw(r->o, out.d, k);
    if (k < out.n) buf_raw(&f->pipe_out, out.d + k, out.n - k);
    uint32_t status = k < out.n ? ST_BUFFER_OVERFLOW : ST_OK;
    buf_free(&out);
    return status;
}

// ------------------------------------------------------------------ dispatch
static uint32_t dispatch(rq_t *r, uint16_t cmd) {
    switch (cmd) {
        case C_NEGOTIATE: return do_negotiate(r);
        case C_SESSION_SETUP: return do_session_setup(r);
        case C_ECHO: return simple_ok(r);
        default: break;
    }
    if (!r->s) return ST_USER_SESSION_DELETED;
    if (cmd == C_LOGOFF) return do_logoff(r);
    if (cmd == C_TREE_CONNECT) return do_tree_connect(r);
    if (!(r->s->trees & (1u << r->tree)) || r->tree == 0 || r->tree > 2) return ST_NETWORK_NAME_DELETED;
    switch (cmd) {
        case C_TREE_DISCONNECT: return do_tree_disconnect(r);
        case C_CREATE: return do_create(r);
        case C_CLOSE: return do_close(r);
        case C_FLUSH: { if (r->blen < 24 || !req_file(r, r->b + 8)) return ST_INVALID_HANDLE; return simple_ok(r); }
        case C_READ: return do_read(r);
        case C_WRITE: return do_write(r);
        case C_LOCK: { if (r->blen < 24 || !req_file(r, r->b + 8)) return ST_INVALID_HANDLE; return simple_ok(r); }
        case C_IOCTL: return do_ioctl(r);
        case C_QUERY_DIRECTORY: return do_query_directory(r);
        case C_CHANGE_NOTIFY: return ST_NOT_SUPPORTED;
        case C_QUERY_INFO: return do_query_info(r);
        case C_SET_INFO: return do_set_info(r);
        default: return ST_NOT_SUPPORTED;
    }
}

static void handle_message(conn_t *c, const uint8_t *m, uint32_t len) {
    buf_t *o = c->delay_until ? &c->delayed : &c->out;
    size_t nb = o->n;
    if (!buf_room(o, 4)) { conn_close(c, "out of memory"); return; }
    if (len >= 4 && m[0] == 0xFF && m[1] == 'S' && m[2] == 'M' && m[3] == 'B') {
        if (c->negotiated) { conn_close(c, "SMB1 after SMB2"); return; }
        smb1_negotiate(c, m, len, o);
    } else {
        uint32_t off = 0;
        size_t prev_rsp = (size_t)-1;
        sess_t *prev_sess = 0;
        uint64_t sess_id = 0; uint32_t tree = 0;
        uint64_t fid_p = 0, fid_v = 0; int have_fid = 0;
        uint32_t prev_status = ST_OK;
        for (;;) {
            if (len - off < 64 || m[off] != 0xFE || m[off + 1] != 'S' || m[off + 2] != 'M' || m[off + 3] != 'B' || le16(m + off + 4) != 64) {
                conn_close(c, "not an SMB2 message"); o->n = nb; return;
            }
            const uint8_t *h = m + off;
            uint32_t next = le32(h + 20);
            uint32_t mlen = next ? next : len - off;
            if (next && (next < 64 || (next & 7) || next > len - off)) { conn_close(c, "bad compound"); o->n = nb; return; }
            uint16_t cmd = le16(h + 12);
            uint32_t flags = le32(h + 16);
            if (cmd == C_CANCEL) { if (!next) break; off += next; continue; }
            rq_t r;
            memset(&r, 0, sizeof(r));
            r.c = c; r.req = h; r.len = mlen; r.b = h + 64; r.blen = mlen - 64; r.o = o;
            int related = (flags & FL_RELATED) && prev_rsp != (size_t)-1;
            r.sess_id = related ? sess_id : le64(h + 40);
            r.tree = related ? tree : le32(h + 36);
            r.have_fid = related && have_fid; r.fid_p = fid_p; r.fid_v = fid_v;
            r.s = sess_find(c, r.sess_id);
            if (r.s && !r.s->valid) r.s = 0;
            // pad the previous response to 8 bytes, link it, sign it
            if (prev_rsp != (size_t)-1) {
                buf_align(o, 8, prev_rsp);
                if (!o->bad) {
                    put32(o->d + prev_rsp + 20, (uint32_t)(o->n - prev_rsp));
                    if (prev_sess && (prev_sess->signing || (le32(o->d + prev_rsp + 16) & FL_SIGNED))) sign(prev_sess, o->d + prev_rsp, o->n - prev_rsp);
                }
            }
            r.rsp = o->n;
            uint8_t *rh = buf_room(o, 64);
            if (!rh) { conn_close(c, "out of memory"); return; }
            memcpy(rh, h, 64);
            put32(rh + 8, 0);
            uint16_t want = le16(h + 14);
            put16(rh + 14, want == 0 ? 1 : want > 64 ? 64 : want);
            put32(rh + 16, FL_RESPONSE | (flags & FL_RELATED));
            put32(rh + 20, 0);
            put64(rh + 40, r.sess_id);
            put32(rh + 36, r.tree);
            memset(rh + 48, 0, 16);
            uint32_t status;
            // integrity: a signed request must verify; with signing on, unsigned ones are refused
            sess_t *vs = r.s;
            if (vs && (flags & FL_SIGNED) && !verify(vs, h, mlen)) {
                conn_close(c, "bad message signature");
                o->n = nb;
                return;
            }
            if (vs && vs->signing && !(flags & FL_SIGNED) && cmd != C_ECHO) status = ST_ACCESS_DENIED;
            else if (related && prev_status != ST_OK && prev_status != ST_BUFFER_OVERFLOW) status = prev_status;
            else {
                // v5.4: the request runs as its session's user (nobody without one)
                uint32_t old = plat_become(r.s ? r.s->uid : PLAT_UID_NOBODY);
                status = dispatch(&r, cmd);
                plat_become(old);
            }
            if (r.no_reply) { o->n = nb; return; }
            size_t body_at = r.rsp + 64;
            int keep_body = status == ST_OK || status == ST_MORE_PROCESSING || status == ST_BUFFER_OVERFLOW;
            if (!keep_body) {
                o->n = body_at;
                uint8_t *e = buf_room(o, 9);
                if (e) {
                    put16(e, 9);
                    if (status == ST_BUFFER_TOO_SMALL && r.err_data) { put32(e + 4, 4); o->n--; buf_u32(o, r.err_data); }
                }
            }
            if (o->bad) { conn_close(c, "out of memory"); return; }
            put32(o->d + r.rsp + 8, status);
            put64(o->d + r.rsp + 40, r.sess_id);
            sess_t *ss = sess_find(c, r.sess_id);
            if (ss && !ss->valid) ss = 0;
            if (ss && (ss->signing || (flags & FL_SIGNED))) put32(o->d + r.rsp + 16, le32(o->d + r.rsp + 16) | FL_SIGNED);
            prev_sess = ss;
            prev_rsp = r.rsp;
            sess_id = r.sess_id; tree = r.tree;
            if (r.have_fid) { fid_p = r.fid_p; fid_v = r.fid_v; have_fid = 1; }
            prev_status = status;
            if (!next) break;
            off += next;
        }
        if (prev_rsp != (size_t)-1 && prev_sess && (le32(o->d + prev_rsp + 16) & FL_SIGNED)) sign(prev_sess, o->d + prev_rsp, o->n - prev_rsp);
        // sessions that logged off are removed now that their last response is signed
        for (int i = 0; i < MAX_SESS; i++) if (c->sess[i].used && c->sess[i].valid == 2) { ntlm_free(&c->sess[i].ntlm); memset(&c->sess[i], 0, sizeof(c->sess[i])); }
    }
    if (o->bad || o->n == nb + 4) { o->n = nb; return; }
    uint32_t total = (uint32_t)(o->n - nb - 4);
    o->d[nb] = 0; o->d[nb + 1] = (uint8_t)(total >> 16); o->d[nb + 2] = (uint8_t)(total >> 8); o->d[nb + 3] = (uint8_t)total;
    if (c->out.n > OUT_MAX) conn_close(c, "client is not reading");
}

static void process_input(conn_t *c) {
    while (!c->closing && !c->delay_until && c->out.n < OUT_MAX / 2 && c->in_n >= 4) {
        uint8_t type = c->in[0];
        uint32_t len = ((uint32_t)c->in[1] << 16) | ((uint32_t)c->in[2] << 8) | c->in[3];
        if (type == 0x85) { memmove(c->in, c->in + 4, c->in_n - 4); c->in_n -= 4; continue; }   // keep-alive
        if (type != 0x00 || len > IN_CAP - 4) { conn_close(c, "bad NetBIOS frame"); return; }
        if (c->in_n < 4 + len) return;
        c->last = plat_ms();
        handle_message(c, c->in + 4, len);
        memmove(c->in, c->in + 4 + len, c->in_n - 4 - len);
        c->in_n -= 4 + len;
    }
}

static void flush_out(conn_t *c) {
    while (c->out.n > 0) {
        long k = plat_send(c->fd, c->out.d, c->out.n);
        if (k == -PLAT_EAGAIN) return;
        if (k <= 0) { c->out.n = 0; conn_close(c, "network error"); return; }
        buf_consume(&c->out, (size_t)k);
    }
}

// ------------------------------------------------------------------ settings

static void load_config(void) {
    memset(&g_cfg, 0, sizeof(g_cfg));
    strcpy(g_cfg.share, "C");
    g_cfg.signing_required = 1;
    g_cfg.port = 445;
    g_cfg.max_conn = MAX_CONN;
    static char text[2048];
    long n = plat_read_file(CFG_PATH, text, sizeof(text) - 1);
    if (n <= 0) {
        char def[800];
        snprintf(def, sizeof(def),
            "# SmolOS file sharing (Control Panel > File Sharing edits this file).\r\n"
            "# Every account with a sharing password can log on as itself.\r\n"
            "# share: the share name (\\\\%s\\C)\r\n"
            "share=C\r\n"
            "# read_only: 1 = other computers can only read\r\n"
            "read_only=0\r\n"
            "# signing: required (recommended) or enabled\r\n"
            "signing=required\r\n", g_netbios);
        plat_write_file(CFG_PATH, def, strlen(def));
        return;
    }
    text[n] = 0;
    char *save = 0;
    for (char *ln = strtok_r(text, "\r\n", &save); ln; ln = strtok_r(0, "\r\n", &save)) {
        while (*ln == ' ') ln++;
        if (*ln == '#') continue;
        char *eq = strchr(ln, '=');
        if (!eq) continue;
        *eq = 0;
        const char *v = eq + 1;
        if (!strcmp(ln, "share") && *v && strlen(v) < sizeof(g_cfg.share) && !strchr(v, '\\') && !strchr(v, '/') && !ieq(v, "IPC$")) strcpy(g_cfg.share, v);
        else if (!strcmp(ln, "read_only")) g_cfg.read_only = v[0] == '1';
        else if (!strcmp(ln, "signing")) g_cfg.signing_required = strcmp(v, "enabled") != 0;
        else if (!strcmp(ln, "port")) { long p = strtol(v, 0, 10); if (p > 0 && p < 65536) g_cfg.port = (unsigned)p; }
        else if (!strcmp(ln, "max_connections")) { long k = strtol(v, 0, 10); if (k >= 1 && k <= MAX_CONN) g_cfg.max_conn = (int)k; }
    }
    explicit_bzero(text, sizeof(text));
}

// ------------------------------------------------------------------ main loop
static void update_status(int listening) {
    static char last[96];
    char s[96];
    int n = 0, a = 0;
    for (int i = 0; i < MAX_CONN; i++) if (g_c[i].used) {
        n++;
        for (int k = 0; k < MAX_SESS; k++) if (g_c[i].sess[k].valid == 1) { a++; break; }
    }
    if (!listening) snprintf(s, sizeof(s), "waiting for port %u to be free", g_cfg.port);
    else snprintf(s, sizeof(s), "\\\\%s\\%s%s, %d client%s (%d logged on)", g_netbios, g_cfg.share, g_cfg.read_only ? " (read-only)" : "", n, n == 1 ? "" : "s", a);
    if (strcmp(s, last)) { strcpy(last, s); plat_status(s); }
}

// A session on this connection has logged on.
static int logged_on(const conn_t *c) {
    for (int k = 0; k < MAX_SESS; k++) if (c->sess[k].valid == 1) return 1;
    return 0;
}
static void accept_new(int lfd) {
    for (;;) {
        uint32_t ip; uint16_t port;
        int fd = plat_accept(lfd, &ip, &port);
        if (fd < 0) return;
        uint64_t now = plat_ms();
        // v5.4: one computer keeps at most PREAUTH_PER_IP connections that
        // have not logged on yet (so it cannot hold every slot for the logon
        // time): a new one replaces its oldest
        int waiting = 0;
        conn_t *oldest = 0;
        for (int i = 0; i < MAX_CONN; i++) {
            conn_t *o = &g_c[i];
            if (!o->used || o->closing || o->ip != ip || logged_on(o)) continue;
            waiting++;
            if (!oldest || o->start < oldest->start) oldest = o;
        }
        if (waiting >= PREAUTH_PER_IP && oldest && !penalized(ip, now)) conn_free(oldest);
        int active = 0;
        conn_t *c = 0;
        for (int i = 0; i < MAX_CONN; i++) { if (g_c[i].used) active++; else if (!c) c = &g_c[i]; }
        if (!c || active >= g_cfg.max_conn || penalized(ip, now)) {
            plat_close(fd);
            static uint64_t last_note;
            if (since(now, last_note) > 60000) { last_note = now; logf_(ip, "connection refused (%s)", penalized(ip, now) ? "address penalized" : "too many connections"); }
            continue;
        }
        memset(c, 0, sizeof(*c));
        c->used = 1; c->fd = fd; c->ip = ip; c->port = port; c->start = c->last = now;
        c->in = (uint8_t *)malloc(IN_CAP);
        c->files = (ofile_t *)calloc(MAX_FILES, sizeof(ofile_t));
        if (!c->in || !c->files) { conn_free(c); continue; }
        for (int i = 0; i < MAX_FILES; i++) c->files[i].fd = -1;
        logf_(ip, "connection from port %u", port);
    }
}

int main(void) {
    plat_daemon("smbd");
    for (int i = 0; i < MAX_CONN; i++) g_c[i].fd = -1;
    plat_identity(&g_id);
    size_t k = 0;
    for (const char *p = g_id.computer; *p && k < 15; p++) { char ch = *p; if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32); g_netbios[k++] = ch; }
    g_netbios[k] = 0;
    if (!k) strcpy(g_netbios, "SMOLOS-PC");
    plat_random(g_server_guid, sizeof(g_server_guid));
    g_start = plat_unix_time();
    plat_mkdir("/system");
    plat_mkdir(SMB_DIR);
    load_config();
    int lfd = -1;
    uint64_t next_try = 0;
    for (;;) {
        uint64_t now = plat_ms();
        if (lfd < 0 && now >= next_try) {
            lfd = plat_listen((uint16_t)g_cfg.port);
            if (lfd < 0) next_try = now + 5000;
            else logf_(0, "sharing \\\\%s\\%s on port %u (%s, signing %s)", g_netbios, g_cfg.share, g_cfg.port,
                       g_cfg.read_only ? "read-only" : "read-write", g_cfg.signing_required ? "required" : "enabled");
        }
        update_status(lfd >= 0);
        plat_poll_t pf[MAX_CONN + 1];
        conn_t *who[MAX_CONN + 1];
        int np = 0;
        if (lfd >= 0) { pf[np].fd = lfd; pf[np].events = PLAT_IN; who[np++] = 0; }
        for (int i = 0; i < MAX_CONN; i++) {
            conn_t *c = &g_c[i];
            if (!c->used) continue;
            int want_in = !c->closing && c->in_n < IN_CAP;
            pf[np].fd = c->fd;
            pf[np].events = (want_in ? PLAT_IN : 0) | (c->out.n ? PLAT_OUT : 0);
            who[np++] = c;
        }
        plat_poll(pf, np, 250);
        now = plat_ms();
        int want_accept = 0;
        for (int j = 0; j < np; j++) {
            if (!who[j]) { if (pf[j].revents & PLAT_IN) want_accept = 1; continue; }   // after this loop: accept_new() may free a connection who[] still lists
            conn_t *c = who[j];
            if (!c->closing && (pf[j].revents & PLAT_HUP) && c->in_n >= IN_CAP) conn_close(c, "client closed the connection");
            if (!c->closing && (pf[j].revents & (PLAT_IN | PLAT_HUP))) {
                while (c->in_n < IN_CAP) {
                    long r = plat_recv(c->fd, c->in + c->in_n, IN_CAP - c->in_n);
                    if (r == -PLAT_EAGAIN) break;
                    if (r <= 0) { conn_close(c, r == 0 ? "client closed the connection" : "network error"); break; }
                    c->in_n += (uint32_t)r;
                }
            }
        }
        if (want_accept) accept_new(lfd);             // hang-ups seen above are closing already: they do not count
        for (int i = 0; i < MAX_CONN; i++) {
            conn_t *c = &g_c[i];
            if (!c->used) continue;
            if (c->delay_until && now >= c->delay_until) {
                c->delay_until = 0;
                buf_raw(&c->out, c->delayed.d, c->delayed.n);
                c->delayed.n = 0;
            }
            if (!c->closing) process_input(c);
            if (!c->closing && !logged_on(c) && since(now, c->start) > GRACE_MS) conn_close(c, "no logon in 30 seconds");
            if (!c->closing && since(now, c->last) > IDLE_MS) conn_close(c, "idle for 15 minutes");
            flush_out(c);
            if (c->closing && ((c->out.n == 0 && !c->delay_until) || since(now, c->closing_since) > 3000)) conn_free(c);
        }
    }
}
