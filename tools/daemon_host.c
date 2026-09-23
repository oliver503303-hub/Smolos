// Host test platform for the SmolOS network daemons (user/daemons/common/plat.h
// on POSIX). Lets sshd and smbd run on a Linux host, against the real OpenSSH
// client and smbclient, and under the fuzzer, before they run in SmolOS.
//
//   SMOL_ROOT   folder that stands for C:\ (default ./hostroot)
//   SMOL_USERS  the accounts, "name:password:admin|standard[:sharing password],..."
//               (default "tester:secret:admin:sharepass1"); uids count from 1000.
//               An empty password means the account has none.
//   SMOL_NOPW   set: the first account has no password (SYS_AUTH returns -2)
//   SMOL_SLOW_SEND  bytes: sends are slow (see plat_send)
//
// v5.4: like the SmolOS kernel, every file call is checked with the access
// rules of src/kernel/acc.c (compiled in below) for the user the daemon
// currently acts as (plat_become); SYSTEM passes. Homes are
// SMOL_ROOT/Users/<name>. The fake shell knows echo, cd, pwd, whoami, big
// (20000 bytes of output), clear; everything else is "unknown command".
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <poll.h>
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/random.h>
#include <sys/statvfs.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include "plat.h"
#include "../src/kernel/acc.c"          // the kernel's access rules, unchanged

static const char *root(void) { const char *r = getenv("SMOL_ROOT"); return r && *r ? r : "./hostroot"; }
static void hpath(const char *p, char *out, size_t cap) { snprintf(out, cap, "%s%s", root(), p); }

// ---- v5.4: accounts and the current user ----
typedef struct { char name[32], pw[64], share[64]; int admin; } hacct_t;
static hacct_t g_acct[16];
static int g_nacct = -1;
static uint32_t g_cur_uid = PLAT_UID_SYSTEM;
static void load_accounts(void) {
    if (g_nacct >= 0) return;
    g_nacct = 0;
    const char *e = getenv("SMOL_USERS");
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", e && *e ? e : "tester:secret:admin:sharepass1");
    char *save = 0;
    for (char *it = strtok_r(buf, ",", &save); it && g_nacct < 16; it = strtok_r(0, ",", &save)) {
        hacct_t *a = &g_acct[g_nacct];
        memset(a, 0, sizeof(*a));
        char *f[4] = { 0 }; int nf = 0;
        char *p = it;
        f[nf++] = p;
        while (*p && nf < 4) { if (*p == ':') { *p = 0; f[nf++] = p + 1; } p++; }
        snprintf(a->name, sizeof(a->name), "%s", f[0]);
        if (nf > 1) snprintf(a->pw, sizeof(a->pw), "%s", f[1]);
        a->admin = nf > 2 && !strcmp(f[2], "admin");
        if (nf > 3) snprintf(a->share, sizeof(a->share), "%s", f[3]);
        g_nacct++;
    }
    if (getenv("SMOL_NOPW") && g_nacct) g_acct[0].pw[0] = 0;
}
static int acct_find(const char *name) {
    load_accounts();
    for (int i = 0; i < g_nacct; i++) if (!strcasecmp(g_acct[i].name, name)) return i;
    return -1;
}
// 0 = allowed; -EACCES = denied (the same answer the kernel gives)
static int hacc(const char *path, int op) {
    if (g_cur_uid == PLAT_UID_SYSTEM) return 0;
    load_accounts();
    const char *homes[16];
    for (int i = 0; i < g_nacct; i++) homes[i] = g_acct[i].name;
    int k = (int)g_cur_uid - 1000;
    if (k < 0 || k >= g_nacct) return -EACCES;
    acc_who_t who = { g_cur_uid, g_acct[k].admin, g_acct[k].name };
    acc_policy_t pol = { getenv("SMOL_WWW_EDITORS") != 0, homes, g_nacct };
    return acc_check(&who, &pol, path, op) == 0 ? 0 : -EACCES;
}
uint32_t plat_become(uint32_t uid) { uint32_t o = g_cur_uid; g_cur_uid = uid; return o; }
int plat_access(const char *path, int op) { return hacc(path, op) == 0 ? 0 : -PLAT_EACCES; }
int plat_user(const char *name, plat_user_t *u) {
    int i = acct_find(name);
    if (i < 0) return -1;
    memset(u, 0, sizeof(*u));
    u->uid = 1000u + (uint32_t)i; u->admin = g_acct[i].admin;
    u->has_password = g_acct[i].pw[0] != 0; u->has_share_password = g_acct[i].share[0] != 0;
    snprintf(u->name, sizeof(u->name), "%s", g_acct[i].name);
    snprintf(u->home, sizeof(u->home), "/Users/%s", g_acct[i].name);
    return 0;
}
void md4(const void *data, size_t n, uint8_t out[16]) __attribute__((weak));
int plat_share_hash(const char *name, uint8_t hash[16]) {
    int i = acct_find(name);
    if (i < 0 || !g_acct[i].share[0] || !md4) return -1;
    uint8_t u16[128]; size_t n = strlen(g_acct[i].share);
    for (size_t k = 0; k < n && k < 64; k++) { u16[2 * k] = (uint8_t)g_acct[i].share[k]; u16[2 * k + 1] = 0; }
    md4(u16, 2 * n, hash);
    return 1000 + i;
}

