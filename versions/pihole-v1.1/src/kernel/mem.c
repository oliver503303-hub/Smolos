// SmolOS — physical memory manager (bitmap) and bump kmalloc.
//
// Physical memory layout we're working with:
//   0x00000000 - 0x000FFFFF  Reserved low memory (BIOS, IVT, EBDA, framebuffer-ish)
//   0x00010000 - 0x000FFFFF  Kernel code/data + early page tables
//   0x00100000 - ...         Heap and free physical frames
//
// We allocate 4 KiB physical frames out of [HEAP_BASE .. HEAP_END).
//
// All public entry points disable IRQs across bitmap/heap mutations so
// a PIT tick that lands mid-allocation can't race a second allocator
// call into double-issuing the same frame or over-bumping the heap.

#include "kernel.h"
#include "io.h"

extern void kprintf(const char *, ...);

#define PAGE_SIZE        4096
#define PMM_BASE         0x00200000ULL    // 2 MiB - leaves stage2 + early tables alone
// v1.0: bumped from 256 MiB to 1 GiB. Stage2 identity-maps the first
// 4 GiB with 2 MiB huge pages, so the whole [PMM_BASE..PMM_LIMIT) range
// is reachable from the kernel without us having to walk the page tables.
#define PMM_LIMIT        0x40000000ULL    // 1 GiB cap
#define PMM_FRAMES       ((PMM_LIMIT - PMM_BASE) / PAGE_SIZE)
#define PMM_BITMAP_BYTES (PMM_FRAMES / 8)

static uint8_t pmm_bitmap[PMM_BITMAP_BYTES];
static uint64_t pmm_free_count;
static uint64_t pmm_total_count;
// Bump cursor for the bitmap walk. We always start the search from
// the last successful allocation index, falling back to a full pass
// only if the tail comes up empty. With ~65k frames this turns a
// per-allocation O(n) walk into amortised O(1).
static uint64_t pmm_cursor;

static inline uint64_t irq_save_cli(void) {
    uint64_t flags;
    __asm__ __volatile__("pushfq; pop %0; cli" : "=r"(flags) :: "memory");
    return flags;
}
static inline void irq_restore(uint64_t flags) {
    __asm__ __volatile__("push %0; popfq" :: "r"(flags) : "memory", "cc");
}

static void bm_set(uint64_t i)   { pmm_bitmap[i / 8] |=  (1u << (i % 8)); }
static void bm_clear(uint64_t i) { pmm_bitmap[i / 8] &= ~(1u << (i % 8)); }
static int  bm_test(uint64_t i)  { return (pmm_bitmap[i / 8] >> (i % 8)) & 1; }

void pmm_init(void) {
    for (uint64_t i = 0; i < PMM_BITMAP_BYTES; i++) pmm_bitmap[i] = 0;
    pmm_total_count = PMM_FRAMES;
    pmm_free_count  = PMM_FRAMES;
    kprintf("[pmm] %lu frames (%lu MiB) at 0x%lx..0x%lx\n",
            (unsigned long)pmm_total_count,
            (unsigned long)((PMM_LIMIT - PMM_BASE) >> 20),
            (unsigned long)PMM_BASE,
            (unsigned long)PMM_LIMIT);
}

// Mark [pa, pa+size) as in-use. Used to fence off the linear framebuffer
// and any other physical region we don't want PMM handing out.
void pmm_reserve_range(uint64_t pa, uint64_t size) {
    if (size == 0) return;
    uint64_t start = pa & ~(PAGE_SIZE - 1ULL);
    uint64_t end   = (pa + size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1ULL);
    uint64_t reserved = 0;
    uint64_t flags = irq_save_cli();
    for (uint64_t a = start; a < end; a += PAGE_SIZE) {
        if (a < PMM_BASE || a >= PMM_LIMIT) continue;
        uint64_t i = (a - PMM_BASE) / PAGE_SIZE;
        if (!bm_test(i)) {
            bm_set(i);
            pmm_free_count--;
            reserved++;
        }
    }
    irq_restore(flags);
    if (reserved) {
        kprintf("[pmm] reserved %lu frames at 0x%lx..0x%lx\n",
                (unsigned long)reserved,
                (unsigned long)start,
                (unsigned long)end);
    }
}

