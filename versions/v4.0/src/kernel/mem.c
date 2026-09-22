// SmolOS — physical memory manager (bitmap). The kernel heap lives in kheap.c.
//
// Physical memory layout we're working with:
//   0x00000000 - 0x000FFFFF  Reserved low memory (BIOS, IVT, EBDA, page
//                            tables built by stage2, stage2 image, VESA
//                            bootinfo, kernel low load buffer)
//   0x00100000 - 0x003FFFFF  Kernel image + BSS + kernel stack
//                            (image is ~150 KiB but BSS pushes the
//                            high-water mark to about 2 MiB)
//   0x00400000 - ...         Heap and free physical frames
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
// PMM starts at 4 MiB. The kernel is now linked at 0x100000 (1 MiB) and
// its BSS plus 64 KiB stack run to roughly 2 MiB; 4 MiB gives us a clean
// page-aligned starting point with breathing room for kernel growth.
#define PMM_BASE         0x00400000ULL    // 4 MiB - clear of kernel BSS at 0x100000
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

static void bm_set(uint64_t i)   { pmm_bitmap[i / 8] |=  (1u << (i % 8)); }
static void bm_clear(uint64_t i) { pmm_bitmap[i / 8] &= ~(1u << (i % 8)); }
static int  bm_test(uint64_t i)  { return (pmm_bitmap[i / 8] >> (i % 8)) & 1; }

// v1.3 P1: pmm_init now starts with EVERYTHING in [PMM_BASE..PMM_LIMIT)
// reserved. The kernel then calls pmm_consume_e820 with the BIOS map
// to free the bits that are real usable RAM. If the BIOS didn't supply
// an E820 map, pmm_consume_e820_fallback is used instead — that one
// frees the whole legacy range, matching the v1.2 behaviour.
void pmm_init(void) {
    for (uint64_t i = 0; i < PMM_BITMAP_BYTES; i++) pmm_bitmap[i] = 0xFF;
    pmm_total_count = PMM_FRAMES;
    pmm_free_count  = 0;
    pmm_cursor      = 0;
    kprintf("[pmm] init: %lu frames in [0x%lx..0x%lx) (all reserved until E820 walk)\n",
            (unsigned long)pmm_total_count,
            (unsigned long)PMM_BASE,
            (unsigned long)PMM_LIMIT);
}

static const char *e820_type_name(uint32_t t) {
    switch (t) {
        case 1: return "usable";
        case 2: return "reserved";
        case 3: return "ACPI reclaim";
        case 4: return "ACPI NVS";
        case 5: return "bad";
        default: return "unknown";
    }
}

void pmm_consume_e820(const mmap_entry_t *entries, uint32_t n) {
    if (!n || !entries) {
        // Legacy fallback: BIOS gave no map, so assume the entire
        // [PMM_BASE..PMM_LIMIT) is usable. This is exactly v1.2 behaviour.
        kprintf("[pmm] no E820 map; assuming flat usable region\n");
        for (uint64_t i = 0; i < PMM_BITMAP_BYTES; i++) pmm_bitmap[i] = 0;
        pmm_free_count = pmm_total_count;
        return;
    }
    uint64_t flags = irq_save_cli();
    uint64_t freed_total = 0;
    for (uint32_t k = 0; k < n; k++) {
        uint64_t base = entries[k].base;
        uint64_t end  = base + entries[k].length;
        kprintf("[pmm] e820[%u] %p..%p len=%lu KiB type=%u (%s)\n",
                (unsigned)k, (void *)base, (void *)end,
                (unsigned long)(entries[k].length >> 10),
                entries[k].type, e820_type_name(entries[k].type));
        if (entries[k].type != MMAP_TYPE_USABLE) continue;
        // Clip to [PMM_BASE, PMM_LIMIT).
        if (end <= PMM_BASE) continue;
        if (base >= PMM_LIMIT) continue;
        if (base < PMM_BASE) base = PMM_BASE;
        if (end > PMM_LIMIT) end = PMM_LIMIT;
        // Round inwards so we never claim a partial frame as usable.
        base = (base + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
        end  = end & ~(uint64_t)(PAGE_SIZE - 1);
        for (uint64_t a = base; a + PAGE_SIZE <= end; a += PAGE_SIZE) {
            uint64_t i = (a - PMM_BASE) / PAGE_SIZE;
            if (bm_test(i)) {
                bm_clear(i);
                pmm_free_count++;
                freed_total++;
            }
        }
    }
    irq_restore(flags);
    kprintf("[pmm] e820 freed %lu frames (%lu MiB usable in [0x%lx..0x%lx))\n",
            (unsigned long)freed_total,
            (unsigned long)((freed_total * PAGE_SIZE) >> 20),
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

int pmm_addr_in_range(uint64_t pa) {
    return pa >= PMM_BASE && pa < PMM_LIMIT;
}

// ----------------------------------------------------------------------
// Contiguous runs. The kernel heap (kheap.c) takes 64 KiB arenas and
// large blocks straight from here, and hands them back when they are
// freed, so the bitmap is the single source of truth for physical
// memory. First-fit scan; a byte of 0xFF (eight used frames) is skipped
// in one step so a nearly-full bitmap is still cheap to walk.
//
// Frames are NOT zeroed here (pmm_alloc_frame zeroes because page-table
// code relies on it); kheap zero-fills the payload it hands out.
// ----------------------------------------------------------------------
uint64_t pmm_alloc_contig(uint64_t n) {
    if (n == 0 || n > PMM_FRAMES) return 0;
    uint64_t flags = irq_save_cli();
    uint64_t pa = 0;
    uint64_t run = 0;
    for (uint64_t i = 0; i < PMM_FRAMES; ) {
        if ((i & 7) == 0 && pmm_bitmap[i / 8] == 0xFF) {
            run = 0;
            i += 8;
            continue;
        }
        if (bm_test(i)) {
            run = 0;
        } else if (++run == n) {
            uint64_t first = i + 1 - n;
            for (uint64_t k = first; k <= i; k++) bm_set(k);
            pmm_free_count -= n;
            pa = PMM_BASE + first * PAGE_SIZE;
            break;
        }
        i++;
    }
    irq_restore(flags);
    return pa;
}

void pmm_free_contig(uint64_t pa, uint64_t n) {
    if (n == 0 || pa < PMM_BASE || pa >= PMM_LIMIT) return;
    if ((pa & (PAGE_SIZE - 1)) != 0) return;
    uint64_t first = (pa - PMM_BASE) / PAGE_SIZE;
    if (first + n > PMM_FRAMES) return;
    uint64_t flags = irq_save_cli();
    for (uint64_t i = first; i < first + n; i++) {
        if (bm_test(i)) {
            bm_clear(i);
            pmm_free_count++;
        }
    }
    if (first < pmm_cursor) pmm_cursor = first;
    irq_restore(flags);
}
