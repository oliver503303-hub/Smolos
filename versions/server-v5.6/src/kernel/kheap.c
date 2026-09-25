// SmolOS — kernel heap.
//
// Replaces the v1.x..v3.1 bump allocator (whose kfree was a no-op, so
// every app open/close leaked its state and Paint leaked its 576 KiB
// canvas each time). Design goals, in order: never corrupt silently,
// never panic on a bad caller, give memory back, be cheap.
//
//   * Small requests (payload + 8-byte trailer <= 4 KiB) come from
//     size-class free lists. Each class is carved out of 64 KiB arenas
//     taken from the PMM (pmm_alloc_contig). Arenas stay with the heap
//     once carved; the blocks in them are recycled through the lists.
//   * Large requests get their own run of frames straight from the PMM
//     and go straight back to it on kfree, so a closed Paint window
//     really returns its canvas.
//   * Every block has a 32-byte header {magic, class, state, size,
//     front guard, caller, link} directly before the payload and an
//     8-byte trailer guard directly after the requested size. Both
//     guards are derived from the block address, so a stray write of
//     the "right" constant still fails the check.
//   * kfree validates alignment, address range, magic, front guard and
//     trailer. Double free, foreign pointer, overflow and free-list
//     corruption are each counted, logged with the caller address, and
//     survived (the block is leaked rather than trusted).
//   * Freed payloads are poisoned with 0xDD; kheap_check() verifies the
//     poison is intact on every free block, which catches writes after
//     free. Allocated payloads are zero-filled (the old bump heap handed
//     out zeroed frames, so callers may depend on it; kzalloc is now an
//     alias kept for readability).
//   * Leak accounting: live count/bytes/peak per class and in total,
//     plus a per-caller breakdown (kheap_dump) built by walking every
//     live block. Resolve the addresses with
//     `nm -n build/kernel.elf` / `addr2line -e build/kernel.elf`.
//
// Everything mutates under the spinlock "kheap" (v5.6 Phase 4: any core
// may allocate; interrupts are off on this core while it is held). The
// only work done outside it is the zero-fill of a fresh block (already
// ours) and the PMM release of a large block (the PMM's own lock). Small
// blocks are poisoned before they are published on a free list. Inside
// it the heap takes the PMM's lock (a new arena, a large block) and the
// kernel log's (its fault reports), so "kheap" comes before both in the
// lock order (STABILITY.md, v5.6).
//
// Host builds (tools/test_kheap.c, and tools/test_kheap_mt.c with real
// threads under ThreadSanitizer) define HOST_TEST and SPINLOCK_HOST and
// supply the PMM / kprintf / spinlock stubs, then #include this file, so
// the exact kernel code is exercised under the sanitizers.

#ifdef HOST_TEST
#include <stdint.h>
#include <stddef.h>
#include <string.h>
uint64_t pmm_alloc_contig(uint64_t n);
void     pmm_free_contig(uint64_t pa, uint64_t n);
int      pmm_addr_in_range(uint64_t pa);
void     kprintf(const char *fmt, ...);
int      ksnprintf(char *out, size_t cap, const char *fmt, ...);
#include "kheap.h"
#else
#include "kernel.h"
#include "io.h"
#endif
#include "spinlock.h"

static spinlock_t g_kh_lock = SPINLOCK_INIT("kheap");

#define KH_PAGE          4096u
#define KH_ARENA_FRAMES  16u                      // 64 KiB
#define KH_HDR           32u
#define KH_TRAILER       8u
#define KH_ARENA_HDR     64u
#define KH_POISON        0xDD
#define KH_MAGIC_LIVE    0x4C4F4D53u              // "SMOL"
#define KH_MAGIC_FREE    0x45455246u              // "FREE"
#define KH_MAGIC_ARENA   0x414E5241u              // "ARNA"
#define KH_CLS_LARGE     0xFF
#define KH_STATE_FREE    0
#define KH_STATE_LIVE    1
#define KH_STATE_LEAKED  2                        // overflowed; never reused
#define KH_MAX_REQUEST   (256u << 20)             // 256 MiB: anything bigger is a bug
#define KH_LOG_LIMIT     16                       // fault lines per category before going quiet

