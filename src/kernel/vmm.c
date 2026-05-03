// SmolOS — Virtual memory manager.
//
// We give every process its own PML4. The bottom half of every PML4 is
// shared with stage2's identity map of the first 1 GiB so kernel code,
// data, MMIO and the framebuffer are reachable from any address space.
//
// User pages are mapped in the upper half (canonical 64-bit) below the
// kernel — actually we keep it simple and use the lower half too, just
// at fixed VAs that don't collide with the kernel's identity-mapped
// 0..1 GiB region. Pick user code at 0x40000000 and stack at
// 0x7FFF_F000 (just below the 2 GiB mark, still within 1 GiB? no —
// we'll simply put it inside the identity range). For a hobby OS this
// is fine: kernel runs identity-mapped at <1 GiB and user runs at
// fixed 0x40000000+ in the same lower half but with USER bit set.

#include "kernel.h"

#define PTE_P    0x001
#define PTE_RW   0x002
#define PTE_US   0x004
#define PTE_PS   0x080         // 2 MiB page (only valid in PD)

static uint64_t g_kernel_pml4_pa;        // copy of stage2's PML4 we use as template

static uint64_t *phys_to_virt(uint64_t pa) {
    // We're identity-mapped, so VA = PA in kernel mode.
    return (uint64_t *)pa;
}

static uint64_t pml4_idx(uint64_t va) { return (va >> 39) & 0x1FF; }
static uint64_t pdpt_idx(uint64_t va) { return (va >> 30) & 0x1FF; }
static uint64_t pd_idx  (uint64_t va) { return (va >> 21) & 0x1FF; }
static uint64_t pt_idx  (uint64_t va) { return (va >> 12) & 0x1FF; }

uint64_t vmm_kernel_pml4(void) {
    if (!g_kernel_pml4_pa) {
        // CR3 was set by stage2 to PML4_ADDR; capture it.
        uint64_t cr3;
        __asm__ __volatile__("mov %%cr3, %0" : "=r"(cr3));
        g_kernel_pml4_pa = cr3 & ~0xFFFULL;
    }
    return g_kernel_pml4_pa;
}

uint64_t vmm_new_address_space(void) {
    uint64_t kpml4 = vmm_kernel_pml4();
    uint64_t pa    = pmm_alloc_frame();
    if (!pa) return 0;

    uint64_t *dst = phys_to_virt(pa);
    uint64_t *src = phys_to_virt(kpml4);
    // Copy the lower 256 entries (lower half) so user code sees the
    // kernel's identity-mapped 0..1 GiB. Upper half stays 0 — the
    // kernel doesn't currently use it, and copying it would leak any
    // future kernel-only mappings into a user PML4.
    for (int i = 0; i < 256; i++) dst[i] = src[i];
    for (int i = 256; i < 512; i++) dst[i] = 0;
    return pa;
}

static uint64_t alloc_table(void) {
    return pmm_alloc_frame();
}

void vmm_map(uint64_t pml4_pa, uint64_t va, uint64_t pa, uint64_t flags) {
    uint64_t *pml4 = phys_to_virt(pml4_pa);
    uint64_t i4 = pml4_idx(va);

    if (!(pml4[i4] & PTE_P)) {
        uint64_t t = alloc_table();
        // PMM exhaustion in the middle of a vmm_map walk used to silently
        // store 0 as a table address; the next dereference would walk
        // through phys 0 (real-mode IVT etc.) and corrupt arbitrary memory
        // before faulting. Make it loud instead.
        if (!t) panic("vmm_map: PMM exhausted (PDPT)");
        pml4[i4] = t | PTE_P | PTE_RW | (flags & PTE_US);
    } else {
        // ensure US is propagated up if we're mapping a user page
        pml4[i4] |= (flags & PTE_US);
    }
    uint64_t *pdpt = phys_to_virt(pml4[i4] & ~0xFFFULL);

    uint64_t i3 = pdpt_idx(va);
    if (!(pdpt[i3] & PTE_P)) {
        uint64_t t = alloc_table();
        if (!t) panic("vmm_map: PMM exhausted (PD)");
        pdpt[i3] = t | PTE_P | PTE_RW | (flags & PTE_US);
    } else {
        if (pdpt[i3] & PTE_PS) {
            // Stage2's PD uses 2 MiB pages — we need to split. For our
            // simple scheme, we never user-map inside that range, so
            // panic if someone tries.
            panic("vmm_map: collision with 2 MiB kernel page");
        }
        pdpt[i3] |= (flags & PTE_US);
    }
    uint64_t *pd = phys_to_virt(pdpt[i3] & ~0xFFFULL);

    uint64_t i2 = pd_idx(va);
    if (!(pd[i2] & PTE_P)) {
        uint64_t t = alloc_table();
        if (!t) panic("vmm_map: PMM exhausted (PT)");
        pd[i2] = t | PTE_P | PTE_RW | (flags & PTE_US);
    } else {
        if (pd[i2] & PTE_PS) {
            panic("vmm_map: collision with 2 MiB kernel page (PD)");
        }
        pd[i2] |= (flags & PTE_US);
    }
    uint64_t *pt = phys_to_virt(pd[i2] & ~0xFFFULL);

    uint64_t i1 = pt_idx(va);
    pt[i1] = (pa & ~0xFFFULL) | PTE_P | flags;

    __asm__ __volatile__("invlpg (%0)" : : "r"(va) : "memory");
}

void vmm_destroy_address_space(uint64_t pml4_pa) {
    // Walk the user half of the PML4 and free every PDPT/PD/PT we
    // allocated during vmm_map. The kernel half is shared (entries 0..255
    // come from kernel PML4) and must NOT be freed.
    //
    // Mapped data frames themselves are owned by the caller, not by us;
    // we still don't free them, but we no longer leak the page-table
    // pages on every user-task exit.
    if (!pml4_pa) return;
    uint64_t *pml4 = phys_to_virt(pml4_pa);
    for (int i = 256; i < 512; i++) {
        uint64_t pml4e = pml4[i];
        if (!(pml4e & PTE_P)) continue;
        uint64_t *pdpt = phys_to_virt(pml4e & ~0xFFFULL);
        for (int j = 0; j < 512; j++) {
            uint64_t pdpe = pdpt[j];
            if (!(pdpe & PTE_P) || (pdpe & PTE_PS)) continue;
            uint64_t *pd = phys_to_virt(pdpe & ~0xFFFULL);
            for (int k = 0; k < 512; k++) {
                uint64_t pde = pd[k];
                if (!(pde & PTE_P) || (pde & PTE_PS)) continue;
                pmm_free_frame(pde & ~0xFFFULL);
            }
            pmm_free_frame(pdpe & ~0xFFFULL);
        }
        pmm_free_frame(pml4e & ~0xFFFULL);
    }
    pmm_free_frame(pml4_pa);
}
