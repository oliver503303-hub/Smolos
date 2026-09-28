// SmolOS - system call dispatcher (INT 0x80).
//
// Calling convention (include/smolos/abi.h):
//   RAX = syscall number
//   RDI = arg0   RSI = arg1   RDX = arg2   R10 = arg3   R8 = arg4
//   return value goes back in RAX (negative = error)
//
// The IDT vector 0x80 is a trap gate with DPL=3 so user mode can int
// 0x80 and handlers run with IRQs enabled. The shared isr_common stub
// saves all GP regs into the frame we receive here; we patch the saved
// RAX to deliver the return value back to userspace.
//
// v4.0: every pointer a process hands us is checked against its own
// page tables (proc_user_range_ok) before the kernel touches it. The
// kernel runs identity-mapped below 1 GiB and user memory sits in
// [1 GiB, 3 GiB), so after the check a plain dereference is safe while
// the process's CR3 is loaded (which it is: we are on its task).

#include "kernel.h"
#include "io.h"
#include "smolos/abi.h"
#include "vfs.h"
#include "socket.h"
#include "tcp.h"
#include "net.h"
#include "cmdshell.h"
#include "users.h"

#ifdef PIHOLE_BUILD
// The headless flavour runs no user programs: INT 0x80 only knows how
// to end the calling task. Everything else is "not supported".
void syscall_dispatch(isr_frame_t *f) {
    if (f->rax == SYS_EXIT) task_exit();
    kprintf("[syscall] nr=%lu not available in the Pi-hole build\n", f->rax);
    f->rax = (uint64_t)-1;
}
void syscall_init(void) { kprintf("[syscall] INT 0x80 ready (headless: exit only)\n"); }
#else
#include "wm.h"

extern void shell_print(const char *s);

// The process behind the current call (0 for a kernel task). It is
// looked up from the current task every time rather than cached in a
// static: a syscall can block (event wait, wait, sleep) or be preempted,
// and another task's syscall would overwrite a cached pointer under it
// (v4.2: a brk from a fresh process returned -1 that way and the
// program wrote through the -1 it got back).
#define g_p (proc_current())

#ifdef SERVER_BUILD
// v5.6 Phase 6: a buffer the kernel will read (uok_in) or write (uok_out):
// every page present (made so if it was not yet: a page on first use, or
// one back from the swap file), writable for out, and pinned until the
// call ends so the pager leaves it alone (srv_mm.c). Before any lock.
#include "mm.h"
static int uok_in(const void *p, uint64_t n) {
    return g_p && proc_user_prepare(g_p, (uint64_t)(uintptr_t)p, n, 0);
}
static int uok_out(const void *p, uint64_t n) {
    return g_p && proc_user_prepare(g_p, (uint64_t)(uintptr_t)p, n, 1);
}
// A NUL-terminated string of at most `max` bytes: each page made ready
// before its bytes are read.
static int ustr_ok(const char *s, uint64_t max) {
    if (!s || !g_p) return 0;
    uint64_t pg = ~0ULL;
    for (uint64_t i = 0; i < max; i++) {
        uint64_t a = (uint64_t)(uintptr_t)s + i;
        if ((a & ~0xFFFULL) != pg) {
            pg = a & ~0xFFFULL;
            if (!proc_user_prepare(g_p, a, 1, 0)) return 0;
        }
        if (s[i] == 0) return 1;
    }
    return 0;
}
#else
static int uok_in(const void *p, uint64_t n) {
    if (!g_p) return 0;
    return proc_user_range_ok(g_p, (uint64_t)(uintptr_t)p, n);
}
#define uok_out uok_in
// A NUL-terminated string of at most `max` bytes, fully mapped.
static int ustr_ok(const char *s, uint64_t max) {
    if (!s || !g_p) return 0;
    for (uint64_t i = 0; i < max; i++) {
        if (!proc_user_range_ok(g_p, (uint64_t)(uintptr_t)s + i, 1)) return 0;
        if (s[i] == 0) return 1;
    }
    return 0;
}
#endif

void klog_prog(int pid, const char *tag, const char *s, uint64_t n);   // klog.c
void serial_port_putc(char c);                                       // serial.c
void serial_port_write(const char *s, int n);                        // serial.c (Server build)

static int64_t sys_write(int fd, const char *buf, uint64_t n) {
    (void)fd;
    if (n > 4096) n = 4096;
    if (!uok_in(buf, n)) return -1;
    // v5.5: control characters but tab and newline show as '?' (in the log
    // and on the port), and a program an account started is named in front
    // of its lines in the log (klog_prog): it cannot write lines that look
    // like the kernel's or a service's, such as "[auth] ... accepted"
    const char *tag = proc_uid(g_p) == ACC_UID_SYSTEM ? 0 : proc_name(g_p);
    char k[256];
    for (uint64_t off = 0; off < n; ) {
        uint64_t m = n - off > sizeof(k) ? sizeof(k) : n - off;
        for (uint64_t i = 0; i < m; i++) {
            char c = buf[off + i];
            k[i] = ((unsigned char)c < 0x20 && c != '\n' && c != '\t' && c != '\r') || c == 0x7F ? '?' : c;
        }
        klog_prog(proc_pid(g_p), tag, k, m);
#ifdef SERVER_BUILD
        serial_port_write(k, (int)m);            // v5.6 Phase 7: in one piece (serial.c)
#else
        for (uint64_t i = 0; i < m; i++) if (k[i] != '\r') serial_port_putc(k[i]);
#endif
        off += m;
    }
    return (int64_t)n;
}

static int64_t sys_read(int fd, char *buf, uint64_t n) {
    (void)fd;
    if (n == 0 || !uok_out(buf, 1)) return -1;
    buf[0] = kbd_getc();
    return 1;
}

// The v4.0 flat-file calls (Notepad, Paint, WordPad, ...). v5.4: a bare
// name is in the program's working folder (the user's Documents for a
// program started from the desktop), not always in C:\.
static int legacy_path(const char *name, char *canon) {
    if (!ustr_ok(name, SMOL_PATH_MAX)) return -1;
    return vfs_normalize(proc_cwd(g_p), name, canon, VFS_PATH_MAX) < 0 ? -1 : 0;
}
static int64_t sys_fsread(const char *name, char *buf, uint64_t cap) {
    char canon[VFS_PATH_MAX];
    if (legacy_path(name, canon) < 0 || !uok_out(buf, cap)) return -1;
    return fs_read(canon, buf, (uint32_t)cap);
}

