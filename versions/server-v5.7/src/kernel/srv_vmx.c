// SmolOS Server: VM Station on Intel VT-x (v5.7). The owner, 2026-09-25:
// "my proxmox has a intel cpu ... make it able to run intel". The same small
// PC as on AMD-V (srv_vm.c, the devices in srv_vm_dev.c): the guest runs in
// VMX non-root operation with EPT (extended page tables: it sees only its
// own memory, as with AMD's nested paging) on its reserved core, and every
// VM exit goes to the same devices, MSRs and CPUID as on AMD.
//
// What differs from AMD-V:
//   - VMXON on the core while a VM runs there (CR4.VMXE; the firmware's
//     IA32_FEATURE_CONTROL must allow it), a VMCS for each VM (VMCLEAR,
//     VMPTRLD, VMLAUNCH, then VMRESUME). The VMCS is written on the VM's
//     own core: the core the VM is prepared on (0) has no VMXON.
//   - The guest's RAX is not kept by the processor: vm_vmx_run keeps it
//     with the other registers (vm_gregs_t.rax).
//   - STAR, LSTAR, CSTAR, SFMASK and KERNEL_GS_BASE go in and out through
//     the VMCS's MSR areas (AMD's VMLOAD/VMSAVE switched them).
//   - VMX fixes some bits of CR0 and CR4 (PE, NE, PG; VMXE): the guest sees
//     its own values (read shadows); a write that changes one exits here.
//     Paging off is refused, as on AMD.
//   - An NMI while the guest runs exits here and goes to the kernel's own
//     handler (int $2): NMIs stop the cores at a panic (srv_smp.c).
//   - An exit leaves the GDT and IDT limits at 0xFFFF: the kernel's are
//     loaded again when the VM stops.
// Nested virtualization (SmolOS itself in a VM, as on the owner's Proxmox):
// the SmolOS VM needs the CPU type "host" (or a model with vmx) and nested
// virtualization on in the host's kvm_intel.
#include "kernel.h"
#include "cmdshell.h"
#include "srv_vm.h"


// ---- the capability MSRs (Intel SDM vol. 3, appendix A)
#define MSR_FEATURE_CONTROL 0x3A
#define MSR_VMX_BASIC       0x480
#define MSR_VMX_PIN         0x481
#define MSR_VMX_PROC        0x482
#define MSR_VMX_EXIT        0x483
#define MSR_VMX_ENTRY       0x484
#define MSR_VMX_CR0_FIXED0  0x486
#define MSR_VMX_CR0_FIXED1  0x487
#define MSR_VMX_CR4_FIXED0  0x488
#define MSR_VMX_CR4_FIXED1  0x489
#define MSR_VMX_PROC2       0x48B
#define MSR_VMX_EPT_VPID    0x48C
#define MSR_VMX_TRUE_PIN    0x48D
#define MSR_VMX_TRUE_PROC   0x48E
#define MSR_VMX_TRUE_EXIT   0x48F
#define MSR_VMX_TRUE_ENTRY  0x490
#define MSR_EFER            0xC0000080
#define MSR_PAT             0x277
#define CR4_VMXE            (1ull << 13)

// ---- the controls
#define PIN_EXTINT      (1u << 0)
#define PIN_NMI         (1u << 3)
#define PROC_INTWIN     (1u << 2)
#define PROC_TSCOFF     (1u << 3)
#define PROC_HLT        (1u << 7)
#define PROC_MWAIT      (1u << 10)
#define PROC_CR8LOAD    (1u << 19)
#define PROC_CR8STORE   (1u << 20)
#define PROC_IO         (1u << 24)
#define PROC_MSRBM      (1u << 28)
#define PROC_MONITOR    (1u << 29)
#define PROC_2ND        (1u << 31)
#define PROC2_EPT       (1u << 1)
#define PROC2_VPID      (1u << 5)
#define PROC2_WBINVD    (1u << 6)
#define EXIT_HOST64     (1u << 9)
#define EXIT_SAVE_PAT   (1u << 18)
#define EXIT_LOAD_PAT   (1u << 19)
#define EXIT_SAVE_EFER  (1u << 20)
#define EXIT_LOAD_EFER  (1u << 21)
#define ENTRY_IA32E     (1u << 9)
#define ENTRY_LOAD_PAT  (1u << 14)
#define ENTRY_LOAD_EFER (1u << 15)

// ---- VMCS fields (appendix B)
enum {
    F_VPID = 0x0000,
    G_ES_SEL = 0x0800, G_CS_SEL = 0x0802, G_SS_SEL = 0x0804, G_DS_SEL = 0x0806, G_FS_SEL = 0x0808, G_GS_SEL = 0x080A,
    G_LDTR_SEL = 0x080C, G_TR_SEL = 0x080E,
    H_ES_SEL = 0x0C00, H_CS_SEL = 0x0C02, H_SS_SEL = 0x0C04, H_DS_SEL = 0x0C06, H_FS_SEL = 0x0C08, H_GS_SEL = 0x0C0A,
    H_TR_SEL = 0x0C0C,
    F_MSR_BITMAP = 0x2004, F_EXIT_MSR_STORE = 0x2006, F_EXIT_MSR_LOAD = 0x2008, F_ENTRY_MSR_LOAD = 0x200A,
    F_TSC_OFFSET = 0x2010, F_EPTP = 0x201A, R_GUEST_PHYS = 0x2400,
    G_LINK = 0x2800, G_DEBUGCTL = 0x2802, G_PAT = 0x2804, G_EFER = 0x2806,
    H_PAT = 0x2C00, H_EFER = 0x2C02,
    F_PIN = 0x4000, F_PROC = 0x4002, F_EXC_BITMAP = 0x4004, F_PF_MASK = 0x4006, F_PF_MATCH = 0x4008, F_CR3_COUNT = 0x400A,
    F_EXIT_CTLS = 0x400C, F_EXIT_STORE_N = 0x400E, F_EXIT_LOAD_N = 0x4010, F_ENTRY_CTLS = 0x4012, F_ENTRY_LOAD_N = 0x4014,
    F_ENTRY_INFO = 0x4016, F_ENTRY_ERR = 0x4018, F_ENTRY_LEN = 0x401A, F_PROC2 = 0x401E,
    R_INSN_ERROR = 0x4400, R_REASON = 0x4402, R_INTR_INFO = 0x4404, R_INTR_ERR = 0x4406, R_IDT_INFO = 0x4408,
    R_IDT_ERR = 0x440A, R_INSN_LEN = 0x440C,
    G_ES_LIM = 0x4800, G_CS_LIM = 0x4802, G_SS_LIM = 0x4804, G_DS_LIM = 0x4806, G_FS_LIM = 0x4808, G_GS_LIM = 0x480A,
    G_LDTR_LIM = 0x480C, G_TR_LIM = 0x480E, G_GDTR_LIM = 0x4810, G_IDTR_LIM = 0x4812,
    G_ES_AR = 0x4814, G_CS_AR = 0x4816, G_SS_AR = 0x4818, G_DS_AR = 0x481A, G_FS_AR = 0x481C, G_GS_AR = 0x481E,
    G_LDTR_AR = 0x4820, G_TR_AR = 0x4822, G_INTR_STATE = 0x4824, G_ACTIVITY = 0x4826, G_SYSENTER_CS = 0x482A,
    H_SYSENTER_CS = 0x4C00,
    F_CR0_MASK = 0x6000, F_CR4_MASK = 0x6002, F_CR0_SHADOW = 0x6004, F_CR4_SHADOW = 0x6006,
    R_QUAL = 0x6400,
    G_CR0 = 0x6800, G_CR3 = 0x6802, G_CR4 = 0x6804, G_ES_BASE = 0x6806, G_CS_BASE = 0x6808, G_SS_BASE = 0x680A,
    G_DS_BASE = 0x680C, G_FS_BASE = 0x680E, G_GS_BASE = 0x6810, G_LDTR_BASE = 0x6812, G_TR_BASE = 0x6814,
    G_GDTR_BASE = 0x6816, G_IDTR_BASE = 0x6818, G_DR7 = 0x681A, G_RSP = 0x681C, G_RIP = 0x681E, G_RFLAGS = 0x6820,
    G_PENDING_DBG = 0x6822, G_SYSENTER_ESP = 0x6824, G_SYSENTER_EIP = 0x6826,
    H_CR0 = 0x6C00, H_CR3 = 0x6C02, H_CR4 = 0x6C04, H_FS_BASE = 0x6C06, H_GS_BASE = 0x6C08, H_TR_BASE = 0x6C0A,
    H_GDTR_BASE = 0x6C0C, H_IDTR_BASE = 0x6C0E, H_SYSENTER_ESP = 0x6C10, H_SYSENTER_EIP = 0x6C12, H_RSP = 0x6C14,
    H_RIP = 0x6C16,
};

