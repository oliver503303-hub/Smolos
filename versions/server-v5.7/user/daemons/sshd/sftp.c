// SmolOS SSH server — the SFTP subsystem (protocol version 3,
// draft-ietf-secsh-filexfer-02, as spoken by OpenSSH's sftp and scp).
//
// "sftp pc" and, since OpenSSH 9.0, "scp file pc:" open the subsystem
// "sftp" on a session channel; sshd.c feeds the channel's bytes here.
// Requests are handled one at a time, in order, and only while the
// caller has room for the largest reply, so a client that sends many
// requests at once (OpenSSH keeps up to 64 in flight) is slowed down by
// the SSH window instead of growing our buffers.
//
// What works: reading and writing files (any offset, append, create,
// truncate, exclusive create), listing folders, stat, mkdir, rmdir,
// remove, rename (and OpenSSH's posix-rename, which replaces), realpath,
// setstat of the size. Permissions and times are accepted and ignored
// (FAT has neither Unix modes nor settable times here). Symbolic links
// do not exist on SmolOS. Extensions: posix-rename, statvfs, limits,
// expand-path (all @openssh.com).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "plat.h"
#include "sftp.h"

enum {
    FXP_INIT = 1, FXP_VERSION = 2, FXP_OPEN = 3, FXP_CLOSE = 4, FXP_READ = 5, FXP_WRITE = 6,
    FXP_LSTAT = 7, FXP_FSTAT = 8, FXP_SETSTAT = 9, FXP_FSETSTAT = 10, FXP_OPENDIR = 11,
    FXP_READDIR = 12, FXP_REMOVE = 13, FXP_MKDIR = 14, FXP_RMDIR = 15, FXP_REALPATH = 16,
    FXP_STAT = 17, FXP_RENAME = 18, FXP_READLINK = 19, FXP_SYMLINK = 20,
    FXP_STATUS = 101, FXP_HANDLE = 102, FXP_DATA = 103, FXP_NAME = 104, FXP_ATTRS = 105,
    FXP_EXTENDED = 200, FXP_EXTENDED_REPLY = 201,
};
enum {
    FX_OK = 0, FX_EOF = 1, FX_NO_SUCH_FILE = 2, FX_PERMISSION_DENIED = 3, FX_FAILURE = 4,
    FX_BAD_MESSAGE = 5, FX_OP_UNSUPPORTED = 8,
};
#define ATTR_SIZE        0x00000001u
#define ATTR_UIDGID      0x00000002u
#define ATTR_PERMISSIONS 0x00000004u
#define ATTR_ACMODTIME   0x00000008u
#define ATTR_EXTENDED    0x80000000u
#define PF_READ   0x01u
#define PF_WRITE  0x02u
#define PF_APPEND 0x04u
#define PF_CREAT  0x08u
#define PF_TRUNC  0x10u
#define PF_EXCL   0x20u

#define MAX_HANDLES   12           // v5.4 (32 before): 8 connections x 12 stay within the process's 128 handles
#define MAX_READ      32768u
#define MAX_PKT       (XFER_IN_MAX - 4)        // one request must fit the input buffer
#define DIR_BATCH     64                        // entries per READDIR reply
#define DIR_BYTES     (24 * 1024)               // ... and at most this much of them
#define PATH_CAP      260

typedef struct {
    int      used, is_dir;
    uint16_t gen;
    int      fd;                 // file
    uint32_t pflags;
    uint32_t dir_index;          // folder: next plat_readdir index
    int      dir_done;
    uint64_t moved;              // bytes read or written (for the log)
    char     path[PATH_CAP];
} handle_t;

struct sftp {
    xfer_io_t io;
    uint8_t  *in; size_t in_n;
    int       inited;
    uint16_t  gen;
    handle_t  h[MAX_HANDLES];
    // the reply being built
    uint8_t  *rep; size_t rep_n, rep_cap; int rep_bad;
};
// v5.4: relative paths start in the user's home folder
#define HOME(s) ((s)->io.home && (s)->io.home[0] ? (s)->io.home : "/")


// ------------------------------------------------------------------ paths
static int ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return 0;
    }
    return !*a && !*b;
}

int xfer_hidden(const char *path) {
    const char *p = path;
    while (*p == '/') p++;
    const char *e = strchr(p, '/');
    size_t n = e ? (size_t)(e - p) : strlen(p);
    char first[16];
    if (n == 0 || n >= sizeof(first)) return 0;
    memcpy(first, p, n); first[n] = 0;
    return ieq(first, "system");
}

