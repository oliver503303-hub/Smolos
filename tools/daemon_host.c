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

typedef struct { uint32_t uid; int32_t admin, has_password, has_share_password; char name[32]; char home[64]; } smol_host_userinfo_t;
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
    if (getenv("SMOL_NOACCOUNTS")) return;          // v5.5: a new server, not set up yet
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
// v5.5: the kernel's "update check|apply FILE" with the kernel's own
// checker (src/kernel/update_fmt.c, linked in by tools/test_webadmin.sh,
// which defines SMOL_HOST_UPDATE; the sshd and smbd tests do without);
// "apply" removes the file instead of writing a disk
#ifdef SMOL_HOST_UPDATE
#include "../src/kernel/update_fmt.h"
static long host_update(const char *line, char *out, size_t cap) {
    int apply = !strncmp(line, "update apply ", 13);
    load_accounts();
    int k = (int)g_cur_uid - 1000;
    if (!(k >= 0 && k < g_nacct && g_acct[k].admin)) return snprintf(out, cap, "ok=0\nerror=Only an Administrator can install updates.\n");
    char hp[400];
    hpath(line + 13, hp, sizeof(hp));
    FILE *f = fopen(hp, "rb");
    if (!f) return snprintf(out, cap, "ok=0\nerror=There is no update file (upload one first).\n");
    static uint8_t buf[UPD_FILE_MAX + 1];
    size_t len = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    upd_info_t u;
    char err[160];
    if (len > UPD_FILE_MAX || upd_verify(buf, (uint32_t)len, "server", &u, err, sizeof(err)) != 0)
        return snprintf(out, cap, "ok=0\nerror=%s\n", len > UPD_FILE_MAX ? "That file is not a SmolOS update file (its size is wrong)." : err);
    if (apply) unlink(hp);
    return snprintf(out, cap, "edition=%s\nversion=%s\nbuild=%s\nkernel=%u\nprograms=%u\ninstalled=5.5\nok=1\n%s",
                    u.edition, u.version, u.build, u.kernel_bytes, u.pack_bytes, apply ? "The update is installed. Restart to start the new version.\n" : "");
}
#else
static long host_update(const char *line, char *out, size_t cap) {
    (void)line;
    return snprintf(out, cap, "ok=0\nerror=This test build has no update checker.\n");
}
#endif

