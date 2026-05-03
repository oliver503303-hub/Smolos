// SmolOS - system call dispatcher (INT 0x80).
//
// Calling convention (matches what user code in usermode.asm uses):
//   RAX = syscall number
//   RDI = arg0   RSI = arg1   RDX = arg2   R10 = arg3   R8 = arg4
//   return value goes back in RAX
//
// The IDT vector 0x80 has DPL=3 so user mode can int 0x80. The shared
// isr_common stub saves all GP regs into the frame we receive here;
// we patch the saved RAX to deliver the return value back to userspace.

#include "kernel.h"

typedef struct __attribute__((packed)) {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t vector, error;
    uint64_t rip, cs, rflags, rsp, ss;
} isr_frame_t;

enum {
    SYS_EXIT     = 0,
    SYS_WRITE    = 1,
    SYS_READ     = 2,
    SYS_GETPID   = 3,
    SYS_YIELD    = 4,
    SYS_SLEEP    = 5,
    SYS_OPEN     = 6,
    SYS_FSREAD   = 7,
    SYS_FSWRITE  = 8,
    SYS_FSLIST   = 9,
    SYS_TIME     = 10,
    SYS_PUTS_GFX = 11,
    SYS_BEEP     = 12,
    SYS_RTC_NOW  = 13,
    SYS_RAND     = 14,
    SYS_POWER_OFF = 15,
    SYS_REBOOT   = 16,
    SYS_DISK_INFO = 17,
    SYS_MAX,
};

extern void shell_print(const char *s);

// Reject pointers from a ring-3 caller that overlap the kernel's
// identity-mapped lower half. User mappings in this kernel live in
// canonical upper-half range (>= 1 << 47) — see usertest.c. Anything
// below that is kernel territory or unmapped, so it's never valid for
// a syscall buffer. We also catch pointer + length overflow.
//
// This is the smallest validator that actually buys us something: a
// malicious or buggy user binary can no longer point sys_fsread at a
// kernel address and have us write to it.
static int user_ptr_ok(uint64_t p, uint64_t n) {
    if (n == 0) return 1;
    uint64_t end = p + n;
    if (end < p) return 0;                        // overflow
    if (p < 0x0000400000000000ULL) return 0;      // kernel lower half
    if (p >= 0xFFFF800000000000ULL) return 0;     // canonical upper kernel
    return 1;
}

static int sys_exit(int64_t code) {
    (void)code;
    extern void task_exit(void);
    task_exit();
    return 0;
}

static int sys_write(int fd, const char *buf, uint64_t n) {
    (void)fd;
    if (!buf) return -1;
    if (!user_ptr_ok((uint64_t)buf, n < 4096 ? n : 4096)) return -1;
    for (uint64_t i = 0; i < n && i < 4096; i++) {
        char c = buf[i];
        if (c == 0) break;
        serial_putc(c);
    }
    return (int)n;
}

static int sys_read(int fd, char *buf, uint64_t n) {
    (void)fd;
    if (!buf || n == 0) return 0;
    if (!user_ptr_ok((uint64_t)buf, n)) return -1;
    char c = kbd_getc();
    buf[0] = c;
    return 1;
}

static int sys_yield(void) {
    sched_yield();
    return 0;
}

static int sys_sleep(uint32_t ms) {
    task_sleep_ms(ms);
    return 0;
}

static int sys_getpid(void) {
    return task_id(task_current());
}

static int sys_fsread(const char *name, char *buf, uint64_t cap) {
    if (!name || !buf) return -1;
    if (!user_ptr_ok((uint64_t)name, FS_MAX_NAME)) return -1;
    if (!user_ptr_ok((uint64_t)buf,  cap)) return -1;
    return fs_read(name, buf, (uint32_t)cap);
}