int xfer_path(const char *in, const char *cwd, char *out, size_t cap) {
    char buf[2 * PATH_CAP + 8];
    const char *p = in;
    // "C:\x", "/C:/x", "c:" name the root of C: whatever cwd is
    const char *q = (p[0] == '/' || p[0] == '\\') ? p + 1 : p;
    int abs = 0;
    if ((q[0] == 'C' || q[0] == 'c') && q[1] == ':' && (q[2] == 0 || q[2] == '/' || q[2] == '\\')) { p = q + 2; abs = 1; }
    else if (p[0] == '/' || p[0] == '\\') abs = 1;
    if (strlen(p) + strlen(cwd) + 2 >= sizeof(buf)) return -XFER_EINVAL;
    if (abs) snprintf(buf, sizeof(buf), "%s", p);
    else snprintf(buf, sizeof(buf), "%s/%s", cwd, p);
    // resolve component by component into out
    if (cap < 2) return -XFER_EINVAL;
    size_t o = 0;
    out[o++] = '/'; out[o] = 0;
    const char *s = buf;
    while (*s) {
        while (*s == '/' || *s == '\\') s++;
        if (!*s) break;
        const char *b = s;
        while (*s && *s != '/' && *s != '\\') s++;
        size_t n = (size_t)(s - b);
        if (n == 1 && b[0] == '.') continue;
        if (n == 2 && b[0] == '.' && b[1] == '.') {
            // up one; the root's parent is the root
            while (o > 1 && out[o - 1] != '/') o--;
            if (o > 1) o--;
            out[o] = 0;
            continue;
        }
        for (size_t i = 0; i < n; i++) {
            unsigned char c = (unsigned char)b[i];
            if (c < 0x20 || c == 0x7F || strchr("\"*?<>|:", c)) return -XFER_EINVAL;
        }
        // FAT drops trailing dots and spaces: never let "system." alias anything
        if (b[n - 1] == '.' || b[n - 1] == ' ') return -XFER_EINVAL;
        if (n > 255 || o + (o > 1) + n + 1 > cap || o + n + 1 >= PATH_CAP) return -XFER_EINVAL;
        if (o > 1) out[o++] = '/';
        memcpy(out + o, b, n);
        o += n;
        out[o] = 0;
    }
    if (xfer_hidden(out)) return -PLAT_EACCES;
    return 0;
}

// ------------------------------------------------------------------ input
typedef struct { const uint8_t *p; size_t n, off; int bad; } rd_t;

static uint8_t rd_u8(rd_t *r) { if (r->bad || r->n - r->off < 1) { r->bad = 1; return 0; } return r->p[r->off++]; }
static uint32_t rd_u32(rd_t *r) {
    if (r->bad || r->n - r->off < 4) { r->bad = 1; return 0; }
    const uint8_t *q = r->p + r->off; r->off += 4;
    return (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3];
}
static uint64_t rd_u64(rd_t *r) { uint64_t hi = rd_u32(r); return hi << 32 | rd_u32(r); }
static const uint8_t *rd_str(rd_t *r, uint32_t *len) {
    uint32_t n = rd_u32(r);
    if (r->bad || r->n - r->off < n) { r->bad = 1; *len = 0; return (const uint8_t *)""; }
    const uint8_t *q = r->p + r->off; r->off += n; *len = n;
    return q;
}
// a string as a C string; NUL inside or too long is an error
static int rd_cstr(rd_t *r, char *out, size_t cap) {
    uint32_t n; const uint8_t *s = rd_str(r, &n);
    if (r->bad) return -1;
    if (n >= cap || memchr(s, 0, n)) { out[0] = 0; return -1; }
    memcpy(out, s, n); out[n] = 0;
    return 0;
}
// skip an ATTRS block, returning the size if it sets one (else -1)
static int64_t rd_attrs(rd_t *r) {
    uint32_t fl = rd_u32(r);
    int64_t size = -1;
    if (fl & ATTR_SIZE) size = (int64_t)rd_u64(r);
    if (fl & ATTR_UIDGID) { rd_u32(r); rd_u32(r); }
    if (fl & ATTR_PERMISSIONS) rd_u32(r);
    if (fl & ATTR_ACMODTIME) { rd_u32(r); rd_u32(r); }
    if (fl & ATTR_EXTENDED) {
        uint32_t cnt = rd_u32(r);
        for (uint32_t i = 0; i < cnt && !r->bad; i++) { uint32_t l; rd_str(r, &l); rd_str(r, &l); }
    }
    return size < 0 ? -1 : size;
}

// ------------------------------------------------------------------ replies
static void w_raw(sftp_t *s, const void *p, size_t n) {
    if (s->rep_bad) return;
    if (s->rep_n + n > s->rep_cap) {
        size_t c = s->rep_cap ? s->rep_cap : 1024;
        while (c < s->rep_n + n) c *= 2;
        uint8_t *d = (uint8_t *)realloc(s->rep, c);
        if (!d) { s->rep_bad = 1; return; }
        s->rep = d; s->rep_cap = c;
    }
    memcpy(s->rep + s->rep_n, p, n);
    s->rep_n += n;
}
static void w_u8(sftp_t *s, uint8_t v) { w_raw(s, &v, 1); }
static void w_u32(sftp_t *s, uint32_t v) { uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v }; w_raw(s, b, 4); }
static void w_u64(sftp_t *s, uint64_t v) { w_u32(s, (uint32_t)(v >> 32)); w_u32(s, (uint32_t)v); }
static void w_str(sftp_t *s, const void *p, size_t n) { w_u32(s, (uint32_t)n); w_raw(s, p, n); }
static void w_cstr(sftp_t *s, const char *p) { w_str(s, p, strlen(p)); }

