// SmolOS user runtime — the app-facing API.
//
// This header deliberately has the same name and the same function
// names as the kernel's kernel.h, so an application written against
// the in-kernel API (src/kernel/app_*.c up to v3.3) builds unchanged as
// a user-space process: drawing calls land in the window's back-buffer,
// files and clocks become system calls, kmalloc is a per-process heap.
// See user/lib/*.c for what each one does.

#ifndef SMOLOS_USER_KERNEL_H
#define SMOLOS_USER_KERNEL_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "smolos/abi.h"
#include "smolos/colors.h"
#include "smolos/keys.h"

// ----- string / memory (libsmol.c) -----
void  *memset(void *dst, int v, size_t n);
void  *memcpy(void *dst, const void *src, size_t n);
void  *memmove(void *dst, const void *src, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);
char  *strcpy(char *dst, const char *src);
char  *strncpy(char *dst, const char *src, size_t n);
char  *strchr(const char *s, int c);
char  *strtok_r(char *s, const char *delim, char **save);

// ----- formatted output (libsmol.c) -----
void kprintf(const char *fmt, ...);                       // to the serial log
int  ksnprintf(char *out, size_t cap, const char *fmt, ...);
int  kvsnprintf(char *out, size_t cap, const char *fmt, __builtin_va_list ap);

// ----- heap (libsmol.c) -----
void *kmalloc(size_t n);          // zero-filled, like the kernel's
void *kzalloc(size_t n);
void *krealloc(void *p, size_t n);
void  kfree(void *p);

// ----- time / misc (libsmol.c) -----
uint64_t pit_ticks(void);         // 100 Hz
void     task_sleep_ms(uint32_t ms);
uint32_t rand32(void);
uint64_t rand64(void);
void     pcspk_beep(uint32_t hz, uint32_t ms);
typedef struct { int year, month, day, hour, minute, second; } rtc_time_t;
void     rtc_read(rtc_time_t *out);
uint64_t rtc_unix_now(void);
int      boot_text_only(void);
uint64_t pmm_free_count_frames(void);
uint64_t pmm_total_frames(void);
int      proc_spawn_user(const char *exe, const char *arg);   // start another program

// ----- files (libsmol.c; the kernel's fs.c through syscalls) -----
#define FS_MAX_FILES 32
#define FS_MAX_NAME  32
#define FS_MAX_SIZE  4096
typedef struct {
    char     name[FS_MAX_NAME];
    uint8_t  data[FS_MAX_SIZE];
    uint32_t size;
    uint8_t  used;
    uint8_t  readonly;
} fs_file_t;
fs_file_t *fs_find(const char *name);          // loads the file into a static slot
int        fs_write(const char *name, const void *data, uint32_t size);
int        fs_read(const char *name, void *out, uint32_t cap);
int        fs_unlink(const char *name);
int        fs_list(fs_file_t **out, int max);  // names + sizes (data not loaded)
int        fs_uses_disk(void);

// ----- graphics (ugfx.c) — draw into the current window's back-buffer -----
uint32_t gfx_w(void);             // screen size (for centring windows)
uint32_t gfx_h(void);
void     gfx_clear(color_t);
void     gfx_fill(int, int, int, int, color_t);
void     gfx_rect(int, int, int, int, color_t);
void     gfx_bevel(int, int, int, int, bool);
void     gfx_hline(int, int, int, color_t);
void     gfx_vline(int, int, int, color_t);
void     gfx_text(int, int, const char *, color_t, color_t, int);
void     gfx_text_t(int, int, const char *, color_t, int);
void     gfx_char(int, int, char, color_t, color_t, int);
void     gfx_put_px(int x, int y, color_t c);
color_t  gfx_get_px(int x, int y);
void     gfx_gradient_h(int x, int y, int w, int h, color_t a, color_t b);
void     gfx_gradient_v(int x, int y, int w, int h, color_t a, color_t b);
void     gfx_dotted_rect(int x, int y, int w, int h, color_t c);
void     gfx_text_clip(int x, int y, int maxw, const char *s, color_t fg, color_t bg, int scale);
int      gfx_text_width(const char *s, int scale);
void     gfx_fill_round(int x, int y, int w, int h, int r, color_t c);
void     gfx_gradient_v_round(int x, int y, int w, int h, int r, int corners, color_t a, color_t b);
void     gfx_text_shadow(int x, int y, const char *s, color_t fg, color_t shadow, int scale);
void     gfx_text_bold(int x, int y, const char *s, color_t fg, int scale);
void     gfx_blit32(int x, int y, int w, int h, const uint32_t *src, int src_stride);
uint32_t gfx_bpp(void);
typedef struct {
    uint16_t       w, h;
    uint16_t       ncol;
    uint16_t       transparent;
    const uint8_t *pal;
    const uint8_t *rle;
    uint32_t       rle_len;
} smol_img_t;
void     gfx_image_draw(int x, int y, const smol_img_t *img);
int      gfx_image_decode(const smol_img_t *img, uint8_t *out, size_t cap);
// Runtime-internal: point the gfx layer at a window's buffer.
void     ugfx_set_target(uint32_t *fb, int stride, int ox, int oy, int cw, int ch);

#define PAGE_SIZE 4096

#endif