// Payload capacities (trailer included). Stride = KH_HDR + cap; every
// stride is a multiple of 16 so payloads are 16-byte aligned.
static const uint32_t kh_cap[KHEAP_NCLS] = {
    16, 32, 48, 64, 96, 128, 192, 256, 384, 512, 768, 1024, 1536, 2048, 3072, 4096
};

typedef struct kh_hdr {
    uint32_t magic;
    uint8_t  cls;        // class index or KH_CLS_LARGE
    uint8_t  state;      // KH_STATE_*
    uint16_t pad;
    uint32_t size;       // requested bytes
    uint32_t guard;      // front guard, derived from &hdr
    uint64_t caller;     // return address of the allocator (live) / freer (free)
    uint64_t link;       // free: next free header; large: frame count
} kh_hdr_t;
_Static_assert(sizeof(kh_hdr_t) == KH_HDR, "kh_hdr_t must be 32 bytes");

typedef struct kh_arena {
    uint32_t magic;
    uint8_t  cls;
    uint8_t  frames;
    uint16_t nblocks;
    struct kh_arena *next;
    uint64_t pad[6];
} kh_arena_t;
_Static_assert(sizeof(kh_arena_t) == KH_ARENA_HDR, "kh_arena_t must be 64 bytes");

// Large block: 32 bytes of list linkage at the frame start, then the
// standard header, then the payload (so kfree finds the header at
// p - 32 like any other block).
typedef struct kh_large {
    struct kh_large *prev;
    struct kh_large *next;
    uint64_t frames;
    uint64_t pad;
    kh_hdr_t hdr;
} kh_large_t;
_Static_assert(sizeof(kh_large_t) == 64, "kh_large_t must be 64 bytes");

static kh_hdr_t   *g_free[KHEAP_NCLS];
static kh_arena_t *g_arenas;
static kh_large_t *g_large;
static kheap_stats_t g_st;
static uint32_t    g_logged[8];      // per-category log counters

enum { LOG_OOM, LOG_BADPTR, LOG_DOUBLE, LOG_OVERFLOW, LOG_FREELIST, LOG_UAF };

// ---- guards ----------------------------------------------------------
static inline uint32_t kh_fguard(const kh_hdr_t *h) {
    uint64_t a = (uint64_t)(uintptr_t)h;
    return (uint32_t)((a >> 4) * 0x9E3779B1u) ^ 0xA5C3F00Du;
}
static inline uint64_t kh_tguard(const kh_hdr_t *h) {
    uint64_t a = (uint64_t)(uintptr_t)h;
    return (a * 0x9E3779B97F4A7C15ull) ^ 0xC0DEC0DEDEADBEEFull;
}
static inline uint8_t *kh_payload(kh_hdr_t *h) { return (uint8_t *)h + KH_HDR; }
static inline uint32_t kh_stride(int cls) { return KH_HDR + kh_cap[cls]; }

static void kh_put_trailer(kh_hdr_t *h) {
    uint64_t g = kh_tguard(h);
    uint8_t *t = kh_payload(h) + h->size;
    for (int i = 0; i < (int)KH_TRAILER; i++) t[i] = (uint8_t)(g >> (8 * i));
}
static int kh_trailer_ok(const kh_hdr_t *h) {
    uint64_t g = kh_tguard(h);
    const uint8_t *t = (const uint8_t *)h + KH_HDR + h->size;
    for (int i = 0; i < (int)KH_TRAILER; i++)
        if (t[i] != (uint8_t)(g >> (8 * i))) return 0;
    return 1;
}
static int kh_poison_ok(const kh_hdr_t *h, uint32_t bytes) {
    const uint8_t *p = (const uint8_t *)h + KH_HDR;
    for (uint32_t i = 0; i < bytes; i++)
        if (p[i] != KH_POISON) return 0;
    return 1;
}