static void begin(sftp_t *s, uint8_t type, uint32_t id, int with_id) {
    s->rep_n = 0; s->rep_bad = 0;
    w_u32(s, 0);                              // length, filled in by send()
    w_u8(s, type);
    if (with_id) w_u32(s, id);
}
static void send_rep(sftp_t *s) {
    if (s->rep_bad || s->rep_n < 5) return;
    uint32_t l = (uint32_t)(s->rep_n - 4);
    s->rep[0] = (uint8_t)(l >> 24); s->rep[1] = (uint8_t)(l >> 16); s->rep[2] = (uint8_t)(l >> 8); s->rep[3] = (uint8_t)l;
    s->io.out(s->io.ctx, s->rep, s->rep_n);
}

static void status(sftp_t *s, uint32_t id, uint32_t code, const char *msg) {
    static const char *const def[] = { "Success", "End of file", "No such file", "Permission denied",
                                       "Failure", "Bad message", "No connection", "Connection lost", "Operation unsupported" };
    begin(s, FXP_STATUS, id, 1);
    w_u32(s, code);
    w_cstr(s, msg ? msg : (code < 9 ? def[code] : "Failure"));
    w_cstr(s, "en");
    send_rep(s);
}

// a negative PLAT_E* error as an SFTP status
static void status_err(sftp_t *s, uint32_t id, int err) {
    switch (-err) {
        case PLAT_ENOENT: status(s, id, FX_NO_SUCH_FILE, 0); break;
        case PLAT_EACCES: status(s, id, FX_PERMISSION_DENIED, 0); break;
        case PLAT_EEXIST: status(s, id, FX_FAILURE, "Already exists"); break;
        case PLAT_ENOTDIR: status(s, id, FX_NO_SUCH_FILE, "Not a folder"); break;
        case PLAT_EISDIR: status(s, id, FX_FAILURE, "Is a folder"); break;
        case PLAT_ENOSPC: status(s, id, FX_FAILURE, "The disk is full"); break;
        case PLAT_ENOTEMPTY: status(s, id, FX_FAILURE, "The folder is not empty"); break;
        case XFER_EINVAL: status(s, id, FX_FAILURE, "Not a valid file name on SmolOS"); break;
        default: status(s, id, FX_FAILURE, 0); break;
    }
}

static void w_attrs(sftp_t *s, const plat_stat_t *st) {
    w_u32(s, ATTR_SIZE | ATTR_UIDGID | ATTR_PERMISSIONS | ATTR_ACMODTIME);
    w_u64(s, st->is_dir ? 0 : st->size);
    w_u32(s, 0); w_u32(s, 0);
    w_u32(s, st->is_dir ? 040755u : (st->readonly ? 0100444u : 0100644u));
    w_u32(s, st->mtime); w_u32(s, st->mtime);
}

