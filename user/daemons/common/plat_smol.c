// SmolOS network daemons — plat.h on SmolOS system calls (v5.1).
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include "plat.h"
#include "smolos.h"
#include "syscall.h"

void plat_daemon(const char *tag) { smol_daemon(tag); }

int plat_listen(uint16_t port) {
    int fd = sys_socket(SMOL_SOCK_STREAM);
    if (fd < 0) return fd;
    int r = sys_bind(fd, port);
    // A restarted daemon may find its old self still holding the port
    // for a moment (the kernel reaps the old process first): retry.
    for (int i = 0; r == 0 && i < 50; i++) {
        r = sys_listen(fd, 16);
        if (r == 0) return fd;
        if (r != -98) break;             // EADDRINUSE
        r = 0;
        sys_sleep(200);
    }
    sys_close(fd);
    return r < 0 ? r : -98;
}

int plat_accept(int lfd, uint32_t *ip, uint16_t *port) {
    smol_sockaddr_t a;
    int r = sys_accept(lfd, &a, SMOL_MSG_DONTWAIT);
    if (r == -PLAT_EAGAIN) return -PLAT_EAGAIN;
    if (r >= 0) { if (ip) *ip = a.ip; if (port) *port = a.port; }
    return r;
}
long plat_recv(int fd, void *buf, size_t n) { return (long)sys_recv(fd, buf, n, SMOL_MSG_DONTWAIT); }
long plat_send(int fd, const void *buf, size_t n) { return (long)sys_send(fd, buf, n, SMOL_MSG_DONTWAIT); }
void plat_close(int fd) { sys_close(fd); }

int plat_poll(plat_poll_t *p, int n, int timeout_ms) {
    smol_pollfd_t f[SMOL_POLL_MAX];
    if (n > SMOL_POLL_MAX) n = SMOL_POLL_MAX;
    for (int i = 0; i < n; i++) { f[i].fd = p[i].fd; f[i].events = (int16_t)p[i].events; f[i].revents = 0; }
    int r = sys_poll(f, (uint64_t)n, timeout_ms);
    for (int i = 0; i < n; i++) p[i].revents = f[i].revents;
    return r;
}

uint64_t plat_ms(void) { return sys_time() * 10; }
void plat_sleep_ms(unsigned ms) { sys_sleep(ms); }
void plat_random(void *buf, size_t n) { smol_random(buf, n); }
int plat_auth(const char *user, const char *pw) { return sys_auth(user, pw); }
uint32_t plat_become(uint32_t uid) { int64_t r = sys_setuser(uid); return r < 0 ? PLAT_UID_NOBODY : (uint32_t)r; }
int plat_user(const char *name, plat_user_t *u) {
    smol_userinfo_t k;
    memset(&k, 0, sizeof(k));
    if (sys_userinfo(name, -1, &k) < 0) return -1;
    memset(u, 0, sizeof(*u));
    u->uid = k.uid; u->admin = k.admin; u->has_password = k.has_password; u->has_share_password = k.has_share_password;
    memcpy(u->name, k.name, sizeof(u->name)); u->name[sizeof(u->name) - 1] = 0;
    snprintf(u->home, sizeof(u->home), "/Users/%s", u->name);
    return 0;
}
int plat_share_hash(const char *name, uint8_t hash[16]) { return (int)sys_sharehash(name, hash); }
int plat_access(const char *path, int op) { return sys_access(path, op) == 0 ? 0 : -PLAT_EACCES; }
long plat_shell(const char *line, char *out, size_t cap, char *cwd) { return (long)sys_shell(line, out, cap, cwd); }

void plat_identity(plat_identity_t *id) {
    smol_identity_t k;
    memset(&k, 0, sizeof(k));
    sys_identity(&k);
    memset(id, 0, sizeof(*id));
    memcpy(id->computer, k.computer, sizeof(id->computer));
    memcpy(id->user, k.user, sizeof(id->user));
    id->computer[sizeof(id->computer) - 1] = 0;
    id->user[sizeof(id->user) - 1] = 0;
    id->has_password = k.has_password;
    id->ip = k.ip;
    id->entropy_ready = k.entropy_ready;
}

