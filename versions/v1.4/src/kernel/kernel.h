// SmolOS shared kernel types and prototypes.

#ifndef SMOLOS_KERNEL_H
#define SMOLOS_KERNEL_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

// Boot info struct populated by stage2 at physical address 0x9000.
// Layout MUST match src/boot/stage2.asm.
//
// In graphics mode (the common case) fb_addr points at the VBE LFB,
// width/height are pixels, and bpp is 24 or 32.
//
// In v1.3 text-only fallback (BIOS rejected every VBE mode) bpp=0 and
// flags bit 0 is set; fb_addr=0xB8000, width=80 (columns), height=25
// (rows), pitch=160 (bytes per row). The kernel notices the flag and
// brings up a text shell instead of the graphical desktop.
#define BOOT_FLAG_TEXT_ONLY 0x1

typedef struct __attribute__((packed)) {
    uint64_t fb_addr;     // linear framebuffer / 0xB8000 physical address
    uint32_t pitch;       // bytes per scanline / per text row
    uint32_t width;       // pixels (graphics) or columns (text)
    uint32_t height;      // pixels (graphics) or rows    (text)
    uint32_t bpp;         // bits per pixel (24/32) or 0 in text mode
    uint32_t flags;       // BOOT_FLAG_*
    uint32_t mmap_addr;   // physical addr of mmap_entry_t[] from INT 15h E820
    uint32_t mmap_count;  // number of entries (0 = no map; PMM falls back)
} boot_info_t;

// One entry of the BIOS E820 memory map, as captured by stage2. Layout
// matches the on-disk INT 15h record (ACPI 3.0+ — first 20 bytes are
// the legacy struct; +20 is the extended attribute word).
//
// type values per ACPI:
//   1 = usable RAM
//   2 = reserved
//   3 = ACPI reclaimable
//   4 = ACPI NVS
//   5 = bad memory
typedef struct __attribute__((packed)) {
    uint64_t base;
    uint64_t length;
    uint32_t type;
    uint32_t attrs;
} mmap_entry_t;
#define MMAP_TYPE_USABLE 1

// Color helpers — input is 0xRRGGBB.
typedef uint32_t color_t;

#define COL_BLACK      0x000000
#define COL_WHITE      0xFFFFFF
#define COL_LIGHT_GRAY 0xC0C0C0
#define COL_GRAY       0x808080
#define COL_DARK_GRAY  0x404040
#define COL_TEAL       0x008080
#define COL_BLUE       0x0000A8
#define COL_LIGHT_BLUE 0x1084D0
#define COL_ELECTRIC   0x1E90FF
#define COL_RED        0xC00000
#define COL_YELLOW     0xFFFF00
#define COL_GREEN      0x008000

// v1.0 Ubuntu-Edition palette. The desktop chrome — wallpaper, title
// bars, taskbar, Start menu accent — is rebuilt from these so the
// running OS looks like an Ubuntu desktop rather than the Win98 default.
// Source values are the canonical Ubuntu brand colours (aubergine /
// orange) from design.ubuntu.com.
#define COL_AUBERGINE      0x2C001E   // primary background / chrome
#define COL_AUBERGINE_DARK 0x1F0014
#define COL_AUBERGINE_MID  0x5E2750   // gradient highlight
#define COL_UBUNTU_ORANGE  0xE95420   // accent / Start button
#define COL_UBUNTU_ORANGE_LT 0xF29153
#define COL_WARM_GREY      0x333333   // taskbar text background
#define COL_COOL_GREY      0xAEA79F   // inactive chrome
#define COL_LAUNCHER_BG    0x1A0010   // Unity launcher dark

// Keyboard special key codes (returned by kbd_getc / kbd_poll).
#define KEY_BACKSPACE 0x08
#define KEY_ENTER     0x0A
#define KEY_ESC       0x1B
#define KEY_TAB       0x09
// Extended keys (synthesised from PS/2 0xE0-prefixed scancodes). Picked
// from the C0 control range so they round-trip as `char` and don't
// collide with ASCII printable characters.
#define KEY_UP        0x11
#define KEY_DOWN      0x12
#define KEY_LEFT      0x13
#define KEY_RIGHT     0x14
#define KEY_HOME      0x02
#define KEY_END       0x05
#define KEY_PGUP      0x10
#define KEY_PGDN      0x0F
#define KEY_DELETE    0x7F

// ----- string.c -----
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