// ---- the instructions
static inline int vmx_on(uint64_t pa) {
    uint8_t bad;
    __asm__ __volatile__("vmxon %1; setna %0" : "=q"(bad) : "m"(pa) : "cc", "memory");
    return bad ? -1 : 0;
}
static inline void vmx_off(void) { __asm__ __volatile__("vmxoff" ::: "cc", "memory"); }
static inline int vmclear(uint64_t pa) {
    uint8_t bad;
    __asm__ __volatile__("vmclear %1; setna %0" : "=q"(bad) : "m"(pa) : "cc", "memory");
    return bad ? -1 : 0;
}
static inline int vmptrld(uint64_t pa) {
    uint8_t bad;
    __asm__ __volatile__("vmptrld %1; setna %0" : "=q"(bad) : "m"(pa) : "cc", "memory");
    return bad ? -1 : 0;
}
static inline uint64_t vmread(uint64_t f) {
    uint64_t v = 0;
    __asm__ __volatile__("vmread %1, %0" : "=r"(v) : "r"(f) : "cc");
    return v;
}
static int g_wfail;                              // a VMWRITE that failed (the field's name is in the log)
static inline void vmwrite(uint64_t f, uint64_t v) {
    uint8_t bad;
    __asm__ __volatile__("vmwrite %2, %1; setna %0" : "=q"(bad) : "r"(f), "r"(v) : "cc");
    if (bad && !g_wfail) { g_wfail = 1; kprintf("[vm] VT-x: VMWRITE of field 0x%lx failed\n", (unsigned long)f); }
}
static inline void invept(int type, uint64_t eptp) {
    struct { uint64_t eptp, zero; } __attribute__((aligned(16))) d = { eptp, 0 };
    __asm__ __volatile__("invept %0, %1" : : "m"(d), "r"((uint64_t)type) : "cc", "memory");
}
static inline void invvpid(int type, uint16_t vpid) {
    struct { uint64_t vpid, gla; } __attribute__((aligned(16))) d = { vpid, 0 };
    __asm__ __volatile__("invvpid %0, %1" : : "m"(d), "r"((uint64_t)type) : "cc", "memory");
}
static inline uint64_t rdtsc(void) { uint32_t lo, hi; __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi)); return ((uint64_t)hi << 32) | lo; }
static inline uint64_t cr0_get(void) { uint64_t v; __asm__ __volatile__("mov %%cr0, %0" : "=r"(v)); return v; }
static inline uint64_t cr3_get(void) { uint64_t v; __asm__ __volatile__("mov %%cr3, %0" : "=r"(v)); return v; }
static inline uint64_t cr4_get(void) { uint64_t v; __asm__ __volatile__("mov %%cr4, %0" : "=r"(v)); return v; }
static inline void cr0_set(uint64_t v) { __asm__ __volatile__("mov %0, %%cr0" : : "r"(v) : "memory"); }
static inline void cr4_set(uint64_t v) { __asm__ __volatile__("mov %0, %%cr4" : : "r"(v) : "memory"); }

// VMLAUNCH / VMRESUME with the guest's registers (RSP and RIP are in the
// VMCS). The exit lands at vm_vmx_exit with RSP as it was written to
// HOST_RSP here (the guest registers pointer on top): 0 after an exit, 1
// when the processor refused the entry (VMfail: the VM-instruction error
// field says why). Called with interrupts off.
extern int vm_vmx_run(vm_gregs_t *g, uint64_t *host_rsp, int resume);
extern void vm_vmx_exit(void);
__asm__(
    ".text\n.global vm_vmx_run\nvm_vmx_run:\n"
    "  push %rbx\n  push %rbp\n  push %r12\n  push %r13\n  push %r14\n  push %r15\n"
    "  push %rdi\n"
    "  cmp (%rsi), %rsp\n  je 1f\n"
    "  mov %rsp, (%rsi)\n  mov $0x6C14, %eax\n  vmwrite %rsp, %rax\n"
    "1:\n"
    "  test %edx, %edx\n"                         // (the flags last until VMLAUNCH/VMRESUME: MOV keeps them)
    "  mov %rdi, %rax\n"
    "  mov 0(%rax), %rbx\n  mov 8(%rax), %rcx\n  mov 16(%rax), %rdx\n  mov 24(%rax), %rsi\n  mov 32(%rax), %rdi\n"
    "  mov 40(%rax), %rbp\n  mov 48(%rax), %r8\n  mov 56(%rax), %r9\n  mov 64(%rax), %r10\n  mov 72(%rax), %r11\n"
    "  mov 80(%rax), %r12\n  mov 88(%rax), %r13\n  mov 96(%rax), %r14\n  mov 104(%rax), %r15\n"
    "  mov 112(%rax), %rax\n"
    "  jnz 2f\n  vmlaunch\n  jmp 3f\n"
    "2:\n  vmresume\n"
    "3:\n"
    "  pop %rdi\n  pop %r15\n  pop %r14\n  pop %r13\n  pop %r12\n  pop %rbp\n  pop %rbx\n"
    "  mov $1, %eax\n  ret\n"
    ".global vm_vmx_exit\nvm_vmx_exit:\n"
    "  push %rax\n  mov 8(%rsp), %rax\n"
    "  mov %rbx, 0(%rax)\n  mov %rcx, 8(%rax)\n  mov %rdx, 16(%rax)\n  mov %rsi, 24(%rax)\n  mov %rdi, 32(%rax)\n"
    "  mov %rbp, 40(%rax)\n  mov %r8, 48(%rax)\n  mov %r9, 56(%rax)\n  mov %r10, 64(%rax)\n  mov %r11, 72(%rax)\n"
    "  mov %r12, 80(%rax)\n  mov %r13, 88(%rax)\n  mov %r14, 96(%rax)\n  mov %r15, 104(%rax)\n"
    "  pop %rbx\n  mov %rbx, 112(%rax)\n"
    "  pop %rdi\n  pop %r15\n  pop %r14\n  pop %r13\n  pop %r12\n  pop %rbp\n  pop %rbx\n"
    "  xor %eax, %eax\n  ret\n");
