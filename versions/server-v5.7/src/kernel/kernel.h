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

#include "smolos/colors.h"
#include "smolos/keys.h"

// ----- string.c -----
void  *memset(void *dst, int v, size_t n);
void  *memcpy(void *dst, const void *src, size_t n);
void  *memmove(void *dst, const void *src, size_t n);
void   page_zero(void *page);          // v5.6: one page-aligned 4 KiB page to zero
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
// Physical RAM below PMM_LOW_LIMIT is identity-mapped in every address
// space; everything above is reachable by the kernel only through the
// physmap at PHYSMAP_BASE (PML4 entry PHYSMAP_PML4_IDX, shared).
#define PMM_LOW_LIMIT    0x40000000ULL
#define PHYSMAP_PML4_IDX 256
#define PHYSMAP_BASE     0xFFFF800000000000ULL
static inline void *pmm_p2v(uint64_t pa) {
    return (void *)(uintptr_t)(pa < PMM_LOW_LIMIT ? pa : PHYSMAP_BASE + pa);
}
void     pmm_init(void);
void     pmm_consume_e820(const mmap_entry_t *entries, uint32_t n);
void     pmm_init_physmap(void);                // after the E820 walk; maps all RAM
uint64_t pmm_physmap_pml4e(void);               // the PML4 entry every address space copies
uint64_t pmm_top(void);                         // end of usable RAM
void     pmm_reserve_range(uint64_t pa, uint64_t size);
uint64_t pmm_alloc_frame(void);                 // kernel use: low zone, identity, zeroed
uint64_t pmm_alloc_frame_user(void);            // process memory: high zone first, zeroed
void     pmm_free_frame(uint64_t pa);
uint64_t pmm_free_count_frames(void);
uint64_t pmm_total_frames(void);
uint64_t pmm_free_low_frames(void);
uint64_t pmm_free_high_frames(void);
uint64_t pmm_alloc_contig(uint64_t n);          // n contiguous low frames, not zeroed
uint64_t pmm_alloc_contig_user(uint64_t n);     // n contiguous frames, high zone first
void     pmm_free_contig(uint64_t pa, uint64_t n);
int      pmm_addr_in_range(uint64_t pa);        // low (identity) zone?
// v5.6 Phase 6: memory available to use: free, plus what the disk cache
// holds (it gives that back when memory is short). The other editions: free.
uint64_t mem_available_frames(void);
#ifdef SERVER_BUILD
uint64_t pmm_alloc_frame_cache(void);          // srv_bcache.c: a frame while more than the floor is free, not zeroed
uint64_t pmm_cache_floor(void);                // the floor (frames)
void     pmm_marks(uint64_t *reserve, uint64_t *low, uint64_t *high, uint64_t *floor);
uint64_t pmm_alloc_2m(void);                   // VM Station: 512 free frames, 2 MiB-aligned, high zone, not zeroed
#endif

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
    icon_clock_16, icon_wordpad_16,
    icon_browser_32, icon_browser_16;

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
// v5.6: at most this many cores are used (srv_smp.c; a machine with more
// starts only the first 8). A core's number (0 = the one that booted)
// comes from its task register: core n loads the TSS at 0x28 + 16 * n.
#define SMP_MAX 8
static inline int cpu_id(void) {
    uint16_t tr;
    __asm__ __volatile__("str %0" : "=r"(tr));
    return tr >= 0x28 ? (tr - 0x28) >> 4 : 0;
}
void gdt_init(void);
void gdt_add_cpu(int n, uint64_t stack_top, uint64_t df_top);
void gdt_load_cpu(int n);
void tss_set_kernel_stack(uint64_t rsp0);
void idt_init(void);
void idt_load_cpu(void);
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
task_t *task_spawn_kernel_on(const char *name, void (*entry)(void *), void *arg, int core);   // v5.6 Phase 4
int     sched_started(void);
int     task_is_idle(task_t *t);         // a core's idle task
#ifdef SERVER_BUILD
uint64_t irq_count(int core, int irq);   // v5.6 Phase 4: interrupts a core took on an ISA line (irq.c)
#endif
void    task_nap_until(volatile int *flag, uint32_t ms);   // v5.6 Phase 4: nap unless *flag is set (cleared)
#ifdef SERVER_BUILD
int     net_core(void);                  // v5.6 Phase 4: the network's core, 0 = core 0 with the rest (srv_smp.c)
#else
static inline int net_core(void) { return 0; }
#endif
#define TASK_NAME_MAX 24
// v5.6: the task starts BLOCKED, already tied to its process: the caller
// finishes its bookkeeping, then task_wake() lets it run
task_t *task_spawn_user(const char *name, uint64_t entry,
                        uint64_t pml4_pa, uint64_t user_rsp,
                        uint64_t arg0, uint64_t arg1, uint32_t uid, void *proc);