static int64_t sys_fswrite(const char *name, const char *buf, uint64_t n) {
    char canon[VFS_PATH_MAX];
    if (legacy_path(name, canon) < 0 || !uok_in(buf, n)) return -1;
    return fs_write(canon, buf, (uint32_t)n);
}

static int64_t sys_fslist(char *buf, uint64_t cap) {
    if (!uok_out(buf, cap) || cap == 0) return -1;
    uint64_t off = 0;
    vfs_dirent_t d;
    for (uint32_t i = 0; i < FS_MAX_FILES; i++) {
        if (vfs_readdir(proc_cwd(g_p), i, &d) != 0) break;
        for (int j = 0; d.name[j] && off + 1 < cap; j++) buf[off++] = d.name[j];
        if (off + 1 < cap) buf[off++] = '\n';
    }
    buf[off < cap ? off : cap - 1] = 0;
    return (int64_t)off;
}

static int64_t sys_fsunlink(const char *name) {
    char canon[VFS_PATH_MAX];
    if (legacy_path(name, canon) < 0) return -1;
    return fs_unlink(canon);
}

static int64_t sys_fsstat(const char *name, smol_stat_t *st) {
    char canon[VFS_PATH_MAX]; vfs_stat_t vs;
    if (legacy_path(name, canon) < 0 || !uok_out(st, sizeof(*st))) return -1;
    if (vfs_stat(canon, &vs) < 0) return -1;
    st->size = (uint32_t)vs.size;
    st->readonly = vs.readonly;
    st->mtime = vs.mtime;
    st->is_dir = vs.is_dir;
    return 0;
}

static int64_t sys_puts_gfx(const char *s) {
    if (!ustr_ok(s, 256)) return -1;
    shell_print(s);
    return 0;
}

static int64_t sys_disk_info(uint32_t *out) {
    if (!uok_out(out, 4 * sizeof(uint32_t))) return -1;
    out[0] = sysdisk_present();
    out[1] = sysdisk_total_sectors();
    out[2] = (uint32_t)((vfs_total_bytes() - vfs_free_bytes()) >> 10);   // KiB used
    out[3] = (uint32_t)(vfs_total_bytes() >> 10);                        // KiB total
    return 0;
}

static int64_t sys_rtc_read(smol_rtc_t *out) {
    if (!uok_out(out, sizeof(*out))) return -1;
    rtc_time_t t; rtc_read(&t);
    out->year = t.year; out->month = t.month; out->day = t.day;
    out->hour = t.hour; out->minute = t.minute; out->second = t.second;
    // Zeller-ish weekday, 0 = Sunday.
    int y = t.year, m = t.month, d = t.day;
    if (m < 3) { m += 12; y--; }
    out->weekday = (d + 13 * (m + 1) / 5 + y + y / 4 - y / 100 + y / 400 + 6) % 7;
    return 0;
}

static int64_t sys_sysinfo(smol_sysinfo_t *out) {
    if (!uok_out(out, sizeof(*out))) return -1;
    memset(out, 0, sizeof(*out));
    out->uptime_ticks = pit_ticks();
    out->mem_total_frames = pmm_total_frames();
    out->mem_free_frames = mem_available_frames();      // v5.6 Phase 6: the disk cache counts as free
    out->heap_used = kheap_used_bytes();
    out->heap_total = kheap_total_bytes();
    out->screen_w = (int32_t)gfx_w(); out->screen_h = (int32_t)gfx_h();
    out->pid = proc_pid(g_p); out->ppid = proc_ppid(g_p);
    return 0;
}

// ---- processes ----
static int64_t sys_spawn(const char *exe, const char *arg) {
    if (!ustr_ok(exe, 32)) return -1;
    if (arg && !ustr_ok(arg, 256)) return -1;
    char e[32], a[256];
    strncpy(e, exe, sizeof(e) - 1); e[sizeof(e) - 1] = 0;
    if (arg) { strncpy(a, arg, sizeof(a) - 1); a[sizeof(a) - 1] = 0; }
    return proc_spawn(e, arg ? a : 0, proc_pid(g_p));
}

static int64_t sys_wait(int pid, int *status) {
    if (status && !uok_out(status, sizeof(int))) return -1;
    int st = 0;
    int r = proc_wait(g_p, pid, &st);
    if (r > 0 && status) *status = st;
    return r;
}

// ---- windows ----
static int64_t sys_win_create(smol_win_desc_t *d) {
    if (!uok_out(d, sizeof(*d))) return -1;
    smol_win_desc_t k = *d;              // work on a kernel copy, then publish
    k.title[sizeof(k.title) - 1] = 0;
    if (k.w < 60) k.w = 60;
    if (k.h < 40) k.h = 40;
    if (k.w > 4096 || k.h > 4096) return -1;
    int id = proc_win_create(g_p, &k);
    if (id < 0) return -1;
    *d = k;
    return id;
}

static int64_t sys_win_title(int id, const char *title) {
    if (!ustr_ok(title, WM_TITLE_LEN)) return -1;
    return proc_win_title(g_p, id, title);
}

static int64_t sys_event_wait(smol_event_t *ev, int block) {
    if (!uok_out(ev, sizeof(*ev))) return -1;
    smol_event_t k;
    int r = proc_event_wait(g_p, &k, block);
    if (r < 0) proc_exit(-9);            // killed while waiting
    if (r == 1) *ev = k;
    return r;
}

static int64_t sys_msgbox(const char *title, const char *body) {
    if (!ustr_ok(title, 64) || !ustr_ok(body, 512)) return -1;
    char t[64], b[512];
    strncpy(t, title, 63); t[63] = 0;
    strncpy(b, body, 511); b[511] = 0;
    return proc_msgbox(t, b);
}

