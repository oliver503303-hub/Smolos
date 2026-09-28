// SmolOS user runtime — raw system call stubs (INT 0x80).
#ifndef SMOL_SYSCALL_H
#define SMOL_SYSCALL_H

#include <stdint.h>
#include "smolos/abi.h"

static inline int64_t sys_call5(uint64_t n, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4) {
    int64_t ret;
    register uint64_t r10 __asm__("r10") = a3;
    register uint64_t r8  __asm__("r8")  = a4;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(n), "D"(a0), "S"(a1), "d"(a2), "r"(r10), "r"(r8)
                         : "rcx", "r11", "memory");
    return ret;
}
#define sys_call0(n)                 sys_call5((n), 0, 0, 0, 0, 0)
#define sys_call1(n, a)              sys_call5((n), (uint64_t)(a), 0, 0, 0, 0)
#define sys_call2(n, a, b)           sys_call5((n), (uint64_t)(a), (uint64_t)(b), 0, 0, 0)
#define sys_call3(n, a, b, c)        sys_call5((n), (uint64_t)(a), (uint64_t)(b), (uint64_t)(c), 0, 0)
#define sys_call4(n, a, b, c, d)     sys_call5((n), (uint64_t)(a), (uint64_t)(b), (uint64_t)(c), (uint64_t)(d), 0)