void plat_daemon(const char *tag) { (void)tag; setvbuf(stdout, 0, _IOLBF, 0); }

int plat_listen(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -errno;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(fd, 8) < 0) { int e = errno; close(fd); return -e; }
    fcntl(fd, F_SETFL, O_NONBLOCK);
    return fd;
}
int plat_accept(int lfd, uint32_t *ip, uint16_t *port) {
    struct sockaddr_in a; socklen_t l = sizeof(a);
    int fd = accept(lfd, (struct sockaddr *)&a, &l);
    if (fd < 0) return errno == EAGAIN || errno == EWOULDBLOCK ? -PLAT_EAGAIN : -errno;
    fcntl(fd, F_SETFL, O_NONBLOCK);
    int one = 1; setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    if (ip) *ip = ntohl(a.sin_addr.s_addr);
    if (port) *port = ntohs(a.sin_port);
    return fd;
}
long plat_recv(int fd, void *buf, size_t n) {
    long r = recv(fd, buf, n, MSG_DONTWAIT);
    if (r < 0) return errno == EAGAIN || errno == EWOULDBLOCK ? -PLAT_EAGAIN : -errno;
    return r;
}
long plat_send(int fd, const void *buf, size_t n) {
    // SMOL_SLOW_SEND=bytes: a slow network (at most that much per call,
    // and every other call "would block"), as under QEMU's user networking
    static long slow = -1; static int flip;
    if (slow < 0) { const char *e = getenv("SMOL_SLOW_SEND"); slow = e ? atol(e) : 0; }
    if (slow > 0) { if ((flip ^= 1)) return -PLAT_EAGAIN; if (n > (size_t)slow) n = (size_t)slow; }
    long r = send(fd, buf, n, MSG_DONTWAIT | MSG_NOSIGNAL);
    if (r < 0) return errno == EAGAIN || errno == EWOULDBLOCK ? -PLAT_EAGAIN : -errno;
    return r;
}
void plat_close(int fd) { close(fd); }
int plat_poll(plat_poll_t *p, int n, int timeout_ms) {
    struct pollfd f[64];
    for (int i = 0; i < n; i++) {
        f[i].fd = p[i].fd;
        f[i].events = (short)(((p[i].events & PLAT_IN) ? POLLIN : 0) | ((p[i].events & PLAT_OUT) ? POLLOUT : 0));
        f[i].revents = 0;
    }
    int r = poll(f, (nfds_t)n, timeout_ms);
    for (int i = 0; i < n; i++) {
        p[i].revents = ((f[i].revents & POLLIN) ? PLAT_IN : 0) | ((f[i].revents & POLLOUT) ? PLAT_OUT : 0) |
                       ((f[i].revents & (POLLHUP | POLLERR)) ? PLAT_HUP : 0);
    }
    return r;
}
uint64_t plat_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000; }
void plat_sleep_ms(unsigned ms) { usleep(ms * 1000); }
void plat_random(void *buf, size_t n) {
    uint8_t *p = buf;
    while (n) { ssize_t r = getrandom(p, n, 0); if (r <= 0) abort(); p += r; n -= (size_t)r; }
}
int plat_auth(const char *user, const char *pw) {
    int i = acct_find(user);
    if (i < 0) return -1;
    if (!g_acct[i].pw[0]) return -2;
    return strcmp(pw, g_acct[i].pw) == 0 ? 1000 + i : -1;
}
long plat_shell(const char *line, char *out, size_t cap, char *cwd) {
    long n = 0;
    if (!strncmp(line, "echo ", 5)) n = snprintf(out, cap, "%s\n", line + 5);
    else if (!strcmp(line, "pwd")) n = snprintf(out, cap, "C:%s\n", cwd);
    else if (!strcmp(line, "whoami")) {
        load_accounts();
        int k = (int)g_cur_uid - 1000;
        n = snprintf(out, cap, "%s\n", g_cur_uid == 0 ? "SYSTEM" : k >= 0 && k < g_nacct ? g_acct[k].name : "nobody");
    }
    else if (!strncmp(line, "cd ", 3)) { snprintf(cwd, 260, "/%s", line + 3); n = 0; }
    else if (!strcmp(line, "big")) { for (n = 0; n < 20000 && (size_t)n + 1 < cap; n++) out[n] = (n % 64 == 63) ? '\n' : (char)('a' + n % 26); }
    else if (!strcmp(line, "clear")) n = snprintf(out, cap, "\x1b[2J\x1b[H");
    else n = snprintf(out, cap, "unknown command: %s (try 'help')\n", line);
    if (n > (long)cap) n = (long)cap;
    return n;
}
void plat_identity(plat_identity_t *id) {
    memset(id, 0, sizeof(*id));
    strcpy(id->computer, "HOSTTEST");
    load_accounts();
    int k = (int)g_cur_uid - 1000;
    if (k >= 0 && k < g_nacct) { snprintf(id->user, sizeof(id->user), "%s", g_acct[k].name); id->has_password = g_acct[k].pw[0] != 0; }
    id->ip = 0x7F000001;
    id->entropy_ready = 1;
}
void plat_status(const char *text) { fprintf(stderr, "[status] %s\n", text); }
void plat_log(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    fprintf(stderr, "[log] "); vfprintf(stderr, fmt, ap); fprintf(stderr, "\n");
    va_end(ap);
}
void plat_time_str(char *out, size_t cap) {
    time_t t = time(0); struct tm tm; localtime_r(&t, &tm);
    strftime(out, cap, "%Y-%m-%d %H:%M:%S", &tm);
}
uint32_t plat_unix_time(void) { return (uint32_t)time(0); }