static int64_t sys_prompt(const char *title, const char *label, const char *initial, int token) {
    if (!ustr_ok(title, 64) || !ustr_ok(label, 64) || (initial && !ustr_ok(initial, 64))) return -1;
    char t[64], l[64], in[64];
    strncpy(t, title, 63); t[63] = 0;
    strncpy(l, label, 63); l[63] = 0;
    if (initial) { strncpy(in, initial, 63); in[63] = 0; } else in[0] = 0;
    return proc_prompt(g_p, t, l, in, token);
}

// ---- v5.0: real files ----------------------------------------------
static int upath(const char *path, char *canon) {
    if (!ustr_ok(path, SMOL_PATH_MAX)) return -VFS_EINVAL;
    return vfs_normalize(proc_cwd(g_p), path, canon, VFS_PATH_MAX);
}
static int64_t sys_open2(const char *path, int flags) {
    char canon[VFS_PATH_MAX];
    int r = upath(path, canon);
    if (r < 0) return r;
    int h = vfs_open(canon, flags);
    if (h < 0) return h;
    int fd = proc_fd_alloc(g_p, h);
    if (fd < 0) { vfs_close(h); return -VFS_EMFILE; }
    return fd;
}
static int64_t sys_close(int fd) {
    int h = proc_fd_handle(g_p, fd);
    if (h < 0) return -VFS_EBADF;
    if (h >= SOCK_FD_BASE) {
        // v5.6: the fd and its socket go together (interrupts off: a kill
        // lands only at an interrupt or a switch, so none falls between)
        uint64_t fl = irq_save_cli();
        proc_fd_free(g_p, fd);
        int r = sock_close(h - SOCK_FD_BASE);
        irq_restore(fl);
        return r;
    }
    proc_fd_free(g_p, fd);
    return vfs_close(h);
}
static int64_t sys_pread(int fd, void *buf, uint64_t n) {
    int h = proc_fd_handle(g_p, fd);
    if (h < 0) return -VFS_EBADF;
    if (n > 0 && !uok_out(buf, n)) return -VFS_EINVAL;
    if (h >= SOCK_FD_BASE) return sock_recv(h - SOCK_FD_BASE, buf, (uint32_t)(n > 0x7FFFFFFF ? 0x7FFFFFFF : n), 1);
    return vfs_read(h, buf, n);
}
static int64_t sys_pwrite(int fd, const void *buf, uint64_t n) {
    if (fd == 1 || fd == 2) return sys_write(fd, (const char *)buf, n);
    int h = proc_fd_handle(g_p, fd);
    if (h < 0) return -VFS_EBADF;
    if (n > 0 && !uok_in(buf, n)) return -VFS_EINVAL;
    if (h >= SOCK_FD_BASE) return sock_send(h - SOCK_FD_BASE, buf, (uint32_t)(n > 0x7FFFFFFF ? 0x7FFFFFFF : n), 1);
    return vfs_write(h, buf, n);
}

