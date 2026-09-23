// SmolOS user/kernel ABI — shared by the kernel (syscall.c, proc.c)
// and the user runtime (user/lib). Keep this header freestanding.
//
// Calling convention (INT 0x80): RAX = number, RDI RSI RDX R10 R8 =
// arguments, RAX = return value (negative = error).

#ifndef SMOLOS_ABI_H
#define SMOLOS_ABI_H

#include <stdint.h>

// ---- address space (see src/kernel/vmm.c) ----
#define SMOL_USER_BASE       0x40000000ULL   // program image is linked here
#define SMOL_USER_STACK_TOP  0x80000000ULL   // initial stack grows down from here
#define SMOL_USER_STACK_SIZE (256 * 1024)
#define SMOL_USER_HEAP_MAX   0x70000000ULL   // brk may not grow past this
#define SMOL_USER_SHM_BASE   0x80000000ULL   // window back-buffers, 4 MiB slots
#define SMOL_USER_SHM_SLOT   (4 * 1024 * 1024)
#define SMOL_USER_END        0xC0000000ULL

// ---- system calls ----
enum {
    SYS_EXIT        = 0,   // (code)
    SYS_WRITE       = 1,   // (fd, buf, n) -> serial log
    SYS_READ        = 2,   // (fd, buf, n) one key from the keyboard (console apps)
    SYS_GETPID      = 3,
    SYS_YIELD       = 4,
    SYS_SLEEP       = 5,   // (ms)
    SYS_OPEN        = 6,   // unused
    SYS_FSREAD      = 7,   // (name, buf, cap) -> bytes or -1
    SYS_FSWRITE     = 8,   // (name, buf, n)   -> 0 or -1
    SYS_FSLIST      = 9,   // (buf, cap) "name\n"... -> bytes
    SYS_TIME        = 10,  // -> PIT ticks (100 Hz)
    SYS_PUTS_GFX    = 11,  // (s) legacy shell print
    SYS_BEEP        = 12,  // (hz, ms)
    SYS_RTC_NOW     = 13,  // -> unix seconds
    SYS_RAND        = 14,  // -> 64 random bits
    SYS_POWER_OFF   = 15,
    SYS_REBOOT      = 16,
    SYS_DISK_INFO   = 17,  // (uint32_t out[4])
    // v4.0 — processes
    SYS_BRK         = 18,  // (new_brk or 0) -> current brk
    SYS_SPAWN       = 19,  // (exe, arg) -> pid or -1
    SYS_WAIT        = 20,  // (pid or -1, int *status) -> pid or -1
    SYS_KILL        = 21,  // (pid) -> 0 or -1
    // v4.0 — windows
    SYS_WIN_CREATE  = 22,  // (smol_win_desc_t *) -> win id or -1
    SYS_WIN_CLOSE   = 23,  // (win)
    SYS_WIN_FLUSH   = 24,  // (win) back-buffer changed, repaint
    SYS_WIN_TITLE   = 25,  // (win, title)
    SYS_EVENT_WAIT  = 26,  // (smol_event_t *, block) -> 1 got one, 0 none
    SYS_MSGBOX      = 27,  // (title, body)
    SYS_PROMPT      = 28,  // (title, label, initial, token) -> 0; result arrives as SMOL_EV_PROMPT_DONE
    SYS_RTC_READ    = 29,  // (smol_rtc_t *)
    SYS_FSUNLINK    = 30,  // (name)
    SYS_FSSTAT      = 31,  // (name, smol_stat_t *) -> 0 or -1
    SYS_SYSINFO     = 32,  // (smol_sysinfo_t *)
    // v5.0: real files (paths, directories, any size) — fds 3.. are files
    SYS_OPEN2       = 33,  // (path, flags) -> fd or -errno
    SYS_CLOSE       = 34,  // (fd)
    SYS_PREAD       = 35,  // (fd, buf, n) -> bytes (0 = EOF) or -errno   [SYS_READ stays the keyboard]
    SYS_PWRITE      = 36,  // (fd, buf, n) -> bytes or -errno             [SYS_WRITE fd 1/2 = serial]
    SYS_LSEEK       = 37,  // (fd, off, whence) -> pos or -errno
    SYS_STAT        = 38,  // (path, smol_stat_t *) -> 0 or -errno
    SYS_FSTAT       = 39,  // (fd, smol_stat_t *)
    SYS_MKDIR       = 40,  // (path)
    SYS_RMDIR       = 41,  // (path)
    SYS_UNLINK      = 42,  // (path)
    SYS_RENAME      = 43,  // (from, to)
    SYS_READDIR     = 44,  // (path, index, smol_dirent_t *) -> 0 entry, 1 end, -errno
    SYS_CHDIR       = 45,  // (path)
    SYS_GETCWD      = 46,  // (buf, cap) -> length
    SYS_FTRUNCATE   = 47,  // (fd, size)
    // v5.0: sockets (ip/port in host order in the ABI; libc converts)
    SYS_SOCKET      = 48,  // (type: 1 stream, 2 dgram) -> fd
    SYS_BIND        = 49,  // (fd, port)
    SYS_LISTEN      = 50,  // (fd, backlog)
    SYS_ACCEPT      = 51,  // (fd, smol_sockaddr_t *peer, flags) -> fd
    SYS_CONNECT     = 52,  // (fd, ip, port, flags) flags SMOL_MSG_DONTWAIT (v5.2): don't wait for the handshake
    SYS_SEND        = 53,  // (fd, buf, n, flags) -> bytes
    SYS_RECV        = 54,  // (fd, buf, n, flags) -> bytes, 0 = closed
    SYS_SENDTO      = 55,  // (fd, buf, n, smol_sockaddr_t *to) -> bytes
    SYS_RECVFROM    = 56,  // (fd, buf, n, smol_sockaddr_t *from, flags) -> bytes
    SYS_RESOLVE     = 57,  // (host, uint32_t *ip) -> 0 or -errno (blocks up to 5 s)
    SYS_NETINFO     = 58,  // (smol_netinfo_t *)
    // v5.1: network services run as user processes (sshd, smbd)
    SYS_GETRANDOM   = 59,  // (buf, n) -> n; the kernel CSPRNG (n <= 4096)
    SYS_POLL        = 60,  // (smol_pollfd_t *, n, timeout_ms; -1 = forever) -> ready count
    SYS_AUTH        = 61,  // (user, password) -> uid (v5.4; >= 1000) ok, -1 wrong, -2 no password; SYSTEM programs only
    SYS_SHELL       = 62,  // (line, out, cap, cwd[SMOL_PATH_MAX] in/out) -> output bytes; one shell command
    SYS_IDENTITY    = 63,  // (smol_identity_t *)
    SYS_SVC_STATUS  = 64,  // (text) one-line status shown by Network Services
    // v5.4: user accounts
    SYS_SETUSER     = 65,  // (uid) act as that user from now on -> the previous one; network services (SYSTEM) only
    SYS_USERINFO    = 66,  // (name or 0, uid or -1 = me, smol_userinfo_t *) -> 0 or -2 (no such account)
    SYS_SHAREHASH   = 67,  // (name, uint8_t hash[16]) -> uid, or -1 (no account / no sharing password); SYSTEM only
    SYS_ACCESS      = 68,  // (path, SMOL_ACC_*) -> 0 if the user the caller acts as may, -13 if not
    SYS_MAX
};