_Static_assert(__builtin_offsetof(vm_gregs_t, rax) == 112, "vm_vmx_run keeps RAX at 112");

// ---------------------------------------------------------------- VT-x here?
static struct {
    int      ok;
    uint32_t rev;                                   // the VMCS revision
    uint32_t pin, proc, proc2, exit, entry;         // the controls, with the bits the processor wants on
    uint64_t cr0_fixed0, cr0_fixed1, cr4_fixed0, cr4_fixed1;
    int      vpid, invept_type;                     // VPID usable; INVEPT single (1) or all (2) contexts
} g_cap;

// a control: what we want, with what the processor wants set (allowed-0
// settings); -1 when a bit we need is not allowed (allowed-1)
static int ctl(uint32_t msr, uint32_t want, uint32_t *out) {
    uint64_t v = rdmsr(msr);
    uint32_t must = (uint32_t)v, may = (uint32_t)(v >> 32);
    if (want & ~may) return -1;
    *out = want | must;
    return 0;
}

int vmx_check(char *why, int cap) {
    uint32_t a, b, c, d;
    __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1u), "c"(0));
    if (!(c & (1u << 5))) return 0;                 // (the caller says: neither AMD-V nor VT-x)
    uint64_t fc = rdmsr(MSR_FEATURE_CONTROL);
    if ((fc & 1) && !(fc & 4)) {
        ksnprintf(why, cap, "Intel VT-x is turned off in the firmware (IA32_FEATURE_CONTROL): turn it on in the BIOS setup");
        return -1;
    }
    uint64_t basic = rdmsr(MSR_VMX_BASIC);
    int tru = (basic >> 55) & 1;
    if (((basic >> 32) & 0x1FFF) > 4096 || ((basic >> 50) & 0xF) != 6 || ((basic >> 48) & 1)) {
        ksnprintf(why, cap, "the processor's Intel VT-x keeps its VMCS in a way VM Station does not use");
        return -1;
    }
    g_cap.rev = (uint32_t)basic & 0x7FFFFFFFu;
    uint32_t p1;
    if (ctl(tru ? MSR_VMX_TRUE_PROC : MSR_VMX_PROC, PROC_2ND, &p1) < 0 ||
        ctl(MSR_VMX_PROC2, PROC2_EPT, &p1) < 0) {
        ksnprintf(why, cap, "the processor has Intel VT-x but no EPT (extended page tables): in Proxmox, set the CPU type to host");
        return -1;
    }
    uint64_t ev = rdmsr(MSR_VMX_EPT_VPID);
    if (!(ev & (1ull << 6)) || !(ev & (1ull << 14)) || !(ev & (1ull << 16)) || !(ev & (1ull << 20)) || !(ev & (3ull << 25))) {
        ksnprintf(why, cap, "the processor's EPT lacks 4-level tables, write-back memory, 2 MiB pages or INVEPT");
        return -1;
    }
    g_cap.invept_type = (ev & (1ull << 25)) ? 1 : 2;
    const char *miss = 0;
    if (ctl(tru ? MSR_VMX_TRUE_PIN : MSR_VMX_PIN, PIN_EXTINT | PIN_NMI, &g_cap.pin) < 0) miss = "interrupt and NMI exits";
    else if (ctl(tru ? MSR_VMX_TRUE_PROC : MSR_VMX_PROC, PROC_TSCOFF | PROC_HLT | PROC_MWAIT | PROC_CR8LOAD | PROC_CR8STORE |
                 PROC_IO | PROC_MSRBM | PROC_MONITOR | PROC_2ND, &g_cap.proc) < 0) miss = "HLT, I/O, CR8 and MSR exits";
    else if (ctl(tru ? MSR_VMX_TRUE_PROC : MSR_VMX_PROC, PROC_INTWIN, &p1) < 0) miss = "interrupt-window exits";
    else if (ctl(tru ? MSR_VMX_TRUE_EXIT : MSR_VMX_EXIT, EXIT_HOST64 | EXIT_SAVE_PAT | EXIT_LOAD_PAT | EXIT_SAVE_EFER | EXIT_LOAD_EFER,
                 &g_cap.exit) < 0) miss = "a 64-bit host with PAT and EFER switched";
    else if (ctl(tru ? MSR_VMX_TRUE_ENTRY : MSR_VMX_ENTRY, ENTRY_IA32E | ENTRY_LOAD_PAT | ENTRY_LOAD_EFER, &g_cap.entry) < 0)
        miss = "64-bit guests with PAT and EFER loaded";
    else if (ctl(MSR_VMX_PROC2, PROC2_EPT | PROC2_WBINVD, &g_cap.proc2) < 0) miss = "WBINVD exits";
    if (miss) { ksnprintf(why, cap, "the processor's Intel VT-x lacks what VM Station needs (%s)", miss); return -1; }
    // VPID (the guest's TLB entries kept apart, not flushed at each exit): when there
    uint32_t p2;
    if (ctl(MSR_VMX_PROC2, PROC2_EPT | PROC2_WBINVD | PROC2_VPID, &p2) == 0 && (ev & (1ull << 32)) && (ev & (1ull << 41))) {
        g_cap.proc2 = p2;
        g_cap.vpid = 1;
    }
    g_cap.cr0_fixed0 = rdmsr(MSR_VMX_CR0_FIXED0); g_cap.cr0_fixed1 = rdmsr(MSR_VMX_CR0_FIXED1);
    g_cap.cr4_fixed0 = rdmsr(MSR_VMX_CR4_FIXED0); g_cap.cr4_fixed1 = rdmsr(MSR_VMX_CR4_FIXED1);
    g_cap.ok = 1;
    ksnprintf(why, cap, "Intel VT-x with EPT%s", g_cap.vpid ? " and VPID" : "");
    return 1;
}

// ---------------------------------------------------------------- the core
typedef struct { uint64_t cr0, cr4; uint16_t ds, es; uint8_t gdtr[10], idtr[10]; } core_save_t;

// VT-x on this core (interrupts off): 0, or why not
static const char *core_on(uint64_t vmxon, core_save_t *s) {
    uint64_t fc = rdmsr(MSR_FEATURE_CONTROL);
    if (!(fc & 1)) wrmsr(MSR_FEATURE_CONTROL, fc | 5);          // (not locked by the firmware: VMX allowed, then locked)
    else if (!(fc & 4)) return "Intel VT-x is turned off in the firmware (IA32_FEATURE_CONTROL)";
    s->cr0 = cr0_get(); s->cr4 = cr4_get();
    __asm__ __volatile__("mov %%ds, %0; mov %%es, %1; sgdt %2; sidt %3" : "=r"(s->ds), "=r"(s->es), "=m"(s->gdtr), "=m"(s->idtr));
    cr0_set((s->cr0 | g_cap.cr0_fixed0) & g_cap.cr0_fixed1);     // (NE: the cores have it already)
    cr4_set(((s->cr4 | g_cap.cr4_fixed0) & g_cap.cr4_fixed1) | CR4_VMXE);
    *(uint32_t *)(uintptr_t)vmxon = g_cap.rev;
    if (vmx_on(vmxon) < 0) { cr4_set(s->cr4); cr0_set(s->cr0); return "VMXON failed on its core (another hypervisor there?)"; }
    return 0;
}
static void core_off(core_save_t *s) {
    vmx_off();
    cr4_set(s->cr4 & ~CR4_VMXE);
    cr0_set(s->cr0);
    // an exit set the GDT and IDT limits to 0xFFFF and emptied DS, ES
    __asm__ __volatile__("lgdt %0; lidt %1" : : "m"(s->gdtr), "m"(s->idtr));
    __asm__ __volatile__("mov %0, %%ds; mov %1, %%es" : : "r"(s->ds), "r"(s->es));
}

