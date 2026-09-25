// SmolOS Server v5.6 Phase 6: a program's memory.
//
// Pages on first use. A program's heap (below its break), its stack and
// the zero part of its data (.bss) get memory only when the program first
// touches a page: the page fault comes to core 0 (isr.c), which takes a
// zeroed frame and maps it, and the program goes on. A run of such faults
// in a row maps more pages at a time (up to 16: fault-around). Its code and
// constants are the app pack's own pages, mapped read-only (shared code:
// pak.c keeps each program on page boundaries); only the pages of its
// data that hold bytes from the file are copied at start.
//
// Commit. What a program may use is promised at spawn (its own image
// pages, 64 pages of stack) and at brk (its heap): the promise fails, as
// memory ran out did in v5.5 (spawn fails, malloc returns NULL), when all
// the promises would be more than memory (free, the disk cache, what the
// programs hold) plus the swap file, less a reserve only the kernel uses.
//
// Pointer checks (syscall.c's uok_in, uok_out, ustr_ok): before a system
// call uses a buffer, every page of it is made present (a page on first
// use, or read back from the swap file) and pinned: the PIN bit in its
// page-table entry, set with an atomic compare-and-swap, keeps the pager
// away from it until the call ends (mm_call_end clears it). A page with
// the bit set is never taken away; the pager takes a page only with the
// same kind of compare-and-swap, so one of the two always loses and looks
// again. An "out" buffer must be writable.
//
// Where it runs: everything that changes a program's page tables runs on
// core 0 with the program's mm_lock (proc.c) taken: its faults, the slow
// part of its pointer checks (a call running on the network's core moves
// to core 0 for that and back), brk, and the pager. The fast part of a
// pointer check (the page is there: pin it) and the unpinning at the end of
// a call are atomic operations on the entries and run on any core.
#include "kernel.h"
#include "proc_int.h"
#include "spinlock.h"
#include "bcache.h"
#include "mm.h"

#define PTE_P      0x001ULL
#define PTE_RW     0x002ULL
#define PTE_US     0x004ULL
#define PTE_A      0x020ULL
#define PTE_D      0x040ULL
#define PTE_SHARED (1ULL << 9)
#define PTE_PIN    (1ULL << 10)
#define PTE_SWAP   (1ULL << 11)
#define PTE_NX     (1ULL << 63)
#define PTE_ADDR   0x000FFFFFFFFFF000ULL
#define PG         4096ULL
#define PAGE_UP(x) (((x) + PG - 1) & ~(PG - 1))
#define STACK_PAGES (SMOL_USER_STACK_SIZE / PG)
#define AROUND_MAX 16

static inline void invlpg(uint64_t va) { __asm__ __volatile__("invlpg (%0)" : : "r"(va) : "memory"); }

// ---------------------------------------------------------------- counts
static spinlock_t g_commit_lock = SPINLOCK_INIT("commit");   // (a leaf)
static uint64_t g_committed;                // pages promised to all programs
static volatile uint64_t g_prog_frames;     // frames the programs hold (their private pages)
static volatile uint64_t g_faults_zero, g_faults_swap, g_commit_refused;

void mm_frames_add(proc_t *p, int64_t n) {
    p->frames = (uint64_t)((int64_t)p->frames + n);
    __atomic_add_fetch(&g_prog_frames, (uint64_t)n, __ATOMIC_RELAXED);
}
uint64_t mm_program_frames(void) { return g_prog_frames; }
uint64_t mm_committed(void) { return g_committed; }

// what may be promised in all: memory (free, the cache, what the programs
// hold) and the swap file, less the kernel's reserve
uint64_t mm_commit_limit(void) {
    uint64_t r;
    pmm_marks(&r, 0, 0, 0);
    uint64_t have = mem_available_frames() + g_prog_frames + swap_total_slots();
    return have > r ? have - r : 0;
}