// ---- v5.0: sockets ----
static int sockfd(int fd) {
    int h = proc_fd_handle(g_p, fd);
    return h >= SOCK_FD_BASE ? h - SOCK_FD_BASE : -1;
}
// v5.6: socket() and accept() give the new socket its fd in the same
// interrupts-off section that made it (a kill lands only at an interrupt
// or a switch): a program ended in between left a socket nobody could
// close (accept: with its connection). accept's wait turns interrupts on,
// before it takes a connection.
static int64_t sys_socket(int type) {
    uint64_t fl = irq_save_cli();
    int s = sock_create(type);
    int fd = s < 0 ? s : proc_fd_alloc(g_p, SOCK_FD_BASE + s);
    if (s >= 0 && fd < 0) { sock_close(s); fd = -VFS_EMFILE; }
    irq_restore(fl);
    return fd;
}
static int64_t sys_accept(int fd, smol_sockaddr_t *peer, int flags) {
    int s = sockfd(fd);
    if (s < 0) return -VFS_EBADF;
    if (peer && !uok_out(peer, sizeof(*peer))) return -VFS_EINVAL;
    sock_addr_t a;
    uint64_t fl = irq_save_cli();
    int ns = sock_accept(s, &a, !(flags & SMOL_MSG_DONTWAIT));
    int nfd = ns < 0 ? ns : proc_fd_alloc(g_p, SOCK_FD_BASE + ns);
    if (ns >= 0 && nfd < 0) { sock_close(ns); nfd = -VFS_EMFILE; }
    irq_restore(fl);
    if (nfd >= 0 && peer) { peer->ip = a.ip; peer->port = a.port; peer->pad = 0; }
    return nfd;
}
static int64_t sys_sendto(int fd, const void *buf, uint64_t n, const smol_sockaddr_t *to) {
    int s = sockfd(fd);
    if (s < 0) return -VFS_EBADF;
    if (!uok_in(buf, n) || !uok_in(to, sizeof(*to))) return -VFS_EINVAL;
    return sock_sendto(s, buf, (uint32_t)n, to->ip, to->port);
}
static int64_t sys_recvfrom(int fd, void *buf, uint64_t n, smol_sockaddr_t *from, int flags) {
    int s = sockfd(fd);
    if (s < 0) return -VFS_EBADF;
    if (!uok_out(buf, n) || (from && !uok_out(from, sizeof(*from)))) return -VFS_EINVAL;
    sock_addr_t a;
    int r = sock_recvfrom(s, buf, (uint32_t)n, &a, !(flags & SMOL_MSG_DONTWAIT));
    if (r >= 0 && from) { from->ip = a.ip; from->port = a.port; from->pad = 0; }
    return r;
}
static int64_t sys_resolve(const char *host, uint32_t *ip) {
    if (!ustr_ok(host, 128) || !uok_out(ip, sizeof(*ip))) return -VFS_EINVAL;
    char h[128]; strncpy(h, host, sizeof(h) - 1); h[sizeof(h) - 1] = 0;
    uint64_t deadline = pit_ticks() + 500;
    for (;;) {
        uint32_t out = 0;
        int r = net_resolve(h, &out);
        if (r == 1) { *ip = out; return 0; }
        if (r == -1) return -2;                 // ENOENT: no such host
        if (pit_ticks() > deadline) return -TCP_ETIMEDOUT;
        task_sleep_ms(50);
    }
}
static int64_t sys_netinfo(smol_netinfo_t *ni) {
    if (!uok_out(ni, sizeof(*ni))) return -VFS_EINVAL;
    memset(ni, 0, sizeof(*ni));
    ni->present = net_present(); ni->link_up = net_present() ? net_link_up() : 0;
    ni->ip = net_local_ip(); ni->mask = net_subnet(); ni->gateway = net_gateway_ip(); ni->dns = net_dns_ip();
    memcpy(ni->mac, net_mac(), 6);
    return 0;
}
static int64_t sys_lseek(int fd, int64_t off, int whence) {
    int h = proc_fd_handle(g_p, fd);
    if (h < 0) return -VFS_EBADF;
    return vfs_lseek(h, off, whence);
}
static void stat_out(smol_stat_t *st, const vfs_stat_t *vs) {
    st->size = vs->size > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)vs->size;
    st->mtime = vs->mtime; st->readonly = vs->readonly; st->is_dir = vs->is_dir;
}
static int64_t sys_stat(const char *path, smol_stat_t *st) {
    char canon[VFS_PATH_MAX]; vfs_stat_t vs;
    int r = upath(path, canon);
    if (r < 0) return r;
    if (!uok_out(st, sizeof(*st))) return -VFS_EINVAL;
    r = vfs_stat(canon, &vs);
    if (r < 0) return r;
    stat_out(st, &vs);
    return 0;
}
static int64_t sys_fstat(int fd, smol_stat_t *st) {
    int h = proc_fd_handle(g_p, fd);
    if (h < 0) return -VFS_EBADF;
    if (!uok_out(st, sizeof(*st))) return -VFS_EINVAL;
    vfs_stat_t vs;
    int r = vfs_fstat(h, &vs);
    if (r < 0) return r;
    stat_out(st, &vs);
    return 0;
}
static int64_t sys_path1(int what, const char *path) {
    char canon[VFS_PATH_MAX];
    int r = upath(path, canon);
    if (r < 0) return r;
    switch (what) {
        case SYS_MKDIR:  return vfs_mkdir(canon);
        case SYS_RMDIR:  return vfs_rmdir(canon);
        case SYS_UNLINK: return vfs_unlink(canon);
        case SYS_CHDIR: {
            vfs_stat_t vs;
            r = vfs_stat(canon, &vs);
            if (r < 0) return r;
            if (!vs.is_dir) return -VFS_ENOTDIR;
            proc_set_cwd(g_p, canon);
            return 0;
        }
    }
    return -VFS_EINVAL;
}
static int64_t sys_rename(const char *a, const char *b) {
    char ca[VFS_PATH_MAX], cb[VFS_PATH_MAX];
    int r = upath(a, ca); if (r < 0) return r;
    r = upath(b, cb); if (r < 0) return r;
    return vfs_rename(ca, cb);
}
static int64_t sys_readdir(const char *path, uint32_t index, smol_dirent_t *d) {
    char canon[VFS_PATH_MAX]; vfs_dirent_t vd;
    int r = upath(path, canon);
    if (r < 0) return r;
    if (!uok_out(d, sizeof(*d))) return -VFS_EINVAL;
    r = vfs_readdir(canon, index, &vd);
    if (r != 0) return r;
    memset(d, 0, sizeof(*d));
    strncpy(d->name, vd.name, 255);
    d->size_lo = (uint32_t)vd.size; d->size_hi = (uint32_t)(vd.size >> 32);
    d->mtime = vd.mtime; d->is_dir = vd.is_dir;
    return 0;
}
static int64_t sys_getcwd(char *buf, uint64_t cap) {
    if (cap == 0 || !uok_out(buf, cap)) return -VFS_EINVAL;
    char disp[VFS_PATH_MAX + 4];
    vfs_display(proc_cwd(g_p), disp, sizeof(disp));
    uint64_t n = strlen(disp);
    if (n + 1 > cap) return -VFS_ENAMETOOLONG;
    memcpy(buf, disp, n + 1);
    return (int64_t)n;
}
static int64_t sys_ftruncate(int fd, uint64_t size) {
    int h = proc_fd_handle(g_p, fd);
    if (h < 0) return -VFS_EBADF;
    return vfs_ftruncate(h, size);
}

// ---- v5.1: network daemons ----
static int64_t sys_getrandom(void *buf, uint64_t n) {
    if (n > 4096) n = 4096;
    if (n == 0) return 0;
    if (!uok_out(buf, n)) return -VFS_EINVAL;
    rand_bytes(buf, n);
    return (int64_t)n;
}

// Poll sockets for readiness. The kernel TCP has no per-socket wait
// queues, so this re-checks every 10 ms; it holds no lock while it waits
// (the call is interruptible for proc_kill).
static int64_t sys_poll(smol_pollfd_t *ufds, uint64_t n, int64_t timeout_ms) {
    if (n > SMOL_POLL_MAX) return -VFS_EINVAL;
    if (n && !uok_out(ufds, n * sizeof(smol_pollfd_t))) return -VFS_EINVAL;
    uint64_t deadline = timeout_ms < 0 ? ~0ULL : pit_ticks() + (uint64_t)(timeout_ms + 9) / 10;
    for (;;) {
        int ready = 0;
        for (uint64_t i = 0; i < n; i++) {
            int s = sockfd(ufds[i].fd), m;
            m = s < 0 ? (ufds[i].fd < 0 ? 0 : SMOL_POLLHUP) : sock_poll(s);
            int16_t rev = (int16_t)(m & (ufds[i].events | SMOL_POLLHUP));
            ufds[i].revents = rev;
            if (rev) ready++;
        }
        if (ready || timeout_ms == 0 || pit_ticks() >= deadline) return ready;
        task_sleep_ms(10);
    }
}