static int kh_should_log(int cat) {
    if (g_logged[cat] >= KH_LOG_LIMIT) return 0;
    g_logged[cat]++;
    return 1;
}

static int kh_pick_class(size_t need) {
    for (int c = 0; c < KHEAP_NCLS; c++)
        if (need <= kh_cap[c]) return c;
    return -1;
}

// ---- arenas ----------------------------------------------------------
// Carve a new arena for `cls`, pushing its blocks (lowest address first)
// onto the class free list. Called with the heap's lock held.
static int kh_arena_new(int cls) {
    uint32_t stride = kh_stride(cls);
    uint32_t min_frames = (KH_ARENA_HDR + stride + KH_PAGE - 1) / KH_PAGE;
    // Prefer 64 KiB; on a fragmented PMM accept 16 KiB, then whatever
    // still holds at least one block.
    const uint32_t tries[3] = { KH_ARENA_FRAMES, 4, min_frames };
    uint32_t frames = 0;
    uint64_t pa = 0;
    for (int t = 0; t < 3 && !pa; t++) {
        if (tries[t] < min_frames) continue;
        if (t > 0 && tries[t] == tries[t - 1]) continue;
        frames = tries[t];
        pa = pmm_alloc_contig(frames);
    }
    if (!pa) return 0;

    kh_arena_t *a = (kh_arena_t *)(uintptr_t)pa;
    uint32_t bytes = frames * KH_PAGE;
    uint32_t nblocks = (bytes - KH_ARENA_HDR) / stride;
    a->magic   = KH_MAGIC_ARENA;
    a->cls     = (uint8_t)cls;
    a->frames  = (uint8_t)frames;
    a->nblocks = (uint16_t)nblocks;
    for (int i = 0; i < 6; i++) a->pad[i] = 0;
    a->next    = g_arenas;
    g_arenas   = a;

    uint8_t *base = (uint8_t *)a + KH_ARENA_HDR;
    for (int i = (int)nblocks - 1; i >= 0; i--) {
        kh_hdr_t *h = (kh_hdr_t *)(base + (uint32_t)i * stride);
        h->magic  = KH_MAGIC_FREE;
        h->cls    = (uint8_t)cls;
        h->state  = KH_STATE_FREE;
        h->pad    = 0;
        h->size   = 0;
        h->guard  = kh_fguard(h);
        h->caller = 0;
        h->link   = (uint64_t)(uintptr_t)g_free[cls];
        memset(kh_payload(h), KH_POISON, kh_cap[cls]);
        g_free[cls] = h;
    }
    g_st.arenas++;
    g_st.arena_bytes += bytes;
    g_st.total_bytes += bytes;
    g_st.cls[cls].total += nblocks;
    return 1;
}

// Pop a validated free block for `cls`, or 0. The heap's lock held.
static kh_hdr_t *kh_pop(int cls) {
    kh_hdr_t *h = g_free[cls];
    if (!h) return 0;
    if (h->magic != KH_MAGIC_FREE || h->cls != cls ||
        h->state != KH_STATE_FREE || h->guard != kh_fguard(h)) {
        // Somebody wrote through a freed block's header. Drop the whole
        // list: the blocks behind it are unreachable now, but nothing
        // on it will ever be handed out. A fresh arena replaces them.
        g_st.faults++;
        g_st.faults_freelist++;
        if (kh_should_log(LOG_FREELIST))
            kprintf("[kheap] FAULT free-list corruption in class %u at %p "
                    "(magic %x state %u) — list abandoned\n",
                    (unsigned)cls, (void *)h, (unsigned)h->magic, (unsigned)h->state);
        g_free[cls] = 0;
        return 0;
    }
    g_free[cls] = (kh_hdr_t *)(uintptr_t)h->link;
    return h;
}