// "drwxr-xr-x    1 owner    owner        4096 Sep 23 11:02 name", like ls -l
static void longname(char *out, size_t cap, const char *name, const plat_stat_t *st, const char *user) {
    static const char *const mon[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    // days since 1970 -> civil date (H. Hinnant's algorithm)
    int64_t z = (int64_t)(st->mtime / 86400u) + 719468;
    int64_t era = z / 146097, doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    int d = (int)(doy - (153 * mp + 2) / 5 + 1), m = (int)(mp < 10 ? mp + 3 : mp - 9);
    int y = (int)(yoe + era * 400 + (m <= 2));
    uint32_t sod = st->mtime % 86400u;
    uint32_t now = plat_unix_time();
    char when[16];
    if (st->mtime + 183u * 86400u > now && st->mtime <= now + 3600u)
        snprintf(when, sizeof(when), "%s %2d %02u:%02u", mon[m - 1], d, sod / 3600u, sod / 60u % 60u);
    else
        snprintf(when, sizeof(when), "%s %2d  %4d", mon[m - 1], d, y);
    const char *mode = st->is_dir ? "drwxr-xr-x" : (st->readonly ? "-r--r--r--" : "-rw-r--r--");
    const char *u = user && *user ? user : "owner";
    snprintf(out, cap, "%s    1 %-8.32s %-8.32s %12llu %s %s", mode, u, u,
             (unsigned long long)(st->is_dir ? 0 : st->size), when, name);
}

// ------------------------------------------------------------------ handles
static handle_t *new_handle(sftp_t *s) {
    for (int i = 0; i < MAX_HANDLES; i++) {
        if (!s->h[i].used) {
            handle_t *h = &s->h[i];
            memset(h, 0, sizeof(*h));
            h->used = 1; h->fd = -1;
            h->gen = ++s->gen;
            return h;
        }
    }
    return 0;
}
static void w_handle(sftp_t *s, const handle_t *h) {
    uint8_t b[4] = { 'H', (uint8_t)(h - s->h), (uint8_t)(h->gen >> 8), (uint8_t)h->gen };
    w_str(s, b, 4);
}
static handle_t *get_handle(sftp_t *s, rd_t *r) {
    uint32_t n; const uint8_t *b = rd_str(r, &n);
    if (r->bad || n != 4 || b[0] != 'H' || b[1] >= MAX_HANDLES) return 0;
    handle_t *h = &s->h[b[1]];
    if (!h->used || h->gen != (uint16_t)(b[2] << 8 | b[3])) return 0;
    return h;
}
static void close_handle(sftp_t *s, handle_t *h) {
    if (!h->is_dir && h->fd >= 0) {
        plat_fclose(h->fd);
        char m[PATH_CAP + 64];
        if (h->pflags & PF_WRITE) { if (h->moved) { snprintf(m, sizeof(m), "sftp: wrote %s (%llu bytes)", h->path, (unsigned long long)h->moved); s->io.log(s->io.ctx, m); } }
        else if (h->moved) { snprintf(m, sizeof(m), "sftp: read %s (%llu bytes)", h->path, (unsigned long long)h->moved); s->io.log(s->io.ctx, m); }
    }
    h->used = 0; h->fd = -1;
}

// ------------------------------------------------------------------ requests
static void do_open(sftp_t *s, uint32_t id, rd_t *r) {
    char in[PATH_CAP * 2], path[PATH_CAP];
    int bad = rd_cstr(r, in, sizeof(in));
    uint32_t pf = rd_u32(r);
    int64_t init_size = rd_attrs(r);
    (void)init_size;
    if (r->bad) { status(s, id, FX_BAD_MESSAGE, 0); return; }
    if (bad) { status(s, id, FX_NO_SUCH_FILE, 0); return; }
    int e = xfer_path(in, HOME(s), path, sizeof(path));
    if (e < 0) { status_err(s, id, e); return; }
    if (!(pf & (PF_READ | PF_WRITE))) { status(s, id, FX_BAD_MESSAGE, "Open for neither reading nor writing"); return; }
    if (!strcmp(path, "/")) { status_err(s, id, -PLAT_EISDIR); return; }
    int fl = (pf & PF_READ) && (pf & PF_WRITE) ? PLAT_O_RDWR : (pf & PF_WRITE) ? PLAT_O_WRONLY : PLAT_O_RDONLY;
    if (pf & PF_WRITE) {
        if (pf & PF_CREAT) fl |= PLAT_O_CREAT;
        if (pf & PF_TRUNC) fl |= PLAT_O_TRUNC;
        if (pf & PF_EXCL) fl |= PLAT_O_EXCL | PLAT_O_CREAT;
    }
    plat_stat_t st;
    int se = plat_stat(path, &st);
    if (se == 0 && st.is_dir) { status_err(s, id, -PLAT_EISDIR); return; }
    if (se == 0 && (fl & PLAT_O_EXCL)) { status_err(s, id, -PLAT_EEXIST); return; }
    if (se == 0 && st.readonly && (pf & PF_WRITE)) { status_err(s, id, -PLAT_EACCES); return; }
    handle_t *h = new_handle(s);
    if (!h) { status(s, id, FX_FAILURE, "Too many open files"); return; }
    int fd = plat_open(path, fl);
    if (fd < 0) { h->used = 0; status_err(s, id, fd); return; }
    h->fd = fd; h->pflags = pf;
    snprintf(h->path, sizeof(h->path), "%s", path);
    begin(s, FXP_HANDLE, id, 1);
    w_handle(s, h);
    send_rep(s);
}

static void do_read(sftp_t *s, uint32_t id, rd_t *r) {
    handle_t *h = get_handle(s, r);
    uint64_t off = rd_u64(r);
    uint32_t len = rd_u32(r);
    if (r->bad) { status(s, id, FX_BAD_MESSAGE, 0); return; }
    if (!h || h->is_dir) { status(s, id, FX_FAILURE, "Invalid handle"); return; }
    if (!(h->pflags & PF_READ)) { status(s, id, FX_PERMISSION_DENIED, "Not opened for reading"); return; }
    if (len > MAX_READ) len = MAX_READ;
    // build the DATA reply in place: header, then the bytes read straight in
    begin(s, FXP_DATA, id, 1);
    size_t at = s->rep_n;
    w_u32(s, 0);
    if (!s->rep_bad && s->rep_cap < s->rep_n + len) {
        uint8_t *d = (uint8_t *)realloc(s->rep, s->rep_n + len);
        if (d) { s->rep = d; s->rep_cap = s->rep_n + len; } else s->rep_bad = 1;
    }
    if (s->rep_bad) { status(s, id, FX_FAILURE, "Out of memory"); return; }
    long n = len ? plat_pread(h->fd, s->rep + s->rep_n, len, off) : 0;
    if (n < 0) { status_err(s, id, (int)n); return; }
    if (n == 0) { status(s, id, FX_EOF, 0); return; }
    s->rep[at] = (uint8_t)((uint32_t)n >> 24); s->rep[at + 1] = (uint8_t)((uint32_t)n >> 16);
    s->rep[at + 2] = (uint8_t)((uint32_t)n >> 8); s->rep[at + 3] = (uint8_t)n;
    s->rep_n += (size_t)n;
    h->moved += (uint64_t)n;
    send_rep(s);
}

static void do_write(sftp_t *s, uint32_t id, rd_t *r) {
    handle_t *h = get_handle(s, r);
    uint64_t off = rd_u64(r);
    uint32_t n; const uint8_t *d = rd_str(r, &n);
    if (r->bad) { status(s, id, FX_BAD_MESSAGE, 0); return; }
    if (!h || h->is_dir) { status(s, id, FX_FAILURE, "Invalid handle"); return; }
    if (!(h->pflags & PF_WRITE)) { status(s, id, FX_PERMISSION_DENIED, "Not opened for writing"); return; }
    if (h->pflags & PF_APPEND) {
        plat_stat_t st;
        if (plat_stat(h->path, &st) == 0) off = st.size;
    }
    if (off > 0xFFFFFFFFull - n) { status(s, id, FX_FAILURE, "Files on SmolOS are at most 4 GiB"); return; }
    size_t done = 0;
    while (done < n) {
        long k = plat_pwrite(h->fd, d + done, n - done, off + done);
        if (k <= 0) { status_err(s, id, k < 0 ? (int)k : -PLAT_ENOSPC); return; }
        done += (size_t)k;
    }
    h->moved += n;
    status(s, id, FX_OK, 0);
}

static void do_stat_path(sftp_t *s, uint32_t id, rd_t *r) {
    char in[PATH_CAP * 2], path[PATH_CAP];
    int bad = rd_cstr(r, in, sizeof(in));
    if (r->bad) { status(s, id, FX_BAD_MESSAGE, 0); return; }
    if (bad) { status(s, id, FX_NO_SUCH_FILE, 0); return; }
    int e = xfer_path(in, HOME(s), path, sizeof(path));
    if (e < 0) { status_err(s, id, e == -XFER_EINVAL ? -PLAT_ENOENT : e); return; }
    plat_stat_t st;
    e = plat_stat(path, &st);
    if (e < 0) { status_err(s, id, e); return; }
    begin(s, FXP_ATTRS, id, 1);
    w_attrs(s, &st);
    send_rep(s);
}

static void do_fstat(sftp_t *s, uint32_t id, rd_t *r) {
    handle_t *h = get_handle(s, r);
    if (r->bad) { status(s, id, FX_BAD_MESSAGE, 0); return; }
    if (!h) { status(s, id, FX_FAILURE, "Invalid handle"); return; }
    plat_stat_t st;
    int e = plat_stat(h->path, &st);
    if (e < 0) { status_err(s, id, e); return; }
    begin(s, FXP_ATTRS, id, 1);
    w_attrs(s, &st);
    send_rep(s);
}

// only the size can change; modes and times are accepted and ignored
static void set_size(sftp_t *s, uint32_t id, const char *path, int fd, int64_t size) {
    if (size < 0) { status(s, id, FX_OK, 0); return; }
    if ((uint64_t)size > 0xFFFFFFFFull) { status(s, id, FX_FAILURE, "Files on SmolOS are at most 4 GiB"); return; }
    plat_stat_t st;
    int e = plat_stat(path, &st);
    if (e < 0) { status_err(s, id, e); return; }
    if (st.is_dir) { status_err(s, id, -PLAT_EISDIR); return; }
    int own = fd < 0;
    if (own) { fd = plat_open(path, PLAT_O_WRONLY); if (fd < 0) { status_err(s, id, fd); return; } }
    e = plat_ftruncate(fd, (uint64_t)size);
    if (own) plat_fclose(fd);
    if (e < 0) status_err(s, id, e); else status(s, id, FX_OK, 0);
}

static void do_setstat(sftp_t *s, uint32_t id, rd_t *r) {
    char in[PATH_CAP * 2], path[PATH_CAP];
    int bad = rd_cstr(r, in, sizeof(in));
    int64_t size = rd_attrs(r);
    if (r->bad) { status(s, id, FX_BAD_MESSAGE, 0); return; }
    if (bad) { status(s, id, FX_NO_SUCH_FILE, 0); return; }
    int e = xfer_path(in, HOME(s), path, sizeof(path));
    if (e < 0) { status_err(s, id, e); return; }
    plat_stat_t st;
    if ((e = plat_stat(path, &st)) < 0) { status_err(s, id, e); return; }
    set_size(s, id, path, -1, size);
}

static void do_fsetstat(sftp_t *s, uint32_t id, rd_t *r) {
    handle_t *h = get_handle(s, r);
    int64_t size = rd_attrs(r);
    if (r->bad) { status(s, id, FX_BAD_MESSAGE, 0); return; }
    if (!h) { status(s, id, FX_FAILURE, "Invalid handle"); return; }
    if (size >= 0 && (h->is_dir || !(h->pflags & PF_WRITE))) { status(s, id, FX_PERMISSION_DENIED, "Not opened for writing"); return; }
    set_size(s, id, h->path, h->is_dir ? -1 : h->fd, size);
}

static void do_opendir(sftp_t *s, uint32_t id, rd_t *r) {
    char in[PATH_CAP * 2], path[PATH_CAP];
    int bad = rd_cstr(r, in, sizeof(in));
    if (r->bad) { status(s, id, FX_BAD_MESSAGE, 0); return; }
    if (bad) { status(s, id, FX_NO_SUCH_FILE, 0); return; }
    int e = xfer_path(in, HOME(s), path, sizeof(path));
    if (e < 0) { status_err(s, id, e == -XFER_EINVAL ? -PLAT_ENOENT : e); return; }
    plat_stat_t st;
    if ((e = plat_stat(path, &st)) < 0) { status_err(s, id, e); return; }
    if (!st.is_dir) { status_err(s, id, -PLAT_ENOTDIR); return; }
    handle_t *h = new_handle(s);
    if (!h) { status(s, id, FX_FAILURE, "Too many open folders"); return; }
    h->is_dir = 1;
    snprintf(h->path, sizeof(h->path), "%s", path);
    begin(s, FXP_HANDLE, id, 1);
    w_handle(s, h);
    send_rep(s);
}

static void do_readdir(sftp_t *s, uint32_t id, rd_t *r) {
    handle_t *h = get_handle(s, r);
    if (r->bad) { status(s, id, FX_BAD_MESSAGE, 0); return; }
    if (!h || !h->is_dir) { status(s, id, FX_FAILURE, "Invalid handle"); return; }
    if (h->dir_done) { status(s, id, FX_EOF, 0); return; }
    begin(s, FXP_NAME, id, 1);
    size_t count_at = s->rep_n;
    w_u32(s, 0);
    uint32_t count = 0;
    char ln[400];
    while (count < DIR_BATCH && s->rep_n < DIR_BYTES) {
        plat_dirent_t de;
        int e = plat_readdir(h->path, h->dir_index, &de);
        if (e == 1) { h->dir_done = 1; break; }
        if (e < 0) { if (count == 0) { status_err(s, id, e); return; } h->dir_done = 1; break; }
        h->dir_index++;
        if (!strcmp(de.name, ".") || !strcmp(de.name, "..")) continue;
        if (!strcmp(h->path, "/") && ieq(de.name, "system")) continue;      // never shown
        plat_stat_t st = { de.size, de.mtime, de.is_dir, 0 };
        char full[PATH_CAP + 260];
        snprintf(full, sizeof(full), "%s/%s", strcmp(h->path, "/") ? h->path : "", de.name);
        plat_stat_t fst;
        if (!de.is_dir && plat_stat(full, &fst) == 0) st.readonly = fst.readonly;
        w_cstr(s, de.name);
        longname(ln, sizeof(ln), de.name, &st, s->io.user);
        w_cstr(s, ln);
        w_attrs(s, &st);
        count++;
    }
    if (count == 0) { status(s, id, FX_EOF, 0); return; }
    if (s->rep_bad) { status(s, id, FX_FAILURE, "Out of memory"); return; }
    s->rep[count_at] = (uint8_t)(count >> 24); s->rep[count_at + 1] = (uint8_t)(count >> 16);
    s->rep[count_at + 2] = (uint8_t)(count >> 8); s->rep[count_at + 3] = (uint8_t)count;
    send_rep(s);
}

// one path argument, then plat_*(path)
static void do_path_op(sftp_t *s, uint32_t id, rd_t *r, int op) {
    char in[PATH_CAP * 2], path[PATH_CAP];
    int bad = rd_cstr(r, in, sizeof(in));
    if (op == FXP_MKDIR) rd_attrs(r);
    if (r->bad) { status(s, id, FX_BAD_MESSAGE, 0); return; }
    if (bad) { status(s, id, FX_NO_SUCH_FILE, 0); return; }
    int e = xfer_path(in, HOME(s), path, sizeof(path));
    if (e < 0) { status_err(s, id, e); return; }
    if (!strcmp(path, "/")) { status(s, id, FX_PERMISSION_DENIED, 0); return; }
    plat_stat_t st;
    int se = plat_stat(path, &st);
    const char *what = "";
    if (op == FXP_REMOVE) {
        if (se < 0) { status_err(s, id, se); return; }
        if (st.is_dir) { status_err(s, id, -PLAT_EISDIR); return; }
        e = plat_unlink(path); what = "deleted";
    } else if (op == FXP_RMDIR) {
        if (se < 0) { status_err(s, id, se); return; }
        if (!st.is_dir) { status_err(s, id, -PLAT_ENOTDIR); return; }
        e = plat_rmdir(path); what = "removed folder";
    } else {
        if (se == 0) { status_err(s, id, -PLAT_EEXIST); return; }
        e = plat_mkdir(path); what = "made folder";
    }
    if (e < 0) { status_err(s, id, e); return; }
    char m[PATH_CAP + 32];
    snprintf(m, sizeof(m), "sftp: %s %s", what, path);
    s->io.log(s->io.ctx, m);
    status(s, id, FX_OK, 0);
}

static void do_rename(sftp_t *s, uint32_t id, rd_t *r, int replace) {
    char a_in[PATH_CAP * 2], b_in[PATH_CAP * 2], a[PATH_CAP], b[PATH_CAP];
    int bad = rd_cstr(r, a_in, sizeof(a_in));
    bad |= rd_cstr(r, b_in, sizeof(b_in));
    if (r->bad) { status(s, id, FX_BAD_MESSAGE, 0); return; }
    if (bad) { status(s, id, FX_NO_SUCH_FILE, 0); return; }
    int e = xfer_path(a_in, HOME(s), a, sizeof(a));
    if (e == 0) e = xfer_path(b_in, HOME(s), b, sizeof(b));
    if (e < 0) { status_err(s, id, e); return; }
    if (!strcmp(a, "/") || !strcmp(b, "/")) { status(s, id, FX_PERMISSION_DENIED, 0); return; }
    plat_stat_t sa, sb;
    if ((e = plat_stat(a, &sa)) < 0) { status_err(s, id, e); return; }
    // a folder into itself ("x" -> "x/y") would cut it off the tree
    size_t al = strlen(a);
    if (sa.is_dir && !strncmp(b, a, al) && b[al] == '/') { status(s, id, FX_FAILURE, "Cannot move a folder into itself"); return; }
    if (plat_stat(b, &sb) == 0 && !ieq(a, b)) {
        if (!replace) { status_err(s, id, -PLAT_EEXIST); return; }
        if (sb.is_dir || sa.is_dir) { status_err(s, id, -PLAT_EEXIST); return; }
        if ((e = plat_unlink(b)) < 0) { status_err(s, id, e); return; }
    }
    e = plat_rename(a, b);
    if (e < 0) { status_err(s, id, e); return; }
    char m[2 * PATH_CAP + 32];
    snprintf(m, sizeof(m), "sftp: renamed %s to %s", a, b);
    s->io.log(s->io.ctx, m);
    status(s, id, FX_OK, 0);
}

static void name_reply(sftp_t *s, uint32_t id, const char *path) {
    plat_stat_t st;
    begin(s, FXP_NAME, id, 1);
    w_u32(s, 1);
    w_cstr(s, path);
    if (plat_stat(path, &st) == 0) {
        char ln[400];
        longname(ln, sizeof(ln), path, &st, s->io.user);
        w_cstr(s, ln);
        w_attrs(s, &st);
    } else {
        w_cstr(s, path);
        w_u32(s, 0);
    }
    send_rep(s);
}

static void do_realpath(sftp_t *s, uint32_t id, rd_t *r, int expand) {
    char in[PATH_CAP * 2], path[PATH_CAP];
    int bad = rd_cstr(r, in, sizeof(in));
    if (r->bad) { status(s, id, FX_BAD_MESSAGE, 0); return; }
    if (bad) { status(s, id, FX_NO_SUCH_FILE, 0); return; }
    const char *p = in;
    // "~" and "~/x" (expand-path@openssh.com) are the home folder
    // (C:\Users\<name>, v5.4), which is also where relative paths start
    if (expand && p[0] == '~' && (p[1] == 0 || p[1] == '/')) { p++; if (*p == '/') p++; }
    int e = xfer_path(*p ? p : ".", HOME(s), path, sizeof(path));
    if (e < 0) { status_err(s, id, e == -XFER_EINVAL ? -PLAT_ENOENT : e); return; }
    name_reply(s, id, path);
}

static void do_extended(sftp_t *s, uint32_t id, rd_t *r) {
    char name[64];
    if (rd_cstr(r, name, sizeof(name)) < 0) { status(s, id, FX_BAD_MESSAGE, 0); return; }
    if (!strcmp(name, "posix-rename@openssh.com")) { do_rename(s, id, r, 1); return; }
    if (!strcmp(name, "expand-path@openssh.com")) { do_realpath(s, id, r, 1); return; }
    if (!strcmp(name, "limits@openssh.com")) {
        begin(s, FXP_EXTENDED_REPLY, id, 1);
        w_u64(s, MAX_PKT);                 // max-packet-length
        w_u64(s, MAX_READ);                // max-read-length
        w_u64(s, MAX_READ);                // max-write-length
        w_u64(s, MAX_HANDLES);             // max-open-handles
        send_rep(s);
        return;
    }
    if (!strcmp(name, "statvfs@openssh.com")) {
        char in[PATH_CAP * 2], path[PATH_CAP];
        int bad = rd_cstr(r, in, sizeof(in));
        if (r->bad || bad) { status(s, id, FX_BAD_MESSAGE, 0); return; }
        int e = xfer_path(in, HOME(s), path, sizeof(path));
        if (e < 0) { status_err(s, id, e); return; }
        uint64_t tot, fr, bs = 4096;
        plat_vol_space(path, &tot, &fr);          // v5.7: the volume that path is on (C:\Volumes)
        begin(s, FXP_EXTENDED_REPLY, id, 1);
        w_u64(s, bs); w_u64(s, bs);               // bsize, frsize
        w_u64(s, tot / bs); w_u64(s, fr / bs); w_u64(s, fr / bs);   // blocks, bfree, bavail
        w_u64(s, 0); w_u64(s, 0); w_u64(s, 0);    // files, ffree, favail (unknown)
        w_u64(s, 0x534D4F4C);                     // fsid
        w_u64(s, 0);                              // flags
        w_u64(s, 255);                            // namemax
        send_rep(s);
        return;
    }
    status(s, id, FX_OP_UNSUPPORTED, 0);
}

static int handle_packet(sftp_t *s, const uint8_t *p, size_t n) {
    rd_t r = { p, n, 0, 0 };
    uint8_t type = rd_u8(&r);
    if (!s->inited) {
        if (type != FXP_INIT) return -1;
        rd_u32(&r);                               // client version; we speak 3
        s->inited = 1;
        begin(s, FXP_VERSION, 0, 0);
        w_u32(s, 3);
        w_cstr(s, "posix-rename@openssh.com"); w_cstr(s, "1");
        w_cstr(s, "statvfs@openssh.com"); w_cstr(s, "2");
        w_cstr(s, "limits@openssh.com"); w_cstr(s, "1");
        w_cstr(s, "expand-path@openssh.com"); w_cstr(s, "1");
        send_rep(s);
        return 0;
    }
    uint32_t id = rd_u32(&r);
    if (r.bad) return -1;
    switch (type) {
        case FXP_OPEN: do_open(s, id, &r); break;
        case FXP_CLOSE: {
            handle_t *h = get_handle(s, &r);
            if (!h) { status(s, id, FX_FAILURE, "Invalid handle"); break; }
            close_handle(s, h);
            status(s, id, FX_OK, 0);
            break;
        }
        case FXP_READ: do_read(s, id, &r); break;
        case FXP_WRITE: do_write(s, id, &r); break;
        case FXP_LSTAT: case FXP_STAT: do_stat_path(s, id, &r); break;
        case FXP_FSTAT: do_fstat(s, id, &r); break;
        case FXP_SETSTAT: do_setstat(s, id, &r); break;
        case FXP_FSETSTAT: do_fsetstat(s, id, &r); break;
        case FXP_OPENDIR: do_opendir(s, id, &r); break;
        case FXP_READDIR: do_readdir(s, id, &r); break;
        case FXP_REMOVE: case FXP_MKDIR: case FXP_RMDIR: do_path_op(s, id, &r, type); break;
        case FXP_REALPATH: do_realpath(s, id, &r, 0); break;
        case FXP_RENAME: do_rename(s, id, &r, 0); break;
        case FXP_READLINK: case FXP_SYMLINK: status(s, id, FX_OP_UNSUPPORTED, "SmolOS has no symbolic links"); break;
        case FXP_EXTENDED: do_extended(s, id, &r); break;
        default: status(s, id, FX_OP_UNSUPPORTED, 0); break;
    }
    return 0;
}

// ------------------------------------------------------------------ interface
sftp_t *sftp_new(const xfer_io_t *io) {
    sftp_t *s = (sftp_t *)calloc(1, sizeof(*s));
    if (!s) return 0;
    s->io = *io;
    s->in = (uint8_t *)malloc(XFER_IN_MAX);
    if (!s->in) { free(s); return 0; }
    for (int i = 0; i < MAX_HANDLES; i++) s->h[i].fd = -1;
    return s;
}

void sftp_free(sftp_t *s) {
    if (!s) return;
    for (int i = 0; i < MAX_HANDLES; i++) if (s->h[i].used) close_handle(s, &s->h[i]);
    free(s->in);
    free(s->rep);
    free(s);
}

int sftp_input(sftp_t *s, const uint8_t *d, size_t n) {
    if (n > XFER_IN_MAX - s->in_n) return -1;
    memcpy(s->in + s->in_n, d, n);
    s->in_n += n;
    return 0;
}

size_t sftp_buffered(const sftp_t *s) { return s->in_n; }

int sftp_run(sftp_t *s, size_t room) {
    size_t off = 0;
    int rc = 0;
    while (room >= XFER_MAX_REPLY && s->in_n - off >= 4) {
        const uint8_t *q = s->in + off;
        uint32_t l = (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3];
        if (l == 0 || l > MAX_PKT) { rc = -1; break; }
        if (s->in_n - off - 4 < l) break;
        if (handle_packet(s, q + 4, l) < 0) { rc = -1; break; }
        off += 4 + (size_t)l;
        room -= s->rep_n <= room ? s->rep_n : room;
        // keep the reply buffer small between requests
        if (s->rep_cap > 64 * 1024) { free(s->rep); s->rep = 0; s->rep_cap = 0; }
    }
    if (off) { memmove(s->in, s->in + off, s->in_n - off); s->in_n -= off; }
    return rc;
}