// Network logins (SSH) check an account's password. The check itself
// costs one PBKDF2 run (tens of milliseconds); the daemons add their own
// per-connection delays and per-address penalties without blocking their
// other clients, so the call does not sleep. v5.4: only the network
// services (SYSTEM programs) may ask; an ordinary program could otherwise
// guess passwords as fast as PBKDF2 runs. Returns the account's uid.
static int64_t sys_auth(const char *user, const char *pw) {
    if (proc_uid(g_p) != ACC_UID_SYSTEM) return -VFS_EACCES;
    if (!ustr_ok(user, 64) || !ustr_ok(pw, 128)) return -1;
    char u[64], p[128];
    strncpy(u, user, sizeof(u) - 1); u[sizeof(u) - 1] = 0;
    strncpy(p, pw, sizeof(p) - 1); p[sizeof(p) - 1] = 0;
    int r = users_login_network(u, p);
    explicit_bzero(p, sizeof(p));
    // v5.5: the name as it came from the network, for the log: a line break
    // in it must not start a log line of its own (a forged event)
    char shown[64];
    int k = 0;
    for (const char *q = u; *q && k < (int)sizeof(shown) - 1; q++) shown[k++] = ((unsigned char)*q < 0x20 || *q == 0x7F) ? '?' : *q;
    shown[k] = 0;
    if (r > 0) { kprintf("[auth] %s: network login for '%s' accepted\n", proc_name(g_p), shown); return r; }
    if (r == USERS_ENOPASS) { kprintf("[auth] %s: network login refused: the account '%s' has no password\n", proc_name(g_p), shown); return -2; }
    kprintf("[auth] %s: wrong user name or password ('%s')\n", proc_name(g_p), shown);
    return -1;
}

// v5.4: a network service (a SYSTEM program serving several logged-in
// users at once) acts as one of them while it works for them. Only a
// program that is itself SYSTEM may switch, and only to SYSTEM, nobody
// or an account that exists.
static int64_t sys_setuser(uint32_t uid) {
    if (proc_uid(g_p) != ACC_UID_SYSTEM) return -VFS_EACCES;
    user_info_t u;
    if (uid != ACC_UID_SYSTEM && uid != ACC_UID_NOBODY && users_get(uid, &u) < 0) return -VFS_EINVAL;
    uint32_t old = cred_current();
    task_set_uid(task_current(), uid);
    return (int64_t)old;
}
static int64_t sys_userinfo(const char *name, int32_t uid, smol_userinfo_t *out) {
    if (!uok_out(out, sizeof(*out)) || (name && !ustr_ok(name, 64))) return -VFS_EINVAL;
    uint32_t id = name ? users_find(name) : uid < 0 ? cred_current() : (uint32_t)uid;
    user_info_t u;
    smol_userinfo_t k;
    memset(&k, 0, sizeof(k));
    if (id == 0 || users_get(id, &u) < 0) return -VFS_ENOENT;
    k.uid = u.uid; k.admin = u.admin; k.has_password = u.has_password; k.has_share_password = u.has_share_password;
    strncpy(k.name, u.name, sizeof(k.name) - 1);
    ksnprintf(k.home, sizeof(k.home), "C:\\Users\\%s", u.name);
    *out = k;
    return 0;
}
static int64_t sys_sharehash(const char *name, uint8_t *hash) {
    if (proc_uid(g_p) != ACC_UID_SYSTEM) return -VFS_EACCES;
    if (!ustr_ok(name, 64) || !uok_out(hash, 16)) return -VFS_EINVAL;
    uint8_t h[16]; uint32_t uid = 0;
    if (users_share_hash(name, h, &uid) < 0) return -1;
    memcpy(hash, h, 16);
    explicit_bzero(h, sizeof(h));
    return (int64_t)uid;
}
// v5.4: would the rules let the caller (as the user it acts as) do this?
// The file sharing server asks before it promises a delete that happens
// only when the file is closed.
#ifdef SERVER_BUILD
// v5.7: the size and free space of the volume a path is on (C:, or one of
// the disks under C:\Volumes): an upload's room is checked where it goes
static int64_t sys_vol_space(const char *path, uint64_t *out) {
    char canon[VFS_PATH_MAX];
    if (!uok_out(out, 2 * sizeof(uint64_t)) || upath(path, canon) < 0) return -1;
    extern int vfs_space_at(const char *canon, uint64_t *total, uint64_t *free);
    uint64_t t, f;
    if (vfs_space_at(canon, &t, &f) < 0) return -1;
    out[0] = t; out[1] = f;
    return 0;
}
#endif
static int64_t sys_access(const char *path, int op) {
    char canon[VFS_PATH_MAX];
    int r = upath(path, canon);
    if (r < 0) return r;
    if (op != ACC_READ && op != ACC_LOOK && op != ACC_WRITE && op != ACC_DELETE && op != ACC_RENAME) return -VFS_EINVAL;
    return users_acc_check(cred_current(), canon, op) == 0 ? 0 : -VFS_EACCES;
}
// v5.4: turning the computer off from a program (or the Terminal) is for
// Administrators; the Start menu's Turn Off is at the console.
static int64_t sys_power(int reboot) {
    if (!users_caller_is_admin()) return -VFS_EACCES;
    if (reboot) power_reboot();
    power_off();
}
// v5.4: ports below 1024 (the ones the services use) are for SYSTEM and
// Administrators, so a program cannot pretend to be the SSH server.
static int64_t sys_bind(int fd, uint32_t port) {
    int s = sockfd(fd);
    if (s < 0) return -VFS_EBADF;
    if (port > 65535) return -VFS_EINVAL;             // checked before the cast: 65616 must not become 80
    if (port < 1024 && !users_caller_is_admin()) return -VFS_EACCES;
    // v5.5: the kernel's mDNS responder (mdns.c): a program holding it
    // while .local answers are off would keep them off and get the questions
    if (port == 5353) return -VFS_EACCES;
    return sock_bind(s, (uint16_t)port);
}