// v5.4: credentials (see task.c and users.c)
uint32_t task_uid(task_t *t);
void     task_set_uid(task_t *t, uint32_t uid);
uint32_t cred_current(void);          // the user the running task acts as (0 = SYSTEM)
uint32_t cred_enter_system(void);     // kernel code about to touch system files: returns the old user
void     cred_leave(uint32_t old);
void   task_set_proc(task_t *t, void *p);
void  *task_get_proc(task_t *t);
int    task_is_dead(task_t *t);
int    task_is_blocked(task_t *t);    // v5.1: parked in task_block_current() (holds no lock)
void   task_block_current(void);
void   task_wake(task_t *t);
void   task_wake_id(task_t *t, int id);   // v5.6: only if that slot still holds task `id` (see task.c)
void   task_kill_other(task_t *t);
void   sched_yield(void);
int    sched_running(void);           // v5.6 Phase 6: sched_start has run
void   sched_tick(void);
void   sched_start(void) __attribute__((noreturn));
// v5.6: cores (task.c, srv_smp.c)
task_t *task_spawn_idle(int core, void (*entry)(void *));   // a core's idle task
void   sched_preempt(void);           // this core's tick, or a wake-up from another core (interrupt handler)
void   sched_start_core(int core) __attribute__((noreturn));
void   task_hop(int core);            // move the running task to that core; it continues there
void   fpu_enable(void);              // SSE/x87 on for programs, on each core
void   sched_core_stats(int core, uint64_t *switches, uint64_t *busy, uint64_t *idle);
uint64_t sched_core_steals(int core);
unsigned sched_cores_with_pml4(uint64_t pml4);   // other cores with that address space loaded
int    smp_tlb_shootdown(uint64_t pml4);         // srv_smp.c: they drop its cached translations; 0 ok
// v5.6 Phase 3: programs on the other cores
int     sched_place_program(const char *name);   // v5.6: a new program's home core (Phase 5: by its name)
int    sched_offload_core(void);      // a core for a burst of computation, -1 with one core
int    task_offload_begin(void);      // move there for pure computation; returns where to come back to
void   task_offload_end(int back);
void   task_set_home(task_t *t, int core);
int    task_home(task_t *t);
int    task_pinned(task_t *t);             // v5.6 Phase 7: it runs only on its home core
void   task_rehome(task_t *t, int core);   // v5.6 Phase 5: a new home while it runs (a pin)
void   task_set_pinned(task_t *t, int on); // v5.6 Phase 5: a pinned program is never borrowed
void   sched_core_task(int core, char *out, int cap);
// v5.6 Phase 6 (measuring): task_hop's moves, [0] to core 0 and [1] to the
// other cores: how many, and their time in all and the longest (TSC cycles)
void   sched_hop_stats(uint64_t n[2], uint64_t tsc[2], uint64_t max[2]);
// the TSC's rate, measured against the PIT from early in the boot on
// (srv_smp.c, Server Edition only): 0 in the first 100 ms
uint64_t smp_tsc_khz(void);
uint64_t smp_tsc_us(uint64_t cycles);         // cycles -> microseconds (0 while the rate is unknown)
task_t *task_current(void);
const char *task_name(task_t *t);
int    task_id(task_t *t);
int    task_count(void);
void   task_list_snapshot(int *ids, const char **names, int max);
void   task_exit(void) __attribute__((noreturn));
void   task_kill_current(const char *reason) __attribute__((noreturn));
int    task_addr_is_stack_overflow(uint64_t addr);
void   task_sleep_ms(uint32_t ms);
void   task_nap_ms(uint32_t ms);          // v5.4: sleep, but task_wake() ends it early