// ---- events (SYS_EVENT_WAIT) ----
enum {
    SMOL_EV_NONE = 0,
    SMOL_EV_PAINT,          // window created / resized: redraw everything
    SMOL_EV_MOUSE_DOWN,     // x, y (screen coords), button
    SMOL_EV_MOUSE_UP,
    SMOL_EV_MOUSE_MOVE,
    SMOL_EV_KEY,            // ch
    SMOL_EV_CLOSE,          // user clicked X; close the window or ignore
    SMOL_EV_TIMER,          // 10 Hz while the window is visible
    SMOL_EV_FOCUS,
    SMOL_EV_BLUR,
    SMOL_EV_PROMPT_DONE,    // token, text
    SMOL_EV_CHILD_EXIT,     // x = pid, y = exit code
};

typedef struct {
    uint32_t type;
    int32_t  win;                   // window id, -1 if not window related
    int32_t  x, y;                  // mouse position (screen coordinates)
    int32_t  button;
    int32_t  ch;
    int32_t  wx, wy, ww, wh;        // window outer rect (screen coords)
    int32_t  cx, cy, cw, chh;       // content rect (screen coords)
    int32_t  token;
    char     text[64];
} smol_event_t;

#define SMOL_EVQ_CAP 64

// ---- windows (SYS_WIN_CREATE) ----
typedef struct {
    char     title[40];
    int32_t  x, y, w, h;            // outer rect; -1 x/y = centre
    uint32_t bg;
    int32_t  min_w, min_h;
    // filled in by the kernel:
    uint64_t fb_va;                 // 32-bit 0xRRGGBB pixels, fb_w x fb_h, mapped read/write
    int32_t  fb_w, fb_h;            // back-buffer size (the whole screen)
    int32_t  screen_w, screen_h;
    int32_t  id;
    int32_t  cx, cy, cw, chh;       // initial content rect
} smol_win_desc_t;