typedef struct { char *out; uint64_t cap, len; int trunc; } shell_cap_t;
static void shell_line(cmd_ctx_t *c, const char *text) {
    shell_cap_t *sc = (shell_cap_t *)c->user;
    uint64_t n = strlen(text);
    if (sc->len + n + 1 > sc->cap) { sc->trunc = 1; return; }
    memcpy(sc->out + sc->len, text, n);
    sc->out[sc->len + n] = '\n';
    sc->len += n + 1;
}
static int64_t sys_shell(const char *line, char *out, uint64_t cap, char *cwd) {
    if (cap > 65536) cap = 65536;
    if (!ustr_ok(line, 512) || cap < 64 || !uok_out(out, cap) || !uok_out(cwd, SMOL_PATH_MAX)) return -VFS_EINVAL;
    cmd_ctx_t *c = (cmd_ctx_t *)kzalloc(sizeof(*c));
    char *l = (char *)kmalloc(512);
    if (!c || !l) { kfree(c); kfree(l); return -VFS_ENOMEM; }
    shell_cap_t sc = { out, cap, 0, 0 };
    char cw[SMOL_PATH_MAX];
    memcpy(cw, cwd, SMOL_PATH_MAX); cw[SMOL_PATH_MAX - 1] = 0;
    vfs_stat_t st;
    if (vfs_normalize("/", cw, c->cwd, sizeof(c->cwd)) < 0 || vfs_stat(c->cwd, &st) < 0 || !st.is_dir) strcpy(c->cwd, "/");
    strncpy(l, line, 511); l[511] = 0;
    c->line = shell_line; c->user = &sc; c->remote = 1;
    cmd_run(c, l);
    if (c->clear && sc.len + 8 <= cap) { memcpy(out + sc.len, "\x1b[2J\x1b[H", 7); sc.len += 7; }
    if (sc.trunc && sc.len + 22 <= cap) { memcpy(out + sc.len, "[output truncated]\n", 19); sc.len += 19; }
    memcpy(cwd, c->cwd, SMOL_PATH_MAX < sizeof(c->cwd) ? SMOL_PATH_MAX : sizeof(c->cwd));
    cwd[SMOL_PATH_MAX - 1] = 0;
    kfree(c); kfree(l);
    return (int64_t)sc.len;
}

static int64_t sys_identity(smol_identity_t *id) {
    if (!uok_out(id, sizeof(*id))) return -1;
    smol_identity_t k;
    memset(&k, 0, sizeof(k));
    strncpy(k.computer, setup_computer_name(), sizeof(k.computer) - 1);
    user_info_t u;                                  // v5.4: the user the caller acts as
    if (users_get(cred_current(), &u) == 0) { strncpy(k.user, u.name, sizeof(k.user) - 1); k.has_password = u.has_password; }
    k.ip = net_local_ip();
    k.entropy_ready = rand_entropy_ready();
    *id = k;
    return 0;
}

// v5.5: accounts for the web admin (and any program): each change runs
// as the user the caller acts as, with the same checks as Control Panel >
// User Accounts. SMOL_ACCT_SETUP makes the first Administrator of a new
// Server edition; only SYSTEM (the web admin itself) may, and only while
// no account exists.
static int copy_ustr(const char *u, char *k, int cap) {
    if (!u) { k[0] = 0; return 0; }
    if (!ustr_ok(u, (uint64_t)cap)) return -1;
    strncpy(k, u, (size_t)cap - 1); k[cap - 1] = 0;
    return 0;
}
static int64_t sys_account(int op, const char *ua, const char *ub, const char *uc, int64_t n) {
    char a[64], b[132], c[132];
    int64_t r;
    if (op == SMOL_ACCT_AT) {
        smol_userinfo_t *out = (smol_userinfo_t *)(uintptr_t)ua;
        if (!uok_out(out, sizeof(*out))) return -VFS_EINVAL;
        user_info_t u;
        if (n < 0 || !users_at((int)n, &u)) return 1;
        smol_userinfo_t k;
        memset(&k, 0, sizeof(k));
        k.uid = u.uid; k.admin = u.admin; k.has_password = u.has_password; k.has_share_password = u.has_share_password;
        strncpy(k.name, u.name, sizeof(k.name) - 1);
        ksnprintf(k.home, sizeof(k.home), "C:\\Users\\%s", u.name);
        *out = k;
        return 0;
    }
    if (op == SMOL_ACCT_STATE) return users_damaged() ? 2 : users_demo() ? 1 : 0;
    if (copy_ustr(ua, a, sizeof(a)) < 0 || copy_ustr(ub, b, sizeof(b)) < 0 || copy_ustr(uc, c, sizeof(c)) < 0) return -VFS_EINVAL;
    uint32_t uid = a[0] ? users_find(a) : 0;
    switch (op) {
    case SMOL_ACCT_SETUP:
        if (proc_uid(g_p) != ACC_UID_SYSTEM || cred_current() != ACC_UID_SYSTEM) { r = USERS_EDENIED; break; }
        if (!users_demo()) { r = USERS_EEXIST; break; }
        if (!setup_name_valid(c) || !b[0]) { r = USERS_EINVAL; break; }
        r = users_first_account(a, b);
        if (r > 0) {
            int e = setup_set_computer_name(c);
            if (e < 0) kprintf("[setup] WARN: the computer name '%s' was not saved: %s\n", c, users_strerror(e));
            kprintf("[setup] set up from the web: computer '%s', Administrator '%s'\n", c, a);
        }
        break;
    case SMOL_ACCT_ADD:      r = users_add(a, n == 1, b); break;
    case SMOL_ACCT_REMOVE:   r = uid ? users_remove(uid, n == 1) : USERS_ENOUSER; break;
    case SMOL_ACCT_TYPE:     r = uid ? users_set_admin(uid, n == 1) : USERS_ENOUSER; break;
    case SMOL_ACCT_PASSWORD: r = uid ? users_set_password(uid, b, c) : USERS_ENOUSER; break;
    case SMOL_ACCT_SHAREPW:  r = uid ? users_set_share_password(uid, b) : USERS_ENOUSER; break;
    case SMOL_ACCT_WWW:      r = users_set_www_editors(n == 1); break;
    case SMOL_ACCT_HOSTNAME: r = setup_set_computer_name(a); break;
    default:                 r = -VFS_EINVAL; break;
    }
    explicit_bzero(b, sizeof(b)); explicit_bzero(c, sizeof(c));
    return r;
}