// the host's state for the exit (this core's), into the current VMCS
static void host_state(void) {
    uint16_t cs, ss, tr;
    uint8_t gd[10], id[10];
    __asm__ __volatile__("mov %%cs, %0; mov %%ss, %1; str %2; sgdt %3; sidt %4" : "=r"(cs), "=r"(ss), "=r"(tr), "=m"(gd), "=m"(id));
    uint64_t gb, ib;
    memcpy(&gb, gd + 2, 8); memcpy(&ib, id + 2, 8);
    const uint8_t *td = (const uint8_t *)(uintptr_t)(gb + (tr & ~7u));        // the core's TSS descriptor (16 bytes)
    uint64_t tb = (uint64_t)td[2] | ((uint64_t)td[3] << 8) | ((uint64_t)td[4] << 16) | ((uint64_t)td[7] << 24) |
                  ((uint64_t)td[8] << 32) | ((uint64_t)td[9] << 40) | ((uint64_t)td[10] << 48) | ((uint64_t)td[11] << 56);
    vmwrite(H_CR0, cr0_get()); vmwrite(H_CR3, cr3_get()); vmwrite(H_CR4, cr4_get());
    vmwrite(H_CS_SEL, cs & ~7u); vmwrite(H_SS_SEL, ss & ~7u);
    vmwrite(H_DS_SEL, 0); vmwrite(H_ES_SEL, 0); vmwrite(H_FS_SEL, 0); vmwrite(H_GS_SEL, 0);   // (core_off loads DS, ES again)
    vmwrite(H_TR_SEL, tr & ~7u);
    vmwrite(H_FS_BASE, rdmsr(0xC0000100)); vmwrite(H_GS_BASE, rdmsr(0xC0000101));
    vmwrite(H_TR_BASE, tb); vmwrite(H_GDTR_BASE, gb); vmwrite(H_IDTR_BASE, ib);
    vmwrite(H_SYSENTER_CS, rdmsr(0x174)); vmwrite(H_SYSENTER_ESP, rdmsr(0x175)); vmwrite(H_SYSENTER_EIP, rdmsr(0x176));
    vmwrite(H_EFER, rdmsr(MSR_EFER)); vmwrite(H_PAT, rdmsr(MSR_PAT));
    vmwrite(H_RIP, (uint64_t)(uintptr_t)vm_vmx_exit);
}

// ---------------------------------------------------------------- the guest's CPU
// the MSRs VMLOAD/VMSAVE switched on AMD: the MSR areas switch them here
static const uint32_t g_swap_msr[5] = { 0xC0000081, 0xC0000082, 0xC0000083, 0xC0000084, 0xC0000102 };
#define NSWAP 5
#define AREA_HOST 256                                   // (the host's values: the second half of the page's first 512 bytes)

// the MSR bitmap: every MSR exits, but those the VMCS or the MSR areas switch
static void msr_bitmap(uint64_t page) {
    uint8_t *bm = (uint8_t *)(uintptr_t)page;
    memset(bm, 0xFF, PAGE_SIZE);
    static const uint32_t pass[] = { 0x174, 0x175, 0x176, 0xC0000081, 0xC0000082, 0xC0000083, 0xC0000084,
                                     0xC0000100, 0xC0000101, 0xC0000102 };
    for (unsigned i = 0; i < sizeof(pass) / sizeof(pass[0]); i++) {
        uint32_t m = pass[i], base = m >= 0xC0000000u ? 1024 : 0, bit = m & 0x1FFF;
        bm[base + bit / 8] &= (uint8_t)~(1u << (bit % 8));                 // reads
        bm[base + 2048 + bit / 8] &= (uint8_t)~(1u << (bit % 8));          // writes
    }
}

// segment access rights in VMX's form from AMD's packed attribute
static uint32_t ar(uint16_t svm_attr) { return (uint32_t)(svm_attr & 0xFF) | ((uint32_t)(svm_attr & 0xF00) << 4); }

typedef struct {
    uint64_t rip, rsp, cr3, gdt_base, idt_base, eptp, tsc_off, msrbm, msrs;
    uint32_t gdt_lim, idt_lim;
    uint16_t vpid;
    int      probe;                                 // vm probe's guest
} guest_init_t;