static int sys_fswrite(const char *name, const char *buf, uint64_t n) {
    if (!name || !buf) return -1;
    if (!user_ptr_ok((uint64_t)name, FS_MAX_NAME)) return -1;
    if (!user_ptr_ok((uint64_t)buf,  n)) return -1;
    return fs_write(name, buf, (uint32_t)n);
}

static int sys_fslist(char *buf, uint64_t cap) {
    if (!buf) return -1;
    if (!user_ptr_ok((uint64_t)buf, cap)) return -1;
    fs_file_t *files[16];
    int n = fs_list(files, 16);
    uint64_t off = 0;
    for (int i = 0; i < n; i++) {
        const char *nm = files[i]->name;
        for (int j = 0; nm[j] && off + 1 < cap; j++) buf[off++] = nm[j];
        if (off + 1 < cap) buf[off++] = '\n';
    }
    if (off < cap) buf[off] = 0;
    return (int)off;
}

static uint64_t sys_time(void) {
    return pit_ticks();
}

static int sys_puts_gfx(const char *s) {
    if (!s) return -1;
    if (!user_ptr_ok((uint64_t)s, 1)) return -1;
    shell_print(s);
    return 0;
}

static int sys_beep(uint32_t hz, uint32_t ms) {
    pcspk_beep(hz, ms);
    return 0;
}

static uint64_t sys_rtc_now(void) {
    return rtc_unix_now();
}

static uint64_t sys_rand(void) {
    return rand64();
}

static int sys_power_off(void) {
    power_off();
    return 0;       // unreachable
}

static int sys_reboot(void) {
    power_reboot();
    return 0;       // unreachable
}

static int sys_disk_info(uint32_t *out) {
    if (!out) return -1;
    if (!user_ptr_ok((uint64_t)out, 4 * sizeof(uint32_t))) return -1;
    out[0] = ata_present();
    out[1] = ata_total_sectors();
    out[2] = sfs_used_blocks();
    out[3] = sfs_total_blocks();
    return 0;
}

void syscall_dispatch(isr_frame_t *f) {
    int64_t ret = -1;
    switch (f->rax) {
        case SYS_EXIT:     ret = sys_exit((int64_t)f->rdi); break;
        case SYS_WRITE:    ret = sys_write((int)f->rdi, (const char *)f->rsi, f->rdx); break;
        case SYS_READ:     ret = sys_read((int)f->rdi, (char *)f->rsi, f->rdx); break;
        case SYS_GETPID:   ret = sys_getpid(); break;
        case SYS_YIELD:    ret = sys_yield(); break;
        case SYS_SLEEP:    ret = sys_sleep((uint32_t)f->rdi); break;
        case SYS_FSREAD:   ret = sys_fsread((const char *)f->rdi, (char *)f->rsi, f->rdx); break;
        case SYS_FSWRITE:  ret = sys_fswrite((const char *)f->rdi, (const char *)f->rsi, f->rdx); break;
        case SYS_FSLIST:   ret = sys_fslist((char *)f->rdi, f->rsi); break;
        case SYS_TIME:     ret = (int64_t)sys_time(); break;
        case SYS_PUTS_GFX: ret = sys_puts_gfx((const char *)f->rdi); break;
        case SYS_BEEP:     ret = sys_beep((uint32_t)f->rdi, (uint32_t)f->rsi); break;
        case SYS_RTC_NOW:  ret = (int64_t)sys_rtc_now(); break;
        case SYS_RAND:     ret = (int64_t)sys_rand(); break;
        case SYS_POWER_OFF: ret = sys_power_off(); break;
        case SYS_REBOOT:   ret = sys_reboot(); break;
        case SYS_DISK_INFO: ret = sys_disk_info((uint32_t *)f->rdi); break;
        default:
            kprintf("[syscall] unknown nr=%lu from rip=%p\n",
                    f->rax, (void *)f->rip);
            ret = -1;
    }
    f->rax = (uint64_t)ret;
}

void syscall_init(void) {
    kprintf("[syscall] INT 0x80 ready (%d calls)\n", SYS_MAX);
}