static int64_t sys_stats(smol_stats_t *out) {
    if (!uok_out(out, sizeof(*out))) return -VFS_EINVAL;
    extern void sysstat_fill(smol_stats_t *s);
    smol_stats_t *k = (smol_stats_t *)kmalloc(sizeof(*k));
    if (!k) return -VFS_ENOMEM;
    sysstat_fill(k);
    *out = *k;
    kfree(k);
    return 0;
}

// v5.5: the system log names accounts and files: Administrators only.
static int64_t sys_klog(uint64_t *upos, char *out, uint64_t cap) {
    if (!users_caller_is_admin()) return -VFS_EACCES;
    if (cap > 32768) cap = 32768;
    if (!uok_out(upos, sizeof(*upos)) || !cap || !uok_out(out, cap)) return -VFS_EINVAL;
    extern int64_t klog_read(uint64_t *pos, char *out, uint64_t cap);
    char *k = (char *)kmalloc(cap);
    if (!k) return -VFS_ENOMEM;
    uint64_t pos = *upos;
    int64_t n = klog_read(&pos, k, cap);
    if (n > 0) memcpy(out, k, (size_t)n);
    kfree(k);
    *upos = pos;
    return n;
}

static int64_t sys_svc_status(const char *text) {
    if (!ustr_ok(text, 96)) return -1;
    proc_set_status(g_p, text);
    return 0;
}

// Calls that hold no kernel lock while they run or wait: a kill ends the
// process at once instead of at the end of the call (see proc_kill).
static int call_interruptible(uint64_t nr) {
    switch (nr) {
        case SYS_SLEEP: case SYS_YIELD: case SYS_READ: case SYS_GETRANDOM: case SYS_POLL:
        case SYS_SOCKET: case SYS_BIND: case SYS_LISTEN: case SYS_ACCEPT: case SYS_CONNECT:
        case SYS_SEND: case SYS_RECV: case SYS_SENDTO: case SYS_RECVFROM: case SYS_RESOLVE: case SYS_NETINFO:
            return 1;
        default:
            return 0;
    }
}

