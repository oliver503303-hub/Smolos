// SmolOS — virtual memory manager (v4.0: real per-process address spaces).
//
// Layout of every address space (pml4[0] only; the upper 511 entries
// are unused):
//
//   PDPT[0]  0 .. 1 GiB   kernel: stage2's identity map (PD0), shared,
//                         supervisor-only (the PDEs carry US=0).
//   PDPT[1]  1 .. 2 GiB   process image (linked at 0x40000000), heap
//   PDPT[2]  2 .. 3 GiB   process stack (top at 0x80000000) and the
//                         window back-buffers the kernel maps in
//   PDPT[3]  3 .. 4 GiB   kernel: framebuffer / MMIO (PD3), shared
//   PML4[256] (0xFFFF8000_00000000): the physmap, a supervisor-only
//                         linear map of all physical RAM (mem.c), so the
//                         kernel can reach frames above 1 GiB whatever
//                         CR3 is loaded. Page tables themselves always
//                         come from the low zone (identity-mapped).
//
// The kernel is linked at 1 MiB and runs identity-mapped, so kernel
// code can dereference a validated user pointer directly while the
// process's CR3 is loaded (syscalls) — no copy_from_user gymnastics.
// User code links with the default small code model because
// everything it addresses by symbol sits below 2 GiB.
//
// The kernel's own PML4 (stage2's, at 0x1000) is left untouched: its
// pml4[0] has US=0, so nothing under it is ever reachable from ring 3
// even if a stray user mapping ended up in the wrong table.

#include "kernel.h"

#define PTE_P    0x001
#define PTE_RW   0x002
#define PTE_US   0x004
#define PTE_PS   0x080
#define PTE_SHARED (1ULL << 9)      // AVL bit: frame owned by the kernel, don't free

static uint64_t g_kernel_pml4_pa;

static uint64_t *P(uint64_t pa) { return (uint64_t *)(uintptr_t)pa; }   // identity map

static uint64_t pdpt_idx(uint64_t va) { return (va >> 30) & 0x1FF; }
static uint64_t pd_idx  (uint64_t va) { return (va >> 21) & 0x1FF; }
static uint64_t pt_idx  (uint64_t va) { return (va >> 12) & 0x1FF; }

uint64_t vmm_kernel_pml4(void) {
    if (!g_kernel_pml4_pa) {
        uint64_t cr3;
        __asm__ __volatile__("mov %%cr3, %0" : "=r"(cr3));
        g_kernel_pml4_pa = cr3 & ~0xFFFULL;
    }
    return g_kernel_pml4_pa;
}

int vmm_user_va_ok(uint64_t va) {
    return va >= VMM_USER_LO && va < VMM_USER_HI;
}

uint64_t vmm_new_address_space(void) {
    uint64_t kpml4 = vmm_kernel_pml4();
    uint64_t *kpdpt = P(P(kpml4)[0] & ~0xFFFULL);
    uint64_t pml4 = pmm_alloc_frame();
    uint64_t pdpt = pmm_alloc_frame();
    if (!pml4 || !pdpt) {
        if (pml4) pmm_free_frame(pml4);
        if (pdpt) pmm_free_frame(pdpt);
        return 0;
    }
    uint64_t *d = P(pdpt);
    d[0] = kpdpt[0];                         // kernel 0..1 GiB (US=0 on the PDEs)
    d[3] = kpdpt[3];                         // framebuffer / MMIO 3..4 GiB
    P(pml4)[0] = pdpt | PTE_P | PTE_RW | PTE_US;
    P(pml4)[PHYSMAP_PML4_IDX] = pmm_physmap_pml4e();   // all RAM, supervisor only
    return pml4;
}

// Map one 4 KiB page. `flags` = PTE_RW / PTE_US / PTE_SHARED bits; P is
// implied. Returns 0 on success, -1 if a table could not be allocated
// or the VA is outside the user window.
int vmm_map(uint64_t pml4_pa, uint64_t va, uint64_t pa, uint64_t flags) {
    if (!vmm_user_va_ok(va)) return -1;
    uint64_t *pdpt = P(P(pml4_pa)[0] & ~0xFFFULL);
    uint64_t i3 = pdpt_idx(va);
    if (!(pdpt[i3] & PTE_P)) {
        uint64_t t = pmm_alloc_frame();
        if (!t) return -1;
        pdpt[i3] = t | PTE_P | PTE_RW | PTE_US;
    }
    uint64_t *pd = P(pdpt[i3] & ~0xFFFULL);
    uint64_t i2 = pd_idx(va);
    if (!(pd[i2] & PTE_P)) {
        uint64_t t = pmm_alloc_frame();
        if (!t) return -1;
        pd[i2] = t | PTE_P | PTE_RW | PTE_US;
    }
    uint64_t *pt = P(pd[i2] & ~0xFFFULL);
    uint64_t i1 = pt_idx(va);
    pt[i1] = (pa & ~0xFFFULL) | PTE_P | (flags & (PTE_RW | PTE_US | PTE_SHARED));
    __asm__ __volatile__("invlpg (%0)" : : "r"(va) : "memory");
    return 0;
}

