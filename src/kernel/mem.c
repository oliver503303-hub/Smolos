// SmolOS — physical memory manager (bitmap). The kernel heap lives in kheap.c.
//
// Physical memory layout we're working with:
//   0x00000000 - 0x000FFFFF  Reserved low memory (BIOS, IVT, EBDA, page
//                            tables built by stage2, stage2 image, VESA
//                            bootinfo, kernel low load buffer)
//   0x00100000 - 0x003FFFFF  Kernel image + BSS + kernel stack
//   0x00400000 - 1 GiB       "low" zone: identity-mapped in EVERY address
//                            space (stage2's PD0 is shared, see vmm.c),
//                            so a frame from here is usable as a kernel
//                            pointer no matter which CR3 is loaded.
//                            Kernel heap, page tables, everything the
//                            kernel touches by address comes from here.
//   1 GiB - top of RAM       "high" zone (v4.2): all the rest of the
//                            machine's RAM, reachable by the kernel only
//                            through the physmap (a supervisor-only
//                            linear map of all RAM at PHYSMAP_BASE that
//                            every address space carries, built by
//                            pmm_init_physmap). Process memory (images,
//                            heaps, stacks, window back-buffers) is taken
//                            from here first and falls back to the low
//                            zone on a small machine.
//
// pmm_p2v(pa) (kernel.h) gives the kernel pointer for any frame of
// either zone. Both zones are bitmaps; the low one is static, the high
// one is sized from the E820 map at boot and lives in the low zone.
//
// All public entry points disable IRQs across bitmap mutations so a PIT
// tick that lands mid-allocation can't race a second allocator call into
// double-issuing the same frame. v5.6 Phase 4: any core may take frames
// (the kernel heap's large blocks, from the network's core), so they take
// the spinlock "pmm" (interrupts off on this core while it is held). It is
// a leaf: nothing is called under it that takes another lock. Only the
// boot's E820 walk, on core 0 before the other cores start, works under
// irq_save_cli() alone. The free counts are read without it (snapshots).

#include "kernel.h"
#include "io.h"
#include "spinlock.h"

extern void kprintf(const char *, ...);

static spinlock_t g_pmm_lock = SPINLOCK_INIT("pmm");

#define PMM_BASE         0x00400000ULL         // 4 MiB - clear of kernel BSS at 0x100000
#define LOW_LIMIT        PMM_LOW_LIMIT         // 1 GiB: end of the identity-mapped zone
#define HIGH_CAP         (64ULL << 30)         // physmap / bitmap ceiling: 64 GiB
#define LOW_FRAMES       ((LOW_LIMIT - PMM_BASE) / PAGE_SIZE)

typedef struct {
    uint8_t *bm;          // 1 bit per frame, 1 = in use
    uint64_t base;        // physical address of frame 0
    uint64_t frames;      // frames covered
    uint64_t free;        // free frames
    uint64_t cursor;      // next-fit cursor
} zone_t;

static uint8_t low_bitmap[LOW_FRAMES / 8];
static zone_t  g_low  = { low_bitmap, PMM_BASE, LOW_FRAMES, 0, 0 };
static zone_t  g_high = { 0, LOW_LIMIT, 0, 0, 0 };
static uint64_t g_top;                 // end of the highest usable RAM (page-rounded)
static uint64_t g_total_frames;        // usable frames found by the E820 walk (+ the 4 MiB below PMM_BASE)

static void bm_set(zone_t *z, uint64_t i)   { z->bm[i / 8] |=  (uint8_t)(1u << (i % 8)); }
static void bm_clear(zone_t *z, uint64_t i) { z->bm[i / 8] &= (uint8_t)~(1u << (i % 8)); }
static int  bm_test(zone_t *z, uint64_t i)  { return (z->bm[i / 8] >> (i % 8)) & 1; }

static zone_t *zone_of(uint64_t pa) {
    if (pa >= g_low.base && pa < g_low.base + g_low.frames * PAGE_SIZE) return &g_low;
    if (g_high.bm && pa >= g_high.base && pa < g_high.base + g_high.frames * PAGE_SIZE) return &g_high;
    return 0;
}

