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

static inline void     sys_exit(int code)                        { sys_call1(SYS_EXIT, code); for (;;) {} }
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

#endif