static void kh_account_alloc(kh_hdr_t *h, uint64_t footprint) {
    g_st.alloc_calls++;
    g_st.live_blocks++;
    g_st.live_payload_bytes += h->size;
    g_st.used_bytes += footprint;
    if (g_st.used_bytes > g_st.peak_used_bytes) g_st.peak_used_bytes = g_st.used_bytes;
    if (h->cls != KH_CLS_LARGE) {
        kheap_cls_stats_t *c = &g_st.cls[h->cls];
        c->live++;
        c->live_bytes += h->size;
        if (c->live > c->peak) c->peak = c->live;
    } else {
        g_st.large_blocks++;
        g_st.large_bytes += footprint;
    }
}

// ---- public API ------------------------------------------------------
void kheap_init(void) {
    for (int i = 0; i < KHEAP_NCLS; i++) g_free[i] = 0;
    g_arenas = 0;
    g_large  = 0;
    memset(&g_st, 0, sizeof(g_st));
    memset(g_logged, 0, sizeof(g_logged));
    for (int i = 0; i < KHEAP_NCLS; i++) g_st.cls[i].cap = kh_cap[i];
    kprintf("[kheap] init: %u size classes (16..4096 B) in %u KiB arenas, "
            "large blocks direct from PMM, guards + poison on\n",
            (unsigned)KHEAP_NCLS, (unsigned)(KH_ARENA_FRAMES * KH_PAGE / 1024));
}

static void *kh_alloc(size_t n, uint64_t caller) {
    if (n == 0 || n > KH_MAX_REQUEST) return 0;
    size_t need = n + KH_TRAILER;
    int cls = kh_pick_class(need);
    uint64_t flags = spin_lock_irqsave(&g_kh_lock);
    kh_hdr_t *h = 0;

    if (cls >= 0) {
        h = kh_pop(cls);
        if (!h && kh_arena_new(cls)) h = kh_pop(cls);
        if (h) {
            h->magic  = KH_MAGIC_LIVE;
            h->state  = KH_STATE_LIVE;
            h->size   = (uint32_t)n;
            h->guard  = kh_fguard(h);
            h->caller = caller;
            h->link   = 0;
            kh_put_trailer(h);
            kh_account_alloc(h, kh_stride(cls));
        }
    } else {
        uint64_t frames = (sizeof(kh_large_t) + need + KH_PAGE - 1) / KH_PAGE;
        uint64_t pa = pmm_alloc_contig(frames);
        if (pa) {
            kh_large_t *L = (kh_large_t *)(uintptr_t)pa;
            L->frames = frames;
            L->pad    = 0;
            L->prev   = 0;
            L->next   = g_large;
            if (g_large) g_large->prev = L;
            g_large   = L;
            h = &L->hdr;
            h->magic  = KH_MAGIC_LIVE;
            h->cls    = KH_CLS_LARGE;
            h->state  = KH_STATE_LIVE;
            h->pad    = 0;
            h->size   = (uint32_t)n;
            h->guard  = kh_fguard(h);
            h->caller = caller;
            h->link   = frames;
            kh_put_trailer(h);
            g_st.total_bytes += frames * KH_PAGE;
            kh_account_alloc(h, frames * KH_PAGE);
        }
    }
    // out of memory: counted under the lock, reported after it
    int log_oom = 0;
    uint64_t used = 0, total = 0;
    if (!h) {
        g_st.oom_count++;
        log_oom = kh_should_log(LOG_OOM);
        used = g_st.used_bytes;
        total = g_st.total_bytes;
    }
    spin_unlock_irqrestore(&g_kh_lock, flags);

    if (!h) {
        if (log_oom)
            kprintf("[kheap] WARN: out of memory: %lu B requested by %p "
                    "(used %lu KiB, total %lu KiB)\n",
                    (unsigned long)n, (void *)(uintptr_t)caller,
                    (unsigned long)(used >> 10), (unsigned long)(total >> 10));
        return 0;
    }
    memset(kh_payload(h), 0, n);
    return kh_payload(h);
}

void *kmalloc(size_t n) {
    return kh_alloc(n, (uint64_t)(uintptr_t)__builtin_return_address(0));
}