// Everything starts reserved; pmm_consume_e820 frees what the BIOS calls
// usable RAM.
void pmm_init(void) {
    for (uint64_t i = 0; i < sizeof(low_bitmap); i++) low_bitmap[i] = 0xFF;
    g_low.free = 0; g_low.cursor = 0;
    g_high.bm = 0; g_high.frames = 0; g_high.free = 0; g_high.cursor = 0;
    g_top = 0; g_total_frames = 0;
    kprintf("[pmm] init: low zone [0x%lx..0x%lx) reserved until the E820 walk\n",
            (unsigned long)PMM_BASE, (unsigned long)LOW_LIMIT);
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

// Free the usable part of [base, end) inside zone z. Returns frames freed.
static uint64_t zone_free_range(zone_t *z, uint64_t base, uint64_t end) {
    uint64_t zend = z->base + z->frames * PAGE_SIZE;
    if (end <= z->base || base >= zend) return 0;
    if (base < z->base) base = z->base;
    if (end > zend) end = zend;
    base = (base + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);   // round inwards
    end  = end & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t n = 0;
    for (uint64_t a = base; a + PAGE_SIZE <= end; a += PAGE_SIZE) {
        uint64_t i = (a - z->base) / PAGE_SIZE;
        if (bm_test(z, i)) { bm_clear(z, i); z->free++; n++; }
    }
    return n;
}

static uint64_t zone_alloc_contig(zone_t *z, uint64_t n);

void pmm_consume_e820(const mmap_entry_t *entries, uint32_t n) {
    if (!n || !entries) {
        // Legacy fallback: BIOS gave no map; assume 1 GiB flat (the v1.2
        // behaviour). Nothing above it is touched.
        kprintf("[pmm] no E820 map; assuming a flat 1 GiB\n");
        g_top = LOW_LIMIT;
        uint64_t f = zone_free_range(&g_low, PMM_BASE, LOW_LIMIT);
        g_total_frames = f + PMM_BASE / PAGE_SIZE;
        return;
    }
    uint64_t flags = irq_save_cli();
    // Pass 1: print the map, find the top of usable RAM.
    for (uint32_t k = 0; k < n; k++) {
        uint64_t base = entries[k].base;
        uint64_t end  = base + entries[k].length;
        kprintf("[pmm] e820[%u] %p..%p len=%lu KiB type=%u (%s)\n",
                (unsigned)k, (void *)base, (void *)end,
                (unsigned long)(entries[k].length >> 10),
                entries[k].type, e820_type_name(entries[k].type));
        if (entries[k].type != MMAP_TYPE_USABLE || end < base) continue;
        if (end > g_top) g_top = end;
    }
    if (g_top > HIGH_CAP) {
        kprintf("[pmm] RAM above %lu GiB is ignored (physmap ceiling)\n", (unsigned long)(HIGH_CAP >> 30));
        g_top = HIGH_CAP;
    }
    g_top &= ~(uint64_t)(PAGE_SIZE - 1);
    // Pass 2: free the low zone.
    uint64_t freed_low = 0;
    for (uint32_t k = 0; k < n; k++) {
        if (entries[k].type != MMAP_TYPE_USABLE) continue;
        freed_low += zone_free_range(&g_low, entries[k].base, entries[k].base + entries[k].length);
    }
    // Pass 3: the high zone, if the machine has RAM above 1 GiB. Its
    // bitmap comes out of the low zone we just freed.
    uint64_t freed_high = 0;
    if (g_top > LOW_LIMIT) {
        uint64_t hframes = (g_top - LOW_LIMIT) / PAGE_SIZE;
        uint64_t bmbytes = (hframes + 7) / 8;
        uint64_t bmframes = (bmbytes + PAGE_SIZE - 1) / PAGE_SIZE;
        // straight from the zone: boot, one core, and pmm_alloc_contig
        // would take the PMM's lock inside this section
        uint64_t pa = zone_alloc_contig(&g_low, bmframes);
        if (pa) {
            g_high.bm = (uint8_t *)(uintptr_t)pa;
            g_high.base = LOW_LIMIT; g_high.frames = hframes; g_high.free = 0; g_high.cursor = 0;
            for (uint64_t i = 0; i < bmframes * PAGE_SIZE; i++) g_high.bm[i] = 0xFF;
            for (uint32_t k = 0; k < n; k++) {
                if (entries[k].type != MMAP_TYPE_USABLE) continue;
                freed_high += zone_free_range(&g_high, entries[k].base, entries[k].base + entries[k].length);
            }
            kprintf("[pmm] high zone [0x%lx..0x%lx): %lu frames, bitmap %lu KiB at 0x%lx\n",
                    (unsigned long)LOW_LIMIT, (unsigned long)g_top, (unsigned long)hframes,
                    (unsigned long)(bmbytes >> 10), (unsigned long)pa);
        } else {
            kprintf("[pmm] WARN: no room for the high-zone bitmap; RAM above 1 GiB unused\n");
            g_top = LOW_LIMIT;
        }
    }
    g_total_frames = freed_low + freed_high + PMM_BASE / PAGE_SIZE;
    irq_restore(flags);
    kprintf("[pmm] RAM: %lu MiB total, %lu MiB low (identity) + %lu MiB high (physmap) usable\n",
            (unsigned long)((g_total_frames * PAGE_SIZE) >> 20),
            (unsigned long)((freed_low * PAGE_SIZE) >> 20),
            (unsigned long)((freed_high * PAGE_SIZE) >> 20));
}

// Map all of physical RAM [0, top) at PHYSMAP_BASE with 2 MiB pages
// (supervisor only) in the kernel's PML4. Every address space created
// later copies the PML4 entry (vmm_new_address_space), so the kernel
// can touch a high-zone frame through pmm_p2v() whatever CR3 is loaded.
// The tables come from the low zone (identity), so nothing here needs
// the map it is building.
static uint64_t g_physmap_pml4e;
void pmm_init_physmap(void) {
    uint64_t cr3;
    __asm__ __volatile__("mov %%cr3, %0" : "=r"(cr3));
    uint64_t *pml4 = (uint64_t *)(uintptr_t)(cr3 & ~0xFFFULL);
    uint64_t end = g_top < LOW_LIMIT ? LOW_LIMIT : g_top;
    uint64_t gibs = (end + (1ULL << 30) - 1) >> 30;
    if (gibs > 512) gibs = 512;
    uint64_t pdpt = pmm_alloc_frame();                 // zeroed
    if (!pdpt) panic("physmap: no frame for the PDPT");
    uint64_t *pd_tab = (uint64_t *)(uintptr_t)pdpt;
    for (uint64_t g = 0; g < gibs; g++) {
        uint64_t pd = pmm_alloc_frame();
        if (!pd) panic("physmap: no frame for a PD");
        uint64_t *pde = (uint64_t *)(uintptr_t)pd;
        for (uint64_t i = 0; i < 512; i++)
            pde[i] = ((g << 30) | (i << 21)) | 0x83;    // P | RW | PS (2 MiB), supervisor
        pd_tab[g] = pd | 0x03;
    }
    g_physmap_pml4e = pdpt | 0x03;
    pml4[PHYSMAP_PML4_IDX] = g_physmap_pml4e;
    kprintf("[pmm] physmap: %lu GiB at %p (%lu KiB of tables)\n",
            (unsigned long)gibs, (void *)PHYSMAP_BASE, (unsigned long)((gibs + 1) * 4));
}
uint64_t pmm_physmap_pml4e(void) { return g_physmap_pml4e; }
uint64_t pmm_top(void) { return g_top; }

// Mark [pa, pa+size) as in-use. Used to fence off the linear framebuffer
// and any other physical region we don't want PMM handing out.
void pmm_reserve_range(uint64_t pa, uint64_t size) {
    if (size == 0) return;
    uint64_t start = pa & ~(PAGE_SIZE - 1ULL);
    uint64_t end   = (pa + size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1ULL);
    uint64_t reserved = 0;
    uint64_t flags = spin_lock_irqsave(&g_pmm_lock);
    for (uint64_t a = start; a < end; a += PAGE_SIZE) {
        zone_t *z = zone_of(a);
        if (!z) continue;
        uint64_t i = (a - z->base) / PAGE_SIZE;
        if (!bm_test(z, i)) { bm_set(z, i); z->free--; reserved++; }
    }
    spin_unlock_irqrestore(&g_pmm_lock, flags);
    if (reserved)
        kprintf("[pmm] reserved %lu frames at 0x%lx..0x%lx\n",
                (unsigned long)reserved, (unsigned long)start, (unsigned long)end);
}

// One frame from zone z (next-fit), or 0. Caller holds the PMM's lock.
static uint64_t zone_alloc(zone_t *z) {
    if (!z->bm || z->free == 0) return 0;
    for (int pass = 0; pass < 2; pass++) {
        uint64_t start = pass == 0 ? z->cursor : 0;
        uint64_t end   = pass == 0 ? z->frames : z->cursor;
        for (uint64_t i = start; i < end; ) {
            if ((i & 7) == 0 && z->bm[i / 8] == 0xFF) { i += 8; continue; }
            if (!bm_test(z, i)) {
                bm_set(z, i);
                z->free--;
                z->cursor = i + 1;
                return z->base + i * PAGE_SIZE;
            }
            i++;
        }
    }
    return 0;
}

// n contiguous frames from zone z (first-fit), or 0. Caller holds the
// PMM's lock (or is the boot's E820 walk).
static uint64_t zone_alloc_contig(zone_t *z, uint64_t n) {
    if (!z->bm || n == 0 || n > z->free) return 0;
    uint64_t run = 0;
    for (uint64_t i = 0; i < z->frames; ) {
        if ((i & 7) == 0 && z->bm[i / 8] == 0xFF) { run = 0; i += 8; continue; }
        if (bm_test(z, i)) {
            run = 0;
        } else if (++run == n) {
            uint64_t first = i + 1 - n;
            for (uint64_t k = first; k <= i; k++) bm_set(z, k);
            z->free -= n;
            return z->base + first * PAGE_SIZE;
        }
        i++;
    }
    return 0;
}

static void zone_free(zone_t *z, uint64_t pa, uint64_t n) {
    uint64_t first = (pa - z->base) / PAGE_SIZE;
    if (first + n > z->frames) n = z->frames - first;
    for (uint64_t i = first; i < first + n; i++)
        if (bm_test(z, i)) { bm_clear(z, i); z->free++; }
    if (first < z->cursor) z->cursor = first;
}

// Kernel-use frame: low zone only (identity-mapped everywhere), zeroed.
uint64_t pmm_alloc_frame(void) {
    uint64_t flags = spin_lock_irqsave(&g_pmm_lock);
    uint64_t pa = zone_alloc(&g_low);
    spin_unlock_irqrestore(&g_pmm_lock, flags);
    if (pa) page_zero((void *)(uintptr_t)pa);
    return pa;
}

// Process-memory frame: high zone first, low as the fallback; zeroed
// through the physmap. Never use the result as a bare pointer: go
// through pmm_p2v().
uint64_t pmm_alloc_frame_user(void) {
    uint64_t flags = spin_lock_irqsave(&g_pmm_lock);
    uint64_t pa = zone_alloc(&g_high);
    if (!pa) pa = zone_alloc(&g_low);
    spin_unlock_irqrestore(&g_pmm_lock, flags);
    if (pa) page_zero(pmm_p2v(pa));
    return pa;
}

void pmm_free_frame(uint64_t pa) {
    zone_t *z = zone_of(pa);
    if (!z) return;
    uint64_t flags = spin_lock_irqsave(&g_pmm_lock);
    zone_free(z, pa, 1);
    spin_unlock_irqrestore(&g_pmm_lock, flags);
}

uint64_t pmm_free_count_frames(void) { return g_low.free + g_high.free; }
uint64_t pmm_total_frames(void)      { return g_total_frames; }
uint64_t pmm_free_low_frames(void)   { return g_low.free; }
uint64_t pmm_free_high_frames(void)  { return g_high.free; }

// Low-zone (identity) address? kheap validates its block addresses with
// this; heap arenas only ever come from the low zone.
int pmm_addr_in_range(uint64_t pa) {
    return pa >= g_low.base && pa < g_low.base + g_low.frames * PAGE_SIZE;
}

// ----------------------------------------------------------------------
// Contiguous runs. The kernel heap (kheap.c) takes 64 KiB arenas and
// large blocks straight from here (low zone), window back-buffers take
// theirs with the _user variant (high zone first, zeroed). The kernel
// heap's frames are NOT zeroed here; kheap zero-fills the payload it
// hands out.
// ----------------------------------------------------------------------
uint64_t pmm_alloc_contig(uint64_t n) {
    uint64_t flags = spin_lock_irqsave(&g_pmm_lock);
    uint64_t pa = zone_alloc_contig(&g_low, n);
    spin_unlock_irqrestore(&g_pmm_lock, flags);
    return pa;
}

uint64_t pmm_alloc_contig_user(uint64_t n) {
    uint64_t flags = spin_lock_irqsave(&g_pmm_lock);
    uint64_t pa = zone_alloc_contig(&g_high, n);
    if (!pa) pa = zone_alloc_contig(&g_low, n);
    spin_unlock_irqrestore(&g_pmm_lock, flags);
    // v5.4: these frames are mapped into a process (window back-buffers):
    // never hand it what an earlier owner left in them (the part of the
    // last page past the window's pixels was not cleared before).
    if (pa) for (uint64_t i = 0; i < n; i++) page_zero(pmm_p2v(pa + i * PAGE_SIZE));
    return pa;
}

void pmm_free_contig(uint64_t pa, uint64_t n) {
    if (n == 0 || (pa & (PAGE_SIZE - 1)) != 0) return;
    zone_t *z = zone_of(pa);
    if (!z) return;
    uint64_t flags = spin_lock_irqsave(&g_pmm_lock);
    zone_free(z, pa, n);
    spin_unlock_irqrestore(&g_pmm_lock, flags);
}