// ----- vmm.c / usermode.asm (v4.0 per-process address spaces) -----
#define VMM_USER_LO 0x40000000ULL
#define VMM_USER_HI 0xC0000000ULL
uint64_t vmm_new_address_space(void);
void     vmm_destroy_address_space(uint64_t pml4_pa);
int      vmm_map(uint64_t pml4_pa, uint64_t va, uint64_t pa, uint64_t flags);
uint64_t vmm_unmap(uint64_t pml4_pa, uint64_t va);
uint64_t vmm_lookup(uint64_t pml4_pa, uint64_t va);
int      vmm_range_present(uint64_t pml4_pa, uint64_t va, uint64_t len);
int      vmm_user_va_ok(uint64_t va);
uint64_t vmm_kernel_pml4(void);
#ifdef SERVER_BUILD
uint64_t *vmm_pte(uint64_t pml4_pa, uint64_t va);        // v5.6 Phase 6: a program's page-table entry (no table made)
uint64_t *vmm_pte_make(uint64_t pml4_pa, uint64_t va);   // ... the missing tables made (0: no memory)
#endif
void     usermode_jump(uint64_t entry, uint64_t user_stack) __attribute__((noreturn));

// ----- proc.c (v4.0 processes) -----
typedef struct proc proc_t;
typedef struct {
    int      pid, ppid;
    char     name[24];
    int      zombie;
    int      windows;
    uint32_t mem_kib;
    uint64_t uptime_ticks;
    uint32_t uid;            // v5.4: who started it
} proc_info_t;
int         proc_spawn(const char *exe, const char *arg, int ppid);   // pid or -1 (as the calling task's user)
int         proc_spawn_as(const char *exe, const char *arg, int ppid, uint32_t uid, const char *cwd);   // v5.4
int         proc_kill_by(uint32_t who, int pid);     // v5.4: 0, -1 no such program, -2 not allowed
int         proc_kill_user(uint32_t uid);            // v5.4: Log Off; programs still running
uint32_t    proc_uid(const proc_t *p);
int         proc_fd_alloc(proc_t *p, int handle);      // v5.0
int         proc_fd_handle(proc_t *p, int fd);
void        proc_fd_free(proc_t *p, int fd);
const char *proc_cwd(proc_t *p);
void        proc_set_cwd(proc_t *p, const char *canon);
proc_t     *proc_current(void);
int         proc_pid(const proc_t *p);
int         proc_ppid(const proc_t *p);
const char *proc_name(const proc_t *p);
int         proc_count(void);
int         proc_info_at(int idx, proc_info_t *out);
void        proc_exit(int code) __attribute__((noreturn));
int         proc_kill(int pid);
void        proc_reap(void);
void        proc_fault_current(const char *what) __attribute__((noreturn));
int         proc_user_range_ok(proc_t *p, uint64_t va, uint64_t len);
uint64_t    proc_brk(proc_t *p, uint64_t new_brk);
void        proc_call_begin(proc_t *p, int interruptible);   // v5.1: syscall.c brackets every call
void        proc_call_end(proc_t *p);                        // ends the process if a kill is pending
int         proc_find(const char *name);                     // pid of a running process by name, or 0
int         proc_alive(int pid);
int         proc_exists(int pid);          // v5.5: running or a zombie not reaped yet
int         proc_current_pid(void);        // v5.5: 0 on a kernel task
void        proc_set_status(proc_t *p, const char *text);    // v5.1: SYS_SVC_STATUS
int         proc_status(int pid, char *out, int cap);
// v5.6 Phase 6, for `cpu selftest` (Server Edition): a word of a program's
// image or heap read or written, and one of its pages moved to a new
// frame while it runs (the old frame poisoned after the TLB shootdown);
// *cores: the other cores that had its address space loaded
int         proc_test_word(int pid, uint64_t va, uint64_t *val, int write);
int         proc_test_move_page(int pid, uint64_t va, uint64_t poison, unsigned *cores);
struct smol_event; struct smol_win_desc;

