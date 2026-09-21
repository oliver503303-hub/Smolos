// SmolOS shared kernel types and prototypes.

#ifndef SMOLOS_KERNEL_H
#define SMOLOS_KERNEL_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

// Boot info struct populated by stage2 at physical address 0x0C00 (passed in RDI).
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
    uint32_t boot_drive;  // BIOS drive number stage1 was loaded from (0x80 disk, 0xE0.. CD)
    uint32_t boot_sector_size; // 512 (disk) or 2048 (El Torito CD)
    uint32_t boot_lba_base;    // LBA of the boot image on the device (0 on a disk)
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
#define COL_LIGHT_GRAY 0xECE9D8   // = COL_XP_FACE: dialog face
#define COL_SILVER     0xC0C0C0   // classic 3-D grey (Paint palette etc.)
#define COL_GRAY       0x808080
#define COL_DARK_GRAY  0x404040
#define COL_TEAL       0x008080
#define COL_BLUE       0x0000A8
#define COL_LIGHT_BLUE 0x1084D0
#define COL_ELECTRIC   0x1E90FF
#define COL_RED        0xC00000
#define COL_YELLOW     0xFFFF00
#define COL_GREEN      0x008000

// Classic-XP-style ("Luna"-inspired) palette. Every piece of desktop
// chrome — wallpaper tint, title bars, taskbar, Start menu, buttons,
// menus, the Welcome screen — is built from these. The values are our
// own picks in the spirit of the early-2000s blue/green look; nothing
// here is copied artwork.
#define COL_XP_FACE        0xECE9D8   // dialog / panel face (beige)
#define COL_XP_FACE_DK     0xD4D0C8   // face shadow
#define COL_XP_FACE_LT     0xF7F5EE   // face highlight
#define COL_XP_BLUE        0x0A246A   // deep navy (selected text bg etc.)
#define COL_XP_TITLE_A     0x0058EE   // active title bar gradient start
#define COL_XP_TITLE_B     0x3A93FF   // active title bar gradient end
#define COL_XP_TITLE_C     0x0A48DB   // active title bar lower edge
#define COL_XP_FRAME       0x0831D9   // window frame blue
#define COL_XP_FRAME_LT    0x3D8BF0   // frame inner highlight
#define COL_XP_INACT_A     0x7A96DF   // inactive title bar gradient start
#define COL_XP_INACT_B     0xA5B8EA   // inactive title bar gradient end
#define COL_XP_INACT_FRAME 0x7697E5
#define COL_XP_CLOSE       0xD75434   // close button red
#define COL_XP_CLOSE_LT    0xE8836B
#define COL_XP_CLOSE_DK    0xB0331A
#define COL_XP_BTN_BLUE    0x3C7FFF   // min/max button face
#define COL_XP_BTN_BLUE_DK 0x1C4FD0
#define COL_XP_TASKBAR_A   0x245EDC   // taskbar gradient top
#define COL_XP_TASKBAR_B   0x3168D5   // taskbar gradient middle
#define COL_XP_TASKBAR_C   0x1941A5   // taskbar bottom edge
#define COL_XP_TASKBAR_HL  0x3F8CF3   // taskbar top highlight line
#define COL_XP_TRAY        0x0F8AE8   // system tray light blue
#define COL_XP_TRAY_DK     0x0B6DC0
#define COL_XP_START_A     0x3C8F2A   // start button green top
#define COL_XP_START_B     0x2E7B1F   // start button green bottom
#define COL_XP_START_HL    0x6FCF55
#define COL_XP_START_DK    0x1E5A12
#define COL_XP_PILL        0x3C81F3   // taskbar button face
#define COL_XP_PILL_DN     0x1E52B7   // pressed (focused) taskbar button
#define COL_XP_PILL_HL     0x5AA0FF
#define COL_XP_MENU_BG     0xFFFFFF   // menu / start-menu left column
#define COL_XP_MENU_RIGHT  0xD3E5FA   // start-menu right column
#define COL_XP_MENU_BORDER 0xACA899   // context / popup menu border
#define COL_XP_MENU_SEP    0xC5D6E9
#define COL_XP_HILITE      0x316AC5   // menu selection blue
#define COL_XP_SM_HEAD_A   0x1B55C7   // start menu header gradient
#define COL_XP_SM_HEAD_B   0x3A8AF0
#define COL_XP_SM_FOOT     0x3F8CF3
#define COL_XP_SM_BORDER   0x1B4FBF
#define COL_XP_BTN_BORDER  0x003C74   // Luna push-button outline
#define COL_XP_BTN_HL      0xFFC73C   // Luna button hover glow (orange)
#define COL_XP_FIELD_BRD   0x7F9DB9   // edit-control border
#define COL_XP_TEXT_DIS    0xACA899   // disabled text
#define COL_XP_WELCOME_A   0x5A7EDC   // Welcome screen background
#define COL_XP_WELCOME_B   0x3B6EE0
#define COL_XP_WELCOME_BAND 0x00309C  // Welcome screen top/bottom bands
#define COL_XP_WELCOME_LINE 0xF0A030  // orange separator line
#define COL_XP_BSOD        0x0000AA   // blue-screen background