void syscall_dispatch(isr_frame_t *f) {
    int64_t ret = -1;
    uint64_t a0 = f->rdi, a1 = f->rsi, a2 = f->rdx, a3 = f->r10;
    (void)a3;
    proc_t *cur = g_p;
    proc_call_begin(cur, call_interruptible(f->rax));
    switch (f->rax) {
        case SYS_EXIT:      if (g_p) proc_exit((int)(int64_t)a0); task_exit(); break;
        case SYS_WRITE:     ret = sys_write((int)a0, (const char *)a1, a2); break;
        case SYS_READ:      ret = sys_read((int)a0, (char *)a1, a2); break;
        case SYS_GETPID:    ret = g_p ? proc_pid(g_p) : task_id(task_current()); break;
        case SYS_YIELD:     sched_yield(); ret = 0; break;
        case SYS_SLEEP:     task_sleep_ms((uint32_t)a0); ret = 0; break;
        case SYS_FSREAD:    ret = sys_fsread((const char *)a0, (char *)a1, a2); break;
        case SYS_FSWRITE:   ret = sys_fswrite((const char *)a0, (const char *)a1, a2); break;
        case SYS_FSLIST:    ret = sys_fslist((char *)a0, a1); break;
        case SYS_TIME:      ret = (int64_t)pit_ticks(); break;
        case SYS_PUTS_GFX:  ret = sys_puts_gfx((const char *)a0); break;
        case SYS_BEEP:      pcspk_beep((uint32_t)a0, (uint32_t)(a1 > 2000 ? 2000 : a1)); ret = 0; break;
        case SYS_RTC_NOW:   ret = (int64_t)rtc_unix_now(); break;
        case SYS_RAND:      ret = (int64_t)rand64(); break;
        case SYS_POWER_OFF: ret = sys_power(0); break;
        case SYS_REBOOT:    ret = sys_power(1); break;
        case SYS_DISK_INFO: ret = sys_disk_info((uint32_t *)a0); break;
        case SYS_BRK:       ret = g_p ? (int64_t)proc_brk(g_p, a0) : -1; break;
        case SYS_SPAWN:     ret = g_p ? sys_spawn((const char *)a0, (const char *)a1) : -1; break;
        case SYS_WAIT:      ret = g_p ? sys_wait((int)(int64_t)a0, (int *)a1) : -1; break;
        case SYS_KILL:      { int r = proc_kill_by(cred_current(), (int)(int64_t)a0); ret = r == -2 ? -VFS_EACCES : r; break; }
        case SYS_WIN_CREATE: ret = g_p ? sys_win_create((smol_win_desc_t *)a0) : -1; break;
        case SYS_WIN_CLOSE: ret = g_p ? proc_win_close(g_p, (int)(int64_t)a0) : -1; break;
        case SYS_WIN_FLUSH: ret = g_p ? proc_win_flush(g_p, (int)(int64_t)a0) : -1; break;
        case SYS_WIN_TITLE: ret = g_p ? sys_win_title((int)(int64_t)a0, (const char *)a1) : -1; break;
        case SYS_EVENT_WAIT: ret = g_p ? sys_event_wait((smol_event_t *)a0, (int)a1) : -1; break;
        case SYS_MSGBOX:    ret = sys_msgbox((const char *)a0, (const char *)a1); break;
        case SYS_PROMPT:    ret = g_p ? sys_prompt((const char *)a0, (const char *)a1, (const char *)a2, (int)(int64_t)a3) : -1; break;
        case SYS_RTC_READ:  ret = sys_rtc_read((smol_rtc_t *)a0); break;
        case SYS_FSUNLINK:  ret = sys_fsunlink((const char *)a0); break;
        case SYS_FSSTAT:    ret = sys_fsstat((const char *)a0, (smol_stat_t *)a1); break;
        case SYS_SYSINFO:   ret = sys_sysinfo((smol_sysinfo_t *)a0); break;
        case SYS_OPEN2:     ret = g_p ? sys_open2((const char *)a0, (int)a1) : -1; break;
        case SYS_CLOSE:     ret = g_p ? sys_close((int)(int64_t)a0) : -1; break;
        case SYS_PREAD:     ret = g_p ? sys_pread((int)(int64_t)a0, (void *)a1, a2) : -1; break;
        case SYS_PWRITE:    ret = g_p ? sys_pwrite((int)(int64_t)a0, (const void *)a1, a2) : -1; break;
        case SYS_LSEEK:     ret = g_p ? sys_lseek((int)(int64_t)a0, (int64_t)a1, (int)a2) : -1; break;
        case SYS_STAT:      ret = g_p ? sys_stat((const char *)a0, (smol_stat_t *)a1) : -1; break;
        case SYS_FSTAT:     ret = g_p ? sys_fstat((int)(int64_t)a0, (smol_stat_t *)a1) : -1; break;
        case SYS_MKDIR: case SYS_RMDIR: case SYS_UNLINK: case SYS_CHDIR:
                            ret = g_p ? sys_path1((int)f->rax, (const char *)a0) : -1; break;
        case SYS_RENAME:    ret = g_p ? sys_rename((const char *)a0, (const char *)a1) : -1; break;
        case SYS_READDIR:   ret = g_p ? sys_readdir((const char *)a0, (uint32_t)a1, (smol_dirent_t *)a2) : -1; break;
        case SYS_GETCWD:    ret = g_p ? sys_getcwd((char *)a0, a1) : -1; break;
        case SYS_FTRUNCATE: ret = g_p ? sys_ftruncate((int)(int64_t)a0, a1) : -1; break;
        case SYS_SOCKET:    ret = g_p ? sys_socket((int)a0) : -1; break;
        case SYS_BIND:      ret = g_p ? sys_bind((int)a0, (uint32_t)a1) : -1; break;
        case SYS_LISTEN:    ret = g_p ? (sockfd((int)a0) < 0 ? -VFS_EBADF : sock_listen(sockfd((int)a0), (int)a1)) : -1; break;
        case SYS_ACCEPT:    ret = g_p ? sys_accept((int)a0, (smol_sockaddr_t *)a1, (int)a2) : -1; break;
        case SYS_CONNECT:   ret = g_p ? (sockfd((int)a0) < 0 ? -VFS_EBADF : sock_connect(sockfd((int)a0), (uint32_t)a1, (uint16_t)a2, !(a3 & SMOL_MSG_DONTWAIT))) : -1; break;
        case SYS_SEND:      ret = g_p ? (sockfd((int)a0) < 0 ? -VFS_EBADF : !uok_in((void *)a1, a2) ? -VFS_EINVAL : sock_send(sockfd((int)a0), (const void *)a1, (uint32_t)a2, !(a3 & SMOL_MSG_DONTWAIT))) : -1; break;
        case SYS_RECV:      ret = g_p ? (sockfd((int)a0) < 0 ? -VFS_EBADF : !uok_out((void *)a1, a2) ? -VFS_EINVAL : sock_recv(sockfd((int)a0), (void *)a1, (uint32_t)a2, !(a3 & SMOL_MSG_DONTWAIT))) : -1; break;
        case SYS_SENDTO:    ret = g_p ? sys_sendto((int)a0, (const void *)a1, a2, (const smol_sockaddr_t *)a3) : -1; break;
        case SYS_RECVFROM:  ret = g_p ? sys_recvfrom((int)a0, (void *)a1, a2, (smol_sockaddr_t *)a3, (int)f->r8) : -1; break;
        case SYS_RESOLVE:   ret = g_p ? sys_resolve((const char *)a0, (uint32_t *)a1) : -1; break;
        case SYS_NETINFO:   ret = g_p ? sys_netinfo((smol_netinfo_t *)a0) : -1; break;
        case SYS_GETRANDOM: ret = g_p ? sys_getrandom((void *)a0, a1) : -1; break;
        case SYS_POLL:      ret = g_p ? sys_poll((smol_pollfd_t *)a0, a1, (int64_t)a2) : -1; break;
        case SYS_AUTH:      ret = g_p ? sys_auth((const char *)a0, (const char *)a1) : -1; break;
        case SYS_SHELL:     ret = g_p ? sys_shell((const char *)a0, (char *)a1, a2, (char *)a3) : -1; break;
        case SYS_IDENTITY:  ret = g_p ? sys_identity((smol_identity_t *)a0) : -1; break;
        case SYS_SVC_STATUS: ret = g_p ? sys_svc_status((const char *)a0) : -1; break;
        case SYS_SETUSER:   ret = g_p ? sys_setuser((uint32_t)a0) : -1; break;
        case SYS_USERINFO:  ret = g_p ? sys_userinfo((const char *)a0, (int32_t)a1, (smol_userinfo_t *)a2) : -1; break;
        case SYS_SHAREHASH: ret = g_p ? sys_sharehash((const char *)a0, (uint8_t *)a1) : -1; break;
        case SYS_ACCESS:    ret = g_p ? sys_access((const char *)a0, (int)a1) : -1; break;
        case SYS_ACCOUNT:   ret = g_p ? sys_account((int)a0, (const char *)a1, (const char *)a2, (const char *)a3, (int64_t)f->r8) : -1; break;
        case SYS_STATS:     ret = g_p ? sys_stats((smol_stats_t *)a0) : -1; break;
        case SYS_KLOG:      ret = g_p ? sys_klog((uint64_t *)a0, (char *)a1, a2) : -1; break;
#ifdef SERVER_BUILD
        case SYS_MDISCARD:  ret = g_p ? mm_discard(g_p, a0, a1) : -1; break;   // v5.6 Phase 6: free() gives memory back
        case SYS_VOL_SPACE: ret = g_p ? sys_vol_space((const char *)a0, (uint64_t *)a1) : -1; break;   // v5.7
#endif
        default:
            kprintf("[syscall] unknown nr=%lu from rip=%p (%s)\n",
                    f->rax, (void *)f->rip, g_p ? proc_name(g_p) : "kernel task");
            ret = -1;
    }
    f->rax = (uint64_t)ret;
    proc_call_end(cur);                  // v5.1: a kill requested during the call happens here
}

void syscall_init(void) {
    kprintf("[syscall] INT 0x80 ready (%d calls)\n", SYS_MAX);
}
#endif /* !PIHOLE_BUILD */