// ----- pak.c / atapi.c (v4.0 app pack) -----
int         pak_load(const boot_info_t *bi);
int         pak_find(const char *name, const uint8_t **data, uint32_t *size);
int         pak_count(void);
const char *pak_name_at(int i);
const void *pak_image(uint32_t *bytes);         // the whole pack in memory (for Setup)
void        atapi_init(void);
int         atapi_present(void);
int         atapi_read(uint32_t lba, uint32_t count, void *buf);   // 2048-byte sectors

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
    uint8_t  is_dir;     // v5.0: a folder (fs_list shows folders too)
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
void     rtc_set_unix(uint64_t unix_secs);     // v5.0 (NTP)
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
// v5.1: ChaCha20 CSPRNG (arc4random construction) over a SHA-512 pool
void     rand_bytes(void *out, size_t n);
void     explicit_bzero(void *p, size_t n);                 // v5.1: lib/crypto/smol/util.c
int      timingsafe_bcmp(const void *a, const void *b, size_t n);
void     rand_add(const void *data, size_t n);     // extra input, task context
void     rand_add_irq(uint32_t irq);               // every hardware interrupt
int      rand_entropy_ready(void);                 // enough input for long-term keys
uint32_t rand_irq_events(void);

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
// v5.6 Phase 6: a command carries at most ATA_MAX_SECTORS (callers split);
// every write is followed by a flush, except ata_write_sectors_noflush
// (swap, and VM Station's disks), which leaves the flush to ata_flush
#define ATA_MAX_SECTORS 128
int         ata_read_sectors(uint32_t lba, uint32_t count, void *buf);
int         ata_write_sectors(uint32_t lba, uint32_t count, const void *buf);
int         ata_write_sectors_noflush(uint32_t lba, uint32_t count, const void *buf);
int         ata_write_sectors_cached(uint32_t lba, uint32_t count, const void *buf);   // srv_bcache.c only
int         ata_flush(void);
void        ata_mode(char *out, int cap);      // how the disk is driven, in one line (`disk`, `disk stats`)
void        ata_apply_config(void);            // C:\system\disk.cfg, once C: is up (Server Edition)
void        ata_lock_external(void);
void        ata_unlock_external(void);
void        ata_reset_by_other(void);         // atapi.c reset the primary channel (Server Edition)
// v5.6 Phase 6: what the disk did since the start (Server Edition; all
// zero in the other editions), for `disk stats` and `disk bench`
enum { ATA_ST_READ, ATA_ST_WRITE, ATA_ST_FLUSH, ATA_ST_KINDS };
#define ATA_ST_SIZES 8                      // sectors a command: 1, 2-3, 4-7, ..., 64-127, 128
typedef struct {
    uint64_t cmds[ATA_ST_KINDS];            // commands that worked, of each kind
    uint64_t sectors[ATA_ST_KINDS];
    uint64_t tsc[ATA_ST_KINDS];             // the time they took (TSC cycles)
    uint64_t sizes[2][ATA_ST_SIZES];        // reads and writes by sectors a command
    uint64_t errors;                        // commands that failed (a timeout, a device error)
    uint64_t waits, wait_tsc;               // callers that found the disk busy, and how long they waited
} ata_stats_t;
void        ata_stats(ata_stats_t *out);
// v5.7: the system disk, the one the machine started from. In the Server
// Edition it may be IDE or SATA (srv_bdev.c: the block devices); in the
// other editions it is the IDE disk, and these are ata.c's own calls.
#ifdef SERVER_BUILD
int         sysdisk_present(void);
uint32_t    sysdisk_total_sectors(void);
const char *sysdisk_model(void);
int         sysdisk_read_sectors(uint32_t lba, uint32_t count, void *buf);
int         sysdisk_write_sectors(uint32_t lba, uint32_t count, const void *buf);
int         sysdisk_write_sectors_noflush(uint32_t lba, uint32_t count, const void *buf);
int         sysdisk_write_sectors_cached(uint32_t lba, uint32_t count, const void *buf);
int         sysdisk_flush(void);
void        sysdisk_stats(ata_stats_t *out);
void        sysdisk_mode(char *out, int cap);
const char *sysdisk_bus(void);                 // "IDE", "SATA" (or "no")
#else
#define sysdisk_present               ata_present
#define sysdisk_total_sectors         ata_total_sectors
#define sysdisk_model                 ata_model
#define sysdisk_read_sectors          ata_read_sectors
#define sysdisk_write_sectors         ata_write_sectors
#define sysdisk_write_sectors_noflush ata_write_sectors_noflush
#define sysdisk_write_sectors_cached  ata_write_sectors_cached
#define sysdisk_flush                 ata_flush
#define sysdisk_stats                 ata_stats
#define sysdisk_mode                  ata_mode
#endif

// ----- smolfs.c -----
// v5.0: SmolFS is gone; the file system is FAT32 behind vfs.h.

// ----- setup.c — installer (CD boot) and first-boot account -----
int         setup_should_run(const boot_info_t *bi);
void        setup_run(const boot_info_t *bi);
int         setup_first_boot(void);             // loads setup.cfg; 1 = run setup_oobe
void        setup_oobe(char *user_out, int user_max);   // makes the first Administrator (users.c)
const char *setup_computer_name(void);
int         setup_desktop_on(void);             // v5.5: 1 = the desktop runs on the computer's own screen
int         setup_set_desktop(int on);          // Administrators (Server edition)
int         setup_name_valid(const char *name); // 1-15 letters, digits, '-'
int         setup_set_computer_name(const char *name);   // Administrators; USERS_E* on errors
// v5.4: the accounts and their passwords are in users.h

#endif
