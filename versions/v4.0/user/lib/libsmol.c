// SmolOS user runtime — strings, printf, heap, time, files.
//
// The beginnings of the libc (roadmap item 3): everything here is
// freestanding and talks to the kernel only through syscall.h.

#include "kernel.h"
#include "syscall.h"

// ----------------------------------------------------------------------
// memory / strings
// ----------------------------------------------------------------------
void *memset(void *dst, int v, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++) p[i] = (uint8_t)v;
    return dst;
}
void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst; const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
    return dst;
}
void *memmove(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst; const uint8_t *s = (const uint8_t *)src;
    if (d == s || n == 0) return dst;
    if (d < s) { for (size_t i = 0; i < n; i++) d[i] = s[i]; }
    else       { for (size_t i = n; i-- > 0; ) d[i] = s[i]; }
    return dst;
}
int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
    for (size_t i = 0; i < n; i++) if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (uint8_t)*a - (uint8_t)*b;
}
int strncmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return (uint8_t)a[i] - (uint8_t)b[i];
        if (!a[i]) return 0;
    }
    return 0;
}
char *strcpy(char *dst, const char *src) { char *d = dst; while ((*d++ = *src++)) {} return dst; }
char *strncpy(char *dst, const char *src, size_t n) {
    size_t i = 0;
    for (; i < n && src[i]; i++) dst[i] = src[i];
    for (; i < n; i++) dst[i] = 0;
    return dst;
}
char *strchr(const char *s, int c) {
    for (; *s; s++) if (*s == (char)c) return (char *)s;
    return c == 0 ? (char *)s : 0;
}
char *strtok_r(char *s, const char *delim, char **save) {
    if (!s) s = *save;
    if (!s) return 0;
    while (*s && strchr(delim, *s)) s++;
    if (!*s) { *save = 0; return 0; }
    char *start = s;
    while (*s && !strchr(delim, *s)) s++;
    if (*s) { *s = 0; *save = s + 1; } else *save = 0;
    return start;
}

// ----------------------------------------------------------------------
// printf
// ----------------------------------------------------------------------
typedef struct { char *out; size_t cap, len; } sink_t;
static void emit(sink_t *k, char c) { if (k->len + 1 < k->cap) k->out[k->len] = c; k->len++; }
static void emit_num(sink_t *k, uint64_t v, int base, int upper, int width, char pad, int neg) {
    char buf[32]; int n = 0;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    if (v == 0) buf[n++] = '0';
    while (v && n < 31) { buf[n++] = digits[v % base]; v /= base; }
    if (neg && pad == '0') { emit(k, '-'); width--; }
    else if (neg) buf[n++] = '-';
    while (n < width && n < 31) buf[n++] = pad;
    while (n--) emit(k, buf[n]);
}