// ----- serial.c / printf.c -----
void serial_init(void);
void serial_putc(char c);
void serial_puts(const char *s);
void kprintf(const char *fmt, ...);
int  ksnprintf(char *out, size_t cap, const char *fmt, ...);

// ----- isr frame (shared with panic) -----
// Layout matches what isr_common pushes (see src/kernel/isr_stubs.asm).
typedef struct __attribute__((packed)) {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t vector;
    uint64_t error;
    uint64_t rip;
    uint64_t cs;
    uint64_t rflags;
    uint64_t rsp;
    uint64_t ss;
} isr_frame_t;

// ----- panic.c -----
// `panic` is a macro that stamps __FILE__/__LINE__ into the dump.
// panic_at captures live registers via inline asm and renders.
// panic_from_exception is called by isr.c with the saved frame so the
// dump shows the actual values at the fault, not panic_at's own.
void panic_at(const char *file, int line, const char *msg) __attribute__((noreturn));
void panic_from_exception(const isr_frame_t *f, const char *file,
                          int line, const char *msg) __attribute__((noreturn));
#define panic(msg) panic_at(__FILE__, __LINE__, (msg))

// ----- mem.c -----
#define PAGE_SIZE 4096
void     pmm_init(void);
void     pmm_consume_e820(const mmap_entry_t *entries, uint32_t n);
void     pmm_reserve_range(uint64_t pa, uint64_t size);
uint64_t pmm_alloc_frame(void);
void     pmm_free_frame(uint64_t pa);
uint64_t pmm_free_count_frames(void);
uint64_t pmm_total_frames(void);
void     kheap_init(void);
void    *kmalloc(size_t n);
void    *kzalloc(size_t n);
void     kfree(void *p);
uint64_t kheap_total_bytes(void);
uint64_t kheap_used_bytes(void);

// ----- boot mode query (set by gfx_init based on boot_info flags) -----
int      boot_text_only(void);

// ----- tcon.c — VGA text-mode console (only used when text_only) -----
void     tcon_init(boot_info_t *bi);
void     tcon_clear(void);
void     tcon_putc(char c);
void     tcon_puts(const char *s);
void     tcon_set_attr(uint8_t attr);   // colour byte (0x0F = white on black)

// ----- gfx.c -----
void     gfx_init(boot_info_t *);
uint32_t gfx_w(void);
uint32_t gfx_h(void);
uint64_t gfx_fb_phys(void);
uint64_t gfx_fb_size(void);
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
void     gfx_dotted_rect(int x, int y, int w, int h, color_t c);
void     gfx_text_clip(int x, int y, int maxw, const char *s, color_t fg, color_t bg, int scale);
int      gfx_text_width(const char *s, int scale);

// ----- mouse.c / cursor.c -----
typedef struct {
    int     x, y;
    uint8_t buttons;            // bit0 left, bit1 right, bit2 middle
    uint8_t dirty;
} mouse_state_t;
extern mouse_state_t g_mouse;
void mouse_init(void);
void mouse_irq_handler(void);
void cursor_save_under(int x, int y);
void cursor_restore(void);
void cursor_draw_at(int x, int y);
void cursor_tick(void);
int  cursor_inside(int x, int y, int w, int h);

// ----- kbd.c -----
char kbd_getc(void);
char kbd_poll(void);
void kbd_irq_install(void);
void kbd_push(char c);

// ----- gdt.c / idt.c / pic.c / pit.c -----
void gdt_init(void);
void tss_set_kernel_stack(uint64_t rsp0);
void idt_init(void);
void pic_remap(void);
void pic_send_eoi(uint8_t irq);
void pic_mask(uint8_t irq);
void pic_unmask(uint8_t irq);
void pit_init(uint32_t hz);
uint64_t pit_ticks(void);
uint64_t pit_irq_count(void);

// ----- task.c -----
typedef struct task task_t;
void   sched_init(void);
task_t *task_spawn_kernel(const char *name, void (*entry)(void *), void *arg);
task_t *task_spawn_user(const char *name, uint64_t entry,
                        uint64_t pml4_pa, uint64_t user_rsp);
void   sched_yield(void);
void   sched_tick(void);
void   sched_start(void) __attribute__((noreturn));
task_t *task_current(void);
const char *task_name(task_t *t);
int    task_id(task_t *t);
int    task_count(void);
void   task_list_snapshot(int *ids, const char **names, int max);
void   task_exit(void) __attribute__((noreturn));
void   task_kill_current(const char *reason) __attribute__((noreturn));
int    task_addr_is_stack_overflow(uint64_t addr);
void   task_sleep_ms(uint32_t ms);

