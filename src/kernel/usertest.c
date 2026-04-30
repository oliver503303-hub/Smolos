// SmolOS — load and launch the embedded usertest blob in ring 3.
//
// Strategy:
//   1. Build a fresh address space (vmm_new_address_space) that shares
//      the kernel's identity-mapped lower half via pml4[0].
//   2. Map user pages in pml4[1] (VA >= 512 GiB) so the user mappings
//      are isolated from the shared kernel PDPT.
//   3. Spawn a user task with entry=USER_CODE_VA and the stack just
//      below USER_STACK_TOP.
//
// The embedded blob is in userblob.asm as section .userblob between
// two labels we read here.

#include "kernel.h"

extern uint8_t usertest_blob_start[];
extern uint8_t usertest_blob_end[];

// pml4 index 1 (private per-process, separate from kernel pml4[0])
#define USER_CODE_VA   0x0000008000000000ULL
#define USER_STACK_VA  0x000000800000F000ULL
#define USER_STACK_TOP 0x0000008000010000ULL

#define PTE_P    0x001
#define PTE_RW   0x002
#define PTE_US   0x004
#define PTE_NX   (1ULL << 63)

void usertest_run(void) {
    uint64_t blob_size = (uint64_t)(usertest_blob_end - usertest_blob_start);
    if (blob_size > PAGE_SIZE) {
        kprintf("[usertest] blob too big (%lu bytes)\n", blob_size);
        return;
    }

    uint64_t pml4 = vmm_new_address_space();
    if (!pml4) { kprintf("[usertest] no pml4\n"); return; }

    uint64_t code_pa = pmm_alloc_frame();
    uint64_t stk_pa  = pmm_alloc_frame();
    if (!code_pa || !stk_pa) {
        kprintf("[usertest] OOM\n");
        return;
    }

    // copy blob into code page (kernel sees it identity-mapped)
    uint8_t *kcode = (uint8_t *)code_pa;
    for (uint64_t i = 0; i < blob_size; i++) kcode[i] = usertest_blob_start[i];

    // map user code (executable, RW for now to keep things simple)
    vmm_map(pml4, USER_CODE_VA,  code_pa, PTE_P | PTE_RW | PTE_US);
    // map user stack
    vmm_map(pml4, USER_STACK_VA, stk_pa,  PTE_P | PTE_RW | PTE_US);

    task_spawn_user("usertest", USER_CODE_VA, pml4, USER_STACK_TOP - 16);
    extern void shell_print(const char *);
    shell_print("[shell] usertest spawned in ring 3");
}
