// SmolOS — load and launch the embedded usertest blob in ring 3.
//
// Strategy:
//   1. Build a fresh address space (vmm_new_address_space) that shares
//      the kernel's lower-half identity map.
//   2. Map two user pages: 0x40000000 = code (copy of the blob), and
//      0x4000F000 = user stack (one page).
//   3. Mark all four levels with USER bit so ring 3 can walk them.
//   4. Spawn a user task with entry=0x40000000 and rsp=0x40010000.
//
// The embedded blob is in usertest.asm as section .usertext between two
// labels we read here.

#include "kernel.h"

extern uint8_t usertest_blob_start[];
extern uint8_t usertest_blob_end[];

#define USER_CODE_VA   0x40000000ULL
#define USER_STACK_VA  0x4000F000ULL
#define USER_STACK_TOP 0x40010000ULL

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