void *kzalloc(size_t n) {
    return kh_alloc(n, (uint64_t)(uintptr_t)__builtin_return_address(0));
}

// Locate and validate the header for a payload pointer. Returns 0 (and
// accounts a fault) if `p` is not a live block of ours. The heap's lock
// held.
static kh_hdr_t *kh_lookup(void *p, uint64_t caller, const char *op) {
    uint64_t a = (uint64_t)(uintptr_t)p;
    kh_hdr_t *h = (kh_hdr_t *)((uint8_t *)p - KH_HDR);
    int ok = (a & 15) == 0 && pmm_addr_in_range(a - KH_HDR) &&
             h->guard == kh_fguard(h) &&
             (h->cls < KHEAP_NCLS || h->cls == KH_CLS_LARGE);
    if (ok && h->cls == KH_CLS_LARGE && ((a - sizeof(kh_large_t)) & (KH_PAGE - 1)) != 0) ok = 0;
    if (ok && h->magic == KH_MAGIC_FREE && h->state == KH_STATE_FREE) {
        g_st.faults++;
        g_st.faults_double_free++;
        if (kh_should_log(LOG_DOUBLE))
            kprintf("[kheap] FAULT double %s of %p by %p (first freed by %p)\n",
                    op, p, (void *)(uintptr_t)caller, (void *)(uintptr_t)h->caller);
        return 0;
    }
    if (!ok || h->magic != KH_MAGIC_LIVE || h->state != KH_STATE_LIVE) {
        g_st.faults++;
        g_st.faults_bad_ptr++;
        if (kh_should_log(LOG_BADPTR))
            kprintf("[kheap] FAULT %s of foreign/corrupt pointer %p by %p\n",
                    op, p, (void *)(uintptr_t)caller);
        return 0;
    }
    return h;
}

static void kh_account_free(kh_hdr_t *h, uint64_t footprint) {
    g_st.free_calls++;
    g_st.live_blocks--;
    g_st.live_payload_bytes -= h->size;
    g_st.used_bytes -= footprint;
    if (h->cls != KH_CLS_LARGE) {
        kheap_cls_stats_t *c = &g_st.cls[h->cls];
        c->live--;
        c->live_bytes -= h->size;
    } else {
        g_st.large_blocks--;
        g_st.large_bytes -= footprint;
    }
}

static void kh_free(void *p, uint64_t caller) {
    if (!p) return;
    uint64_t flags = spin_lock_irqsave(&g_kh_lock);
    kh_hdr_t *h = kh_lookup(p, caller, "free");
    if (!h) { spin_unlock_irqrestore(&g_kh_lock, flags); return; }

    int overflow = !kh_trailer_ok(h);
    if (overflow) {
        g_st.faults++;
        g_st.faults_overflow++;
        if (kh_should_log(LOG_OVERFLOW))
            kprintf("[kheap] FAULT buffer overflow past %p (%u B, allocated by %p) "
                    "detected on free by %p\n",
                    p, (unsigned)h->size, (void *)(uintptr_t)h->caller,
                    (void *)(uintptr_t)caller);
    }

    if (h->cls == KH_CLS_LARGE) {
        kh_large_t *L = (kh_large_t *)((uint8_t *)p - sizeof(kh_large_t));
        uint64_t frames = L->frames;
        // Unlink, then hand the frames back. A large block's overflow
        // only reached its own slack (or beyond our frames, where we
        // can do nothing), so it is safe to return either way.
        if (L->prev) L->prev->next = L->next; else g_large = L->next;
        if (L->next) L->next->prev = L->prev;
        kh_account_free(h, frames * KH_PAGE);
        g_st.total_bytes -= frames * KH_PAGE;
        h->magic  = KH_MAGIC_FREE;
        h->state  = KH_STATE_FREE;
        h->caller = caller;
        spin_unlock_irqrestore(&g_kh_lock, flags);
        pmm_free_contig((uint64_t)(uintptr_t)L, frames);
        return;
    }

    int cls = h->cls;
    kh_account_free(h, kh_stride(cls));
    h->magic  = KH_MAGIC_FREE;
    h->caller = caller;
    if (overflow) {
        // The neighbour's header may be damaged; keep this block out
        // of circulation rather than trust either of them.
        h->state = KH_STATE_LEAKED;
        g_st.leaked_blocks++;
        spin_unlock_irqrestore(&g_kh_lock, flags);
        return;
    }
    // Poison under the lock (at most 4 KiB) so the block is never on
    // the list with a partial poison that kheap_check would flag.
    memset(kh_payload(h), KH_POISON, kh_cap[cls]);
    h->state = KH_STATE_FREE;
    h->link  = (uint64_t)(uintptr_t)g_free[cls];
    g_free[cls] = h;
    spin_unlock_irqrestore(&g_kh_lock, flags);
}