int mm_commit(proc_t *p, uint64_t pages) {
    uint64_t lim = mm_commit_limit();
    uint64_t fl = spin_lock_irqsave(&g_commit_lock);
    if (g_committed + pages > lim) {
        g_commit_refused++;
        spin_unlock_irqrestore(&g_commit_lock, fl);
        return -1;
    }
    g_committed += pages;
    p->commit += pages;
    spin_unlock_irqrestore(&g_commit_lock, fl);
    return 0;
}
void mm_uncommit(proc_t *p, uint64_t pages) {
    uint64_t fl = spin_lock_irqsave(&g_commit_lock);
    if (pages > p->commit) pages = p->commit;
    p->commit -= pages;
    g_committed -= pages < g_committed ? pages : g_committed;
    spin_unlock_irqrestore(&g_commit_lock, fl);
}

void mm_counts(mm_counts_t *c) {
    c->committed = g_committed;
    c->commit_limit = mm_commit_limit();
    c->program_frames = g_prog_frames;
    c->faults_zero = g_faults_zero;
    c->faults_swap = g_faults_swap;
    c->commit_refused = g_commit_refused;
}

// ---------------------------------------------------------------- regions
// The pages of p that start as zeros and get memory on first use: its heap
// below the break, its stack, the part of a writable image segment past
// the file's bytes. 1 and [*lo, *hi) and the direction a run of faults
// goes in (the stack grows down), or 0: not such a page.
static int zero_region(proc_t *p, uint64_t pg, uint64_t *lo, uint64_t *hi, int *dir) {
    uint64_t heap_hi = PAGE_UP(p->brk);
    if (pg >= p->brk_start && pg < heap_hi) { *lo = p->brk_start; *hi = heap_hi; *dir = 1; return 1; }
    uint64_t slo = SMOL_USER_STACK_TOP - SMOL_USER_STACK_SIZE;
    if (pg >= slo && pg < SMOL_USER_STACK_TOP) { *lo = slo; *hi = SMOL_USER_STACK_TOP; *dir = -1; return 1; }
    for (int i = 0; i < p->nseg; i++)
        if (p->seg[i].write && pg >= p->seg[i].zero_from && pg < p->seg[i].end) {
            *lo = p->seg[i].zero_from; *hi = p->seg[i].end; *dir = 1;
            return 1;
        }
    return 0;
}

// ---------------------------------------------------------------- frames
// a zeroed frame for a program's page, while more than the kernel's reserve
// is left (the disk cache gives memory back by itself when it is short)
static uint64_t user_frame(void) {
    uint64_t r;
    pmm_marks(&r, 0, 0, 0);
    if (mem_available_frames() <= r) return 0;
    return pmm_alloc_frame_user();
}

