// SmolOS user runtime — kernel-compatible names for ported apps.
//
// Strings, printf and the heap live in the libc (user/libc, roadmap
// item 3); this file keeps the kernel spellings (kmalloc, ksnprintf,
// pit_ticks, fs_read...) as thin wrappers so the apps that were moved
// out of the kernel in v4.0 compile unchanged.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "kernel.h"
#include "syscall.h"

// ----------------------------------------------------------------------
// printf: the kernel-style names are thin wrappers over the libc
// formatter (user/libc/stdio.c) so both spellings behave the same.
// ----------------------------------------------------------------------
int kvsnprintf(char *out, size_t cap, const char *fmt, __builtin_va_list ap) {
    return vsnprintf(out, cap, fmt, ap);
}

int ksnprintf(char *out, size_t cap, const char *fmt, ...) {
    __builtin_va_list ap; __builtin_va_start(ap, fmt);
    int n = vsnprintf(out, cap, fmt, ap);
    __builtin_va_end(ap);
    return n;
}

void kprintf(const char *fmt, ...) {
    char buf[512];
    __builtin_va_list ap; __builtin_va_start(ap, fmt);
    int n = kvsnprintf(buf, sizeof(buf), fmt, ap);
    __builtin_va_end(ap);
    sys_write(1, buf, (uint64_t)n);
}

// ----------------------------------------------------------------------
// heap: the kernel-style names over the libc heap (user/libc/stdlib.c).
// kmalloc zero-fills like the kernel's, so ported apps keep working.
// ----------------------------------------------------------------------
void *kmalloc(size_t n) {
    if (n == 0) return 0;
    void *p = malloc(n);
    if (p) memset(p, 0, n);
    return p;
}
void *kzalloc(size_t n) { return kmalloc(n); }
void  kfree(void *p)    { free(p); }
void *krealloc(void *p, size_t n) {
    if (!p) return kmalloc(n);
    if (n == 0) { free(p); return 0; }
    return realloc(p, n);
}

// ----------------------------------------------------------------------
// time / misc
// ----------------------------------------------------------------------
uint64_t pit_ticks(void)            { return sys_time(); }
void     task_sleep_ms(uint32_t ms) { sys_sleep(ms); }
uint32_t rand32(void)               { return (uint32_t)sys_rand(); }
uint64_t rand64(void)               { return sys_rand(); }
void     pcspk_beep(uint32_t hz, uint32_t ms) { sys_beep(hz, ms); }
void rtc_read(rtc_time_t *out) {
    smol_rtc_t t; sys_rtc_read(&t);
    out->year = t.year; out->month = t.month; out->day = t.day;
    out->hour = t.hour; out->minute = t.minute; out->second = t.second;
}
uint64_t rtc_unix_now(void)         { return sys_rtc_now(); }
int      boot_text_only(void)       { return 0; }
uint64_t pmm_free_count_frames(void) { smol_sysinfo_t si; sys_sysinfo(&si); return si.mem_free_frames; }
uint64_t pmm_total_frames(void)      { smol_sysinfo_t si; sys_sysinfo(&si); return si.mem_total_frames; }
int      proc_spawn_user(const char *exe, const char *arg) { return sys_spawn(exe, arg); }

// ----------------------------------------------------------------------
// files
// ----------------------------------------------------------------------
static fs_file_t g_slots[FS_MAX_FILES];

int fs_read(const char *name, void *out, uint32_t cap)            { return (int)sys_fsread(name, out, cap); }
int fs_write(const char *name, const void *data, uint32_t size)   { return (int)sys_fswrite(name, data, size); }
int fs_unlink(const char *name)                                   { return (int)sys_fsunlink(name); }
int fs_uses_disk(void)                                            { uint32_t d[4] = {0}; sys_disk_info(d); return d[0] != 0; }

fs_file_t *fs_find(const char *name) {
    smol_stat_t st;
    if (sys_fsstat(name, &st) < 0) return 0;
    fs_file_t *f = &g_slots[0];
    memset(f, 0, sizeof(*f));
    strncpy(f->name, name, FS_MAX_NAME - 1);
    int n = (int)sys_fsread(name, f->data, FS_MAX_SIZE);
    f->size = n < 0 ? 0 : (uint32_t)n;
    f->used = 1;
    f->readonly = st.readonly || st.size > FS_MAX_SIZE;
    return f;
}

int fs_list(fs_file_t **out, int max) {
    static char names[FS_MAX_FILES * (FS_MAX_NAME + 1)];
    int got = (int)sys_fslist(names, sizeof(names));
    if (got < 0) return 0;
    int n = 0;
    char *save = 0;
    for (char *t = strtok_r(names, "\n", &save); t && n < max && n < FS_MAX_FILES; t = strtok_r(0, "\n", &save)) {
        fs_file_t *f = &g_slots[n];
        memset(f->name, 0, sizeof(f->name));
        strncpy(f->name, t, FS_MAX_NAME - 1);
        smol_stat_t st;
        f->size = sys_fsstat(t, &st) == 0 ? st.size : 0;
        f->used = 1;
        f->readonly = sys_fsstat(t, &st) == 0 ? (st.readonly || st.size > FS_MAX_SIZE) : 0;
        out[n++] = f;
    }
    return n;
}