void kfree(void *p) {
    kh_free(p, (uint64_t)(uintptr_t)__builtin_return_address(0));
}

size_t ksize(const void *p) {
    if (!p) return 0;
    uint64_t flags = spin_lock_irqsave(&g_kh_lock);
    kh_hdr_t *h = kh_lookup((void *)p, (uint64_t)(uintptr_t)__builtin_return_address(0), "ksize");
    size_t n = h ? h->size : 0;
    spin_unlock_irqrestore(&g_kh_lock, flags);
    return n;
}

void *krealloc(void *p, size_t n) {
    uint64_t caller = (uint64_t)(uintptr_t)__builtin_return_address(0);
    if (!p) return kh_alloc(n, caller);
    if (n == 0) { kh_free(p, caller); return 0; }
    uint64_t flags = spin_lock_irqsave(&g_kh_lock);
    kh_hdr_t *h = kh_lookup(p, caller, "realloc");
    size_t old = h ? h->size : 0;
    // Shrinking or growing inside the same class: keep the block, move
    // the trailer. Only possible for small blocks (large ones have exact
    // frame counts and re-checking slack is not worth the special case).
    if (h && h->cls != KH_CLS_LARGE && n + KH_TRAILER <= kh_cap[h->cls] && kh_trailer_ok(h)) {
        if (n > old) memset(kh_payload(h) + old, 0, n - old);
        h->size = (uint32_t)n;
        kh_put_trailer(h);
        g_st.live_payload_bytes += n; g_st.live_payload_bytes -= old;
        g_st.cls[h->cls].live_bytes += n; g_st.cls[h->cls].live_bytes -= old;
        spin_unlock_irqrestore(&g_kh_lock, flags);
        return p;
    }
    spin_unlock_irqrestore(&g_kh_lock, flags);
    if (!h) return 0;
    void *q = kh_alloc(n, caller);
    if (!q) return 0;
    memcpy(q, p, old < n ? old : n);
    kh_free(p, caller);
    return q;
}

// (word reads without the lock: a snapshot)
uint64_t kheap_total_bytes(void) { return g_st.total_bytes; }
uint64_t kheap_used_bytes(void)  { return g_st.used_bytes; }
uint64_t kheap_fault_count(void) { return g_st.faults; }

void kheap_get_stats(kheap_stats_t *out) {
    uint64_t flags = spin_lock_irqsave(&g_kh_lock);
    *out = g_st;
    spin_unlock_irqrestore(&g_kh_lock, flags);
}

