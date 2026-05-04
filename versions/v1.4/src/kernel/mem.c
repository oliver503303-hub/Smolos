// SmolOS — physical memory manager (bitmap) and bump kmalloc.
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

// ----------------------------------------------------------------------
// kmalloc — multi-segment bump allocator.
//
// v1.2: the heap is no longer a single fixed contiguous chunk. We start
// with one big segment (KHEAP_PRIMARY_FRAMES contiguous frames if we
// can get them; whatever maximum-contiguous run is available
// otherwise) and grow on demand by chaining additional segments off
// the PMM whenever the primary fills up. Two upgrades come out of
// that:
//
//   1. Booting on a fragmented PMM bitmap (because, say, the
//      framebuffer landed in the middle) no longer panics — we keep
//      whatever contiguous slab we can get and chain more later.
//
//   2. A slow leak — DHCP renewal structs, DNS answer buffers, log
//      pages — no longer kills the box. kmalloc requests another
//      chunk from the PMM and keeps going. It only returns NULL if
//      the underlying PMM is genuinely empty, at which point caller
//      paths can degrade rather than the whole kernel falling over.
// ----------------------------------------------------------------------
#define KHEAP_PRIMARY_FRAMES 2048             // 8 MiB, was the v1.1 fixed size
#define KHEAP_GROW_FRAMES    256              // 1 MiB extension chunks
#define KHEAP_MIN_PRIMARY    256              // accept down to 1 MiB at boot

typedef struct kheap_seg {
    uint8_t          *base;
    uint8_t          *top;
    uint8_t          *end;
    struct kheap_seg *next;
} kheap_seg_t;

static kheap_seg_t  g_kheap_first_seg;        // bookkeeping for the boot segment
static kheap_seg_t *g_kheap_active;
static uint64_t     g_kheap_total_bytes;
static uint64_t     g_kheap_used_bytes;
static int          g_kheap_oom_logged;

// Allocate up to `max_frames` contiguous frames; never less than
// `min_frames`. Returns 0 if even the minimum can't be met. Walks the
// PMM bitmap directly — the first frame returned anchors the run, and
// each subsequent frame must be contiguous with the previous one.
static uint64_t alloc_contig(int min_frames, int max_frames, int *got_frames) {
    uint64_t base = 0;
    uint64_t prev = 0;
    int      have = 0;

    for (int i = 0; i < max_frames; i++) {
        uint64_t f = pmm_alloc_frame();
        if (!f) break;
        if (have == 0) { base = f; prev = f; have = 1; continue; }
        if (f != prev + PAGE_SIZE) {
            // PMM gave us a non-adjacent frame. Free it (and the rest
            // of the run we'd accumulated would itself become unusable
            // for an ordered bump heap, so give it back too).
            pmm_free_frame(f);
            // Don't release the run we already built up — it's still a
            // valid contiguous block that the caller can use.
            break;
        }
        prev = f;
        have++;
    }

    if (have < min_frames) {
        // Couldn't meet the minimum; release everything.
        for (int i = 0; i < have; i++) pmm_free_frame(base + (uint64_t)i * PAGE_SIZE);
        if (got_frames) *got_frames = 0;
        return 0;
    }
    if (got_frames) *got_frames = have;
    return base;
}

// Add a new segment to the heap chain. The segment header lives in
// kmalloc'd memory normally, but the very first segment uses static
// storage (g_kheap_first_seg) so we don't have a chicken-and-egg
// problem before kmalloc itself works.
static void seg_append(kheap_seg_t *seg, uint8_t *base, size_t bytes) {
    seg->base = base;
    seg->top  = base;
    seg->end  = base + bytes;
    seg->next = 0;
    if (!g_kheap_active) {
        g_kheap_active = seg;
    } else {
        kheap_seg_t *t = g_kheap_active;
        while (t->next) t = t->next;
        t->next = seg;
        g_kheap_active = seg;
    }
    g_kheap_total_bytes += bytes;
    kprintf("[kheap] seg @ %p .. %p (%lu KiB; total %lu MiB)\n",
            base, base + bytes,
            (unsigned long)(bytes >> 10),
            (unsigned long)(g_kheap_total_bytes >> 20));
}

