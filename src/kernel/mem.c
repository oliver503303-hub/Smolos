// SmolOS — physical memory manager (bitmap) and bump kmalloc.
//
// Physical memory layout we're working with:
//   0x00000000 - 0x000FFFFF  Reserved low memory (BIOS, IVT, EBDA, framebuffer-ish)
//   0x00010000 - 0x000FFFFF  Kernel code/data + early page tables
//   0x00100000 - ...         Heap and free physical frames
//
// We allocate 4 KiB physical frames out of [HEAP_BASE .. HEAP_END).

#include "kernel.h"

extern void kprintf(const char *, ...);

#define PAGE_SIZE        4096
#define PMM_BASE         0x00200000ULL    // 2 MiB - leaves stage2 + early tables alone
#define PMM_LIMIT        0x10000000ULL    // 256 MiB cap (matches QEMU default RAM)
#define PMM_FRAMES       ((PMM_LIMIT - PMM_BASE) / PAGE_SIZE)
#define PMM_BITMAP_BYTES (PMM_FRAMES / 8)

static uint8_t pmm_bitmap[PMM_BITMAP_BYTES];
static uint64_t pmm_free_count;
static uint64_t pmm_total_count;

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

uint64_t pmm_alloc_frame(void) {
    for (uint64_t i = 0; i < PMM_FRAMES; i++) {
        if (!bm_test(i)) {
            bm_set(i);
            pmm_free_count--;
            uint64_t pa = PMM_BASE + i * PAGE_SIZE;
            // zero the frame so callers get clean memory
            uint8_t *p = (uint8_t *)pa;
            for (int j = 0; j < PAGE_SIZE; j++) p[j] = 0;
            return pa;
        }
    }
    return 0;
}

void pmm_free_frame(uint64_t pa) {
    if (pa < PMM_BASE || pa >= PMM_LIMIT) return;
    uint64_t i = (pa - PMM_BASE) / PAGE_SIZE;
    if (bm_test(i)) {
        bm_clear(i);
        pmm_free_count++;
    }
}

uint64_t pmm_free_count_frames(void) { return pmm_free_count; }
uint64_t pmm_total_frames(void)      { return pmm_total_count; }

// ----------------------------------------------------------------------
// kmalloc — simple bump allocator inside a 1 MiB chunk we grab from PMM.
// Good enough for kernel-internal small bookkeeping. Not a real heap.
// ----------------------------------------------------------------------
static uint8_t *kheap_base;
static uint8_t *kheap_top;
static uint8_t *kheap_end;

void kheap_init(void) {
    // Grab 256 frames = 1 MiB of contiguous heap.
    uint64_t base = pmm_alloc_frame();
    for (int i = 1; i < 256; i++) (void)pmm_alloc_frame();
    kheap_base = (uint8_t *)base;
    kheap_top  = kheap_base;
    kheap_end  = kheap_base + 256 * PAGE_SIZE;
    kprintf("[kheap] %p .. %p (1 MiB)\n", kheap_base, kheap_end);
}

void *kmalloc(size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (kheap_top + n > kheap_end) return 0;
    void *r = kheap_top;
    kheap_top += n;
    return r;
}

void *kzalloc(size_t n) {
    void *p = kmalloc(n);
    if (p) {
        uint8_t *b = (uint8_t *)p;
        for (size_t i = 0; i < ((n + 15) & ~(size_t)15); i++) b[i] = 0;
    }
    return p;
}

// We don't really free, but accept the call to make APIs nicer.
void kfree(void *p) { (void)p; }