long plat_read_file(const char *path, void *buf, size_t cap) {
    int a = hacc(path, ACC_READ); if (a < 0) return a;
    char p[512]; hpath(path, p, sizeof(p));
    int fd = open(p, O_RDONLY);
    if (fd < 0) return -errno;
    size_t got = 0;
    while (got < cap) { ssize_t r = read(fd, (char *)buf + got, cap - got); if (r <= 0) break; got += (size_t)r; }
    close(fd);
    return (long)got;
}
int plat_write_file(const char *path, const void *buf, size_t n) {
    int a = hacc(path, ACC_WRITE); if (a < 0) return a;
    char p[512]; hpath(path, p, sizeof(p));
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -errno;
    ssize_t r = write(fd, buf, n);
    close(fd);
    return r == (ssize_t)n ? 0 : -PLAT_ENOSPC;
}
int plat_append_file(const char *path, const char *text, size_t rotate_at) {
    int a = hacc(path, ACC_WRITE); if (a < 0) return a;
    char p[512]; hpath(path, p, sizeof(p));
    struct stat st;
    if (rotate_at && stat(p, &st) == 0 && (size_t)st.st_size > rotate_at) { char o[520]; snprintf(o, sizeof(o), "%s.old", p); rename(p, o); }
    int fd = open(p, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd < 0) return -errno;
    ssize_t r = write(fd, text, strlen(text));
    close(fd);
    return r < 0 ? -errno : 0;
}
int plat_mkdir(const char *path) {
    int a = hacc(path, ACC_LOOK); if (a < 0) return a;
    char p[512]; hpath(path, p, sizeof(p));
    struct stat st;
    if (stat(p, &st) == 0) return -EEXIST;
    if ((a = hacc(path, ACC_WRITE)) < 0) return a;
    if (mkdir(p, 0700) < 0 && errno != EEXIST) return -errno;
    return 0;
}