void plat_status(const char *text) { sys_svc_status(text); }

void plat_log(const char *fmt, ...) {
    char b[240];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    // v5.5: one call, one log line. Text from the network (a user name, a
    // path) must not start a line of its own that looks like another event.
    for (char *p = b; *p; p++) if ((unsigned char)*p < 0x20 || *p == 0x7F) *p = '?';
    printf("%s\n", b);
    fflush(stdout);
}

void plat_time_str(char *out, size_t cap) {
    smol_rtc_t t;
    sys_rtc_read(&t);
    snprintf(out, cap, "%04d-%02d-%02d %02d:%02d:%02d", t.year, t.month, t.day, t.hour, t.minute, t.second);
}
uint32_t plat_unix_time(void) { return (uint32_t)sys_rtc_now(); }

long plat_read_file(const char *path, void *buf, size_t cap) {
    int fd = sys_open(path, SMOL_O_RDONLY);
    if (fd < 0) return fd;
    size_t got = 0;
    while (got < cap) {
        int64_t r = sys_pread(fd, (char *)buf + got, cap - got);
        if (r < 0) { sys_close(fd); return (long)r; }
        if (r == 0) break;
        got += (size_t)r;
    }
    sys_close(fd);
    return (long)got;
}

int plat_write_file(const char *path, const void *buf, size_t n) {
    int fd = sys_open(path, SMOL_O_WRONLY | SMOL_O_CREAT | SMOL_O_TRUNC);
    if (fd < 0) return fd;
    int64_t r = n ? sys_pwrite(fd, buf, n) : 0;
    sys_close(fd);
    return r == (int64_t)n ? 0 : (r < 0 ? (int)r : -PLAT_ENOSPC);
}

int plat_append_file(const char *path, const char *text, size_t rotate_at) {
    smol_stat_t st;
    if (rotate_at && sys_stat(path, &st) == 0 && st.size > rotate_at) {
        char old[160];
        snprintf(old, sizeof(old), "%.*s.old", (int)(sizeof(old) - 5), path);
        sys_unlink(old);
        sys_rename(path, old);
    }
    int fd = sys_open(path, SMOL_O_WRONLY | SMOL_O_CREAT | SMOL_O_APPEND);
    if (fd < 0) return fd;
    size_t n = strlen(text);
    int64_t r = sys_pwrite(fd, text, n);
    sys_close(fd);
    return r == (int64_t)n ? 0 : -PLAT_ENOSPC;
}

int plat_mkdir(const char *path) { int r = sys_mkdir(path); return r == -PLAT_EEXIST ? 0 : r; }

int plat_open(const char *path, int flags) { return sys_open(path, flags); }
int plat_fclose(int fd) { return sys_close(fd); }
long plat_pread(int fd, void *buf, size_t n, uint64_t off) {
    int64_t p = sys_lseek(fd, (int64_t)off, 0);
    if (p < 0) return (long)p;
    size_t got = 0;
    while (got < n) {
        int64_t r = sys_pread(fd, (char *)buf + got, n - got);
        if (r < 0) return got ? (long)got : (long)r;
        if (r == 0) break;
        got += (size_t)r;
    }
    return (long)got;
}
long plat_pwrite(int fd, const void *buf, size_t n, uint64_t off) {
    int64_t p = sys_lseek(fd, (int64_t)off, 0);
    if (p < 0) return (long)p;
    return (long)sys_pwrite(fd, buf, n);
}
int plat_ftruncate(int fd, uint64_t size) { return sys_ftruncate(fd, size); }
int plat_stat(const char *path, plat_stat_t *st) {
    smol_stat_t s;
    int r = sys_stat(path, &s);
    if (r < 0) return r;
    st->size = s.size; st->mtime = s.mtime; st->is_dir = (int)s.is_dir; st->readonly = (int)s.readonly;
    return 0;
}
int plat_readdir(const char *path, uint32_t index, plat_dirent_t *d) {
    smol_dirent_t e;
    int r = sys_readdir(path, index, &e);
    if (r != 0) return r;
    memcpy(d->name, e.name, sizeof(d->name));
    d->name[sizeof(d->name) - 1] = 0;
    d->size = ((uint64_t)e.size_hi << 32) | e.size_lo;
    d->mtime = e.mtime;
    d->is_dir = (int)e.is_dir;
    return 0;
}
int plat_rmdir(const char *path) { return sys_rmdir(path); }
int plat_unlink(const char *path) { return sys_unlink(path); }
int plat_rename(const char *from, const char *to) { return sys_rename(from, to); }
uint64_t plat_disk_total(void) { uint32_t o[4] = { 0 }; sys_disk_info(o); return (uint64_t)o[3] << 10; }
uint64_t plat_disk_free(void) { uint32_t o[4] = { 0 }; sys_disk_info(o); return o[3] > o[2] ? (uint64_t)(o[3] - o[2]) << 10 : 0; }
void plat_vol_space(const char *path, uint64_t *total, uint64_t *free) {
    uint64_t o[2];
    if (sys_vol_space(path, o) == 0) { *total = o[0]; *free = o[1]; return; }
    *total = plat_disk_total(); *free = plat_disk_free();
}