// Aliases kept for older call sites that still name the previous
// theme's colours. They now map onto the blue/beige palette so any app
// that reaches for them stays on-theme.
#define COL_AUBERGINE        COL_XP_TITLE_A
#define COL_AUBERGINE_DARK   COL_XP_BLUE
#define COL_AUBERGINE_MID    COL_XP_TITLE_B
#define COL_UBUNTU_ORANGE    COL_XP_START_A
#define COL_UBUNTU_ORANGE_LT COL_XP_START_HL
#define COL_WARM_GREY        0x333333
#define COL_COOL_GREY        COL_XP_MENU_BORDER
#define COL_LAUNCHER_BG      COL_XP_TASKBAR_C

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
uint64_t pmm_alloc_contig(uint64_t n);          // n contiguous frames, not zeroed
void     pmm_free_contig(uint64_t pa, uint64_t n);
int      pmm_addr_in_range(uint64_t pa);

// ----- kheap.c -----
#include "kheap.h"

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

// Palettised run-length-encoded image (generated by tools/img2c.py).
// `rle` is a stream of (count, palette index) byte pairs; runs never
// cross a row. `transparent` is a palette index the blitter skips, or
// 0xFFFF for fully opaque images.
typedef struct {
    uint16_t       w, h;
    uint16_t       ncol;
    uint16_t       transparent;
    const uint8_t *pal;        // ncol * 3 bytes, RGB
    const uint8_t *rle;
    uint32_t       rle_len;
} smol_img_t;
// Draw an image 1:1 at (x, y), honouring transparency.
void     gfx_image_draw(int x, int y, const smol_img_t *img);
// Decode an image to 8-bit palette indices (out must hold w*h bytes).
// Returns 0 on success, -1 if the stream is malformed.
int      gfx_image_decode(const smol_img_t *img, uint8_t *out, size_t cap);
// Copy a block of 0xRRGGBB pixels (src_stride in pixels) to the
// framebuffer, clipping to the screen. Much faster than put_px loops.
void     gfx_blit32(int x, int y, int w, int h, const uint32_t *src, int src_stride);
// Framebuffer depth in bits (24 or 32; 0 in text-only mode).
uint32_t gfx_bpp(void);
// Text with a 1px dark drop shadow (desktop icon labels) and pseudo-bold.
void     gfx_text_shadow(int x, int y, const char *s, color_t fg, color_t shadow, int scale);
void     gfx_text_bold(int x, int y, const char *s, color_t fg, int scale);
// Vertical gradient fill (top colour a -> bottom colour b).
void     gfx_gradient_v(int x, int y, int w, int h, color_t a, color_t b);
// Filled rectangle with rounded corners of radius r (r <= 8).
void     gfx_fill_round(int x, int y, int w, int h, int r, color_t c);
void     gfx_gradient_v_round(int x, int y, int w, int h, int r, int corners, color_t a, color_t b);

// Assets (src/kernel/asset_*.c, generated).
extern const smol_img_t img_wallpaper, img_userpic;
extern const smol_img_t icon_mycomputer_32, icon_mydocs_32, icon_recycle_32,
    icon_network_32, icon_notepad_32, icon_calculator_32, icon_paint_32,
    icon_minesweeper_32, icon_solitaire_32, icon_terminal_32,
    icon_controlpanel_32, icon_help_32, icon_run_32, icon_search_32,
    icon_logoff_32, icon_poweroff_32, icon_games_32, icon_user_32,
    icon_clock_32, icon_wordpad_32;
extern const smol_img_t icon_mycomputer_16, icon_mydocs_16, icon_recycle_16,
    icon_network_16, icon_notepad_16, icon_calculator_16, icon_paint_16,
    icon_minesweeper_16, icon_solitaire_16, icon_terminal_16,
    icon_controlpanel_16, icon_help_16, icon_run_16, icon_search_16,
    icon_logoff_16, icon_poweroff_16, icon_games_16, icon_user_16,
    icon_clock_16, icon_wordpad_16;

// ----- mouse.c / cursor.c -----
// Written by the IRQ12 handler, read by the WM task: every field is
// volatile so the compiler reloads them, and readers snapshot x/y/buttons
// once per tick.
typedef struct {
    volatile int     x, y;
    volatile uint8_t buttons;   // bit0 left, bit1 right, bit2 middle
    volatile uint8_t dirty;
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
    uint8_t  readonly;   // on-disk file exceeds FS_MAX_SIZE: mirror is a truncated view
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
int      sfs_stat(const char *name, sfs_stat_t *out);   // by name
int      sfs_sync_clean(void);
int      sfs_mkfs(void);

// ----- setup.c — installer (CD boot) and first-boot account -----
int         setup_should_run(const boot_info_t *bi);
void        setup_run(const boot_info_t *bi);
int         setup_first_boot(void);             // loads setup.cfg; 1 = run setup_oobe
void        setup_oobe(char *user_out, int user_max);
const char *setup_computer_name(void);
const char *setup_account_name(void);           // 0 when no account was set up
int         setup_check_password(const char *user, const char *pw);

#endif
