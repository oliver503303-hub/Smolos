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
#include "smolos/abi.h"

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

static int uok(const void *p, uint64_t n) {
    if (!g_p) return 0;
    return proc_user_range_ok(g_p, (uint64_t)(uintptr_t)p, n);
}
// A NUL-terminated string of at most `max` bytes, fully mapped.
static int ustr_ok(const char *s, uint64_t max) {
    if (!s || !g_p) return 0;
    for (uint64_t i = 0; i < max; i++) {
        if (!proc_user_range_ok(g_p, (uint64_t)(uintptr_t)s + i, 1)) return 0;
        if (s[i] == 0) return 1;
    }
    return 0;
}

static int64_t sys_write(int fd, const char *buf, uint64_t n) {
    (void)fd;
    if (n > 4096) n = 4096;
    if (!uok(buf, n)) return -1;
    for (uint64_t i = 0; i < n; i++) serial_putc(buf[i]);
    return (int64_t)n;
}

static int64_t sys_read(int fd, char *buf, uint64_t n) {
    (void)fd;
    if (n == 0 || !uok(buf, 1)) return -1;
    buf[0] = kbd_getc();
    return 1;
}

static int64_t sys_fsread(const char *name, char *buf, uint64_t cap) {
    if (!ustr_ok(name, FS_MAX_NAME) || !uok(buf, cap)) return -1;
    return fs_read(name, buf, (uint32_t)cap);
}

static int64_t sys_fswrite(const char *name, const char *buf, uint64_t n) {
    if (!ustr_ok(name, FS_MAX_NAME) || !uok(buf, n)) return -1;
    return fs_write(name, buf, (uint32_t)n);
}

static int64_t sys_fslist(char *buf, uint64_t cap) {
    if (!uok(buf, cap)) return -1;
    fs_file_t *files[FS_MAX_FILES];
    int n = fs_list(files, FS_MAX_FILES);
    uint64_t off = 0;
    for (int i = 0; i < n; i++) {
        const char *nm = files[i]->name;
        for (int j = 0; nm[j] && off + 1 < cap; j++) buf[off++] = nm[j];
        if (off + 1 < cap) buf[off++] = '\n';
    }
    if (cap) buf[off < cap ? off : cap - 1] = 0;
    return (int64_t)off;
}

static int64_t sys_fsunlink(const char *name) {
    if (!ustr_ok(name, FS_MAX_NAME)) return -1;
    return fs_unlink(name);
}

static int64_t sys_fsstat(const char *name, smol_stat_t *st) {
    if (!ustr_ok(name, FS_MAX_NAME) || !uok(st, sizeof(*st))) return -1;
    fs_file_t *f = fs_find(name);
    if (!f) return -1;
    st->size = f->size;
    st->readonly = f->readonly;
    st->mtime = 0;
    sfs_stat_t ss;
    if (sfs_stat(name, &ss) == 0) { st->size = ss.size; st->mtime = ss.mtime; }
    return 0;
}

static int64_t sys_puts_gfx(const char *s) {
    if (!ustr_ok(s, 256)) return -1;
    shell_print(s);
    return 0;
}

static int64_t sys_disk_info(uint32_t *out) {
    if (!uok(out, 4 * sizeof(uint32_t))) return -1;
    out[0] = ata_present();
    out[1] = ata_total_sectors();
    out[2] = sfs_used_blocks();
    out[3] = sfs_total_blocks();
    return 0;
}

static int64_t sys_rtc_read(smol_rtc_t *out) {
    if (!uok(out, sizeof(*out))) return -1;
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
    if (!uok(out, sizeof(*out))) return -1;
    memset(out, 0, sizeof(*out));
    out->uptime_ticks = pit_ticks();
    out->mem_total_frames = pmm_total_frames();
    out->mem_free_frames = pmm_free_count_frames();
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
    if (status && !uok(status, sizeof(int))) return -1;
    int st = 0;
    int r = proc_wait(g_p, pid, &st);
    if (r > 0 && status) *status = st;
    return r;
}

// ---- windows ----
static int64_t sys_win_create(smol_win_desc_t *d) {
    if (!uok(d, sizeof(*d))) return -1;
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
    if (!uok(ev, sizeof(*ev))) return -1;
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

void syscall_dispatch(isr_frame_t *f) {
    int64_t ret = -1;
    uint64_t a0 = f->rdi, a1 = f->rsi, a2 = f->rdx, a3 = f->r10;
    (void)a3;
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
        case SYS_POWER_OFF: power_off(); break;
        case SYS_REBOOT:    power_reboot(); break;
        case SYS_DISK_INFO: ret = sys_disk_info((uint32_t *)a0); break;
        case SYS_BRK:       ret = g_p ? (int64_t)proc_brk(g_p, a0) : -1; break;
        case SYS_SPAWN:     ret = g_p ? sys_spawn((const char *)a0, (const char *)a1) : -1; break;
        case SYS_WAIT:      ret = g_p ? sys_wait((int)(int64_t)a0, (int *)a1) : -1; break;
        case SYS_KILL:      ret = proc_kill((int)(int64_t)a0); break;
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
        default:
            kprintf("[syscall] unknown nr=%lu from rip=%p (%s)\n",
                    f->rax, (void *)f->rip, g_p ? proc_name(g_p) : "kernel task");
            ret = -1;
    }
    f->rax = (uint64_t)ret;
}

void syscall_init(void) {
    kprintf("[syscall] INT 0x80 ready (%d calls)\n", SYS_MAX);
}
#endif /* !PIHOLE_BUILD */