// v5.5: the web admin
void plat_stats(plat_stats_t *s) {
    smol_stats_t k;
    memset(&k, 0, sizeof(k));
    sys_stats(&k);
    memset(s, 0, sizeof(*s));
    s->ticks = k.ticks; s->idle_ticks = k.idle_ticks;
    s->net_rx_bytes = k.net_rx_bytes; s->net_tx_bytes = k.net_tx_bytes;
    s->net_rx_packets = k.net_rx_packets; s->net_tx_packets = k.net_tx_packets;
    s->disk_read_sectors = k.disk_read_sectors; s->disk_write_sectors = k.disk_write_sectors;
    s->disk_reads = k.disk_reads; s->disk_writes = k.disk_writes;
    s->mem_total = k.mem_total; s->mem_free = k.mem_free; s->heap_used = k.heap_used; s->heap_total = k.heap_total;
    s->vol_total = k.vol_total; s->vol_free = k.vol_free;
    s->procs = k.procs; s->tasks = k.tasks; s->tcp_conns = k.tcp_conns; s->tcp_listen = k.tcp_listen;
    s->ip = k.ip; s->mask = k.mask; s->gateway = k.gateway; s->dns = k.dns;
    s->addr_source = k.addr_source; s->link_up = k.link_up; s->desktop = k.desktop; s->edition = k.edition;
    s->vol_on_disk = k.vol_on_disk;
    s->cores = k.cores ? k.cores : 1;
    s->boot_unix = k.boot_unix;
    for (int i = 0; i < 8; i++) { s->core_busy[i] = k.core_busy[i]; s->core_all[i] = k.core_all[i]; }
    s->mem_cache = k.mem_cache; s->mem_programs = k.mem_programs; s->swap_total = k.swap_total; s->swap_used = k.swap_used;
    memcpy(s->cpu, k.cpu, sizeof(s->cpu)); s->cpu[sizeof(s->cpu) - 1] = 0;
}
long plat_klog(uint64_t *pos, char *buf, size_t cap) { return (long)sys_klog(pos, buf, cap); }
long plat_account(int op, const char *a, const char *b, const char *c, long n) { return (long)sys_account(op, a, b, c, n); }
int plat_user_at(int i, plat_user_t *u) {
    smol_userinfo_t k;
    memset(&k, 0, sizeof(k));
    long r = (long)sys_account(SMOL_ACCT_AT, (const char *)&k, 0, 0, i);
    if (r != 0) return r > 0 ? 1 : (int)r;
    memset(u, 0, sizeof(*u));
    u->uid = k.uid; u->admin = k.admin; u->has_password = k.has_password; u->has_share_password = k.has_share_password;
    memcpy(u->name, k.name, sizeof(u->name)); u->name[sizeof(u->name) - 1] = 0;
    snprintf(u->home, sizeof(u->home), "/Users/%s", u->name);
    return 0;
}