// Walk every arena and large block. `deep` also verifies the whole
// poison fill of each free block (a few MiB of reads); the light check
// verifies headers, guards, trailers and the first 64 bytes of poison.
// Returns the number of faults found in this walk.
int kheap_check(int deep) {
    int found = 0;
    uint64_t flags = spin_lock_irqsave(&g_kh_lock);
    for (kh_arena_t *a = g_arenas; a; a = a->next) {
        if (a->magic != KH_MAGIC_ARENA || a->cls >= KHEAP_NCLS) {
            found++;
            if (kh_should_log(LOG_UAF))
                kprintf("[kheap] CHECK arena header corrupt at %p\n", (void *)a);
            break;                         // can't trust ->next either
        }
        uint32_t stride = kh_stride(a->cls);
        uint8_t *base = (uint8_t *)a + KH_ARENA_HDR;
        for (uint32_t i = 0; i < a->nblocks; i++) {
            kh_hdr_t *h = (kh_hdr_t *)(base + i * stride);
            int bad = 0;
            if (h->guard != kh_fguard(h) || h->cls != a->cls) bad = 1;
            else if (h->state == KH_STATE_LIVE) {
                if (h->magic != KH_MAGIC_LIVE || h->size + KH_TRAILER > kh_cap[a->cls] ||
                    !kh_trailer_ok(h)) bad = 2;
            } else if (h->state == KH_STATE_FREE) {
                if (h->magic != KH_MAGIC_FREE) bad = 1;
                else if (!kh_poison_ok(h, deep ? kh_cap[a->cls] : (kh_cap[a->cls] < 64 ? kh_cap[a->cls] : 64))) bad = 3;
            } else if (h->state != KH_STATE_LEAKED) bad = 1;
            if (bad) {
                found++;
                if (kh_should_log(LOG_UAF))
                    kprintf("[kheap] CHECK %s at %p (class %u, %u B, caller %p)\n",
                            bad == 1 ? "header corrupt" :
                            bad == 2 ? "overflow on live block" :
                                       "write after free",
                            (void *)kh_payload(h), (unsigned)a->cls,
                            (unsigned)h->size, (void *)(uintptr_t)h->caller);
                if (bad == 3) {
                    // Re-poison so the same block isn't reported forever.
                    memset(kh_payload(h), KH_POISON, kh_cap[a->cls]);
                }
            }
        }
    }
    for (kh_large_t *L = g_large; L; L = L->next) {
        kh_hdr_t *h = &L->hdr;
        if (h->magic != KH_MAGIC_LIVE || h->cls != KH_CLS_LARGE || h->guard != kh_fguard(h) ||
            h->link != L->frames || !kh_trailer_ok(h)) {
            found++;
            if (kh_should_log(LOG_UAF))
                kprintf("[kheap] CHECK large block damaged at %p (%u B, caller %p)\n",
                        (void *)kh_payload(h), (unsigned)h->size, (void *)(uintptr_t)h->caller);
            if (h->guard != kh_fguard(h)) break;   // linkage untrustworthy
        }
    }
    g_st.faults += (uint64_t)found;
    g_st.faults_check += (uint64_t)found;
    g_st.checks++;
    spin_unlock_irqrestore(&g_kh_lock, flags);
    return found;
}

// Per-caller breakdown of live blocks (top 12 by bytes) plus the class
// table. `out` receives one line at a time; pass 0 for serial.
static void kh_line_serial(const char *s) { kprintf("%s\n", s); }

typedef struct { uint64_t caller; uint64_t count; uint64_t bytes; } kh_site_t;
#define KH_SITES 48

static void kh_site_add(kh_site_t *sites, int *n, uint64_t caller, uint64_t bytes) {
    for (int i = 0; i < *n; i++)
        if (sites[i].caller == caller) { sites[i].count++; sites[i].bytes += bytes; return; }
    if (*n < KH_SITES) { sites[*n].caller = caller; sites[*n].count = 1; sites[*n].bytes = bytes; (*n)++; return; }
    // Table full: fold into the "other" slot (caller 0).
    for (int i = 0; i < *n; i++)
        if (sites[i].caller == 0) { sites[i].count++; sites[i].bytes += bytes; return; }
    sites[KH_SITES - 1].caller = 0; sites[KH_SITES - 1].count = 1; sites[KH_SITES - 1].bytes = bytes;
}