// the whole VMCS (current on this core): controls, the guest in long mode
// (flat segments, as srv_vm.c's setup_cpu gives the AMD guest), the host
static void vmcs_fill(const guest_init_t *gi, vm_vmx_t *X) {
    X->proc = g_cap.proc;
    // (the probe runs with interrupts off here: an interrupt waits for the
    // host, never goes to its guest (IF clear), and must not exit at every entry)
    vmwrite(F_PIN, gi->probe ? g_cap.pin & ~PIN_EXTINT : g_cap.pin);
    vmwrite(F_PROC, X->proc);
    vmwrite(F_PROC2, g_cap.proc2);
    vmwrite(F_EXIT_CTLS, g_cap.exit);
    vmwrite(F_ENTRY_CTLS, g_cap.entry);
    vmwrite(F_EXC_BITMAP, 1u << 17);                     // #AC: a guest's #AC loop must not hold the core
    vmwrite(F_PF_MASK, 0); vmwrite(F_PF_MATCH, 0); vmwrite(F_CR3_COUNT, 0);
    vmwrite(F_MSR_BITMAP, gi->msrbm);
    // the switched MSRs: the guest's values in and out at the page's start, the host's after them
    uint8_t *ma = (uint8_t *)(uintptr_t)gi->msrs;
    memset(ma, 0, 512);
    for (int i = 0; i < NSWAP; i++) {
        memcpy(ma + 16 * i, &g_swap_msr[i], 4);
        memcpy(ma + AREA_HOST + 16 * i, &g_swap_msr[i], 4);
        uint64_t hv = rdmsr(g_swap_msr[i]);
        memcpy(ma + AREA_HOST + 16 * i + 8, &hv, 8);
    }
    vmwrite(F_ENTRY_MSR_LOAD, gi->msrs); vmwrite(F_ENTRY_LOAD_N, NSWAP);
    vmwrite(F_EXIT_MSR_STORE, gi->msrs); vmwrite(F_EXIT_STORE_N, NSWAP);
    vmwrite(F_EXIT_MSR_LOAD, gi->msrs + AREA_HOST); vmwrite(F_EXIT_LOAD_N, NSWAP);
    vmwrite(F_TSC_OFFSET, gi->tsc_off);
    vmwrite(F_EPTP, gi->eptp);
    if (g_cap.vpid) vmwrite(F_VPID, gi->vpid);
    vmwrite(F_ENTRY_INFO, 0);
    // CR0, CR4: the bits VMX fixes are the host's; the guest sees what it wrote
    X->cr0_shadow = 0x80000031ull;                        // PG, NE, ET, PE
    X->cr4_shadow = 0x20;                                 // PAE
    vmwrite(F_CR0_MASK, (g_cap.cr0_fixed0 | ~g_cap.cr0_fixed1) & 0xFFFFFFFFull);
    vmwrite(F_CR4_MASK, (g_cap.cr4_fixed0 | ~g_cap.cr4_fixed1 | CR4_VMXE) & 0xFFFFFFFFull);
    vmwrite(F_CR0_SHADOW, X->cr0_shadow); vmwrite(F_CR4_SHADOW, X->cr4_shadow);
    vmwrite(G_CR0, (X->cr0_shadow | g_cap.cr0_fixed0) & g_cap.cr0_fixed1);
    vmwrite(G_CR4, ((X->cr4_shadow | g_cap.cr4_fixed0) & g_cap.cr4_fixed1) | CR4_VMXE);
    vmwrite(G_CR3, gi->cr3);
    // segments: CS 64-bit code 0x10, the data segments 0x18 (srv_vm.c's GDT at 0x8000)
    vmwrite(G_CS_SEL, 0x10); vmwrite(G_CS_BASE, 0); vmwrite(G_CS_LIM, 0xFFFFFFFF); vmwrite(G_CS_AR, ar(0x0A9B));
    static const uint32_t ds[5][4] = { { G_DS_SEL, G_DS_BASE, G_DS_LIM, G_DS_AR }, { G_ES_SEL, G_ES_BASE, G_ES_LIM, G_ES_AR },
                                       { G_SS_SEL, G_SS_BASE, G_SS_LIM, G_SS_AR }, { G_FS_SEL, G_FS_BASE, G_FS_LIM, G_FS_AR },
                                       { G_GS_SEL, G_GS_BASE, G_GS_LIM, G_GS_AR } };
    for (int i = 0; i < 5; i++) { vmwrite(ds[i][0], 0x18); vmwrite(ds[i][1], 0); vmwrite(ds[i][2], 0xFFFFFFFF); vmwrite(ds[i][3], ar(0x0C93)); }
    vmwrite(G_LDTR_SEL, 0); vmwrite(G_LDTR_BASE, 0); vmwrite(G_LDTR_LIM, 0); vmwrite(G_LDTR_AR, 1u << 16);   // (unusable)
    vmwrite(G_TR_SEL, 0); vmwrite(G_TR_BASE, 0); vmwrite(G_TR_LIM, 0x67); vmwrite(G_TR_AR, ar(0x008B));
    vmwrite(G_GDTR_BASE, gi->gdt_base); vmwrite(G_GDTR_LIM, gi->gdt_lim);
    vmwrite(G_IDTR_BASE, gi->idt_base); vmwrite(G_IDTR_LIM, gi->idt_lim);
    vmwrite(G_EFER, (1ull << 8) | (1ull << 10) | (1ull << 11));   // LME, LMA, NXE
    vmwrite(G_PAT, 0x0007040600070406ull);
    vmwrite(G_DEBUGCTL, 0); vmwrite(G_DR7, 0x400);
    vmwrite(G_SYSENTER_CS, 0); vmwrite(G_SYSENTER_ESP, 0); vmwrite(G_SYSENTER_EIP, 0);
    vmwrite(G_RSP, gi->rsp); vmwrite(G_RIP, gi->rip); vmwrite(G_RFLAGS, 2);
    vmwrite(G_LINK, ~0ull);
    vmwrite(G_INTR_STATE, 0); vmwrite(G_ACTIVITY, 0); vmwrite(G_PENDING_DBG, 0);
    host_state();
}

// ---------------------------------------------------------------- a VM's pages
const char *vmx_alloc(vm_t *V) {
    vm_vmx_t *X = &V->x;
    X->vmcs = pmm_alloc_frame(); X->vmxon = pmm_alloc_frame(); X->msrbm = pmm_alloc_frame(); X->msrs = pmm_alloc_frame();
    if (!X->vmcs || !X->vmxon || !X->msrbm || !X->msrs) return "not enough memory in the kernel";
    memset((void *)(uintptr_t)X->vmcs, 0, PAGE_SIZE);
    memset((void *)(uintptr_t)X->vmxon, 0, PAGE_SIZE);
    *(uint32_t *)(uintptr_t)X->vmcs = g_cap.rev;
    msr_bitmap(X->msrbm);
    return 0;
}
void vmx_free(vm_t *V) {
    vm_vmx_t *X = &V->x;
    uint64_t *one[] = { &X->vmcs, &X->vmxon, &X->msrbm, &X->msrs };
    for (unsigned i = 0; i < 4; i++) { if (*one[i]) pmm_free_frame(*one[i]); *one[i] = 0; }
}
// where the guest starts (srv_vm.c's prepare, on core 0: the VMCS itself is
// written on the VM's core, vmx_run)
void vmx_setup_cpu(vm_t *V, uint64_t rip, uint64_t idt_base, uint32_t idt_lim) {
    V->x.rip0 = rip; V->x.idt_base = idt_base; V->x.idt_lim = idt_lim;
    memset(&V->g, 0, sizeof(V->g));
    V->g.rsi = 0x7000;                                    // the zero page (the boot protocol)
    memset(V->fx, 0, sizeof(V->fx));                      // a clean FPU: FCW 0x37F, MXCSR 0x1F80
    uint16_t fcw = 0x37F; uint32_t mx = 0x1F80, mm = 0xFFFF;
    memcpy(V->fx + 0, &fcw, 2); memcpy(V->fx + 24, &mx, 4); memcpy(V->fx + 28, &mm, 4);
}

// ---------------------------------------------------------------- exits
static uint64_t *gpr(vm_t *V, int n) {
    switch (n) {
    case 0: return &V->g.rax; case 1: return &V->g.rcx; case 2: return &V->g.rdx; case 3: return &V->g.rbx;
    case 5: return &V->g.rbp; case 6: return &V->g.rsi; case 7: return &V->g.rdi; case 8: return &V->g.r8;
    case 9: return &V->g.r9; case 10: return &V->g.r10; case 11: return &V->g.r11; case 12: return &V->g.r12;
    case 13: return &V->g.r13; case 14: return &V->g.r14; case 15: return &V->g.r15;
    }
    return 0;
}
static uint64_t reg_get(vm_t *V, int n) { return n == 4 ? vmread(G_RSP) : *gpr(V, n); }
// a MOV to a control register from 32-bit code (compatibility mode) takes the low half
static uint64_t reg_cr(vm_t *V, int n) { uint64_t v = reg_get(V, n); return (vmread(G_CS_AR) & (1u << 13)) ? v : (v & 0xFFFFFFFFull); }
static void reg_set(vm_t *V, int n, uint64_t v) { if (n == 4) vmwrite(G_RSP, v); else *gpr(V, n) = v; }
static void skip(void) { vmwrite(G_RIP, vmread(G_RIP) + vmread(R_INSN_LEN)); }
// an exception for the guest at the next entry
static void inject(vm_t *V, int vec, int err, uint32_t code) {
    vmwrite(F_ENTRY_INFO, (uint32_t)vec | (3u << 8) | (err ? (1u << 11) : 0) | 0x80000000u);
    if (err) vmwrite(F_ENTRY_ERR, code);
    V->x.evt = 1;
}
static void intwin(vm_vmx_t *X, int on) {
    uint32_t p = on ? X->proc | PROC_INTWIN : X->proc & ~PROC_INTWIN;
    if (p != X->proc) { X->proc = p; vmwrite(F_PROC, p); }
}
// the guest's TLB entries, after a change to its paging that exited here
static void flush_guest_tlb(vm_t *V) {
    if (g_cap.vpid) invvpid(1, (uint16_t)(V->slot + 1));
}

