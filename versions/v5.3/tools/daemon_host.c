// Host test platform for the SmolOS network daemons (user/daemons/common/plat.h
// on POSIX). Lets sshd and smbd run on a Linux host, against the real OpenSSH
// client and smbclient, and under the fuzzer, before they run in SmolOS.
//
//   SMOL_ROOT   folder that stands for C:\ (default ./hostroot)
//   SMOL_NOPW   set: the "account" has no password (SYS_AUTH returns -2)
//   SMOL_SLOW_SEND  bytes: sends are slow (see plat_send)
//
// The account is user "tester", password "secret". The fake shell knows
// echo, cd, pwd, big (20000 bytes of output), clear; everything else is
// "unknown command".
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

static const char *root(void) { const char *r = getenv("SMOL_ROOT"); return r && *r ? r : "./hostroot"; }
static void hpath(const char *p, char *out, size_t cap) { snprintf(out, cap, "%s%s", root(), p); }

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
    if (getenv("SMOL_NOPW")) return -2;
    return strcasecmp(user, "tester") == 0 && strcmp(pw, "secret") == 0 ? 0 : -1;
}
long plat_shell(const char *line, char *out, size_t cap, char *cwd) {
    long n = 0;
    if (!strncmp(line, "echo ", 5)) n = snprintf(out, cap, "%s\n", line + 5);
    else if (!strcmp(line, "pwd")) n = snprintf(out, cap, "C:%s\n", cwd);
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
    strcpy(id->user, "tester");
    id->has_password = !getenv("SMOL_NOPW");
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
    char p[512]; hpath(path, p, sizeof(p));
    int fd = open(p, O_RDONLY);
    if (fd < 0) return -errno;
    size_t got = 0;
    while (got < cap) { ssize_t r = read(fd, (char *)buf + got, cap - got); if (r <= 0) break; got += (size_t)r; }
    close(fd);
    return (long)got;
}
int plat_write_file(const char *path, const void *buf, size_t n) {
    char p[512]; hpath(path, p, sizeof(p));
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -errno;
    ssize_t r = write(fd, buf, n);
    close(fd);
    return r == (ssize_t)n ? 0 : -PLAT_ENOSPC;
}
int plat_append_file(const char *path, const char *text, size_t rotate_at) {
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
    char p[512]; hpath(path, p, sizeof(p));
    if (mkdir(p, 0700) < 0 && errno != EEXIST) return -errno;
    return 0;
}

// ---- files for smbd (errno values equal the PLAT_E* ones on Linux) ----
int plat_open(const char *path, int flags) {
    char p[512]; hpath(path, p, sizeof(p));
    int f = (flags & 3) == PLAT_O_RDONLY ? O_RDONLY : (flags & 3) == PLAT_O_WRONLY ? O_WRONLY : O_RDWR;
    if (flags & PLAT_O_CREAT) f |= O_CREAT;
    if (flags & PLAT_O_EXCL) f |= O_EXCL;
    if (flags & PLAT_O_TRUNC) f |= O_TRUNC;
    struct stat st;
    if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) return (flags & 3) == PLAT_O_RDONLY ? open(p, O_RDONLY | O_DIRECTORY) : -EISDIR;
    int fd = open(p, f, 0644);
    return fd < 0 ? -errno : fd;
}
int plat_fclose(int fd) { return close(fd) < 0 ? -errno : 0; }
long plat_pread(int fd, void *buf, size_t n, uint64_t off) { ssize_t r = pread(fd, buf, n, (off_t)off); return r < 0 ? -errno : r; }
long plat_pwrite(int fd, const void *buf, size_t n, uint64_t off) { ssize_t r = pwrite(fd, buf, n, (off_t)off); return r < 0 ? -errno : r; }
int plat_ftruncate(int fd, uint64_t size) { return ftruncate(fd, (off_t)size) < 0 ? -errno : 0; }
int plat_stat(const char *path, plat_stat_t *st) {
    char p[512]; hpath(path, p, sizeof(p));
    struct stat s;
    if (stat(p, &s) < 0) return -errno;
    st->size = (uint64_t)s.st_size; st->mtime = (uint32_t)s.st_mtime; st->is_dir = S_ISDIR(s.st_mode); st->readonly = 0;
    return 0;
}
int plat_readdir(const char *path, uint32_t index, plat_dirent_t *d) {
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
int plat_rmdir(const char *path) { char p[512]; hpath(path, p, sizeof(p)); return rmdir(p) < 0 ? -errno : 0; }
int plat_unlink(const char *path) { char p[512]; hpath(path, p, sizeof(p)); return unlink(p) < 0 ? -errno : 0; }
int plat_rename(const char *from, const char *to) {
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