static int g_grow;                         // v5.5: "disk grow" asked (host stand-in)
static const char *const g_svc_names[] = { "icmp", "http", "https", "ntp", "smb", "ssh", "webadmin", "serial", "qga", 0 };
static int g_svc[] = { 1, 0, 0, 0, 0, 0, 1, 1, 1 };
long plat_shell(const char *line, char *out, size_t cap, char *cwd) {
    long n = 0;
    if (!strncmp(line, "update check ", 13) || !strncmp(line, "update apply ", 13)) {
        n = host_update(line, out, cap);
        return n > (long)cap ? (long)cap : n;
    }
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
    else if (!strcmp(line, "net config")) n = snprintf(out, cap, "mode=dhcp\ncfg_ip=\ncfg_mask=\ncfg_gateway=\ncfg_dns=\nfallback=192.168.1.250/24\nmdns=1\nmdns_name=hosttest.local\nsource=dhcp\nip=127.0.0.1\nmask=255.0.0.0\ngateway=\ndns=\nmac=52:54:00:12:34:56\nlink=1\nstatus=online\n");
    else if (!strcmp(line, "disk")) n = snprintf(out, cap, "model=QEMU HARDDISK\ndisk_bytes=1073741824\nc_start=3145728\nc_bytes=13631488\nc_total=13404160\nc_free=9000000\nafter_c=1056964096\ngrow_possible=1\ngrow_to=1070595584\ngrow_pending=%d\nvolume=FAT32 on IDE disk\n", g_grow);
    else if (!strcmp(line, "disk grow")) { g_grow = 1; n = snprintf(out, cap, "C: grows to 1021 MiB at the next restart.\n"); }
    else if (!strcmp(line, "disk grow off")) { g_grow = 0; n = snprintf(out, cap, "C: will not be grown.\n"); }
    else if (!strcmp(line, "services config")) {
        n = 0;
        for (int i = 0; g_svc_names[i]; i++)
            n += snprintf(out + n, cap - (size_t)n, "%s=%d\n%s_status=%s\n", g_svc_names[i], g_svc[i], g_svc_names[i], g_svc[i] ? "on" : "off");
        n += snprintf(out + n, cap - (size_t)n, "ntp_server=pool.ntp.org\ntz=0\n");
    }
    else if (!strncmp(line, "services ", 9) && strchr(line + 9, ' ')) {
        // "services NAME on|off" (v5.5 stand-in; Administrators only, as in the kernel)
        char nm[16] = ""; const char *sp = strchr(line + 9, ' ');
        size_t l = (size_t)(sp - (line + 9)); if (l >= sizeof(nm)) l = sizeof(nm) - 1;
        memcpy(nm, line + 9, l); nm[l] = 0;
        int i = 0; while (g_svc_names[i] && strcmp(g_svc_names[i], nm)) i++;
        load_accounts();
        int k = (int)g_cur_uid - 1000;
        if (!g_svc_names[i]) n = snprintf(out, cap, "unknown service\n");
        else if (!(g_cur_uid == 0 || (k >= 0 && k < g_nacct && g_acct[k].admin))) n = snprintf(out, cap, "Access is denied: only an Administrator can do that.\n");
        else { g_svc[i] = !strcmp(sp + 1, "on"); n = snprintf(out, cap, "saved to C:\\system\\services.cfg\n"); }
    }
    else n = snprintf(out, cap, "unknown command: %s (try 'help')\n", line);
    if (n > (long)cap) n = (long)cap;
    return n;
}
static char g_computer[32] = "HOSTTEST";
void plat_identity(plat_identity_t *id) {
    memset(id, 0, sizeof(*id));
    strcpy(id->computer, g_computer);
    load_accounts();
    int k = (int)g_cur_uid - 1000;
    if (k >= 0 && k < g_nacct) { snprintf(id->user, sizeof(id->user), "%s", g_acct[k].name); id->has_password = g_acct[k].pw[0] != 0; }
    id->ip = 0x7F000001;
    id->entropy_ready = 1;
}
void plat_status(const char *text) { fprintf(stderr, "[status] %s\n", text); }
// v5.5: a host stand-in for the kernel's log ring (SYS_KLOG): what the
// daemon logs, as "ticks TAB [tag] text" lines
static char g_klog[64 * 1024];
static uint64_t g_klog_head;
static void klog_add(const char *text) {
    char line[400];
    int n = snprintf(line, sizeof(line), "%lu\t[webadmind] %s\n", (unsigned long)(plat_ms() / 10), text);
    if (n < 0) return;
    if (n >= (int)sizeof(line)) n = (int)sizeof(line) - 1;
    for (int i = 0; i < n; i++) { g_klog[g_klog_head % sizeof(g_klog)] = line[i]; g_klog_head++; }
}
void plat_log(const char *fmt, ...) {
    char b[300];
    va_list ap; va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    for (char *p = b; *p; p++) if ((unsigned char)*p < 0x20 || *p == 0x7F) *p = '?';   // as plat_smol.c: one call, one line
    fprintf(stderr, "[log] %s\n", b);
    klog_add(b);
}
long plat_klog(uint64_t *pos, char *buf, size_t cap) {
    uint64_t head = g_klog_head, p = *pos, oldest = head > sizeof(g_klog) ? head - sizeof(g_klog) : 0;
    if (p > head) p = head;
    if (p < oldest) { p = oldest; while (p < head && g_klog[p % sizeof(g_klog)] != '\n') p++; if (p < head) p++; }
    size_t n = (size_t)(head - p), whole = 0;
    if (n > cap) n = cap;
    for (size_t i = 0; i < n; i++) { buf[i] = g_klog[(p + i) % sizeof(g_klog)]; if (buf[i] == '\n') whole = i + 1; }
    *pos = p + whole;
    return (long)whole;
}
void plat_stats(plat_stats_t *s) {
    memset(s, 0, sizeof(*s));
    uint64_t t = plat_ms() / 10;
    s->ticks = t; s->idle_ticks = t - t / 7;
    s->net_rx_bytes = t * 1500; s->net_tx_bytes = t * 900; s->net_rx_packets = t * 2; s->net_tx_packets = t;
    s->disk_read_sectors = t * 3; s->disk_write_sectors = t; s->disk_reads = t / 2; s->disk_writes = t / 4;
    s->mem_total = 1024ull << 20; s->mem_free = 900ull << 20; s->heap_used = 3u << 20; s->heap_total = 16u << 20;
    s->vol_total = plat_disk_total(); s->vol_free = plat_disk_free();
    s->procs = 4; s->tasks = 9; s->tcp_conns = 2; s->tcp_listen = 2;
    s->cores = 2;
    s->core_all[0] = s->core_all[1] = t * 1000;                 // v5.6 Phase 5: core 0 a sixth busy, core 1 a third
    s->core_busy[0] = t * 1000 / 6; s->core_busy[1] = t * 1000 / 3;
    s->mem_cache = 100ull << 20; s->mem_programs = 20ull << 20;     // v5.6 Phase 6 (the cache is part of mem_free)
    s->swap_total = 256ull << 20; s->swap_used = 3ull << 20;
    s->ip = 0x7F000001; s->mask = 0xFF000000; s->addr_source = 1; s->link_up = 1; s->edition = 1;
    s->vol_on_disk = getenv("SMOL_RAMDISK") ? 0 : 1;     // v5.5: SMOL_RAMDISK=1 stands for a VM without an IDE disk
    s->boot_unix = (uint64_t)time(0) - t / 100;
    snprintf(s->cpu, sizeof(s->cpu), "Host test CPU");
}
// SYS_ACCOUNT on the host accounts (same checks as the kernel)
static int host_is_admin(void) {
    if (g_cur_uid == PLAT_UID_SYSTEM) return 1;
    int k = (int)g_cur_uid - 1000;
    return k >= 0 && k < g_nacct && g_acct[k].admin;
}
static int host_name_ok(const char *n) {
    size_t l = strlen(n);
    if (l < 1 || l > 20) return 0;
    for (size_t i = 0; i < l; i++) { char c = n[i]; if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) return 0; }
    return n[0] != '.' && n[0] != '-';
}
static int host_admins(void) { int n = 0; for (int i = 0; i < g_nacct; i++) n += g_acct[i].admin; return n; }
long plat_account(int op, const char *a, const char *b, const char *c, long n) {
    load_accounts();
    int i = a && op != 7 ? acct_find(a) : -1;
    switch (op) {
    case 0:                                           // SETUP
        if (g_cur_uid != PLAT_UID_SYSTEM) return -3;
        if (g_nacct > 0) return -5;
        if (!host_name_ok(a) || !b || !b[0] || !c || !c[0] || strlen(c) > 15) return -4;
        memset(&g_acct[0], 0, sizeof(g_acct[0]));
        snprintf(g_acct[0].name, sizeof(g_acct[0].name), "%s", a);
        snprintf(g_acct[0].pw, sizeof(g_acct[0].pw), "%s", b);
        g_acct[0].admin = 1; g_nacct = 1;
        snprintf(g_computer, sizeof(g_computer), "%s", c);
        return 1000;
    case 1:                                           // ADD
        if (!host_is_admin()) return -3;
        if (!host_name_ok(a) || !b) return -4;
        if (i >= 0) return -5;
        if (g_nacct >= 16) return -8;
        memset(&g_acct[g_nacct], 0, sizeof(g_acct[0]));
        snprintf(g_acct[g_nacct].name, sizeof(g_acct[0].name), "%s", a);
        snprintf(g_acct[g_nacct].pw, sizeof(g_acct[0].pw), "%s", b);
        g_acct[g_nacct].admin = n == 1;
        return 1000 + g_nacct++;
    case 2:                                           // REMOVE (the host keeps uids by shifting: fine for tests)
        if (!host_is_admin()) return -3;
        if (i < 0) return -9;
        if (1000u + (uint32_t)i == g_cur_uid) return -10;
        if (g_acct[i].admin && host_admins() <= 1) return -6;
        for (int k = i; k < g_nacct - 1; k++) g_acct[k] = g_acct[k + 1];
        g_nacct--;
        return 0;
    case 3:                                           // TYPE
        if (!host_is_admin()) return -3;
        if (i < 0) return -9;
        if (!n && g_acct[i].admin && host_admins() <= 1) return -6;
        g_acct[i].admin = n == 1;
        return 0;
    case 4:                                           // PASSWORD
        if (i < 0) return -9;
        if (1000u + (uint32_t)i != g_cur_uid && !host_is_admin()) return -3;
        if (1000u + (uint32_t)i == g_cur_uid && g_acct[i].pw[0] && strcmp(b ? b : "", g_acct[i].pw)) return -1;
        snprintf(g_acct[i].pw, sizeof(g_acct[i].pw), "%s", c ? c : "");
        return 0;
    case 5:                                           // SHAREPW
        if (i < 0) return -9;
        if (1000u + (uint32_t)i != g_cur_uid && !host_is_admin()) return -3;
        if (b && b[0] && strlen(b) < 8) return -4;
        snprintf(g_acct[i].share, sizeof(g_acct[i].share), "%s", b ? b : "");
        return 0;
    case 6: return host_is_admin() ? 0 : -3;          // WWW
    case 7: {                                         // AT
        if (n < 0 || n >= g_nacct) return 1;
        smol_host_userinfo_t *u = (smol_host_userinfo_t *)(void *)a;
        memset(u, 0, sizeof(*u));
        u->uid = 1000u + (uint32_t)n; u->admin = g_acct[n].admin; u->has_password = g_acct[n].pw[0] != 0;
        u->has_share_password = g_acct[n].share[0] != 0;
        snprintf(u->name, sizeof(u->name), "%s", g_acct[n].name);
        return 0;
    }
    case 8: return g_nacct == 0 ? 1 : 0;              // STATE
    case 9:                                           // HOSTNAME
        if (!host_is_admin()) return -3;
        if (!a || !a[0] || strlen(a) > 15) return -4;
        snprintf(g_computer, sizeof(g_computer), "%s", a);
        return 0;
    }
    return -22;
}
int plat_user_at(int i, plat_user_t *u) {
    smol_host_userinfo_t k;
    memset(&k, 0, sizeof(k));
    long r = plat_account(7, (const char *)(void *)&k, 0, 0, i);
    if (r != 0) return r > 0 ? 1 : (int)r;
    memset(u, 0, sizeof(*u));
    u->uid = k.uid; u->admin = k.admin; u->has_password = k.has_password; u->has_share_password = k.has_share_password;
    snprintf(u->name, sizeof(u->name), "%s", k.name);
    snprintf(u->home, sizeof(u->home), "/Users/%s", u->name);
    return 0;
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
void plat_vol_space(const char *path, uint64_t *total, uint64_t *free) { (void)path; *total = plat_disk_total(); *free = plat_disk_free(); }

// OpenBSD freezero() for the vendored cipher-chachapoly.c (SmolOS: user/libc/random.c)
void explicit_bzero(void *p, size_t n);
void freezero(void *p, size_t n) { if (p) { explicit_bzero(p, n); free(p); } }
void arc4random_buf(void *buf, size_t n) { plat_random(buf, n); }
uint32_t arc4random(void) { uint32_t v; plat_random(&v, sizeof(v)); return v; }