#ifdef SERVER_BUILD
// v5.6 Phase 6 (srv_mm.c, srv_swap.c): a program's page-table entry for va,
// to read or change with atomic operations. vmm_pte makes no table (0: the
// tables are not there, so neither is the page); vmm_pte_make makes the
// missing ones (0: no memory for one).
uint64_t *vmm_pte(uint64_t pml4_pa, uint64_t va) {
    if (!vmm_user_va_ok(va)) return 0;
    uint64_t e = P(P(pml4_pa)[0] & ~0xFFFULL)[pdpt_idx(va)];
    if (!(e & PTE_P) || (e & PTE_PS)) return 0;
    e = P(e & ~0xFFFULL)[pd_idx(va)];
    if (!(e & PTE_P) || (e & PTE_PS)) return 0;
    return &P(e & ~0xFFFULL)[pt_idx(va)];
}
uint64_t *vmm_pte_make(uint64_t pml4_pa, uint64_t va) {
    if (!vmm_user_va_ok(va)) return 0;
    uint64_t *pdpt = P(P(pml4_pa)[0] & ~0xFFFULL);
    uint64_t i3 = pdpt_idx(va);
    if (!(pdpt[i3] & PTE_P)) {
        uint64_t t = pmm_alloc_frame();
        if (!t) return 0;
        pdpt[i3] = t | PTE_P | PTE_RW | PTE_US;
    }
    uint64_t *pd = P(pdpt[i3] & ~0xFFFULL);
    uint64_t i2 = pd_idx(va);
    if (!(pd[i2] & PTE_P)) {
        uint64_t t = pmm_alloc_frame();
        if (!t) return 0;
        pd[i2] = t | PTE_P | PTE_RW | PTE_US;
    }
    return &P(pd[i2] & ~0xFFFULL)[pt_idx(va)];
}
#endif

// Physical address behind a user VA, or 0 when not present.
uint64_t vmm_lookup(uint64_t pml4_pa, uint64_t va) {
    if (!vmm_user_va_ok(va)) return 0;
    uint64_t *pdpt = P(P(pml4_pa)[0] & ~0xFFFULL);
    uint64_t e = pdpt[pdpt_idx(va)];
    if (!(e & PTE_P) || (e & PTE_PS)) return 0;
    e = P(e & ~0xFFFULL)[pd_idx(va)];
    if (!(e & PTE_P) || (e & PTE_PS)) return 0;
    e = P(e & ~0xFFFULL)[pt_idx(va)];
    if (!(e & PTE_P)) return 0;
    return (e & 0x000FFFFFFFFFF000ULL) | (va & 0xFFF);
}

// Unmap one page; returns its PTE (so the caller can free the frame if
// it owns it), or 0 if nothing was mapped.
uint64_t vmm_unmap(uint64_t pml4_pa, uint64_t va) {
    if (!vmm_user_va_ok(va)) return 0;
    uint64_t *pdpt = P(P(pml4_pa)[0] & ~0xFFFULL);
    uint64_t e = pdpt[pdpt_idx(va)];
    if (!(e & PTE_P)) return 0;
    uint64_t *pd = P(e & ~0xFFFULL);
    e = pd[pd_idx(va)];
    if (!(e & PTE_P)) return 0;
    uint64_t *pt = P(e & ~0xFFFULL);
    uint64_t pte = pt[pt_idx(va)];
    pt[pt_idx(va)] = 0;
    __asm__ __volatile__("invlpg (%0)" : : "r"(va) : "memory");
    return pte;
}

// Every page of [va, va+len) is present (and user-accessible).
int vmm_range_present(uint64_t pml4_pa, uint64_t va, uint64_t len) {
    if (len == 0) return 1;
    uint64_t end = va + len;
    if (end < va) return 0;
    if (!vmm_user_va_ok(va) || !vmm_user_va_ok(end - 1)) return 0;
    for (uint64_t p = va & ~0xFFFULL; p < end; p += 0x1000)
        if (!vmm_lookup(pml4_pa, p)) return 0;
    return 1;
}

// Free everything the process owns: data frames (unless PTE_SHARED),
// page tables, the PDPT and the PML4. Never touches PDPT[0] / PDPT[3],
// which belong to the kernel.
void vmm_destroy_address_space(uint64_t pml4_pa) {
    if (!pml4_pa) return;
    uint64_t pdpt_pa = P(pml4_pa)[0] & ~0xFFFULL;
    uint64_t *pdpt = P(pdpt_pa);
    for (int i3 = 1; i3 <= 2; i3++) {
        if (!(pdpt[i3] & PTE_P)) continue;
        uint64_t pd_pa = pdpt[i3] & ~0xFFFULL;
        uint64_t *pd = P(pd_pa);
        for (int i2 = 0; i2 < 512; i2++) {
            if (!(pd[i2] & PTE_P) || (pd[i2] & PTE_PS)) continue;
            uint64_t pt_pa = pd[i2] & ~0xFFFULL;
            uint64_t *pt = P(pt_pa);
            for (int i1 = 0; i1 < 512; i1++) {
                uint64_t pte = pt[i1];
                if ((pte & PTE_P) && !(pte & PTE_SHARED))
                    pmm_free_frame(pte & 0x000FFFFFFFFFF000ULL);
#ifdef SERVER_BUILD
                else if (!(pte & PTE_P) && (pte & (1ULL << 11))) {
                    extern void swap_free_entry(uint64_t pte);
                    swap_free_entry(pte);           // v5.6 Phase 6: a page in the swap file
                }
#endif
            }
            pmm_free_frame(pt_pa);
        }
        pmm_free_frame(pd_pa);
        pdpt[i3] = 0;
    }
    pmm_free_frame(pdpt_pa);
    pmm_free_frame(pml4_pa);
}