#define SMOL_MAX_WINDOWS_PER_PROC 8

// ---- misc ----
typedef struct {
    int32_t year, month, day, hour, minute, second, weekday;
} smol_rtc_t;

typedef struct {
    uint32_t size;
    uint32_t mtime;
    uint32_t readonly;
    uint32_t is_dir;       // v5.0
} smol_stat_t;

// v5.0 files: open flags (same values as vfs.h and Linux)
#define SMOL_O_RDONLY    0x0000
#define SMOL_O_WRONLY    0x0001
#define SMOL_O_RDWR      0x0002
#define SMOL_O_CREAT     0x0040
#define SMOL_O_EXCL      0x0080
#define SMOL_O_TRUNC     0x0200
#define SMOL_O_APPEND    0x0400
#define SMOL_O_DIRECTORY 0x10000
#define SMOL_PATH_MAX    260
#define SMOL_FD_MAX      128             // v5.4: 32 before; a busy file server needs more

typedef struct {
    char     name[256];
    uint32_t size_lo, size_hi;
    uint32_t mtime;
    uint32_t is_dir;
} smol_dirent_t;

// v5.0 sockets
#define SMOL_SOCK_STREAM 1
#define SMOL_SOCK_DGRAM  2
#define SMOL_MSG_DONTWAIT 0x40
typedef struct { uint32_t ip; uint16_t port; uint16_t pad; } smol_sockaddr_t;   // host order
typedef struct {
    uint32_t ip, mask, gateway, dns;    // host order, 0 = none
    uint32_t link_up, present;
    uint8_t  mac[6]; uint8_t pad[2];
} smol_netinfo_t;

// v5.1 poll
#define SMOL_POLLIN   1
#define SMOL_POLLOUT  4
#define SMOL_POLLHUP  16
#define SMOL_POLL_MAX 32
typedef struct { int32_t fd; int16_t events; int16_t revents; } smol_pollfd_t;

// v5.1 identity of this computer (for SSH/SMB banners and logins)
typedef struct {
    char     computer[32];
    char     user[32];              // v5.4: the user the caller acts as ("" = SYSTEM / nobody)
    int32_t  has_password;          // network logins need one
    uint32_t ip;                    // host order, 0 = no network
    int32_t  entropy_ready;         // the CSPRNG has seen enough input for long-term keys
    int32_t  pad;
} smol_identity_t;

// v5.4 accounts
#define SMOL_ACC_READ   1               // SYS_ACCESS operations (src/kernel/acc.h)
#define SMOL_ACC_LOOK   2
#define SMOL_ACC_WRITE  4
#define SMOL_ACC_DELETE 8
#define SMOL_ACC_RENAME 16
#define SMOL_UID_SYSTEM 0u              // the kernel and the network services
#define SMOL_UID_NOBODY 1u              // no one: nothing is allowed
typedef struct {
    uint32_t uid;
    int32_t  admin;                     // 1 = Administrator
    int32_t  has_password;
    int32_t  has_share_password;
    char     name[32];
    char     home[64];                  // "C:\Users\<name>"
} smol_userinfo_t;

typedef struct {
    uint64_t uptime_ticks;
    uint64_t mem_total_frames, mem_free_frames;
    uint64_t heap_used, heap_total;
    int32_t  screen_w, screen_h;
    int32_t  pid, ppid;
} smol_sysinfo_t;

#endif