// ---- files for smbd (errno values equal the PLAT_E* ones on Linux) ----
int plat_open(const char *path, int flags) {
    // the kernel's order (vfs_open): see / read first, then write for a change or a new file
    int want_r = (flags & 3) != PLAT_O_WRONLY, want_w = (flags & 3) != PLAT_O_RDONLY || (flags & PLAT_O_TRUNC);
    int a = hacc(path, want_r ? ACC_READ : ACC_LOOK); if (a < 0) return a;
    char p[512]; hpath(path, p, sizeof(p));
    struct stat st;
    int exists = stat(p, &st) == 0;
    if ((want_w || (!exists && (flags & PLAT_O_CREAT))) && (a = hacc(path, ACC_WRITE)) < 0) return a;
    int f = (flags & 3) == PLAT_O_RDONLY ? O_RDONLY : (flags & 3) == PLAT_O_WRONLY ? O_WRONLY : O_RDWR;
    if (flags & PLAT_O_CREAT) f |= O_CREAT;
    if (flags & PLAT_O_EXCL) f |= O_EXCL;
    if (flags & PLAT_O_TRUNC) f |= O_TRUNC;
    if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) return (flags & 3) == PLAT_O_RDONLY ? open(p, O_RDONLY | O_DIRECTORY) : -EISDIR;
    int fd = open(p, f, 0644);
    return fd < 0 ? -errno : fd;
}
int plat_fclose(int fd) { return close(fd) < 0 ? -errno : 0; }
long plat_pread(int fd, void *buf, size_t n, uint64_t off) { ssize_t r = pread(fd, buf, n, (off_t)off); return r < 0 ? -errno : r; }
long plat_pwrite(int fd, const void *buf, size_t n, uint64_t off) { ssize_t r = pwrite(fd, buf, n, (off_t)off); return r < 0 ? -errno : r; }
int plat_ftruncate(int fd, uint64_t size) { return ftruncate(fd, (off_t)size) < 0 ? -errno : 0; }
int plat_stat(const char *path, plat_stat_t *st) {
    int a = hacc(path, ACC_LOOK); if (a < 0) return a;
    char p[512]; hpath(path, p, sizeof(p));
    struct stat s;
    if (stat(p, &s) < 0) return -errno;
    st->size = (uint64_t)s.st_size; st->mtime = (uint32_t)s.st_mtime; st->is_dir = S_ISDIR(s.st_mode); st->readonly = 0;
    return 0;
}
int plat_readdir(const char *path, uint32_t index, plat_dirent_t *d) {
    int a = hacc(path, ACC_LOOK); if (a < 0) return a;
    char p[512]; hpath(path, p, sizeof(p));
    DIR *dir = opendir(p);
    if (!dir) return -errno;
    struct dirent *e; uint32_t i = 0;
    while ((e = readdir(dir))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (i++ == index) {
            snprintf(d->name, sizeof(d->name), "%s", e->d_name);
            char q[800]; snprintf(q, sizeof(q), "%s/%s", p, e->d_name);
            struct stat s;
            if (stat(q, &s) == 0) { d->size = (uint64_t)s.st_size; d->mtime = (uint32_t)s.st_mtime; d->is_dir = S_ISDIR(s.st_mode); }
            closedir(dir);
            return 0;
        }
    }
    closedir(dir);
    return 1;
}
int plat_rmdir(const char *path) {
    int a = hacc(path, ACC_LOOK); if (a == 0) a = hacc(path, ACC_DELETE); if (a < 0) return a;
    char p[512]; hpath(path, p, sizeof(p)); return rmdir(p) < 0 ? -errno : 0;
}
int plat_unlink(const char *path) {
    int a = hacc(path, ACC_LOOK); if (a == 0) a = hacc(path, ACC_DELETE); if (a < 0) return a;
    char p[512]; hpath(path, p, sizeof(p)); return unlink(p) < 0 ? -errno : 0;
}
int plat_rename(const char *from, const char *to) {
    int e = hacc(from, ACC_RENAME); if (e == 0) e = hacc(to, ACC_RENAME); if (e < 0) return e;
    char a[512], b[512]; hpath(from, a, sizeof(a)); hpath(to, b, sizeof(b));
    struct stat st;
    if (stat(b, &st) == 0) return -EEXIST;
    return rename(a, b) < 0 ? -errno : 0;
}
uint64_t plat_disk_total(void) { struct statvfs v; if (statvfs(root(), &v) < 0) return 0; return (uint64_t)v.f_blocks * v.f_frsize; }
uint64_t plat_disk_free(void) { struct statvfs v; if (statvfs(root(), &v) < 0) return 0; return (uint64_t)v.f_bavail * v.f_frsize; }

// OpenBSD freezero() for the vendored cipher-chachapoly.c (SmolOS: user/libc/random.c)
void explicit_bzero(void *p, size_t n);
void freezero(void *p, size_t n) { if (p) { explicit_bzero(p, n); free(p); } }
void arc4random_buf(void *buf, size_t n) { plat_random(buf, n); }
uint32_t arc4random(void) { uint32_t v; plat_random(&v, sizeof(v)); return v; }