static int pat_ok(uint64_t v) {
    for (int i = 0; i < 8; i++) { uint8_t t = (uint8_t)(v >> (8 * i)); if (t == 2 || t == 3 || t > 7) return 0; }
    return 1;
}
static int msr_rd(vm_t *V, uint32_t m, uint64_t *v) {
    switch (m) {
    case 0x10: *v = rdtsc() + V->x.tsc_off; return 0;
    case MSR_EFER: *v = vmread(G_EFER); return 0;
    case MSR_PAT: *v = vmread(G_PAT); return 0;
    case 0x1A0: *v = (1u << 0) | (1u << 11) | (1u << 12); return 0;   // MISC_ENABLE: fast strings; no BTS, no PEBS
    case MSR_FEATURE_CONTROL: *v = 1; return 0;                        // locked, VMX off (the guest has no VT-x)
    }
    return vm_msr_other(V, m, 0, v);
}
static int msr_wr(vm_t *V, uint32_t m, uint64_t v) {
    switch (m) {
    case MSR_EFER:                                        // SCE, LME, LMA, NXE; long mode stays on
        if ((v & ~((1ull << 0) | (1ull << 8) | (1ull << 10) | (1ull << 11))) || !(v & (1ull << 8))) return -1;
        vmwrite(G_EFER, v | (1ull << 10));
        return 0;
    case MSR_PAT: if (!pat_ok(v)) return -1; vmwrite(G_PAT, v); return 0;
    case 0x10: V->x.tsc_off = v - rdtsc(); vmwrite(F_TSC_OFFSET, V->x.tsc_off); return 0;
    case 0x1A0: return 0;
    case MSR_FEATURE_CONTROL: return -1;
    }
    return vm_msr_other(V, m, 1, &v);
}

// MOV to/from CR0, CR3, CR4, CR8, CLTS, LMSW (only what exits: see vmcs_fill)
static void do_cr(vm_t *V) {
    vm_vmx_t *X = &V->x;
    uint64_t q = vmread(R_QUAL);
    int cr = (int)(q & 15), type = (int)((q >> 4) & 3), reg = (int)((q >> 8) & 15);
    V->n_cr0++;
    if (cr == 0 && type != 1) {
        uint64_t sh = X->cr0_shadow, nv;
        if (type == 0) nv = reg_cr(V, reg);
        else if (type == 2) nv = sh & ~8ull;                                           // CLTS
        else nv = (sh & ~0xEull) | ((q >> 16) & 0xF) | (sh & 1);                      // LMSW: cannot clear PE
        if (!(nv & 0x80000000ull)) { vm_stop_why(V, "the guest turned paging off: VM Station does not allow that"); return; }
        if ((nv >> 32) || !(nv & 1) || ((nv & (1ull << 29)) && !(nv & (1ull << 30)))) { inject(V, 13, 1, 0); V->n_gp++; return; }
        X->cr0_shadow = nv;
        vmwrite(F_CR0_SHADOW, nv);
        vmwrite(G_CR0, (nv | g_cap.cr0_fixed0) & g_cap.cr0_fixed1);
        flush_guest_tlb(V);
        skip();
        return;
    }
    if (cr == 4 && type == 0) {
        uint64_t nv = reg_cr(V, reg);
        if ((nv >> 32) || (nv & CR4_VMXE) || (nv & ~g_cap.cr4_fixed1) || !(nv & 0x20)) { inject(V, 13, 1, 0); V->n_gp++; return; }
        X->cr4_shadow = nv;
        vmwrite(F_CR4_SHADOW, nv);
        vmwrite(G_CR4, ((nv | g_cap.cr4_fixed0) & g_cap.cr4_fixed1) | CR4_VMXE);
        flush_guest_tlb(V);
        skip();
        return;
    }
    if (cr == 3 && type == 0) { vmwrite(G_CR3, reg_cr(V, reg) & ~(1ull << 63)); flush_guest_tlb(V); skip(); return; }
    if (cr == 3 && type == 1) { reg_set(V, reg, vmread(G_CR3)); skip(); return; }
    if (cr == 8 && type == 0) { uint64_t v = reg_get(V, reg); if (v >> 4) { inject(V, 13, 1, 0); V->n_gp++; return; } X->tpr = (uint8_t)v; skip(); return; }
    if (cr == 8 && type == 1) { reg_set(V, reg, X->tpr); skip(); return; }
    char b[96];
    ksnprintf(b, sizeof(b), "a control register access this PC does not know (CR%d, type %d)", cr, type);
    vm_stop_why(V, b);
}

static void do_io(vm_t *V) {
    uint64_t q = vmread(R_QUAL);
    V->n_io++;
    if (q & 16) { vm_stop_why(V, "string I/O on a port: this PC does not do that"); return; }
    uint16_t port = (uint16_t)(q >> 16);
    int size = (int)(q & 7) + 1;
    if (q & 8) {
        uint32_t v = vmdev_in(V, port, size);
        uint64_t rax = V->g.rax;
        if (size == 1) rax = (rax & ~0xFFull) | (v & 0xFF);
        else if (size == 2) rax = (rax & ~0xFFFFull) | (v & 0xFFFF);
        else rax = v;
        V->g.rax = rax;
    } else vmdev_out(V, port, size, (uint32_t)V->g.rax & (size == 1 ? 0xFF : size == 2 ? 0xFFFF : 0xFFFFFFFFu));
    skip();
}

static void do_msr(vm_t *V, int wr) {
    uint32_t m = (uint32_t)V->g.rcx;
    V->n_msr++;
    if (!wr) {
        uint64_t v;
        if (msr_rd(V, m, &v) < 0) { inject(V, 13, 1, 0); V->n_gp++; if (V->n_unkmsr < 16) V->unk_msr[V->n_unkmsr++] = m; return; }
        V->g.rax = v & 0xFFFFFFFFu; V->g.rdx = v >> 32;
    } else {
        uint64_t v = (V->g.rax & 0xFFFFFFFFu) | (V->g.rdx << 32);
        if (msr_wr(V, m, v) < 0) { inject(V, 13, 1, 0); V->n_gp++; if (V->n_unkmsr < 16) V->unk_msr[V->n_unkmsr++] = m | 0x80000000u; return; }
    }
    skip();
}