int kvsnprintf(char *out, size_t cap, const char *fmt, __builtin_va_list ap) {
    sink_t k = { out, cap, 0 };
    for (; *fmt; fmt++) {
        if (*fmt != '%') { emit(&k, *fmt); continue; }
        fmt++;
        char pad = ' '; int width = 0, longs = 0;
        if (*fmt == '0') { pad = '0'; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') { width = width * 10 + (*fmt - '0'); fmt++; }
        while (*fmt == 'l' || *fmt == 'z') { longs++; fmt++; }
        switch (*fmt) {
            case 'c': emit(&k, (char)__builtin_va_arg(ap, int)); break;
            case 's': {
                const char *s = __builtin_va_arg(ap, const char *);
                if (!s) s = "(null)";
                int l = (int)strlen(s);
                for (int i = l; i < width; i++) emit(&k, ' ');
                while (*s) emit(&k, *s++);
                break;
            }
            case 'd': case 'i': {
                int64_t v = longs ? __builtin_va_arg(ap, int64_t) : (int64_t)__builtin_va_arg(ap, int);
                int neg = v < 0; uint64_t u = neg ? (uint64_t)(-(v + 1)) + 1 : (uint64_t)v;
                emit_num(&k, u, 10, 0, width, pad, neg); break; }
            case 'u': { uint64_t v = longs ? __builtin_va_arg(ap, uint64_t) : (uint64_t)__builtin_va_arg(ap, unsigned);
                        emit_num(&k, v, 10, 0, width, pad, 0); break; }
            case 'x': case 'X': { uint64_t v = longs ? __builtin_va_arg(ap, uint64_t) : (uint64_t)__builtin_va_arg(ap, unsigned);
                        emit_num(&k, v, 16, *fmt == 'X', width, pad, 0); break; }
            case 'p': { uint64_t v = (uint64_t)(uintptr_t)__builtin_va_arg(ap, void *);
                        emit(&k, '0'); emit(&k, 'x'); emit_num(&k, v, 16, 0, 16, '0', 0); break; }
            case '%': emit(&k, '%'); break;
            case 0:   fmt--; break;
            default:  emit(&k, '%'); emit(&k, *fmt); break;
        }
    }
    if (cap) out[k.len < cap ? k.len : cap - 1] = 0;
    return (int)(k.len < cap ? k.len : cap - 1);
}

int ksnprintf(char *out, size_t cap, const char *fmt, ...) {
    __builtin_va_list ap; __builtin_va_start(ap, fmt);
    int n = kvsnprintf(out, cap, fmt, ap);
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
// heap: first-fit free list over brk, coalescing on free
// ----------------------------------------------------------------------
typedef struct blk { size_t size; int free; struct blk *next; } blk_t;   // 24 bytes; payload 16-aligned after 32
#define BLK_HDR 32
static blk_t *g_head;
static uint64_t g_brk;

static blk_t *heap_grow(size_t need) {
    if (!g_brk) g_brk = sys_brk(0);
    size_t chunk = need + BLK_HDR;
    if (chunk < 64 * 1024) chunk = 64 * 1024;
    chunk = (chunk + 4095) & ~(size_t)4095;
    uint64_t old = g_brk;
    uint64_t nb = sys_brk(old + chunk);
    if (nb < old + chunk) return 0;
    g_brk = nb;
    blk_t *b = (blk_t *)(uintptr_t)old;
    b->size = chunk - BLK_HDR; b->free = 1; b->next = 0;
    if (!g_head) g_head = b;
    else { blk_t *t = g_head; while (t->next) t = t->next; t->next = b; }
    return b;
}

void *kmalloc(size_t n) {
    if (n == 0) return 0;
    n = (n + 15) & ~(size_t)15;
    blk_t *b = g_head;
    for (;;) {
        for (; b; b = b->next) if (b->free && b->size >= n) break;
        if (b) break;
        b = heap_grow(n);
        if (!b) return 0;
    }
    if (b->size >= n + BLK_HDR + 16) {
        blk_t *rest = (blk_t *)((uint8_t *)b + BLK_HDR + n);
        rest->size = b->size - n - BLK_HDR; rest->free = 1; rest->next = b->next;
        b->size = n; b->next = rest;
    }
    b->free = 0;
    void *p = (uint8_t *)b + BLK_HDR;
    memset(p, 0, b->size);
    return p;
}
void *kzalloc(size_t n) { return kmalloc(n); }
void kfree(void *p) {
    if (!p) return;
    blk_t *b = (blk_t *)((uint8_t *)p - BLK_HDR);
    b->free = 1;
    for (blk_t *t = g_head; t; t = t->next) {
        while (t->free && t->next && t->next->free &&
               (uint8_t *)t + BLK_HDR + t->size == (uint8_t *)t->next) {
            t->size += BLK_HDR + t->next->size;
            t->next = t->next->next;
        }
    }
}
void *krealloc(void *p, size_t n) {
    if (!p) return kmalloc(n);
    if (n == 0) { kfree(p); return 0; }
    blk_t *b = (blk_t *)((uint8_t *)p - BLK_HDR);
    if (b->size >= n) return p;
    void *q = kmalloc(n);
    if (!q) return 0;
    memcpy(q, p, b->size);
    kfree(p);
    return q;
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