void kheap_dump(void (*out)(const char *), int what) {
    if (!out) out = kh_line_serial;
    char b[96];
    kheap_stats_t st;
    kheap_get_stats(&st);

    if (what & KHEAP_DUMP_SUMMARY) {
        ksnprintf(b, sizeof(b), "heap: %lu KiB used / %lu KiB held, peak %lu KiB",
                  (unsigned long)(st.used_bytes >> 10), (unsigned long)(st.total_bytes >> 10),
                  (unsigned long)(st.peak_used_bytes >> 10));
        out(b);
        ksnprintf(b, sizeof(b), "live: %lu blocks, %lu KiB payload; large: %lu blocks, %lu KiB",
                  (unsigned long)st.live_blocks, (unsigned long)(st.live_payload_bytes >> 10),
                  (unsigned long)st.large_blocks, (unsigned long)(st.large_bytes >> 10));
        out(b);
        ksnprintf(b, sizeof(b), "calls: %lu alloc, %lu free, %lu oom; arenas: %lu (%lu KiB)",
                  (unsigned long)st.alloc_calls, (unsigned long)st.free_calls,
                  (unsigned long)st.oom_count, (unsigned long)st.arenas,
                  (unsigned long)(st.arena_bytes >> 10));
        out(b);
        ksnprintf(b, sizeof(b), "faults: %lu (bad ptr %lu, double free %lu, overflow %lu, "
                  "list %lu, check %lu)",
                  (unsigned long)st.faults, (unsigned long)st.faults_bad_ptr,
                  (unsigned long)st.faults_double_free, (unsigned long)st.faults_overflow,
                  (unsigned long)st.faults_freelist, (unsigned long)st.faults_check);
        out(b);
    }
    if (what & KHEAP_DUMP_CLASSES) {
        out("class   live   peak  carved   live-bytes");
        for (int c = 0; c < KHEAP_NCLS; c++) {
            if (st.cls[c].total == 0) continue;
            ksnprintf(b, sizeof(b), "%5u %6u %6u %7u %12lu",
                      (unsigned)st.cls[c].cap, (unsigned)st.cls[c].live,
                      (unsigned)st.cls[c].peak, (unsigned)st.cls[c].total,
                      (unsigned long)st.cls[c].live_bytes);
            out(b);
        }
    }
    if (what & KHEAP_DUMP_SITES) {
        static kh_site_t sites[KH_SITES];      // static: this runs on a task stack
        int n = 0;
        uint64_t flags = spin_lock_irqsave(&g_kh_lock);
        for (kh_arena_t *a = g_arenas; a && a->magic == KH_MAGIC_ARENA && a->cls < KHEAP_NCLS; a = a->next) {
            uint32_t stride = kh_stride(a->cls);
            uint8_t *base = (uint8_t *)a + KH_ARENA_HDR;
            for (uint32_t i = 0; i < a->nblocks; i++) {
                kh_hdr_t *h = (kh_hdr_t *)(base + i * stride);
                if (h->state == KH_STATE_LIVE && h->magic == KH_MAGIC_LIVE)
                    kh_site_add(sites, &n, h->caller, h->size);
            }
        }
        for (kh_large_t *L = g_large; L; L = L->next)
            if (L->hdr.magic == KH_MAGIC_LIVE) kh_site_add(sites, &n, L->hdr.caller, L->hdr.size);
        spin_unlock_irqrestore(&g_kh_lock, flags);
        // selection sort by bytes, descending
        for (int i = 0; i < n; i++) {
            int best = i;
            for (int j = i + 1; j < n; j++) if (sites[j].bytes > sites[best].bytes) best = j;
            if (best != i) { kh_site_t t = sites[i]; sites[i] = sites[best]; sites[best] = t; }
        }
        out("live blocks by allocation site (nm -n build/kernel.elf):");
        int shown = 0;
        for (int i = 0; i < n && shown < 12; i++, shown++) {
            ksnprintf(b, sizeof(b), "  %p  %6lu blocks  %10lu B",
                      (void *)(uintptr_t)sites[i].caller,
                      (unsigned long)sites[i].count, (unsigned long)sites[i].bytes);
            out(b);
        }
        if (n > shown) {
            ksnprintf(b, sizeof(b), "  ... %d more sites", n - shown);
            out(b);
        }
    }
}