// memory the guest does not have: below 4 GiB, reads see all ones and
// writes go nowhere (as on AMD); anything else stops it
static void do_ept(vm_t *V) {
    uint64_t q = vmread(R_QUAL), gpa = vmread(R_GUEST_PHYS);
    V->n_npf++;
    if (gpa >= V->ram_size && gpa < (4ull << 30) && !(q & 4) && (!(q & 0x38) || (q & 2))) {
        if (V->n_mmio < 8) V->mmio[V->n_mmio++] = gpa | (q & 2 ? 1 : 0);
        if (vm_npt_map4k(V, gpa & ~0xFFFull, (q & 2) ? V->junk : V->ones, (q & 2) != 0) == 0) {
            invept(g_cap.invept_type, V->npt[0] | 0x1E);
            return;
        }
    }
    char b[160];
    ksnprintf(b, sizeof(b), "a nested page fault at guest address 0x%lx (error 0x%lx, RIP 0x%lx)",
              (unsigned long)gpa, (unsigned long)q, (unsigned long)vmread(G_RIP));
    vm_stop_why(V, b);
}

// the guest runs until stopped (on its own core, VT-x on there)
void vmx_run(vm_t *V) {
    vm_vmx_t *X = &V->x;
    core_save_t cs;
    char b[160];
    uint64_t fl = irq_save_cli();
    const char *err = core_on(X->vmxon, &cs);
    int on = !err;
    if (!err && (vmclear(X->vmcs) < 0 || vmptrld(X->vmcs) < 0)) err = "the VM's VMCS could not be loaded";
    if (!err) {
        guest_init_t gi = { .rip = X->rip0, .rsp = 0x6FF0, .cr3 = 0x9000, .gdt_base = 0x8000, .gdt_lim = 39,
                            .idt_base = X->idt_base, .idt_lim = X->idt_lim, .eptp = V->npt[0] | 0x1E,
                            .tsc_off = (uint64_t)0 - V->tsc0, .msrbm = X->msrbm, .msrs = X->msrs, .vpid = (uint16_t)(V->slot + 1) };
        g_wfail = 0;
        vmcs_fill(&gi, X);
        X->tsc_off = gi.tsc_off;
        X->hrsp = 0; X->launched = 0; X->evt = 0; X->reinj = 0; X->tpr = 0;
        // (a VM that ran before may have left translations tagged the same)
        invept(g_cap.invept_type, gi.eptp);
        if (g_cap.vpid) invvpid(1, gi.vpid);
        if (g_wfail) err = "the VM's VMCS could not be written (see the log)";
    }
    irq_restore(fl);
    if (err) {
        vm_stop_why(V, err);
        if (on) { fl = irq_save_cli(); vmclear(X->vmcs); core_off(&cs); irq_restore(fl); }
        return;
    }
    V->t_start = rdtsc();
    V->running = 1;
    V->starting = 0;
    kprintf("[vm] '%s' runs on core %d (%lu MiB, Intel VT-x)\n", V->name, cpu_id(), (unsigned long)(V->ram_size >> 20));
    while (!V->stop) {
        if (cpu_id() != V->core) { vm_stop_why(V, "it left its core"); break; }
        vmdev_work(V);                                   // (disk requests a kick left waiting)
        if (cpu_id() != V->core) { vm_stop_why(V, "it left its core"); break; }
        vmdev_tick(V);
        if (X->reinj & 0x80000000u) {                    // an event cut short by the exit: again
            uint32_t t = (X->reinj >> 8) & 7;
            vmwrite(F_ENTRY_INFO, X->reinj);
            if (X->reinj & (1u << 11)) vmwrite(F_ENTRY_ERR, X->reinj_err);
            if (t == 4 || t == 5 || t == 6) vmwrite(F_ENTRY_LEN, X->reinj_len);
            X->reinj = 0;
            X->evt = 1;
        } else if (!X->evt && vmdev_pending(V)) {
            if ((vmread(G_RFLAGS) & 0x200) && !(vmread(G_INTR_STATE) & 3)) {
                int vec = vmdev_ack(V);
                if (vec >= 0) { vmwrite(F_ENTRY_INFO, (uint32_t)vec | 0x80000000u); V->n_inj++; X->evt = 1; }
                intwin(X, 0);
            } else intwin(X, 1);                         // exit as soon as it can take one
        }
        __asm__ __volatile__("cli");
        __asm__ __volatile__("fxrstor %0" : : "m"(V->fx));
        int fail = vm_vmx_run(&V->g, &X->hrsp, X->launched);
        __asm__ __volatile__("fxsave %0" : "=m"(V->fx));
        __asm__ __volatile__("sti");                     // (an interrupt that made the exit is taken here)
        X->evt = 0;
        if (fail) {
            ksnprintf(b, sizeof(b), "the processor refused to run the VM (VM-instruction error %lu)", (unsigned long)vmread(R_INSN_ERROR));
            vm_stop_why(V, b);
            break;
        }
        X->launched = 1;
        V->exits++;
        uint32_t why = (uint32_t)vmread(R_REASON), idt = (uint32_t)vmread(R_IDT_INFO);
        if (idt & 0x80000000u) {
            X->reinj = idt & ~(1u << 12);
            X->reinj_err = (idt & (1u << 11)) ? (uint32_t)vmread(R_IDT_ERR) : 0;
            X->reinj_len = (uint32_t)vmread(R_INSN_LEN);
        }
        if (why & 0x80000000u) {
            ksnprintf(b, sizeof(b), "the VM could not start: its state was refused (exit %u, qualification 0x%lx)",
                      why & 0xFFFF, (unsigned long)vmread(R_QUAL));
            vm_stop_why(V, b);
            break;
        }
        switch (why & 0xFFFF) {
        case 0: {                                        // an exception or NMI
            uint32_t ii = (uint32_t)vmread(R_INTR_INFO), vec = ii & 0xFF, t = (ii >> 8) & 7;
            if (t == 2) { V->n_intr++; __asm__ __volatile__("int $2"); break; }   // the kernel's NMI (a panic stops the cores)
            if (vec == 17) { inject(V, 17, 1, (uint32_t)vmread(R_INTR_ERR)); break; }   // #AC back to the guest
            ksnprintf(b, sizeof(b), "exception %u at RIP 0x%lx: this PC cannot do that", vec, (unsigned long)vmread(G_RIP));
            vm_stop_why(V, b);
            break;
        }
        case 1: V->n_intr++; break;                      // an interrupt for the host (taken at the sti above)
        case 2: vm_stop_why(V, "the guest restarted (a triple fault)"); break;
        case 3: vm_stop_why(V, "the guest was sent INIT"); break;
        case 7: V->n_vintr++; intwin(X, 0); break;
        case 10: {
            uint32_t a, bb, c, d;
            V->n_cpuid++;
            vmdev_cpuid((uint32_t)V->g.rax, (uint32_t)V->g.rcx, &a, &bb, &c, &d);
            V->g.rax = a; V->g.rbx = bb; V->g.rcx = c; V->g.rdx = d;
            skip();
            break;
        }
        case 12: {                                       // HLT: sleep until the guest has an interrupt
            V->n_hlt++;
            skip();
            uint64_t is = vmread(G_INTR_STATE);
            if (is & 3) vmwrite(G_INTR_STATE, is & ~3ull);
            if (!(vmread(G_RFLAGS) & 0x200)) { vm_stop_why(V, "the guest turned itself off"); break; }
            vm_idle(V);
            break;
        }
        case 13: case 54: skip(); break;                 // INVD, WBINVD: nothing to do
        case 18: V->g.rax = (uint64_t)-1000; skip(); break;   // VMCALL: -KVM_ENOSYS
        case 11: case 19: case 20: case 21: case 22: case 23: case 24: case 25: case 26: case 27:
        case 36: case 39: case 50: case 51: case 53: case 55: case 58: case 59: case 60:
            inject(V, 6, 0, 0); break;                   // #UD: VT-x, MONITOR/MWAIT, XSETBV... are not offered
        case 28: do_cr(V); break;
        case 30: do_io(V); break;
        case 31: do_msr(V, 0); break;
        case 32: do_msr(V, 1); break;
        case 48: do_ept(V); break;
        case 49:
            ksnprintf(b, sizeof(b), "its page tables for the processor are wrong at 0x%lx (a bug in VM Station)", (unsigned long)vmread(R_GUEST_PHYS));
            vm_stop_why(V, b);
            break;
        default:
            ksnprintf(b, sizeof(b), "exit %u (0x%lx) at RIP 0x%lx: this PC cannot do that",
                      why & 0xFFFF, (unsigned long)vmread(R_QUAL), (unsigned long)vmread(G_RIP));
            vm_stop_why(V, b);
            break;
        }
    }
    fl = irq_save_cli();
    vmclear(X->vmcs);
    core_off(&cs);
    irq_restore(fl);
}