uint64_t pmm_alloc_frame(void) {
    uint64_t flags = irq_save_cli();
    uint64_t pa = 0;
    // Two-pass scan: first from the cursor to the end, then from 0 to
    // the cursor. Common case is the first pass hits immediately.
    for (int pass = 0; pass < 2 && !pa; pass++) {
        uint64_t start = pass == 0 ? pmm_cursor : 0;
        uint64_t end   = pass == 0 ? PMM_FRAMES : pmm_cursor;
        for (uint64_t i = start; i < end; i++) {
            if (!bm_test(i)) {
                bm_set(i);
                pmm_free_count--;
                pmm_cursor = i + 1;
                pa = PMM_BASE + i * PAGE_SIZE;
                break;
            }
        }
    }
    irq_restore(flags);
    if (pa) {
        uint8_t *p = (uint8_t *)pa;
        for (int j = 0; j < PAGE_SIZE; j++) p[j] = 0;
    }
    return pa;
}

void pmm_free_frame(uint64_t pa) {
    if (pa < PMM_BASE || pa >= PMM_LIMIT) return;
    uint64_t i = (pa - PMM_BASE) / PAGE_SIZE;
    uint64_t flags = irq_save_cli();
    if (bm_test(i)) {
        bm_clear(i);
        pmm_free_count++;
        // Bias the next allocation toward this just-freed slot so we
        // re-use freshly-released memory before scanning further.
        if (i < pmm_cursor) pmm_cursor = i;
    }
    irq_restore(flags);
}

uint64_t pmm_free_count_frames(void) { return pmm_free_count; }
uint64_t pmm_total_frames(void)      { return pmm_total_count; }

// ----------------------------------------------------------------------
// kmalloc — simple bump allocator inside a contiguous chunk we grab from
// PMM. Good enough for kernel-internal small bookkeeping. Not a real
// heap. v1.0 bumps the size from 1 MiB to 8 MiB to comfortably absorb
// the 32-bit bitmap (4 KiB), 1 GiB PMM bookkeeping, and any future
// user-task PML4s without ever bumping into the cap.
// ----------------------------------------------------------------------
#define KHEAP_FRAMES 2048
#define KHEAP_BYTES  ((size_t)KHEAP_FRAMES * PAGE_SIZE)

static uint8_t *kheap_base;
static uint8_t *kheap_top;
static uint8_t *kheap_end;

void kheap_init(void) {
    // Grab KHEAP_FRAMES of contiguous heap. The PMM cursor is monotonic
    // at this point (kheap_init runs once at boot before anything else
    // allocates), so consecutive frames really are contiguous. Failing
    // here means the bitmap is broken; panic loudly rather than letting
    // a NULL kheap_base wander into kmalloc.
    uint64_t base = pmm_alloc_frame();
    if (!base) panic("kheap_init: PMM returned NULL for first frame");
    uint64_t prev = base;
    for (int i = 1; i < KHEAP_FRAMES; i++) {
        uint64_t f = pmm_alloc_frame();
        if (!f) panic("kheap_init: PMM exhausted before kheap fill");
        if (f != prev + PAGE_SIZE) panic("kheap_init: non-contiguous frames");
        prev = f;
    }
    kheap_base = (uint8_t *)base;
    kheap_top  = kheap_base;
    kheap_end  = kheap_base + KHEAP_BYTES;
    kprintf("[kheap] %p .. %p (%lu MiB)\n",
            kheap_base, kheap_end, (unsigned long)(KHEAP_BYTES >> 20));
}

void *kmalloc(size_t n) {
    if (n == 0) return 0;
    n = (n + 15) & ~(size_t)15;
    uint64_t flags = irq_save_cli();
    if (kheap_top + n > kheap_end) {
        irq_restore(flags);
        // Loud failure beats silent NULL — the bump heap going dry is a
        // structural bug (something is leaking, not a transient).
        panic("kmalloc: heap exhausted");
    }
    void *r = kheap_top;
    kheap_top += n;
    irq_restore(flags);
    return r;
}

void *kzalloc(size_t n) {
    // Compute the rounded size once so the zero-fill matches what
    // kmalloc actually reserved. The previous code recomputed the round
    // independently of kmalloc's, which was correct by coincidence and
    // would silently desync if kmalloc's alignment ever changed.
    if (n == 0) return 0;
    size_t aligned = (n + 15) & ~(size_t)15;
    void *p = kmalloc(aligned);
    if (p) {
        uint8_t *b = (uint8_t *)p;
        for (size_t i = 0; i < aligned; i++) b[i] = 0;
    }
    return p;
}

// We don't really free; the bump heap doesn't support it. Kept as a
// no-op so call sites read naturally. The big repeat-allocator (task
// stacks) uses its own pool — see task.c.
void kfree(void *p) { (void)p; }