// ----- vmm.c / usermode.c -----
uint64_t vmm_new_address_space(void);
void     vmm_destroy_address_space(uint64_t pml4_pa);
void     vmm_map(uint64_t pml4_pa, uint64_t va, uint64_t pa, uint64_t flags);
uint64_t vmm_kernel_pml4(void);
void     usermode_jump(uint64_t entry, uint64_t user_stack) __attribute__((noreturn));

// ----- syscall.c -----
void syscall_init(void);

// ----- fs.c -----
#define FS_MAX_FILES 32
#define FS_MAX_NAME  32
#define FS_MAX_SIZE  4096
typedef struct {
    char     name[FS_MAX_NAME];
    uint8_t  data[FS_MAX_SIZE];
    uint32_t size;
    uint8_t  used;
} fs_file_t;
void       fs_init(void);
fs_file_t *fs_find(const char *name);
fs_file_t *fs_create(const char *name);
int        fs_write(const char *name, const void *data, uint32_t size);
int        fs_read(const char *name, void *out, uint32_t cap);
int        fs_unlink(const char *name);
int        fs_list(fs_file_t **out, int max);
int        fs_uses_disk(void);

// ----- shell.c -----
void shell_main(void *arg);

// ----- cpu.c -----
void        cpu_init(void);
const char *cpu_vendor(void);
const char *cpu_brand(void);
int         cpu_has_sse(void);
int         cpu_has_sse2(void);
int         cpu_has_avx(void);
int         cpu_has_rdrand(void);
int         cpu_has_hypervisor(void);
int         cpu_has_smep(void);
int         cpu_has_smap(void);
int         cpu_has_nx(void);

// ----- rtc.c -----
typedef struct {
    int year;
    int month;     // 1..12
    int day;       // 1..31
    int hour;      // 0..23
    int minute;
    int second;
} rtc_time_t;
void     rtc_init(void);
void     rtc_read(rtc_time_t *out);
uint64_t rtc_unix(const rtc_time_t *t);
static inline uint64_t rtc_unix_now(void) {
    rtc_time_t t; rtc_read(&t); return rtc_unix(&t);
}

// ----- pcspk.c -----
void     pcspk_init(void);
void     pcspk_on(uint32_t hz);
void     pcspk_off(void);
void     pcspk_beep(uint32_t hz, uint32_t ms);
uint32_t pcspk_note_hz(int midi);

// ----- rand.c -----
void     rand_init(void);
void     rand_seed(uint64_t s);
uint64_t rand64(void);
uint32_t rand32(void);
uint32_t rand_range(uint32_t lo, uint32_t hi);

// ----- power.c -----
void power_off(void)    __attribute__((noreturn));
void power_reboot(void) __attribute__((noreturn));

// ----- pci.c -----
typedef struct {
    uint8_t  bus, slot, fn;
    uint16_t vendor, device;
    uint8_t  class_, subclass, prog_if, revision;
    const char *name;
} pci_dev_t;
void            pci_init(void);
int             pci_count(void);
const pci_dev_t *pci_at(int i);
const char     *pci_vendor_name(uint16_t vendor);
uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t fn, uint8_t off);
uint16_t pci_read16(uint8_t bus, uint8_t slot, uint8_t fn, uint8_t off);
uint8_t  pci_read8 (uint8_t bus, uint8_t slot, uint8_t fn, uint8_t off);

// ----- ata.c -----
void        ata_init(void);
int         ata_present(void);
uint32_t    ata_total_sectors(void);
const char *ata_model(void);
int         ata_read_sectors(uint32_t lba, uint32_t count, void *buf);
int         ata_write_sectors(uint32_t lba, uint32_t count, const void *buf);

// ----- smolfs.c -----
typedef struct {
    char     name[FS_MAX_NAME];
    uint32_t size;
    uint32_t mtime;
} sfs_stat_t;
int      sfs_mount(void);
int      sfs_mounted(void);
uint32_t sfs_total_blocks(void);
uint32_t sfs_used_blocks(void);
uint32_t sfs_inode_count(void);
uint32_t sfs_used_inodes(void);
uint32_t sfs_mount_count(void);
int      sfs_write(const char *name, const void *data, uint32_t size);
int      sfs_read(const char *name, void *out, uint32_t cap);
int      sfs_unlink(const char *name);
int      sfs_stat_at(int idx, sfs_stat_t *out);
int      sfs_sync_clean(void);

#endif