// ---------------------------------------------------------------- vm probe
// the first VM entry: a tiny guest adds 1 to 0x1234, calls the hypervisor
// (VMCALL, the result in RAX) and halts, all with interrupts off here
void vmx_probe(cmd_ctx_t *c, const char *err_in) {
    char b[200];
    const char *err = err_in;
    uint64_t guest = pmm_alloc_contig(8), p[4] = { pmm_alloc_frame(), pmm_alloc_frame(), pmm_alloc_frame(), pmm_alloc_frame() };
    uint64_t vmcs = pmm_alloc_frame(), vmxon = pmm_alloc_frame(), bm = pmm_alloc_frame(), msrs = pmm_alloc_frame();
    if (!err && (!guest || !p[0] || !p[1] || !p[2] || !p[3] || !vmcs || !vmxon || !bm || !msrs)) err = "not enough memory";
    uint32_t codes[4] = { 0 };
    uint64_t rax[4] = { 0 };
    uint32_t ierr = 0;
    int n = 0;
    if (!err) {
        memset((void *)(uintptr_t)guest, 0, 8 * PAGE_SIZE);
        for (int i = 0; i < 4; i++) memset((void *)(uintptr_t)p[i], 0, PAGE_SIZE);
        memset((void *)(uintptr_t)vmcs, 0, PAGE_SIZE);
        memset((void *)(uintptr_t)vmxon, 0, PAGE_SIZE);
        *(uint32_t *)(uintptr_t)vmcs = g_cap.rev;
        msr_bitmap(bm);
        // EPT: guest-physical 0..32 KiB -> the 8 pages (read, write, execute; write-back)
        uint64_t *E4 = (uint64_t *)(uintptr_t)p[0], *E3 = (uint64_t *)(uintptr_t)p[1], *E2 = (uint64_t *)(uintptr_t)p[2], *E1 = (uint64_t *)(uintptr_t)p[3];
        E4[0] = p[1] | 7; E3[0] = p[2] | 7; E2[0] = p[3] | 7;
        for (int i = 0; i < 8; i++) E1[i] = (guest + (uint64_t)i * PAGE_SIZE) | 7 | (6 << 3);
        static const uint8_t code[] = { 0xB8, 0x34, 0x12, 0x00, 0x00, 0x05, 0x01, 0x00, 0x00, 0x00, 0x0F, 0x01, 0xC1, 0xF4, 0xEB, 0xFE };
        uint8_t *g = (uint8_t *)(uintptr_t)guest;
        memcpy(g + 0x1000, code, sizeof(code));
        uint64_t *g4 = (uint64_t *)(g + 0x2000), *g3 = (uint64_t *)(g + 0x3000), *g2 = (uint64_t *)(g + 0x4000);
        g4[0] = 0x3000 | 3; g3[0] = 0x4000 | 3; g2[0] = 0x83;
        uint64_t *gdt = (uint64_t *)(g + 0x5000);           // (the same selectors as a VM's)
        gdt[2] = 0x00AF9A000000FFFFull; gdt[3] = 0x00CF92000000FFFFull;
        vm_vmx_t X;
        memset(&X, 0, sizeof(X));
        vm_gregs_t gr;
        memset(&gr, 0, sizeof(gr));
        core_save_t cs;
        uint64_t fl = irq_save_cli();
        err = core_on(vmxon, &cs);
        if (!err) {
            if (vmclear(vmcs) < 0 || vmptrld(vmcs) < 0) err = "the VMCS could not be loaded";
            else {
                guest_init_t gi = { .rip = 0x1000, .rsp = 0x7FF0, .cr3 = 0x2000, .gdt_base = 0x5000, .gdt_lim = 31,
                                    .idt_base = 0, .idt_lim = 0, .eptp = p[0] | 0x1E, .tsc_off = 0, .msrbm = bm, .msrs = msrs, .vpid = 7,
                                    .probe = 1 };
                g_wfail = 0;
                vmcs_fill(&gi, &X);
                invept(g_cap.invept_type, gi.eptp);
                if (g_cap.vpid) invvpid(1, gi.vpid);
                for (int tries = 0; n < 4 && tries < 64; tries++) {
                    int fail = vm_vmx_run(&gr, &X.hrsp, X.launched);
                    if (fail) { ierr = (uint32_t)vmread(R_INSN_ERROR); codes[n++] = 0xFFFFFFFFu; break; }
                    X.launched = 1;
                    uint32_t why = (uint32_t)vmread(R_REASON);
                    if ((why & 0xFFFF) == 1) continue;       // (an interrupt for the host: it waits, interrupts are off)
                    codes[n] = why; rax[n] = gr.rax; n++;
                    if (why == 18) { skip(); continue; }
                    break;
                }
                vmclear(vmcs);
            }
            core_off(&cs);
        }
        irq_restore(fl);
    }
    int passed = !err && n >= 2 && codes[0] == 18 && (rax[0] & 0xFFFF) == 0x1235 && codes[n - 1] == 12;
    ksnprintf(b, sizeof(b), "probe=%s", passed ? "passed" : "failed"); cmd_out(c, b);
    if (passed) cmd_out(c, "probe_text=a test guest ran, called the hypervisor with the right answer and stopped");
    else {
        if (!err && ierr) ksnprintf(b, sizeof(b), "probe_text=the processor refused the test guest (VM-instruction error %u)", ierr);
        else ksnprintf(b, sizeof(b), "probe_text=%s (first exit %u, AX 0x%lx)", err ? err : "the test guest did not run as it should",
                       codes[0] & 0xFFFF, (unsigned long)(rax[0] & 0xFFFF));
        cmd_out(c, b);
    }
    kprintf("[vm] probe %s (Intel VT-x)\n", passed ? "passed" : "FAILED");
    if (guest) pmm_free_contig(guest, 8);
    uint64_t one[] = { p[0], p[1], p[2], p[3], vmcs, vmxon, bm, msrs };
    for (unsigned i = 0; i < sizeof(one) / sizeof(one[0]); i++) if (one[i]) pmm_free_frame(one[i]);
}
