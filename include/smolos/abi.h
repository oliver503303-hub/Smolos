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
} smol_stat_t;

typedef struct {
    uint64_t uptime_ticks;
    uint64_t mem_total_frames, mem_free_frames;
    uint64_t heap_used, heap_total;
    int32_t  screen_w, screen_h;
    int32_t  pid, ppid;
} smol_sysinfo_t;

#endif