static inline void __attribute__((noreturn)) sys_exit(int code) { sys_call1(SYS_EXIT, code); for (;;) {} }
static inline int64_t  sys_write(int fd, const void *b, uint64_t n) { return sys_call3(SYS_WRITE, fd, b, n); }
static inline int      sys_getpid(void)                          { return (int)sys_call0(SYS_GETPID); }
static inline void     sys_yield(void)                           { sys_call0(SYS_YIELD); }
static inline void     sys_sleep(uint32_t ms)                    { sys_call1(SYS_SLEEP, ms); }
static inline int64_t  sys_fsread(const char *n, void *b, uint64_t cap) { return sys_call3(SYS_FSREAD, n, b, cap); }
static inline int64_t  sys_fswrite(const char *n, const void *b, uint64_t len) { return sys_call3(SYS_FSWRITE, n, b, len); }
static inline int64_t  sys_fslist(char *b, uint64_t cap)         { return sys_call2(SYS_FSLIST, b, cap); }
static inline int64_t  sys_fsunlink(const char *n)               { return sys_call1(SYS_FSUNLINK, n); }
static inline int64_t  sys_fsstat(const char *n, smol_stat_t *st) { return sys_call2(SYS_FSSTAT, n, st); }
static inline uint64_t sys_time(void)                            { return (uint64_t)sys_call0(SYS_TIME); }
static inline void     sys_beep(uint32_t hz, uint32_t ms)        { sys_call2(SYS_BEEP, hz, ms); }
static inline uint64_t sys_rtc_now(void)                         { return (uint64_t)sys_call0(SYS_RTC_NOW); }
static inline uint64_t sys_rand(void)                            { return (uint64_t)sys_call0(SYS_RAND); }
static inline int64_t  sys_disk_info(uint32_t out[4])            { return sys_call1(SYS_DISK_INFO, out); }
static inline uint64_t sys_brk(uint64_t nb)                      { return (uint64_t)sys_call1(SYS_BRK, nb); }
static inline int      sys_spawn(const char *exe, const char *arg) { return (int)sys_call2(SYS_SPAWN, exe, arg); }
static inline int      sys_wait(int pid, int *status)            { return (int)sys_call2(SYS_WAIT, pid, status); }
static inline int      sys_kill(int pid)                         { return (int)sys_call1(SYS_KILL, pid); }
static inline int      sys_win_create(smol_win_desc_t *d)        { return (int)sys_call1(SYS_WIN_CREATE, d); }
static inline int      sys_win_close(int id)                     { return (int)sys_call1(SYS_WIN_CLOSE, id); }
static inline int      sys_win_flush(int id)                     { return (int)sys_call1(SYS_WIN_FLUSH, id); }
static inline int      sys_win_title(int id, const char *t)      { return (int)sys_call2(SYS_WIN_TITLE, id, t); }
static inline int      sys_event_wait(smol_event_t *ev, int block) { return (int)sys_call2(SYS_EVENT_WAIT, ev, block); }
static inline int      sys_msgbox(const char *t, const char *b)  { return (int)sys_call2(SYS_MSGBOX, t, b); }
static inline int      sys_prompt(const char *t, const char *l, const char *init, int token) { return (int)sys_call4(SYS_PROMPT, t, l, init, token); }
static inline int      sys_rtc_read(smol_rtc_t *out)             { return (int)sys_call1(SYS_RTC_READ, out); }
static inline int      sys_sysinfo(smol_sysinfo_t *out)          { return (int)sys_call1(SYS_SYSINFO, out); }
// v5.0 files
static inline int      sys_open(const char *path, int flags)     { return (int)sys_call2(SYS_OPEN2, path, flags); }
static inline int      sys_close(int fd)                         { return (int)sys_call1(SYS_CLOSE, fd); }
static inline int64_t  sys_pread(int fd, void *b, uint64_t n)    { return sys_call3(SYS_PREAD, fd, b, n); }
static inline int64_t  sys_pwrite(int fd, const void *b, uint64_t n) { return sys_call3(SYS_PWRITE, fd, b, n); }
static inline int64_t  sys_lseek(int fd, int64_t off, int whence) { return sys_call3(SYS_LSEEK, fd, off, whence); }
static inline int      sys_stat(const char *path, smol_stat_t *st) { return (int)sys_call2(SYS_STAT, path, st); }
static inline int      sys_fstat(int fd, smol_stat_t *st)        { return (int)sys_call2(SYS_FSTAT, fd, st); }
static inline int      sys_mkdir(const char *path)               { return (int)sys_call1(SYS_MKDIR, path); }
static inline int      sys_rmdir(const char *path)               { return (int)sys_call1(SYS_RMDIR, path); }
static inline int      sys_unlink(const char *path)              { return (int)sys_call1(SYS_UNLINK, path); }
static inline int      sys_rename(const char *a, const char *b)  { return (int)sys_call2(SYS_RENAME, a, b); }
static inline int      sys_readdir(const char *path, uint32_t idx, smol_dirent_t *d) { return (int)sys_call3(SYS_READDIR, path, idx, d); }
static inline int      sys_chdir(const char *path)               { return (int)sys_call1(SYS_CHDIR, path); }
static inline int      sys_getcwd(char *buf, uint64_t cap)       { return (int)sys_call2(SYS_GETCWD, buf, cap); }
static inline int      sys_ftruncate(int fd, uint64_t size)      { return (int)sys_call2(SYS_FTRUNCATE, fd, size); }
// v5.0 sockets
static inline int      sys_socket(int type)                      { return (int)sys_call1(SYS_SOCKET, type); }
static inline int      sys_bind(int fd, uint16_t port)           { return (int)sys_call2(SYS_BIND, fd, port); }
static inline int      sys_listen(int fd, int backlog)           { return (int)sys_call2(SYS_LISTEN, fd, backlog); }
static inline int      sys_accept(int fd, smol_sockaddr_t *peer, int flags) { return (int)sys_call3(SYS_ACCEPT, fd, peer, flags); }
static inline int      sys_connect(int fd, uint32_t ip, uint16_t port) { return (int)sys_call3(SYS_CONNECT, fd, ip, port); }
static inline int      sys_connect_nb(int fd, uint32_t ip, uint16_t port) { return (int)sys_call4(SYS_CONNECT, fd, ip, port, SMOL_MSG_DONTWAIT); }
static inline int64_t  sys_send(int fd, const void *b, uint64_t n, int flags) { return sys_call4(SYS_SEND, fd, b, n, flags); }
static inline int64_t  sys_recv(int fd, void *b, uint64_t n, int flags) { return sys_call4(SYS_RECV, fd, b, n, flags); }
static inline int64_t  sys_sendto(int fd, const void *b, uint64_t n, const smol_sockaddr_t *to) { return sys_call4(SYS_SENDTO, fd, b, n, to); }
static inline int64_t  sys_recvfrom(int fd, void *b, uint64_t n, smol_sockaddr_t *from, int flags) { return sys_call5(SYS_RECVFROM, (uint64_t)fd, (uint64_t)b, n, (uint64_t)from, (uint64_t)flags); }
static inline int      sys_resolve(const char *host, uint32_t *ip) { return (int)sys_call2(SYS_RESOLVE, host, ip); }
static inline int      sys_netinfo(smol_netinfo_t *ni)           { return (int)sys_call1(SYS_NETINFO, ni); }
// v5.1 network daemons
static inline int64_t  sys_getrandom(void *b, uint64_t n)        { return sys_call2(SYS_GETRANDOM, b, n); }
static inline int      sys_poll(smol_pollfd_t *fds, uint64_t n, int64_t timeout_ms) { return (int)sys_call3(SYS_POLL, fds, n, timeout_ms); }
static inline int      sys_auth(const char *user, const char *pw) { return (int)sys_call2(SYS_AUTH, user, pw); }
static inline int64_t  sys_shell(const char *line, char *out, uint64_t cap, char *cwd) { return sys_call4(SYS_SHELL, line, out, cap, cwd); }
static inline int      sys_identity(smol_identity_t *id)         { return (int)sys_call1(SYS_IDENTITY, id); }
static inline int      sys_svc_status(const char *text)          { return (int)sys_call1(SYS_SVC_STATUS, text); }
// v5.4 accounts
static inline int64_t  sys_setuser(uint32_t uid)                 { return sys_call1(SYS_SETUSER, uid); }
static inline int      sys_userinfo(const char *name, int32_t uid, smol_userinfo_t *out) { return (int)sys_call3(SYS_USERINFO, name, (int64_t)uid, out); }
static inline int64_t  sys_sharehash(const char *name, uint8_t hash[16]) { return sys_call2(SYS_SHAREHASH, name, hash); }
static inline int      sys_access(const char *path, int op)     { return (int)sys_call2(SYS_ACCESS, path, op); }
// v5.5 web admin
static inline int64_t  sys_account(int op, const char *a, const char *b, const char *c, int64_t n) { return sys_call5(SYS_ACCOUNT, (uint64_t)op, (uint64_t)(uintptr_t)a, (uint64_t)(uintptr_t)b, (uint64_t)(uintptr_t)c, (uint64_t)n); }
static inline int      sys_stats(smol_stats_t *s)                { return (int)sys_call1(SYS_STATS, s); }
static inline int64_t  sys_klog(uint64_t *pos, char *buf, uint64_t cap) { return sys_call3(SYS_KLOG, pos, buf, cap); }
static inline int64_t  sys_mdiscard(uint64_t va, uint64_t len)   { return sys_call2(SYS_MDISCARD, va, len); }
static inline int64_t  sys_vol_space(const char *path, uint64_t out[2]) { return sys_call2(SYS_VOL_SPACE, path, out); }

#endif