static int nx_on(void) {
    static int v = -1;
    if (v < 0) {
        uint32_t lo, hi;
        __asm__ __volatile__("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000080u));
        v = (lo >> 11) & 1;
    }
    return v;
}

// (mm_lock) the entry for pg, set to e (the tables made if missing). -1: no memory for a table.
static int set_pte(proc_t *p, uint64_t pg, uint64_t e) {
    uint64_t *pte = vmm_pte_make(p->pml4, pg);
    if (!pte) return -1;
    __atomic_store_n(pte, e, __ATOMIC_RELEASE);
    invlpg(pg);
    return 0;
}

// ---------------------------------------------------------------- faults
// (mm_lock, core 0) make page pg of p present: zeros on first use, or back
// from the swap file; pinned too if pin. 1 done; 0 not a page p may have
// (or a write to a read-only one); -1 no memory (waited up to 10 s for the
// pager); -2 its page in the swap file came back damaged.
static int resolve_locked(proc_t *p, uint64_t pg, int write, int pin) {
    for (int waited = 0; ; ) {
        uint64_t *pte = vmm_pte(p->pml4, pg);
        uint64_t e = pte ? __atomic_load_n(pte, __ATOMIC_ACQUIRE) : 0;
        if (e & PTE_P) {
            if (!(e & PTE_US) || (write && !(e & PTE_RW))) return 0;
            if (pin) __atomic_or_fetch(pte, PTE_PIN, __ATOMIC_ACQ_REL);
            return 1;
        }
        int r;
        if (e & PTE_SWAP) {
            r = swap_in_locked(p, pg, pte, pin);
            if (r == 1) { p->faults_swap++; g_faults_swap++; }
        } else if (e) {
            return 0;                               // (not a state a page stays in outside the pager)
        } else {
            uint64_t lo, hi;
            int dir;
            if (!zero_region(p, pg, &lo, &hi, &dir)) return 0;
            uint64_t pa = user_frame();
            if (pa) {
                if (set_pte(p, pg, pa | PTE_P | PTE_RW | PTE_US | PTE_A | PTE_D | (pin ? PTE_PIN : 0)) < 0) {
                    pmm_free_frame(pa);
                    return -1;
                }
                mm_frames_add(p, 1);
                p->faults_zero++;
                g_faults_zero++;
                return 1;
            }
            r = -1;
        }
        if (r != -1) return r;
        // no memory: the pager (swap) makes some, up to 10 s
        if (!swap_on() || waited++ >= 100) return -1;
        swap_wake_pager();
        mm_unlock(p);
        task_sleep_ms(100);
        mm_lock(p);
    }
}

// (mm_lock) after a page on first use at pg: faults in a row get more pages
// mapped at a time, up to 16, in the same region and page table, while
// memory is plentiful (above the pager's high mark)
static void fault_around(proc_t *p, uint64_t pg) {
    uint64_t lo, hi;
    int dir;
    if (!zero_region(p, pg, &lo, &hi, &dir)) return;
    int run = pg == p->fa_next && p->fa_run > 0 ? p->fa_run * 2 : 1;
    if (run > AROUND_MAX) run = AROUND_MAX;
    uint64_t high;
    pmm_marks(0, 0, &high, 0);
    int mapped = 1;
    uint64_t q = pg;
    for (int k = 1; k < run; k++) {
        q = dir > 0 ? q + PG : q - PG;
        if (q < lo || q >= hi || (q >> 21) != (pg >> 21)) break;
        uint64_t *pte = vmm_pte(p->pml4, q);
        if (!pte || *pte) break;
        if (mem_available_frames() <= high) break;
        uint64_t pa = pmm_alloc_frame_user();
        if (!pa) break;
        __atomic_store_n(pte, pa | PTE_P | PTE_RW | PTE_US | PTE_A | PTE_D, __ATOMIC_RELEASE);
        invlpg(q);
        mm_frames_add(p, 1);
        p->faults_zero++;
        mapped++;
    }
    p->fa_run = run;
    p->fa_next = dir > 0 ? pg + (uint64_t)mapped * PG : pg - (uint64_t)mapped * PG;
}

// isr.c: a program's page fault on a page that is not present, on core 0
// with interrupts on. 1: resolved (the program goes on); 0: not a page it
// may have (the fault is reported and ends it); -1: no memory for it.
int mm_user_fault(proc_t *p, uint64_t va, uint64_t err) {
    if (!p || cpu_id() != 0) return 0;
    uint64_t pg = va & ~(PG - 1);
    if (!vmm_user_va_ok(pg)) return 0;
    proc_call_begin(p, 0);                  // (a kill waits until the page is in)
    mm_lock(p);
    uint64_t z0 = p->faults_zero;
    int r = resolve_locked(p, pg, (err & 2) != 0, 0);
    if (r == 1 && p->faults_zero != z0) fault_around(p, pg);   // (after a page on first use, not one back from swap)
    mm_unlock(p);
    proc_call_end(p);                       // (a kill asked meanwhile, or a page back damaged, ends it here)
    return r;
}

// ---------------------------------------------------------------- pins
static void pin_note(proc_t *p, uint64_t lo, uint64_t hi) {
    if (p->npins > 0 && lo <= p->pins[p->npins - 1].hi && hi >= p->pins[p->npins - 1].lo) {
        if (lo < p->pins[p->npins - 1].lo) p->pins[p->npins - 1].lo = lo;
        if (hi > p->pins[p->npins - 1].hi) p->pins[p->npins - 1].hi = hi;
        return;
    }
    if (p->npins < PROC_PINS) { p->pins[p->npins].lo = lo; p->pins[p->npins].hi = hi; p->npins++; }
    else p->pins_lost = 1;
}

// the slow way: on core 0 with the lock (a call on the network's core
// moves there and back, as its gates do)
static int pin_slow(proc_t *p, uint64_t pg, int write) {
    int back = -1;
    if (cpu_id() != 0) { back = cpu_id(); task_hop(0); }
    mm_lock(p);
    int r = resolve_locked(p, pg, write, 1);
    mm_unlock(p);
    if (back >= 0) task_hop(back);
    return r == 1;
}

static int pin_page(proc_t *p, uint64_t pg, int write) {
    for (int tries = 0; tries < 16; tries++) {
        uint64_t *pte = vmm_pte(p->pml4, pg);
        uint64_t e = pte ? __atomic_load_n(pte, __ATOMIC_ACQUIRE) : 0;
        if (!(e & PTE_P)) return pin_slow(p, pg, write);
        if (!(e & PTE_US) || (write && !(e & PTE_RW))) return 0;
        if (e & PTE_PIN) return 1;
        if (__atomic_compare_exchange_n(pte, &e, e | PTE_PIN, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return 1;
    }
    return pin_slow(p, pg, write);
}

// syscall.c: [va, va+len) of the calling program, ready for the kernel to
// read (write = 0) or write (write = 1) until the call ends. 1 yes, 0 no.
int proc_user_prepare(proc_t *p, uint64_t va, uint64_t len, int write) {
    if (!p) return 0;
    if (len == 0) return 1;
    uint64_t end = va + len;
    if (end < va || !vmm_user_va_ok(va) || !vmm_user_va_ok(end - 1)) return 0;
    uint64_t lo = va & ~(PG - 1), hi = PAGE_UP(end);
    pin_note(p, lo, hi);                    // (before: a page pinned and then a failure is unpinned too)
    for (uint64_t pg = lo; pg < hi; pg += PG)
        if (!pin_page(p, pg, write)) return 0;
    return 1;
}

static void unpin_range(proc_t *p, uint64_t lo, uint64_t hi) {
    for (uint64_t pg = lo; pg < hi; pg += PG) {
        uint64_t *pte = vmm_pte(p->pml4, pg);
        if (pte) __atomic_and_fetch(pte, ~PTE_PIN, __ATOMIC_ACQ_REL);
    }
}

// the end of a system call (proc_call_end): its pins go
void mm_call_end(proc_t *p) {
    if (!p || (!p->npins && !p->pins_lost)) return;
    for (int i = 0; i < p->npins; i++) unpin_range(p, p->pins[i].lo, p->pins[i].hi);
    if (p->pins_lost) {                     // (more ranges than it keeps: every page)
        unpin_range(p, SMOL_USER_BASE, PAGE_UP(p->brk));
        unpin_range(p, SMOL_USER_STACK_TOP - SMOL_USER_STACK_SIZE, SMOL_USER_STACK_TOP);
    }
    p->npins = 0;
    p->pins_lost = 0;
}

// ---------------------------------------------------------------- the break
// (mm_lock) give back the pages in [lo, hi): frames and swap slots; the
// page-table entries become empty. How many pages had memory.
uint64_t mm_release_range(proc_t *p, uint64_t lo, uint64_t hi) {
    uint64_t n = 0;
    for (uint64_t pg = lo; pg < hi; pg += PG) {
        uint64_t *pte = vmm_pte(p->pml4, pg);
        if (!pte) { pg = (pg | ((1ULL << 21) - 1)) + 1 - PG; continue; }   // (no table: the next one)
        uint64_t e = __atomic_exchange_n(pte, 0, __ATOMIC_ACQ_REL);
        if (e & PTE_P) {
            invlpg(pg);
            if (!(e & PTE_SHARED)) { pmm_free_frame(e & PTE_ADDR); mm_frames_add(p, -1); n++; }
        } else if (e & PTE_SWAP) {
            swap_free_entry(e);
            if (p->swapped) p->swapped--;
            n++;
        }
    }
    return n;
}

// SYS_BRK (proc.c): the break moves; memory comes on first use. The heap
// promised grows or shrinks with it (a refusal: the old break).
uint64_t mm_brk(proc_t *p, uint64_t new_brk) {
    uint64_t old_end = PAGE_UP(p->brk), new_end = PAGE_UP(new_brk);
    if (new_end > old_end) {
        if (mm_commit(p, (new_end - old_end) / PG) < 0) {
            kprintf("[mm] '%s' pid=%d: the heap may not grow by %lu KiB (memory and swap are promised)\n",
                    p->name, p->pid, (unsigned long)((new_end - old_end) >> 10));
            return p->brk;
        }
        mm_lock(p);
        p->brk = new_brk;
        mm_unlock(p);
    } else {
        mm_lock(p);
        if (new_end < old_end) mm_release_range(p, new_end, old_end);
        p->brk = new_brk;
        mm_unlock(p);
        if (new_end < old_end) mm_uncommit(p, (old_end - new_end) / PG);
    }
    return p->brk;
}

// SYS_MDISCARD: [va, va+len) of the heap (page-aligned, below the break)
// back to the system; the pages read as zeros when touched again (the
// promise stays). How many pages had memory, or -1.
int64_t mm_discard(proc_t *p, uint64_t va, uint64_t len) {
    if ((va & (PG - 1)) || (len & (PG - 1)) || va + len < va) return -1;
    if (va < p->brk_start || va + len > PAGE_UP(p->brk)) return -1;
    mm_lock(p);
    uint64_t n = mm_release_range(p, va, va + len);
    mm_unlock(p);
    return (int64_t)n;
}

// ---------------------------------------------------------------- the image
typedef struct {
    uint8_t  ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} ehdr_t;
typedef struct {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
} phdr_t;
#define PT_LOAD 1
#define PF_X 1
#define PF_W 2

// (spawn, before the program runs: no lock needed) a private page at va:
// zeros, and the segment's file bytes that fall in it
static int private_page(proc_t *p, uint64_t va, const phdr_t *ph, const uint8_t *img, uint64_t flags) {
    uint64_t pa = vmm_lookup(p->pml4, va);
    if (pa) {                               // (two segments in one page: the page is theirs, writable if one is)
        pa &= ~(PG - 1);
        uint64_t *pte = vmm_pte(p->pml4, va);
        if ((flags & PTE_RW) && pte) { *pte = (*pte | PTE_RW) & ~PTE_NX; invlpg(va); }
    } else {
        pa = pmm_alloc_frame_user();
        if (!pa) return -1;
        if (set_pte(p, va, pa | PTE_P | PTE_US | PTE_A | PTE_D | flags) < 0) { pmm_free_frame(pa); return -1; }
        mm_frames_add(p, 1);
    }
    uint64_t a = ph->vaddr > va ? ph->vaddr : va;
    uint64_t b = ph->vaddr + ph->filesz < va + PG ? ph->vaddr + ph->filesz : va + PG;
    if (b > a) memcpy((uint8_t *)pmm_p2v(pa) + (a - va), img + ph->offset + (a - ph->vaddr), b - a);
    return 0;
}

// proc.c's elf_load in the Server Edition. img_pa: where the program's
// bytes are in the shared app pack (page-aligned), 0 if they are not.
const char *mm_load_elf(proc_t *p, const uint8_t *img, uint32_t size, uint64_t img_pa, uint64_t *entry_out) {
    if (size < sizeof(ehdr_t)) return "file too small";
    ehdr_t eh;
    memcpy(&eh, img, sizeof(eh));
    if (eh.ident[0] != 0x7F || eh.ident[1] != 'E' || eh.ident[2] != 'L' || eh.ident[3] != 'F') return "not an ELF file";
    if (eh.ident[4] != 2 || eh.ident[5] != 1) return "not ELF64 little-endian";
    if (eh.machine != 0x3E) return "not x86-64";
    if (eh.type != 2) return "not an executable (ET_EXEC)";
    if (eh.phentsize != sizeof(phdr_t) || eh.phnum == 0 || eh.phnum > 16) return "bad program headers";
    if (eh.phoff > size || eh.phoff + (uint64_t)eh.phnum * sizeof(phdr_t) > size) return "program headers out of file";
    if (!vmm_user_va_ok(eh.entry)) return "entry point outside user space";
    phdr_t ph[16];
    int idx[PROC_SEGS];
    p->nseg = 0;
    uint64_t max_end = SMOL_USER_BASE, own = 0;
    for (int i = 0; i < eh.phnum; i++) {
        memcpy(&ph[i], img + eh.phoff + (uint64_t)i * sizeof(phdr_t), sizeof(phdr_t));
        if (ph[i].type != PT_LOAD || ph[i].memsz == 0) continue;
        const phdr_t *h = &ph[i];
        if (h->filesz > h->memsz) return "segment filesz > memsz";
        if (h->offset > size || h->offset + h->filesz > size) return "segment outside file";
        if (h->vaddr < SMOL_USER_BASE || h->vaddr + h->memsz > SMOL_USER_HEAP_MAX || h->vaddr + h->memsz < h->vaddr)
            return "segment outside the program window";
        if (p->nseg >= PROC_SEGS) return "too many segments";
        int k = p->nseg++;
        idx[k] = i;
        p->seg[k].start = h->vaddr & ~(PG - 1);
        p->seg[k].end = PAGE_UP(h->vaddr + h->memsz);
        p->seg[k].write = (h->flags & PF_W) != 0;
        p->seg[k].zero_from = p->seg[k].write ? PAGE_UP(h->vaddr + h->filesz) : p->seg[k].end;
        if (p->seg[k].zero_from < p->seg[k].start) p->seg[k].zero_from = p->seg[k].start;
        if (p->seg[k].end > max_end) max_end = p->seg[k].end;
    }
    // a read-only segment is shared when its pages are the pack's own
    // (offset and address agree within a page) and no writable segment
    // shares a page with it
    int share[PROC_SEGS];
    for (int k = 0; k < p->nseg; k++) {
        const phdr_t *h = &ph[idx[k]];
        share[k] = !p->seg[k].write && img_pa && (h->offset & (PG - 1)) == (h->vaddr & (PG - 1)) && h->filesz == h->memsz;
        for (int j = 0; j < p->nseg && share[k]; j++)
            if (p->seg[j].write && p->seg[j].start < p->seg[k].end && p->seg[k].start < p->seg[j].end) share[k] = 0;
        if (!share[k]) own += (p->seg[k].end - p->seg[k].start) / PG;
    }
    if (mm_commit(p, own + STACK_PAGES) < 0) return "not enough memory (memory and swap are promised to the programs running)";
    int nx = nx_on();
    for (int k = 0; k < p->nseg; k++) {
        const phdr_t *h = &ph[idx[k]];
        uint64_t nxb = nx && !(h->flags & PF_X) ? PTE_NX : 0;
        if (share[k]) {
            for (uint64_t va = p->seg[k].start; va < p->seg[k].end; va += PG) {
                uint64_t fo = h->offset - (h->vaddr - va);          // (page-aligned)
                if (fo >= size) return "internal: a page past the file";
                if (set_pte(p, va, (img_pa + fo) | PTE_P | PTE_US | PTE_A | PTE_SHARED | nxb) < 0) return "out of memory";
                p->shared++;
            }
        } else if (!p->seg[k].write) {
            for (uint64_t va = p->seg[k].start; va < p->seg[k].end; va += PG)
                if (private_page(p, va, h, img, nxb) < 0) return "out of memory";
        } else {
            for (uint64_t va = p->seg[k].start; va < p->seg[k].zero_from; va += PG)
                if (private_page(p, va, h, img, PTE_RW) < 0) return "out of memory";
        }
    }
    p->brk_start = p->brk = max_end;
    *entry_out = eh.entry;
    return 0;
}

// spawn: the stack's top page now (the arguments are written there), the
// rest on first use. 0, or -1.
int mm_map_stack_top(proc_t *p) {
    uint64_t pg = SMOL_USER_STACK_TOP - PG;
    uint64_t pa = pmm_alloc_frame_user();
    if (!pa) return -1;
    if (set_pte(p, pg, pa | PTE_P | PTE_RW | PTE_US | PTE_A | PTE_D) < 0) { pmm_free_frame(pa); return -1; }
    mm_frames_add(p, 1);
    return 0;
}

// the process slot is freed (proc.c, with its mm_lock, before the address
// space goes): its frames, swap slots and promise
void mm_exit(proc_t *p) {
    uint64_t fl = spin_lock_irqsave(&g_commit_lock);
    g_committed -= p->commit < g_committed ? p->commit : g_committed;
    p->commit = 0;
    spin_unlock_irqrestore(&g_commit_lock, fl);
    __atomic_sub_fetch(&g_prog_frames, p->frames, __ATOMIC_RELAXED);
    p->frames = 0;
    p->swapped = 0;
}