void kheap_init(void) {
    // Try the primary 8 MiB chunk; degrade gracefully if PMM is
    // fragmented. The lower bound (1 MiB) keeps stage2's fixed-cost
    // boot allocations from failing on a heavily fragmented map.
    int got = 0;
    uint64_t base = alloc_contig(KHEAP_MIN_PRIMARY, KHEAP_PRIMARY_FRAMES, &got);
    if (!base) panic("kheap_init: PMM cannot satisfy 1 MiB primary heap");

    seg_append(&g_kheap_first_seg, (uint8_t *)base,
               (size_t)got * PAGE_SIZE);

    if (got < KHEAP_PRIMARY_FRAMES) {
        kprintf("[kheap] WARN: degraded primary segment %d/%d frames; "
                "will grow on demand\n",
                got, KHEAP_PRIMARY_FRAMES);
    }
}

// Try to extend the heap by allocating another contiguous chunk.
// Returns 1 if we got something, 0 if PMM is empty. Called under IRQ
// disable.
static int kheap_try_grow(size_t need) {
    // The new segment's header sits at the start of the chunk, so the
    // caller's request needs PAGE_SIZE-aligned room AFTER the header.
    // Add the header overhead before rounding up to frame count.
    size_t hdr_overhead = (sizeof(kheap_seg_t) + 15) & ~(size_t)15;
    int min_frames = (int)((need + hdr_overhead + PAGE_SIZE - 1) / PAGE_SIZE);
    if (min_frames < 1) min_frames = 1;
    int max_frames = KHEAP_GROW_FRAMES;
    if (max_frames < min_frames) max_frames = min_frames;

    int got = 0;
    uint64_t base = alloc_contig(min_frames, max_frames, &got);
    if (!base) return 0;

    // Carve a segment header out of the new block itself — that way we
    // don't recurse into kmalloc to allocate it.
    kheap_seg_t *hdr = (kheap_seg_t *)(uintptr_t)base;
    uint8_t *body = (uint8_t *)hdr + ((sizeof(*hdr) + 15) & ~(size_t)15);
    size_t   bytes = (size_t)got * PAGE_SIZE;
    size_t   body_bytes = bytes - (size_t)(body - (uint8_t *)hdr);

    hdr->base = body;
    hdr->top  = body;
    hdr->end  = body + body_bytes;
    hdr->next = 0;

    kheap_seg_t *t = &g_kheap_first_seg;
    while (t->next) t = t->next;
    t->next = hdr;
    g_kheap_active = hdr;
    g_kheap_total_bytes += body_bytes;

    kprintf("[kheap] grew +%lu KiB (total %lu MiB)\n",
            (unsigned long)(body_bytes >> 10),
            (unsigned long)(g_kheap_total_bytes >> 20));
    return 1;
}

void *kmalloc(size_t n) {
    if (n == 0) return 0;
    n = (n + 15) & ~(size_t)15;
    uint64_t flags = irq_save_cli();

    // Walk segments looking for one that has room.
    kheap_seg_t *s = &g_kheap_first_seg;
    void *r = 0;
    while (s) {
        if (s->base && s->top + n <= s->end) {
            r = s->top;
            s->top += n;
            g_kheap_used_bytes += n;
            break;
        }
        s = s->next;
    }
    if (!r) {
        // Try to grow.
        if (kheap_try_grow(n)) {
            kheap_seg_t *t = g_kheap_active;
            if (t && t->top + n <= t->end) {
                r = t->top;
                t->top += n;
                g_kheap_used_bytes += n;
            }
        }
    }
    irq_restore(flags);

    if (!r && !g_kheap_oom_logged) {
        // Log once at the first OOM; downstream callers must check NULL.
        g_kheap_oom_logged = 1;
        kprintf("[kheap] WARN: out of memory (req %lu B, total %lu MiB)\n",
                (unsigned long)n,
                (unsigned long)(g_kheap_total_bytes >> 20));
    }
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

uint64_t kheap_total_bytes(void) { return g_kheap_total_bytes; }
uint64_t kheap_used_bytes(void)  { return g_kheap_used_bytes; }

// We don't really free; the bump heap doesn't support it. Kept as a
// no-op so call sites read naturally. The big repeat-allocator (task
// stacks) uses its own pool — see task.c.
void kfree(void *p) { (void)p; }
