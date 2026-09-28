// SmolOS Server: VM Station (srv_vm.h, the devices in srv_vm_dev.c).
//
// A virtual machine is a folder C:\system\vms\NAME\ (Administrators only)
// with vm.cfg and its disk files. It runs in a kernel task of its own on
// a core kept free for virtual machines (cpu.cfg reserve=N, Phase 5): one
// VM on a core, one virtual CPU each.
//   - On core 0 the task takes the guest's memory in 2 MiB pieces of the
//     high zone (zeroed), reads the Linux kernel (a 64-bit bzImage) and its
//     initrd straight into it and fills in the boot parameters the way a
//     boot loader does (the Linux boot protocol, 64-bit entry: no firmware).
//   - Then it moves to its core, turns SVM on there and runs the guest with
//     VMRUN until something needs the host: an I/O port (srv_vm_dev.c), an
//     MSR, CPUID, HLT, an interrupt for the host, a nested page fault.
//   - A disk request moves it to core 0 for the file I/O and back.
//   - Frames go through two rings per VM that the network task empties and
//     fills on the network's core: the bridge sends each frame by its MAC
//     address to the server's card, the server itself or another VM.
//   - It stops when told (`vm stop`), when the guest turns itself off or
//     restarts, or when it does something this small PC cannot do; then it
//     frees everything on core 0.
// The server is kept safe from the guest by nested paging (the guest sees
// only its own memory), by checking every guest address the devices use
// (vm_gp, vm_copy) and by stopping the VM, never the server, on anything
// unexpected. QEMU's CPU emulation (TCG) skips nested paging while a
// guest's paging is off, so a guest that turns it off is stopped (do_cr0).
//
// `vm` (Administrators): probe, list, create, show, set, disk, start,
// stop, delete, console, send, agent, stat, tiny (vm_cmd below).
#include "kernel.h"
#include "io.h"
#include "cmdshell.h"
#include "users.h"
#include "vfs.h"
#include "net.h"
#include "srv_vm.h"
#include "bcache.h"
#include "srv_vol.h"                          // v5.7: C:'s file system (the largest disk a VM gets)

extern int      smp_cores(void);
extern void     smp_kick(int core);
extern int      cpu_mode(int core);
extern void     net_proto_rx(const uint8_t *frame, uint32_t len);
extern int      net_send_wire(const void *data, uint32_t len);
extern uint64_t mm_committed(void);
extern uint64_t mm_commit_limit(void);

#define MSR_EFER      0xC0000080
#define MSR_VM_CR     0xC0010114
#define MSR_VM_HSAVE  0xC0010117
#define EFER_SVME     (1ull << 12)

// VMCB offsets (AMD64 APM vol. 2, appendix B)
#define C_CR_RD    0x000
#define C_EXC      0x008
#define C_MISC1    0x00C
#define C_MISC2    0x010
#define C_IOPM     0x040
#define C_MSRPM    0x048
#define C_TSCOFF   0x050
#define C_ASID     0x058
#define C_TLBCTL   0x05C
#define C_INTCTL   0x060
#define C_INTSTATE 0x068
#define C_EXITCODE 0x070
#define C_INFO1    0x078
#define C_INFO2    0x080
#define C_EXITINT  0x088
#define C_EXITINTERR 0x08C
#define C_NPEN     0x090
#define C_EVINJ    0x0A8
#define C_EVINJERR 0x0AC
#define C_NCR3     0x0B0
#define S_ES 0x400
#define S_CS 0x410
#define S_SS 0x420
#define S_DS 0x430
#define S_FS 0x440
#define S_GS 0x450
#define S_GDTR 0x460
#define S_LDTR 0x470
#define S_IDTR 0x480
#define S_TR 0x490
#define S_CPL 0x4CB
#define S_EFER 0x4D0
#define S_CR4 0x548
#define S_CR3 0x550
#define S_CR0 0x558
#define S_DR7 0x560
#define S_DR6 0x568
#define S_RFLAGS 0x570
#define S_RIP 0x578
#define S_RSP 0x5D8
#define S_RAX 0x5F8
#define S_GPAT 0x668

#define LOAD_ADDR 0x1000000ull              // the kernel's protected-mode part
#define DENIED "Access is denied: only an Administrator can do that."

// VMRUN: the host's registers the guest may change are saved around it;
// the guest's (but RAX and RSP, which live in the VMCB) come from and go
// back to *g. VMSAVE/VMLOAD keep the host's FS/GS/TR/... state in hostarea.
extern void vm_svm_run(uint64_t vmcb, uint64_t hostarea, vm_gregs_t *g);
__asm__(
    ".text\n.global vm_svm_run\nvm_svm_run:\n"
    "  push %rbx\n  push %rbp\n  push %r12\n  push %r13\n  push %r14\n  push %r15\n"
    "  push %rdx\n  push %rsi\n  push %rdi\n"
    "  clgi\n"
    "  mov %rsi, %rax\n  vmsave\n"
    "  mov %rdi, %rax\n  vmload\n"
    "  mov 0(%rdx), %rbx\n  mov 8(%rdx), %rcx\n  mov 24(%rdx), %rsi\n  mov 32(%rdx), %rdi\n  mov 40(%rdx), %rbp\n"
    "  mov 48(%rdx), %r8\n  mov 56(%rdx), %r9\n  mov 64(%rdx), %r10\n  mov 72(%rdx), %r11\n"
    "  mov 80(%rdx), %r12\n  mov 88(%rdx), %r13\n  mov 96(%rdx), %r14\n  mov 104(%rdx), %r15\n"
    "  mov 16(%rdx), %rdx\n"
    "  sti\n"
    "  vmrun\n"
    "  mov 16(%rsp), %rax\n"
    "  mov %rbx, 0(%rax)\n  mov %rcx, 8(%rax)\n  mov %rdx, 16(%rax)\n  mov %rsi, 24(%rax)\n  mov %rdi, 32(%rax)\n  mov %rbp, 40(%rax)\n"
    "  mov %r8, 48(%rax)\n  mov %r9, 56(%rax)\n  mov %r10, 64(%rax)\n  mov %r11, 72(%rax)\n"
    "  mov %r12, 80(%rax)\n  mov %r13, 88(%rax)\n  mov %r14, 96(%rax)\n  mov %r15, 104(%rax)\n"
    "  mov 0(%rsp), %rax\n  vmsave\n"
    "  mov 8(%rsp), %rax\n  vmload\n"
    "  stgi\n"
    "  add $24, %rsp\n"
    "  pop %r15\n  pop %r14\n  pop %r13\n  pop %r12\n  pop %rbp\n  pop %rbx\n"
    "  ret\n");

#include "srv_vm_tiny.h"

// the machines (a slot is 0 or a machine, stopped or not); the bridge's
// lock also guards the slots against the network core's walk (a leaf)
static vm_t *g_vm[VM_MAX];
static spinlock_t g_br_lock = SPINLOCK_INIT("vm-bridge");
static volatile int g_nbridged;
static int g_svm = -1;                      // -1 unknown, 0 no, 1 yes (vm probe); v5.7: AMD-V or Intel VT-x
static char g_svm_why[120];
static int g_vmx;                           // v5.7: 1 = the processor's is Intel VT-x (srv_vmx.c)

static inline uint64_t rdtsc(void) { uint32_t lo, hi; __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi)); return ((uint64_t)hi << 32) | lo; }
static inline uint8_t *VC(vm_t *V) { return (uint8_t *)(uintptr_t)V->vmcb; }
static uint32_t r32(vm_t *V, uint32_t o) { uint32_t x; memcpy(&x, VC(V) + o, 4); return x; }
static uint64_t r64(vm_t *V, uint32_t o) { uint64_t x; memcpy(&x, VC(V) + o, 8); return x; }
static void w16(vm_t *V, uint32_t o, uint16_t x) { memcpy(VC(V) + o, &x, 2); }
static void w32(vm_t *V, uint32_t o, uint32_t x) { memcpy(VC(V) + o, &x, 4); }
static void w64(vm_t *V, uint32_t o, uint64_t x) { memcpy(VC(V) + o, &x, 8); }
static void seg(vm_t *V, uint32_t o, uint16_t sel, uint16_t attr, uint32_t lim, uint64_t base) {
    w16(V, o, sel); w16(V, o + 2, attr); w32(V, o + 4, lim); w64(V, o + 8, base);
}
static uint16_t rd16(const uint8_t *p) { uint16_t x; memcpy(&x, p, 2); return x; }
static uint32_t rd32(const uint8_t *p) { uint32_t x; memcpy(&x, p, 4); return x; }
static void wr16(uint8_t *p, uint16_t x) { memcpy(p, &x, 2); }
static void wr32(uint8_t *p, uint32_t x) { memcpy(p, &x, 4); }
static void wr64(uint8_t *p, uint64_t x) { memcpy(p, &x, 8); }

void vm_stop_why(vm_t *V, const char *why) {
    if (!V->why[0]) { strncpy(V->why, why, sizeof(V->why) - 1); V->why[sizeof(V->why) - 1] = 0; }
    V->stop = 1;
}

// ---------------------------------------------------------------- guest memory
static void mem_free(vm_t *V) {
    if (V->chunk) {
        for (uint32_t i = 0; i < V->nchunks; i++) if (V->chunk[i]) pmm_free_contig(V->chunk[i], VM_CHUNK / PAGE_SIZE);
        kfree(V->chunk);
    }
    V->chunk = 0; V->nchunks = 0; V->ram_size = 0;
    if (V->vmx) vmx_free(V);
    uint64_t *one[] = { &V->vmcb, &V->hostarea, &V->hsave, &V->ones, &V->junk,
                        &V->npt[0], &V->npt[1], &V->npt[2], &V->npt[3], &V->npt[4], &V->npt[5] };
    for (unsigned i = 0; i < sizeof(one) / sizeof(one[0]); i++) { if (*one[i]) pmm_free_frame(*one[i]); *one[i] = 0; }
    if (V->iopm) pmm_free_contig(V->iopm, 3);
    if (V->msrpm) pmm_free_contig(V->msrpm, 2);
    V->iopm = V->msrpm = 0;
    for (int i = 0; i < V->nptp; i++) pmm_free_frame(V->ptpages[i]);
    V->nptp = 0;
}

static const char *mem_alloc(vm_t *V, uint32_t mib) {
    V->nchunks = mib / 2;
    V->ram_size = (uint64_t)mib << 20;
    V->chunk = (uint64_t *)kzalloc(V->nchunks * sizeof(uint64_t));
    if (!V->chunk) return "not enough memory in the kernel";
    for (uint32_t i = 0; i < V->nchunks; i++) {
        uint64_t pa = pmm_alloc_2m();
        if (!pa) return "not enough free memory in whole 2 MiB pieces (the server needs more than 1 GiB, and room for the VM)";
        V->chunk[i] = pa;
        memset(pmm_p2v(pa), 0, VM_CHUNK);               // never hand the guest what was there before
        if (V->stop) return "stopped while it started";
    }
    V->ones = pmm_alloc_frame(); V->junk = pmm_alloc_frame();
    for (int i = 0; i < 6; i++) V->npt[i] = pmm_alloc_frame();
    if (!V->ones || !V->junk || !V->npt[0] || !V->npt[1] || !V->npt[2] || !V->npt[3] || !V->npt[4] || !V->npt[5])
        return "not enough memory in the kernel";
    memset((void *)(uintptr_t)V->ones, 0xFF, PAGE_SIZE);
    if (V->vmx) {                                                    // v5.7: Intel VT-x (srv_vmx.c)
        const char *err = vmx_alloc(V);
        if (err) return err;
    } else {
        V->vmcb = pmm_alloc_frame(); V->hostarea = pmm_alloc_frame(); V->hsave = pmm_alloc_frame();
        V->iopm = pmm_alloc_contig(3); V->msrpm = pmm_alloc_contig(2);
        if (!V->vmcb || !V->hostarea || !V->hsave || !V->iopm || !V->msrpm) return "not enough memory in the kernel";
        memset((void *)(uintptr_t)V->iopm, 0xFF, 3 * PAGE_SIZE);          // every port traps
        memset((void *)(uintptr_t)V->msrpm, 0xFF, 2 * PAGE_SIZE);         // every MSR traps...
        uint8_t *pm = (uint8_t *)(uintptr_t)V->msrpm;                     // ...but those VMLOAD/VMSAVE switch
        static const uint32_t lo[] = { 0x174, 0x175, 0x176 };
        for (unsigned i = 0; i < 3; i++) pm[lo[i] / 4] &= (uint8_t)~(3 << ((lo[i] % 4) * 2));
        static const uint32_t hi[] = { 0xC0000081, 0xC0000082, 0xC0000083, 0xC0000084, 0xC0000100, 0xC0000101, 0xC0000102 };
        for (unsigned i = 0; i < 7; i++) { uint32_t o = (hi[i] - 0xC0000000) + 8192; pm[o / 4] &= (uint8_t)~(3 << ((o % 4) * 2)); }
    }
    // nested page tables: guest-physical [0, ram) -> the pieces, 2 MiB pages
    // (AMD: present, writable, user; Intel's EPT: read, write, execute and
    // write-back memory in bits 5:3 - the same tables otherwise)
    uint64_t *p4 = (uint64_t *)(uintptr_t)V->npt[0], *p3 = (uint64_t *)(uintptr_t)V->npt[1];
    p4[0] = V->npt[1] | 7;
    for (uint64_t g = 0; g < V->ram_size; g += VM_CHUNK) {
        uint64_t *pd = (uint64_t *)(uintptr_t)V->npt[2 + (g >> 30)];
        p3[g >> 30] = V->npt[2 + (g >> 30)] | 7;
        pd[(g >> 21) & 511] = V->chunk[g / VM_CHUNK] | 0x87 | (V->vmx ? 0x30 : 0);   // 2 MiB
    }
    return 0;
}

// map one 4 KiB guest-physical page outside the guest's RAM (below 4 GiB)
// (EPT: read, and write when rw; never execute; write-back)
int vm_npt_map4k(vm_t *V, uint64_t gpa, uint64_t hpa, int rw) {
    uint64_t *p3 = (uint64_t *)(uintptr_t)V->npt[1];
    int i3 = (int)(gpa >> 30);
    if (i3 > 3) return -1;
    if (!(p3[i3] & 1)) p3[i3] = V->npt[2 + i3] | 7;
    uint64_t *pd = (uint64_t *)(uintptr_t)(p3[i3] & ~0xFFFull);
    uint64_t *e = &pd[(gpa >> 21) & 511];
    if (*e & 0x80) return -1;                                          // inside a 2 MiB RAM page
    if (!(*e & 1)) {
        if (V->nptp >= 64) return -1;
        uint64_t t = pmm_alloc_frame();
        if (!t) return -1;
        V->ptpages[V->nptp++] = t;
        *e = t | 7;
    }
    uint64_t *pt = (uint64_t *)(uintptr_t)(*e & ~0xFFFull);
    pt[(gpa >> 12) & 511] = hpa | (V->vmx ? ((rw ? 3u : 1u) | 0x30u) : (rw ? 7u : 5u));
    return 0;
}

// read [off, off+len) of an open file into guest memory at gpa (core 0)
static int file_to_guest(vm_t *V, int h, uint64_t off, uint64_t gpa, uint64_t len) {
    if (!vm_ram_ok(V, gpa, len) || vfs_lseek(h, (int64_t)off, VFS_SEEK_SET) < 0) return -1;
    while (len) {
        uint64_t o = gpa & (VM_CHUNK - 1), k = VM_CHUNK - o;
        if (k > len) k = len;
        if (k > (1u << 20)) k = 1u << 20;                              // a MiB at a time: others get the disk between
        if (vfs_read(h, (uint8_t *)pmm_p2v(V->chunk[gpa / VM_CHUNK]) + o, k) != (int64_t)k) return -1;
        gpa += k; len -= k;
    }
    return 0;
}
static int64_t file_size(int h) { vfs_stat_t st; return vfs_fstat(h, &st) < 0 ? -1 : (int64_t)st.size; }

// A VM's files are read (and its disks written) by the VM's kernel task,
// as SYSTEM: this keeps a VM from files the access rules (acc.c) keep from
// Administrators, the password records and the private keys. Checked as
// the caller (vm create / vm set), or as some Administrator when the
// server itself starts the VM (autostart).
static int vm_path_ok(const char *p, int write) {
    uint32_t uid = cred_current();
    if (!uid) {
        user_info_t u;
        for (int i = 0; users_at(i, &u); i++) if (u.admin) { uid = u.uid; break; }
        if (!uid) return 0;
    }
    if (users_acc_check(uid, p, ACC_READ) < 0) return 0;
    return !write || users_acc_check(uid, p, ACC_WRITE) == 0;
}
#define VM_PATH_DENIED "a file of this VM is one an Administrator may not read or write: it is not for virtual machines"

// a value for vm.cfg: no control characters (a line break would add a line
// to vm.cfg, and `vm show` puts it on terminals), nor UTF-8's C1 ones
static int text_ok(const char *s) {
    for (const uint8_t *p = (const uint8_t *)s; *p; p++)
        if (*p < 0x20 || *p == 0x7F || (*p == 0xC2 && p[1] >= 0x80 && p[1] <= 0x9F)) return 0;
    return 1;
}
// is the canonical path a file in the VM's own folder (C: ignores case)?
static int own_file(const char *name, const char *p) {
    char d[VFS_PATH_MAX];
    ksnprintf(d, sizeof(d), VM_DIR "/%s/", name);
    for (int i = 0; d[i]; i++) {
        char a = p[i], b = d[i];
        if (a >= 'A' && a <= 'Z') a += 32;
        if (a != b) return 0;
    }
    return !strchr(p + strlen(d), '/');
}
// a disk is read-only when asked (,ro), or when its file is not in the
// VM's own folder and read-write was not asked (,rw)
static int disk_ro(const char *name, const vm_cfg_t *c, int k) {
    return c->disk_opt[k] == DISK_RO || (c->disk_opt[k] != DISK_RW && !own_file(name, c->disk[k]));
}
// who ran the command, for the log
static const char *who(char *b, int cap) {
    user_info_t u;
    if (users_get(cred_current(), &u) == 0) ksnprintf(b, cap, "'%s'", u.name);
    else ksnprintf(b, cap, "the server");
    return b;
}

void ksha256_init(void *ctx);
void ksha256_add(void *ctx, const void *p, size_t n);
void ksha256_end(void *ctx, uint8_t out[32]);
#define SHA_CTX 256                                     // (srv_sha256.c's KSHA_CTX)
static const char *ct_pin(const char *path);
// the SHA-256 of what was added to ctx is `hex`?
static int sha_is(void *ctx, const char *hex) {
    uint8_t d[32];
    char x[65];
    ksha256_end(ctx, d);
    for (int i = 0; i < 32; i++) ksnprintf(x + 2 * i, 3, "%02x", d[i]);
    return !strcmp(x, hex);
}
// guest memory [gpa, gpa+len) into a SHA-256 (the range is guest RAM)
static void sha_guest(vm_t *V, void *ctx, uint64_t gpa, uint64_t len) {
    while (len) {
        uint64_t o = gpa & (VM_CHUNK - 1), k = VM_CHUNK - o < len ? VM_CHUNK - o : len;
        ksha256_add(ctx, (uint8_t *)pmm_p2v(V->chunk[gpa / VM_CHUNK]) + o, k);
        gpa += k; len -= k;
    }
}

// ---------------------------------------------------------------- loading Linux
// The Linux x86 boot protocol (Documentation/arch/x86/boot.rst): the
// setup header at 0x1F1 of the bzImage goes into the zero page; the
// protected-mode part is loaded at LOAD_ADDR and entered at +0x200 (the
// 64-bit entry) in long mode, RSI = the zero page.
// Container Manager's Alpine files came over plain HTTP: when a VM boots
// them, what was read into it must have the SHA-256 SmolOS pinned (at every
// start: `vm containers create` checked the files as they were then)
#define PIN_BAD "Container Manager's Alpine files are not the ones SmolOS knows (SHA-256): download them again"
static const char *load_linux(vm_t *V, char *m, int cap) {
    uint8_t *hdr = (uint8_t *)kzalloc(1024);
    const char *err = 0, *kpin = ct_pin(V->cfg.kernel), *ipin = V->cfg.initrd[0] ? ct_pin(V->cfg.initrd) : 0;
    int h = -1, h1 = -1, h2 = -1;
    uint8_t *sha = kpin || ipin ? (uint8_t *)kmalloc(SHA_CTX + 4096) : 0;
    if (!hdr || ((kpin || ipin) && !sha)) { kfree(hdr); kfree(sha); return "not enough memory in the kernel"; }
    if (!V->cfg.kernel[0]) { err = "no kernel set (vm set NAME kernel=PATH)"; goto out; }
    h = vfs_open(V->cfg.kernel, VFS_O_RDONLY);
    int64_t ks = h >= 0 ? file_size(h) : -1;
    if (ks < 1024 || vfs_read(h, hdr, 1024) != 1024) { err = "cannot read the kernel file"; goto out; }
    if (memcmp(hdr + 0x202, "HdrS", 4) || rd16(hdr + 0x206) < 0x20C || !(rd16(hdr + 0x236) & 1)) {
        err = "the kernel file is not a 64-bit Linux kernel (a bzImage, boot protocol 2.12 or later)"; goto out;
    }
    uint64_t pm_off = ((uint64_t)(hdr[0x1F1] ? hdr[0x1F1] : 4) + 1) * 512;
    if ((uint64_t)ks <= pm_off) { err = "the kernel file is cut short"; goto out; }
    uint64_t pm_len = (uint64_t)ks - pm_off, init_size = rd32(hdr + 0x260);
    uint64_t need = init_size > pm_len ? init_size : pm_len;
    if (LOAD_ADDR + need > V->ram_size) { err = "not enough memory for the kernel: give the VM more"; goto out; }
    if (kpin) {                                         // the whole file: its first KiB, the setup sectors, then (below) what is loaded
        ksha256_init(sha);
        ksha256_add(sha, hdr, 1024);
        for (uint64_t o = 1024; o < pm_off; ) {
            uint64_t k = pm_off - o < 4096 ? pm_off - o : 4096;
            if (vfs_read(h, sha + SHA_CTX, k) != (int64_t)k) { err = "cannot read the kernel file"; goto out; }
            ksha256_add(sha, sha + SHA_CTX, k);
            o += k;
        }
    }
    if (file_to_guest(V, h, pm_off, LOAD_ADDR, pm_len) < 0) { err = "cannot read the kernel file"; goto out; }
    if (kpin) { sha_guest(V, sha, LOAD_ADDR, pm_len); if (!sha_is(sha, kpin)) { err = PIN_BAD; goto out; } }
    // the zero page at 0x7000
    uint8_t *bp = vm_gp(V, 0x7000, 4096);
    uint32_t hl = 0x202 + hdr[0x201] - 0x1F1;
    if (0x1F1 + hl > 1024) hl = 1024 - 0x1F1;
    memcpy(bp + 0x1F1, hdr + 0x1F1, hl);
    // the initrd (and a second one appended: Container Manager's settings)
    // at the top of memory below the highest address the kernel takes
    uint64_t s1 = 0, s2 = 0;
    if (V->cfg.initrd[0] && ((h1 = vfs_open(V->cfg.initrd, VFS_O_RDONLY)) < 0 || (int64_t)(s1 = (uint64_t)file_size(h1)) < 0)) { err = "cannot read the initrd file"; goto out; }
    if (V->cfg.initrd2[0] && ((h2 = vfs_open(V->cfg.initrd2, VFS_O_RDONLY)) < 0 || (int64_t)(s2 = (uint64_t)file_size(h2)) < 0)) { err = "cannot read the second initrd file"; goto out; }
    uint64_t at2 = (s1 + 3) & ~3ull, total = s2 ? at2 + s2 : s1, iaddr = 0;
    if (total) {
        uint64_t amax = rd32(hdr + 0x22C) ? rd32(hdr + 0x22C) : 0x37FFFFFF;
        uint64_t top = V->ram_size < amax + 1 ? V->ram_size : amax + 1;
        iaddr = total < top ? (top - total) & ~0xFFFull : 0;
        if (iaddr < LOAD_ADDR + need) { err = "not enough memory for the kernel and its initrd: give the VM more"; goto out; }
        if ((s1 && file_to_guest(V, h1, 0, iaddr, s1) < 0) || (s2 && file_to_guest(V, h2, 0, iaddr + at2, s2) < 0)) {
            err = "cannot read the initrd file"; goto out;
        }
    }
    if (ipin) { ksha256_init(sha); sha_guest(V, sha, iaddr, s1); if (!sha_is(sha, ipin)) { err = PIN_BAD; goto out; } }
    bp[0x210] = 0xFF;                                   // type_of_loader: other
    bp[0x211] |= 0x01;                                  // LOADED_HIGH
    wr16(bp + 0x1FA, 0xFFFF);                           // vid_mode: normal
    wr32(bp + 0x218, (uint32_t)iaddr);
    wr32(bp + 0x21C, (uint32_t)total);
    uint32_t clmax = rd32(hdr + 0x238) ? rd32(hdr + 0x238) : 255;
    char *cl = vm_gp(V, 0x20000, 4096);
    size_t cn = strlen(V->cfg.cmdline);
    if (cn > clmax) cn = clmax;
    if (cn > 4095) cn = 4095;
    memcpy(cl, V->cfg.cmdline, cn); cl[cn] = 0;
    wr32(bp + 0x228, 0x20000);
    uint8_t *sd = vm_gp(V, 0x21000, 64);                // setup_data: a random seed (SETUP_RNG_SEED)
    wr32(sd + 8, 9); wr32(sd + 12, 32);
    rand_bytes(sd + 16, 32);
    wr64(bp + 0x250, 0x21000);
    // the memory map: RAM below 640 KiB, the BIOS areas reserved, RAM from 1 MiB
    static const uint32_t ty[4] = { 1, 2, 2, 1 };
    uint64_t ea[4] = { 0, 0x9FC00, 0xF0000, 0x100000 }, es[4] = { 0x9FC00, 0x400, 0x10000, V->ram_size - 0x100000 };
    for (int i = 0; i < 4; i++) { wr64(bp + 0x2D0 + 20 * i, ea[i]); wr64(bp + 0x2D0 + 20 * i + 8, es[i]); wr32(bp + 0x2D0 + 20 * i + 16, ty[i]); }
    bp[0x1E8] = 4;
    ksnprintf(m, cap, "kernel %lu KiB (protocol %x), initrd %lu KiB", (unsigned long)(ks >> 10), rd16(hdr + 0x206),
              (unsigned long)(total >> 10));
out:
    if (h >= 0) vfs_close(h);
    if (h1 >= 0) vfs_close(h1);
    if (h2 >= 0) vfs_close(h2);
    kfree(hdr);
    kfree(sha);
    return err;
}

// the CPU as the boot protocol wants it for the 64-bit entry: long mode,
// paging on (an identity map of the first 4 GiB), flat segments
static void setup_cpu(vm_t *V, uint64_t rip) {
    uint64_t *gdt = vm_gp(V, 0x8000, 40);
    gdt[0] = 0; gdt[1] = 0; gdt[2] = 0x00AF9A000000FFFFull; gdt[3] = 0x00CF92000000FFFFull;
    gdt[4] = 0x00CF9A000000FFFFull;                     // 0x20: 32-bit code (a tiny test guest's)
    uint64_t *g4 = vm_gp(V, 0x9000, 4096), *g3 = vm_gp(V, 0xA000, 4096);
    g4[0] = 0xA000 | 3;
    for (int i = 0; i < 4; i++) {
        uint64_t *pd = vm_gp(V, 0xB000 + i * 0x1000, 4096);
        g3[i] = (0xB000 + i * 0x1000) | 3;
        for (int j = 0; j < 512; j++) pd[j] = (((uint64_t)i << 30) | ((uint64_t)j << 21)) | 0x83;
    }
    if (V->vmx) { vmx_setup_cpu(V, rip, 0, 0); return; }   // v5.7: Intel VT-x (its VMCS is written on the VM's core)
    uint8_t *v = VC(V);
    memset(v, 0, PAGE_SIZE);
    // intercepts: INTR, NMI, CR0 writes (selective), CPUID, INVD, HLT, I/O, MSRs, SHUTDOWN
    w32(V, C_MISC1, (1u << 0) | (1u << 1) | (1u << 5) | (1u << 18) | (1u << 22) | (1u << 24) | (1u << 27) | (1u << 28) | (1u << 31));
    w32(V, C_MISC2, 0x3FFF & ~(1u << 12));             // VMRUN..XSETBV (not MWAIT_COND)
    w32(V, C_EXC, 1u << 17);                            // #AC: a guest's #AC loop must not hold the core
    w64(V, C_IOPM, V->iopm); w64(V, C_MSRPM, V->msrpm);
    w64(V, C_TSCOFF, (uint64_t)0 - V->tsc0);
    w32(V, C_ASID, 1); v[C_TLBCTL] = 1;                 // flush the ASID on the first run (the core may have run another VM)
    w32(V, C_INTCTL, 1u << 24);                         // V_INTR_MASKING
    w64(V, C_NPEN, 1); w64(V, C_NCR3, V->npt[0]);
    seg(V, S_CS, 0x10, 0x0A9B, 0xFFFFFFFF, 0);
    seg(V, S_DS, 0x18, 0x0C93, 0xFFFFFFFF, 0); seg(V, S_ES, 0x18, 0x0C93, 0xFFFFFFFF, 0); seg(V, S_SS, 0x18, 0x0C93, 0xFFFFFFFF, 0);
    seg(V, S_FS, 0x18, 0x0C93, 0xFFFFFFFF, 0); seg(V, S_GS, 0x18, 0x0C93, 0xFFFFFFFF, 0);
    seg(V, S_GDTR, 0, 0, 39, 0x8000); seg(V, S_IDTR, 0, 0, 0, 0);
    seg(V, S_LDTR, 0, 0x0082, 0, 0); seg(V, S_TR, 0, 0x008B, 0x67, 0);
    w64(V, S_EFER, EFER_SVME | (1ull << 8) | (1ull << 10) | (1ull << 11));
    w64(V, S_CR0, 0x80000031ull); w64(V, S_CR3, 0x9000); w64(V, S_CR4, 0x20);
    w64(V, S_DR6, 0xFFFF0FF0); w64(V, S_DR7, 0x400); w64(V, S_RFLAGS, 2);
    w64(V, S_RIP, rip); w64(V, S_RSP, 0x6FF0); w64(V, S_RAX, 0);
    w64(V, S_GPAT, 0x0007040600070406ull);
    memset(&V->g, 0, sizeof(V->g));
    V->g.rsi = 0x7000;
    memset(V->fx, 0, sizeof(V->fx));                    // a clean FPU: FCW 0x37F, MXCSR 0x1F80
    wr16(V->fx + 0, 0x37F); wr32(V->fx + 24, 0x1F80); wr32(V->fx + 28, 0xFFFF);
}

// a built-in test guest (vm tiny): its code at LOAD_ADDR + 0x200; each
// exception vector v prints 'A' + v on COM1 and halts with interrupts off
static void load_tiny(vm_t *V) {
    const tiny_t *t = &g_tinies[V->tiny - 1];
    vm_copy(V, LOAD_ADDR + 0x200, (void *)t->code, t->len, 1);
    for (int vv = 0; vv < 32; vv++) {
        uint8_t hc[] = { 0xB0, (uint8_t)('A' + vv), 0x66, 0xBA, 0xF8, 0x03, 0xEE, 0xFA, 0xF4, 0xEB, 0xFE };
        vm_copy(V, 0x4000 + vv * 16, hc, sizeof(hc), 1);
        uint64_t off = 0x4000 + (uint64_t)vv * 16;
        uint8_t d[16];
        memset(d, 0, 16);
        d[0] = off & 0xFF; d[1] = (off >> 8) & 0xFF; d[2] = 0x10; d[5] = 0x8E; d[6] = (off >> 16) & 0xFF; d[7] = (off >> 24) & 0xFF;
        vm_copy(V, 0x5000 + vv * 16, d, 16, 1);
    }
}

// ---------------------------------------------------------------- CPU exits
static int gva2gpa(vm_t *V, uint64_t va, uint64_t *out) {
    uint64_t t = r64(V, S_CR3) & 0x000FFFFFFFFFF000ull;
    static const int sh[4] = { 39, 30, 21, 12 };
    for (int l = 0; l < 4; l++) {
        uint64_t *e = vm_gp(V, t + ((va >> sh[l]) & 511) * 8, 8);
        if (!e || !(*e & 1)) return -1;
        if (l > 0 && l < 3 && (*e & 0x80)) { uint64_t sz = 1ull << sh[l]; *out = (*e & 0x000FFFFFFFFFF000ull & ~(sz - 1)) | (va & (sz - 1)); return 0; }
        t = *e & 0x000FFFFFFFFFF000ull;
    }
    *out = t | (va & 0xFFF);
    return 0;
}
static uint64_t *gpr(vm_t *V, int n) {
    switch (n) {
    case 1: return &V->g.rcx; case 2: return &V->g.rdx; case 3: return &V->g.rbx; case 5: return &V->g.rbp;
    case 6: return &V->g.rsi; case 7: return &V->g.rdi; case 8: return &V->g.r8; case 9: return &V->g.r9;
    case 10: return &V->g.r10; case 11: return &V->g.r11; case 12: return &V->g.r12; case 13: return &V->g.r13;
    case 14: return &V->g.r14; case 15: return &V->g.r15;
    }
    return 0;
}
static uint64_t gpr_get(vm_t *V, int n) {
    if (n == 0) return r64(V, S_RAX);
    if (n == 4) return r64(V, S_RSP);
    return *gpr(V, n);
}
static void inject_exc(vm_t *V, int vec, int err, uint32_t code) {
    w32(V, C_EVINJ, (uint32_t)vec | (3u << 8) | (err ? (1u << 11) : 0) | 0x80000000u);
    w32(V, C_EVINJERR, code);
}

// kvmclock (arch/x86/include/asm/pvclock-abi.h)
static void kvm_scale(uint64_t scaled_hz, uint64_t base_hz, int8_t *pshift, uint32_t *pmul) {
    int32_t shift = 0;
    uint64_t tps64 = base_hz, scaled64 = scaled_hz;
    while (tps64 > scaled64 * 2 || (tps64 & 0xffffffff00000000ull)) { tps64 >>= 1; shift--; }
    uint32_t tps32 = (uint32_t)tps64;
    while (tps32 <= scaled64 || (scaled64 & 0xffffffff00000000ull)) {
        if ((scaled64 & 0xffffffff00000000ull) || (tps32 & 0x80000000u)) scaled64 >>= 1; else tps32 <<= 1;
        shift++;
    }
    *pshift = (int8_t)shift;
    *pmul = (uint32_t)((scaled64 << 32) / tps32);
}
// v5.7: kvmclock, and the MSRs read as 0 and written to nothing, the same
// on AMD-V and on Intel VT-x (srv_vmx.c): 0, or -1 (the caller's #GP)
int vm_msr_other(vm_t *V, uint32_t m, int wr, uint64_t *vp) {
    if (!wr) {
        switch (m) {
        case 0x8B: case 0x1D9: case 0xC0010015: case 0xC0011029: case 0xC0011020: case 0xC0010010: case 0xC0000103: case 0xC001001F: *vp = 0; return 0;
        case 0x4b564d00: case 0x4b564d01: *vp = 0; return 0;
        }
        return -1;
    }
    uint64_t v = *vp;
    switch (m) {
    case 0x4b564d01: {                                  // kvmclock: the system time page
        if (!(v & 1)) return 0;
        uint8_t *p = vm_gp(V, v & ~1ull, 32);
        if (!p) return -1;
        memset(p, 0, 32);
        memcpy(p + 24, &V->kmul, 4); p[28] = (uint8_t)V->kshift; p[29] = 1;   // TSC_STABLE
        __atomic_store_n((uint32_t *)p, 2u, __ATOMIC_RELEASE);
        return 0;
    }
    case 0x4b564d00: {                                  // kvmclock: the wall clock at guest TSC 0
        uint8_t *p = vm_gp(V, v, 12);
        if (!p) return -1;
        uint32_t sec = (uint32_t)V->wall0, nsec = 0;
        memcpy(p + 4, &sec, 4); memcpy(p + 8, &nsec, 4);
        __atomic_store_n((uint32_t *)p, 2u, __ATOMIC_RELEASE);
        return 0;
    }
    case 0x8B: case 0x1D9: case 0xC0010015: case 0xC0011029: case 0xC0011020: case 0xC0000103: case 0xC001001F: return 0;
    }
    return -1;
}
static int msr_read(vm_t *V, uint32_t m, uint64_t *v) {
    switch (m) {
    case 0x10: *v = rdtsc() + r64(V, C_TSCOFF); return 0;
    case MSR_EFER: *v = r64(V, S_EFER) & ~EFER_SVME; return 0;
    case 0x277: *v = r64(V, S_GPAT); return 0;
    }
    return vm_msr_other(V, m, 0, v);
}
static int msr_write(vm_t *V, uint32_t m, uint64_t v) {
    switch (m) {
    case MSR_EFER:
        if (v & ~((1ull << 0) | (1ull << 8) | (1ull << 10) | (1ull << 11) | (1ull << 14))) return -1;
        w64(V, S_EFER, v | EFER_SVME | (r64(V, S_EFER) & (1ull << 10)));
        return 0;
    case 0x277: w64(V, S_GPAT, v); return 0;
    case 0x10: w64(V, C_TSCOFF, v - rdtsc()); return 0;
    }
    return vm_msr_other(V, m, 1, &v);
}

// MOV to CR0 / LMSW under the selective CR0 intercept: paging off is refused
static void do_cr0(vm_t *V) {
    uint64_t rip = r64(V, S_RIP), gpa;
    uint8_t b[16];
    for (int i = 0; i < 16; i++) {
        uint8_t *p;
        if (gva2gpa(V, rip + i, &gpa) < 0 || !(p = vm_gp(V, gpa, 1))) { vm_stop_why(V, "CR0 write: cannot read the instruction"); return; }
        b[i] = *p;
    }
    int k = 0, rex = 0;
    while (k < 4 && (b[k] == 0x66 || b[k] == 0x67 || b[k] == 0xF2 || b[k] == 0xF3)) k++;
    if ((b[k] & 0xF0) == 0x40) rex = b[k++];
    if (b[k] != 0x0F) { vm_stop_why(V, "CR0 write: an instruction this PC does not know"); return; }
    uint64_t cr0 = r64(V, S_CR0), nv;
    if (b[k + 1] == 0x22) {
        uint8_t mr = b[k + 2];
        int cr = ((rex & 4) << 1) | ((mr >> 3) & 7), g = ((rex & 1) << 3) | (mr & 7);
        if (cr != 0 || (mr >> 6) != 3) { vm_stop_why(V, "CR0 write: an unexpected form"); return; }
        nv = gpr_get(V, g);
        k += 3;
    } else if (b[k + 1] == 0x01 && ((b[k + 2] >> 3) & 7) == 6 && (b[k + 2] >> 6) == 3) {
        nv = (cr0 & ~0xEull) | (gpr_get(V, ((rex & 1) << 3) | (b[k + 2] & 7)) & 0xF) | (cr0 & 1);
        k += 3;
    } else { vm_stop_why(V, "CR0 write: an instruction this PC does not know"); return; }
    if (!(nv & 0x80000000ull)) { vm_stop_why(V, "the guest turned paging off: VM Station does not allow that"); return; }
    w64(V, S_CR0, nv | 0x10);
    w64(V, S_RIP, rip + k);
    V->n_cr0++;
}

// HLT with interrupts on: the core sleeps until the guest has an interrupt
// (or the VM is stopped); v5.7: the Intel VT-x side's too (srv_vmx.c)
void vm_idle(vm_t *V) {
    while (!V->stop) {
        vmdev_work(V);                                   // (disk requests left waiting: interrupts on)
        __asm__ __volatile__("cli");                     // (a wake-up between the check and hlt ends the hlt)
        vmdev_tick(V);
        if (vmdev_pending(V) || V->stop) { __asm__ __volatile__("sti"); break; }
        if (vmdev_busy(V)) { __asm__ __volatile__("sti"); continue; }
        V->n_waits++;
        __asm__ __volatile__("sti; hlt" ::: "memory");
    }
}

// the guest runs until stopped (on its own core, SVM on there)
static void run(vm_t *V) {
    uint64_t fl = irq_save_cli();
    uint64_t efer = rdmsr(MSR_EFER);
    wrmsr(MSR_EFER, efer | EFER_SVME);
    wrmsr(MSR_VM_HSAVE, V->hsave);
    irq_restore(fl);
    V->t_start = rdtsc();
    V->running = 1;
    V->starting = 0;
    kprintf("[vm] '%s' runs on core %d (%lu MiB)\n", V->name, cpu_id(), (unsigned long)(V->ram_size >> 20));
    while (!V->stop) {
        if (cpu_id() != V->core) { vm_stop_why(V, "it left its core"); break; }
        vmdev_work(V);                                   // (disk requests a kick left waiting)
        if (cpu_id() != V->core) { vm_stop_why(V, "it left its core"); break; }
        vmdev_tick(V);
        uint32_t ei = r32(V, C_EXITINT);
        if (ei & 0x80000000u) {                          // an event cut short by the exit: again
            w32(V, C_EVINJ, ei); w32(V, C_EVINJERR, r32(V, C_EXITINTERR)); w32(V, C_EXITINT, 0);
        } else if (!(r32(V, C_EVINJ) & 0x80000000u) && vmdev_pending(V)) {
            if ((r64(V, S_RFLAGS) & 0x200) && !(r32(V, C_INTSTATE) & 1)) {
                int vec = vmdev_ack(V);
                if (vec >= 0) { w32(V, C_EVINJ, (uint32_t)vec | 0x80000000u); V->n_inj++; }
                w32(V, C_INTCTL, r32(V, C_INTCTL) & ~(1u << 8));
                w32(V, C_MISC1, r32(V, C_MISC1) & ~(1u << 4));
            } else {                                     // exit as soon as it can take one
                w32(V, C_INTCTL, r32(V, C_INTCTL) | (1u << 8) | (1u << 20) | (0xFu << 16));
                w32(V, C_MISC1, r32(V, C_MISC1) | (1u << 4));
            }
        }
        __asm__ __volatile__("fxrstor %0" : : "m"(V->fx));
        vm_svm_run(V->vmcb, V->hostarea, &V->g);
        __asm__ __volatile__("fxsave %0" : "=m"(V->fx));
        VC(V)[C_TLBCTL] = 0;
        V->exits++;
        uint64_t code = r64(V, C_EXITCODE), i1 = r64(V, C_INFO1), i2 = r64(V, C_INFO2), rip = r64(V, S_RIP);
        char b[160];
        switch (code) {
        case 0x60: V->n_intr++; break;                   // an interrupt for the host (taken at stgi)
        case 0x61: break;                                // NMI (likewise)
        case 0x64:
            V->n_vintr++;
            w32(V, C_INTCTL, r32(V, C_INTCTL) & ~(1u << 8));
            w32(V, C_MISC1, r32(V, C_MISC1) & ~(1u << 4));
            break;
        case 0x65: do_cr0(V); break;
        case 0x72: {
            uint32_t a, bb, c, d;
            V->n_cpuid++;
            vmdev_cpuid((uint32_t)r64(V, S_RAX), (uint32_t)V->g.rcx, &a, &bb, &c, &d);
            w64(V, S_RAX, a); V->g.rbx = bb; V->g.rcx = c; V->g.rdx = d;
            w64(V, S_RIP, rip + 2);
            break;
        }
        case 0x7B: {
            V->n_io++;
            uint16_t port = (uint16_t)(i1 >> 16);
            int size = (i1 & 0x10) ? 1 : (i1 & 0x20) ? 2 : 4;
            if (i1 & 4) { vm_stop_why(V, "string I/O on a port: this PC does not do that"); break; }
            if (i1 & 1) {
                uint32_t v = vmdev_in(V, port, size);
                uint64_t rax = r64(V, S_RAX);
                if (size == 1) rax = (rax & ~0xFFull) | (v & 0xFF);
                else if (size == 2) rax = (rax & ~0xFFFFull) | (v & 0xFFFF);
                else rax = v;
                w64(V, S_RAX, rax);
            } else vmdev_out(V, port, size, (uint32_t)r64(V, S_RAX) & (size == 1 ? 0xFF : size == 2 ? 0xFFFF : 0xFFFFFFFFu));
            w64(V, S_RIP, i2);
            break;
        }
        case 0x7C: {
            V->n_msr++;
            uint32_t m = (uint32_t)V->g.rcx;
            if (i1 == 0) {
                uint64_t v;
                if (msr_read(V, m, &v) < 0) { inject_exc(V, 13, 1, 0); V->n_gp++; if (V->n_unkmsr < 16) V->unk_msr[V->n_unkmsr++] = m; break; }
                w64(V, S_RAX, v & 0xFFFFFFFFu); V->g.rdx = v >> 32;
            } else {
                uint64_t v = (r64(V, S_RAX) & 0xFFFFFFFFu) | (V->g.rdx << 32);
                if (msr_write(V, m, v) < 0) { inject_exc(V, 13, 1, 0); V->n_gp++; if (V->n_unkmsr < 16) V->unk_msr[V->n_unkmsr++] = m | 0x80000000u; break; }
            }
            w64(V, S_RIP, rip + 2);
            break;
        }
        case 0x78:                                       // HLT: sleep until the guest has an interrupt
            V->n_hlt++;
            w64(V, S_RIP, rip + 1);
            w32(V, C_INTSTATE, 0);
            if (!(r64(V, S_RFLAGS) & 0x200)) { vm_stop_why(V, "the guest turned itself off"); break; }
            vm_idle(V);
            break;
        case 0x76: case 0x89: w64(V, S_RIP, rip + 2); break;               // INVD, WBINVD: nothing to do
        case 0x81: w64(V, S_RAX, (uint64_t)-1000); w64(V, S_RIP, rip + 3); break;   // VMMCALL: -KVM_ENOSYS
        case 0x80: case 0x82: case 0x83: case 0x84: case 0x85: case 0x86:
        case 0x87: case 0x88: case 0x8A: case 0x8B: case 0x8D:
            inject_exc(V, 6, 0, 0); break;               // #UD: SVM, RDTSCP, MONITOR/MWAIT, XSETBV are not offered
        case 0x51: inject_exc(V, 17, 1, 0); break;       // #AC back to the guest
        case 0x7F: vm_stop_why(V, "the guest restarted (a triple fault)"); break;
        case 0x400:                                      // a nested page fault: memory the guest does not have
            V->n_npf++;
            if (i2 >= V->ram_size && i2 < (4ull << 30) && !(i1 & 0x10) && (!(i1 & 1) || (i1 & 2))) {
                if (V->n_mmio < 8) V->mmio[V->n_mmio++] = i2 | (i1 & 2 ? 1 : 0);
                if (vm_npt_map4k(V, i2 & ~0xFFFull, (i1 & 2) ? V->junk : V->ones, (i1 & 2) != 0) == 0) { VC(V)[C_TLBCTL] = 1; break; }
            }
            ksnprintf(b, sizeof(b), "a nested page fault at guest address 0x%lx (error 0x%lx, RIP 0x%lx)",
                      (unsigned long)i2, (unsigned long)i1, (unsigned long)rip);
            vm_stop_why(V, b);
            break;
        default:
            ksnprintf(b, sizeof(b), "exit 0x%lx (0x%lx 0x%lx) at RIP 0x%lx: this PC cannot do that",
                      (unsigned long)code, (unsigned long)i1, (unsigned long)i2, (unsigned long)rip);
            vm_stop_why(V, b);
            break;
        }
    }
    fl = irq_save_cli();
    wrmsr(MSR_VM_HSAVE, 0);
    wrmsr(MSR_EFER, efer);
    irq_restore(fl);
}

// ---------------------------------------------------------------- disks
// (on core 0: blk_notify moved there) one segment of a request
// The direct way (d->nrun): the file's runs of sectors (vfs_vm_disk), at
// most 128 sectors a command and never across a 2 MiB piece of guest RAM.
// Writes go without their flush (the guest's FLUSH does it, vm_blk_flush)
// and the disk cache forgets those sectors. -1 on an error.
static int blk_direct(vm_t *V, vm_disk_t *d, int write, uint64_t off, uint64_t gpa, uint32_t len) {
    uint64_t s = off / 512, base = 0;
    int i = 0;
    while (len) {
        while (i < d->nrun && s >= base + d->run[i].sectors) { base += d->run[i].sectors; i++; }
        if (i >= d->nrun) return -1;
        uint32_t in_run = (uint32_t)(s - base), k = d->run[i].sectors - in_run;
        uint64_t o = gpa & (VM_CHUNK - 1);
        uint32_t kc = (uint32_t)((VM_CHUNK - o) / 512);  // (gpa is sector-aligned: at least 1)
        if (k > kc) k = kc;
        if (k > len / 512) k = len / 512;
        if (k > ATA_MAX_SECTORS) k = ATA_MAX_SECTORS;
        uint32_t lba = d->run[i].lba + in_run;
        void *p = (uint8_t *)pmm_p2v(V->chunk[gpa / VM_CHUNK]) + o;
        if (write) {
            if (sysdisk_write_sectors_noflush(lba, k, p) < 0) return -1;
            bcache_forget(lba, k);
        } else if (sysdisk_read_sectors(lba, k, p) < 0) return -1;
        s += k; gpa += (uint64_t)k * 512; len -= k * 512;
    }
    return 0;
}
// the guest's FLUSH (on core 0): the direct way's writes on the disk for good
int vm_blk_flush(vm_t *V, int disk) {
    if (cpu_id() != 0) return -1;
    return V->disk[disk].nrun && sysdisk_flush() < 0 ? -1 : 0;
}

void vm_blk_io(vm_t *V, int disk, int write, uint64_t off, uint64_t gpa, uint32_t len, int *err) {
    vm_disk_t *d = &V->disk[disk];
    *err = 0;
    if (d->h < 0 || !vm_ram_ok(V, gpa, len) || cpu_id() != 0) { *err = 1; return; }
    if (d->nrun && !(off & 511) && !(len & 511) && !(gpa & 511)) {
        if (!len || blk_direct(V, d, write, off, gpa, len) < 0) *err = 1;
        return;
    }
    if (vfs_lseek(d->h, (int64_t)off, VFS_SEEK_SET) < 0) *err = 1;
    while (!*err && len) {
        uint64_t o = gpa & (VM_CHUNK - 1), k = VM_CHUNK - o < len ? VM_CHUNK - o : len;
        void *p = (uint8_t *)pmm_p2v(V->chunk[gpa / VM_CHUNK]) + o;
        if ((write ? vfs_write(d->h, p, k) : vfs_read(d->h, p, k)) != (int64_t)k) *err = 1;
        gpa += k; len -= (uint32_t)k;
    }
}

// ---------------------------------------------------------------- the bridge
static int ring_put(vm_ring_t *q, const void *d, uint32_t n) {
    if (n > 1536) return -1;
    uint32_t w = q->w;
    if (w - __atomic_load_n(&q->r, __ATOMIC_ACQUIRE) >= VM_NRING) return -1;
    memcpy(q->buf[w % VM_NRING], d, n);
    q->len[w % VM_NRING] = (uint16_t)n;
    __atomic_store_n(&q->w, w + 1, __ATOMIC_RELEASE);
    return 0;
}
// a frame to the VMs it is for (not `from`): 1 when it was for one VM alone
static int deliver(const uint8_t *f, uint32_t len, const vm_t *from) {
    int bc = f[0] & 1, only = 0;
    uint32_t kick = 0;
    uint64_t fl = spin_lock_irqsave(&g_br_lock);
    for (int i = 0; i < VM_MAX; i++) {
        vm_t *V = g_vm[i];
        if (!V || !V->bridged || V == from || (!bc && memcmp(f, V->mac, 6))) continue;
        if (ring_put(V->rxq, f, len) == 0) kick |= 1u << V->core; else V->n_rxdrop++;
        if (!bc) only = 1;
    }
    spin_unlock_irqrestore(&g_br_lock, fl);
    for (int c = 0; c < SMP_MAX; c++) if (kick & (1u << c)) smp_kick(c);
    return only;
}
// net.c: the server's own frames (its stack sends), and the wire's
int vm_net_host_tx(const uint8_t *f, uint32_t len) { return g_nbridged ? deliver(f, len, 0) : 0; }
int vm_net_from_wire(const uint8_t *f, uint32_t len) { return g_nbridged ? deliver(f, len, 0) : 0; }

// (the network task, on the network's core) the VMs' frames out: to the
// server itself, to another VM, or to the wire (broadcasts to all three)
void vm_net_poll(void) {
    static uint8_t f[1536];
    if (!g_nbridged) return;
    for (int budget = 256; budget > 0; ) {
        int got = 0;
        for (int i = 0; i < VM_MAX && budget > 0; i++) {
            uint32_t n = 0;
            const vm_t *src = 0;
            uint64_t fl = spin_lock_irqsave(&g_br_lock);
            vm_t *V = g_vm[i];
            if (V && V->bridged) {
                vm_ring_t *q = V->txq;
                uint32_t r = q->r;
                if (r != __atomic_load_n(&q->w, __ATOMIC_ACQUIRE)) {
                    n = q->len[r % VM_NRING];
                    memcpy(f, q->buf[r % VM_NRING], n);
                    __atomic_store_n(&q->r, r + 1, __ATOMIC_RELEASE);
                    src = V;
                }
            }
            spin_unlock_irqrestore(&g_br_lock, fl);
            if (!src) continue;
            got = 1; budget--;
            int bc = f[0] & 1;
            if (!bc && !memcmp(f, net_mac(), 6)) { net_proto_rx(f, n); continue; }
            if (deliver(f, n, src)) continue;
            net_send_wire(f, n);
            if (bc) net_proto_rx(f, n);
        }
        if (!got) break;
    }
}
void vm_net_kick(vm_t *V) { (void)V; net_kick(); }

static void bridge(vm_t *V, int on) {
    uint64_t fl = spin_lock_irqsave(&g_br_lock);
    if (on && !V->bridged) { V->bridged = 1; g_nbridged++; }
    else if (!on && V->bridged) { V->bridged = 0; g_nbridged--; }
    spin_unlock_irqrestore(&g_br_lock, fl);
}

// ---------------------------------------------------------------- the VM's task
static const char *prepare(vm_t *V, char *m, int cap) {
    uint32_t mib = V->tiny ? 64 : V->cfg.mem;
    V->vmx = g_vmx;                                     // v5.7: Intel VT-x rather than AMD-V
    uint64_t r, hi;
    if (!V->tiny) {                                     // (vm.cfg may have been edited by hand)
        const char *rd[3] = { V->cfg.kernel, V->cfg.initrd, V->cfg.initrd2 };
        for (int i = 0; i < 3; i++) if (rd[i][0] && !vm_path_ok(rd[i], 0)) return VM_PATH_DENIED;
        for (int k = 0; k < VM_DISKS; k++)
            if (V->cfg.disk[k][0] && !vm_path_ok(V->cfg.disk[k], !disk_ro(V->name, &V->cfg, k))) return VM_PATH_DENIED;
    }
    pmm_marks(&r, 0, &hi, 0);
    // room: the guest's memory, and after it the server's own reserve (the
    // "high" mark, Phase 6) free, and what the programs were promised
    if (mem_available_frames() < (uint64_t)mib * 256 + hi) {
        ksnprintf(m, cap, "not enough free memory: the VM needs %u MiB and the server keeps %lu MiB, %lu MiB are free",
                  mib, (unsigned long)(hi / 256), (unsigned long)(mem_available_frames() / 256));
        return m;
    }
    if (mm_committed() + (uint64_t)mib * 256 + r > mm_commit_limit())
        return "not enough memory: the programs running were promised it (give the VM less, or stop some)";
    const char *err = mem_alloc(V, mib);
    if (err) return err;
    m[0] = 0;
    V->tsc_hz = smp_tsc_khz() * 1000;
    if (!V->tsc_hz) return "the processor's clock rate is not known yet";
    kvm_scale(1000000000ull, V->tsc_hz, &V->kshift, &V->kmul);
    V->tsc0 = rdtsc();
    V->wall0 = rtc_unix_now();
    if (V->tiny) load_tiny(V);
    else if ((err = load_linux(V, m, cap))) return err;
    for (int k = 0; k < VM_DISKS; k++) {
        V->disk[k].h = -1; V->disk[k].size = 0; V->disk[k].ro = 0; V->disk[k].nrun = 0;
        if (V->tiny || !V->cfg.disk[k][0]) continue;
        int ro = disk_ro(V->name, &V->cfg, k);
        int h = vfs_open(V->cfg.disk[k], ro ? VFS_O_RDONLY : VFS_O_RDWR);
        int64_t sz = h >= 0 ? file_size(h) : -1;
        if (sz < 512) { if (h >= 0) vfs_close(h); return k == 0 ? "cannot open disk 1" : k == 1 ? "cannot open disk 2" : "cannot open disk 3"; }
        V->disk[k].h = h;
        V->disk[k].ro = ro;                             // (the guest sees VIRTIO_BLK_F_RO; its writes fail)
        V->disk[k].size = (uint64_t)sz & ~511ull;
        // its sectors read and written directly when the file lies in at
        // most VM_RUNS runs: through the file system every write was
        // flushed on its own and the guest's disk ran at about 0.15 MB/s.
        // The file is pinned meanwhile (vfs.c); else the file system way
        int n = 0;
        strncpy(V->disk[k].path, V->cfg.disk[k], VFS_PATH_MAX - 1);
        V->disk[k].path[VFS_PATH_MAX - 1] = 0;
        if (vfs_vm_disk(V->disk[k].path, 1, V->disk[k].run, VM_RUNS, &n) == 0) V->disk[k].nrun = n;
        kprintf("[vm] '%s': disk %d (%lu MiB%s): %s\n", V->name, k + 1, (unsigned long)(V->disk[k].size >> 20), ro ? ", read-only" : "",
                V->disk[k].nrun ? "its sectors read and written directly" : "through the file system (the file is on another disk, or in too many pieces)");
    }
    V->net = !V->tiny && V->cfg.net;
    if (V->net) {
        V->rxq = (vm_ring_t *)kzalloc(sizeof(vm_ring_t));
        V->txq = (vm_ring_t *)kzalloc(sizeof(vm_ring_t));
        if (!V->rxq || !V->txq) return "not enough memory in the kernel";
    }
    vmdev_reset(V);
    setup_cpu(V, LOAD_ADDR + 0x200);
    if (V->tiny && !g_tinies[V->tiny - 1].noidt) {
        if (V->vmx) { V->x.idt_base = 0x5000; V->x.idt_lim = 32 * 16 - 1; }
        else seg(V, S_IDTR, 0, 0, 32 * 16 - 1, 0x5000);
    }
    if (V->net) bridge(V, 1);
    return 0;
}

static void release(vm_t *V) {
    bridge(V, 0);                                       // the network core leaves its rings alone from here
    for (int k = 0; k < VM_DISKS; k++) {
        if (V->disk[k].nrun) {                          // (on core 0) what it wrote directly, on the disk for good
            if (sysdisk_flush() < 0) kprintf("[vm] '%s': disk %d: the flush failed\n", V->name, k + 1);
            vfs_vm_disk(V->disk[k].path, 0, V->disk[k].run, VM_RUNS, &V->disk[k].nrun);
            V->disk[k].nrun = 0;
        }
        if (V->disk[k].h >= 0) vfs_close(V->disk[k].h);
        V->disk[k].h = -1;
    }
    if (V->rxq) kfree(V->rxq);
    if (V->txq) kfree(V->txq);
    V->rxq = V->txq = 0;
    mem_free(V);
}

static void vm_task(void *arg) {
    vm_t *V = (vm_t *)arg;
    char m[160];
    const char *err = prepare(V, m, sizeof(m));
    if (!err && m[0]) kprintf("[vm] '%s': %s\n", V->name, m);
    if (!err && !V->stop) {
        task_hop(V->core);
        if (cpu_id() == V->core) { if (V->vmx) vmx_run(V); else run(V); }
        else err = "could not move to its core";
    }
    if (err) vm_stop_why(V, err);
    if (cpu_id() != 0) task_hop(0);
    release(V);
    uint64_t secs = V->tsc_hz && V->t_start ? (rdtsc() - V->t_start) / V->tsc_hz : 0;
    kprintf("[vm] '%s' stopped after %lu s: %s\n", V->name, (unsigned long)secs, V->why);
    V->t_stop = rdtsc();
    V->task = 0;
    V->starting = 0;
    __atomic_store_n(&V->running, 0, __ATOMIC_RELEASE);
}

// ---------------------------------------------------------------- settings
static int name_ok(const char *s) {
    int n = 0;
    for (; s[n]; n++) {
        char ch = s[n];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || (ch == '-' && n > 0))) return 0;
    }
    return n >= 1 && n <= VM_NAME;
}
static vm_t *find(const char *name) {
    for (int i = 0; i < VM_MAX; i++) if (g_vm[i] && !strcmp(g_vm[i]->name, name)) return g_vm[i];
    return 0;
}
static void vm_dir(const char *name, const char *file, char *out, int cap) {
    ksnprintf(out, cap, file ? VM_DIR "/%s/%s" : VM_DIR "/%s", name, file);
}
static void cfg_defaults(vm_cfg_t *c) { memset(c, 0, sizeof(*c)); c->mem = 256; c->net = 1; }

static int cfg_save(const vm_t *V) {
    char *b = (char *)kmalloc(8192), p[VFS_PATH_MAX];
    if (!b) return -1;
    const vm_cfg_t *c = &V->cfg;
    int o = ksnprintf(b, 8192, "# VM Station (vm set %s ...)\nmem=%u\nkernel=%s\ninitrd=%s\ninitrd2=%s\ncmdline=%s\n",
                      V->name, c->mem, c->kernel, c->initrd, c->initrd2, c->cmdline);
    for (int k = 0; k < VM_DISKS; k++)
        o += ksnprintf(b + o, 8192 - o, "disk%d=%s%s\n", k + 1, c->disk[k],
                       !c->disk[k][0] ? "" : c->disk_opt[k] == DISK_RO ? ",ro" : c->disk_opt[k] == DISK_RW ? ",rw" : "");
    o += ksnprintf(b + o, 8192 - o, "net=%d\nautostart=%d\nmac=%02x:%02x:%02x:%02x:%02x:%02x\n", c->net, c->autostart,
                   V->mac[0], V->mac[1], V->mac[2], V->mac[3], V->mac[4], V->mac[5]);
    vm_dir(V->name, "vm.cfg", p, sizeof(p));
    uint32_t old = cred_enter_system();
    int r = vfs_write_file(p, b, (uint64_t)o);
    cred_leave(old);
    kfree(b);
    return r;
}
static void set_str(char *dst, int cap, const char *v) { strncpy(dst, v, cap - 1); dst[cap - 1] = 0; }
// "PATH,ro" / "PATH,rw" -> PATH and DISK_RO / DISK_RW (0 without)
static int disk_split(const char *v, char *path, int cap) {
    size_t n = strlen(v);
    int opt = n > 3 && (!strcmp(v + n - 3, ",ro") || !strcmp(v + n - 3, ",rw")) ? (v[n - 1] == 'o' ? DISK_RO : DISK_RW) : 0;
    if (opt) n -= 3;
    if (n >= (size_t)cap) n = (size_t)cap - 1;
    memcpy(path, v, n); path[n] = 0;
    return opt;
}
static int hexv(char ch) { return ch >= '0' && ch <= '9' ? ch - '0' : (ch | 32) >= 'a' && (ch | 32) <= 'f' ? (ch | 32) - 'a' + 10 : -1; }
static int cfg_line(vm_cfg_t *c, const char *k, const char *v) {
    if (!text_ok(v)) return -1;                         // (vm.cfg edited by hand)
    if (!strcmp(k, "mem")) { uint32_t n = 0; for (const char *q = v; *q >= '0' && *q <= '9' && n < 100000; q++) n = n * 10 + (uint32_t)(*q - '0'); c->mem = n; }
    else if (!strcmp(k, "kernel")) set_str(c->kernel, sizeof(c->kernel), v);
    else if (!strcmp(k, "initrd")) set_str(c->initrd, sizeof(c->initrd), v);
    else if (!strcmp(k, "initrd2")) set_str(c->initrd2, sizeof(c->initrd2), v);
    else if (!strcmp(k, "cmdline")) set_str(c->cmdline, sizeof(c->cmdline), v);
    else if (!strncmp(k, "disk", 4) && k[4] >= '1' && k[4] <= '0' + VM_DISKS && !k[5]) {
        int i = k[4] - '1';
        c->disk_opt[i] = (uint8_t)disk_split(v, c->disk[i], VFS_PATH_MAX);
        if (!c->disk[i][0]) c->disk_opt[i] = 0;
    }
    else if (!strcmp(k, "net")) c->net = v[0] == '1';
    else if (!strcmp(k, "autostart")) c->autostart = v[0] == '1';
    else if (!strcmp(k, "mac")) {                       // xx:xx:xx:xx:xx:xx, one address (not a group)
        uint8_t a[6];
        for (int i = 0; i < 6; i++) {
            int hi = hexv(v[3 * i]), lo = hi < 0 ? -1 : hexv(v[3 * i + 1]);
            if (lo < 0 || v[3 * i + 2] != (i < 5 ? ':' : 0)) return -1;
            a[i] = (uint8_t)(hi * 16 + lo);
        }
        if ((a[0] & 1) || !(a[0] | a[1] | a[2] | a[3] | a[4] | a[5])) return -1;
        memcpy(c->mac, a, 6);
        c->has_mac = 1;
    }
    else return -1;
    return 0;
}
static int cfg_load(const char *name, vm_cfg_t *c) {
    char p[VFS_PATH_MAX], *b = (char *)kmalloc(8192);
    if (!b) return -1;
    vm_dir(name, "vm.cfg", p, sizeof(p));
    uint32_t old = cred_enter_system();
    int64_t n = vfs_read_file(p, b, 8191);
    cred_leave(old);
    cfg_defaults(c);
    if (n < 0) { kfree(b); return -1; }
    b[n] = 0;
    for (char *s = b; *s; ) {
        char *e = strchr(s, '\n');
        if (e) *e = 0;
        char *eq = strchr(s, '=');
        if (s[0] != '#' && eq) { *eq = 0; char *v = eq + 1; size_t l = strlen(v); if (l && v[l - 1] == '\r') v[l - 1] = 0; cfg_line(c, s, v); }
        if (!e) break;
        s = e + 1;
    }
    if (c->mem < VM_MEM_MIN) c->mem = VM_MEM_MIN;
    if (c->mem > VM_MEM_MAX) c->mem = VM_MEM_MAX;
    c->mem &= ~1u;
    kfree(b);
    return 0;
}

static vm_t *slot_new(const char *name) {
    int s = -1;
    for (int i = 0; i < VM_MAX; i++) if (!g_vm[i]) { s = i; break; }
    if (s < 0) return 0;
    vm_t *V = (vm_t *)kzalloc(sizeof(vm_t));
    if (!V) return 0;
    V->used = 1; V->slot = s;
    set_str(V->name, sizeof(V->name), name);
    for (int k = 0; k < VM_DISKS; k++) V->disk[k].h = -1;
    uint32_t hsh = 2166136261u;                          // (a VM whose vm.cfg has no mac=: 02:53:4d and its name's hash)
    for (const char *q = name; *q; q++) { hsh ^= (uint8_t)*q; hsh *= 16777619u; }
    V->mac[0] = 0x02; V->mac[1] = 0x53; V->mac[2] = 0x4D;
    V->mac[3] = (uint8_t)(hsh >> 16); V->mac[4] = (uint8_t)(hsh >> 8); V->mac[5] = (uint8_t)hsh;
    uint64_t fl = spin_lock_irqsave(&g_br_lock);
    g_vm[s] = V;
    spin_unlock_irqrestore(&g_br_lock, fl);
    return V;
}
// a new VM's MAC: 02:53:4d and three random bytes, kept in its vm.cfg (the
// same at every start; the name alone gave every server's "containers" one
// MAC, and two of them on one network got in each other's way)
static void new_mac(vm_t *V) {
    for (int t = 0, dup = 1; dup && t < 16; t++) {
        rand_bytes(V->mac + 3, 3);
        dup = 0;
        for (int i = 0; i < VM_MAX; i++) if (g_vm[i] && g_vm[i] != V && !memcmp(g_vm[i]->mac, V->mac, 6)) dup = 1;
    }
}
static void slot_free(vm_t *V) {
    uint64_t fl = spin_lock_irqsave(&g_br_lock);
    g_vm[V->slot] = 0;
    spin_unlock_irqrestore(&g_br_lock, fl);
    kfree(V);
}

// ---------------------------------------------------------------- disk files
// v5.7: the largest disk VM Station makes (MiB): FAT32 keeps files under 4 GiB
static uint32_t vm_disk_max(void) { return vol_c_fs() == FS_EXFAT ? 65536 : 4095; }
// A new disk file is written with zeros in the background (so a guest never
// reads what a deleted file left on C:); the VM cannot start meanwhile.
typedef struct { vm_t *V; char path[VFS_PATH_MAX]; uint64_t bytes; int k; } fill_t;
static volatile uint64_t g_fill_done, g_fill_total;
static volatile int g_filling;
static char g_fill_vm[VM_NAME + 1];
// The file's clusters are taken in one go (vfs_prealloc_new) and the zeros
// go straight to its runs of sectors, ATA_MAX_SECTORS a request without a
// flush, one flush at the end (through the file system it was a flushed
// write per FAT sector: 0.3 MB/s). Nothing else knows the file meanwhile.
#define FILL_MAX_RUNS 512
static void fill_task(void *arg) {
    fill_t *f = (fill_t *)arg;
    uint8_t *z = (uint8_t *)kzalloc(ATA_MAX_SECTORS * 512);
    fat_extent_t *ext = (fat_extent_t *)kmalloc(FILL_MAX_RUNS * sizeof(fat_extent_t));
    uint64_t t0 = pit_ticks(), done = 0;
    int n = 0, ok = z && ext && vfs_prealloc_new(f->path, f->bytes, ext, FILL_MAX_RUNS, &n) == 0;
    uint64_t t1 = pit_ticks();
    for (int i = 0; ok && i < n; i++)
        for (uint32_t s = 0; ok && s < ext[i].sectors; ) {
            uint32_t k = ext[i].sectors - s < ATA_MAX_SECTORS ? ext[i].sectors - s : ATA_MAX_SECTORS;
            if (sysdisk_write_sectors_noflush(ext[i].lba + s, k, z) < 0) ok = 0;
            s += k;
            done += (uint64_t)k * 512;
            g_fill_done = done < f->bytes ? done : f->bytes;
        }
    if (ok && sysdisk_flush() < 0) ok = 0;
    if (!ok && n) { uint32_t old = cred_enter_system(); vfs_unlink(f->path); cred_leave(old); }
    kfree(ext);
    kprintf("[vm] '%s': disk %d (%lu MiB) %s in %lu s (%d runs of sectors, taken in %lu ms)\n", f->V->name, f->k + 1,
            (unsigned long)(f->bytes >> 20), ok ? "written with zeros" : "could NOT be made (C: full?)",
            (unsigned long)((pit_ticks() - t0) / 100), n, (unsigned long)((t1 - t0) * 10));
    if (ok) { set_str(f->V->cfg.disk[f->k], VFS_PATH_MAX, f->path); cfg_save(f->V); }
    kfree(z);
    kfree(f);
    g_filling = 0;
}
static const char *disk_new(vm_t *V, int k, uint32_t mib) {
    if (g_filling) return "another disk is being made: wait for it (vm list)";
    // v5.7: an exFAT C: holds bigger files than FAT32's 4 GiB
    if (mib < 16 || mib > vm_disk_max()) return vol_c_fs() == FS_EXFAT ? "a disk is 16 to 65536 MiB" : "a disk is 16 to 4095 MiB (a FAT32 C: keeps files under 4 GiB; Storage Manager can convert it to exFAT)";
    if (((uint64_t)mib << 20) + (256ull << 20) > vfs_free_bytes()) return "not enough free space on C: (it keeps 256 MiB free)";
    fill_t *f = (fill_t *)kzalloc(sizeof(fill_t));
    if (!f) return "not enough memory in the kernel";
    f->V = V; f->k = k; f->bytes = (uint64_t)mib << 20;
    char fn[16];
    ksnprintf(fn, sizeof(fn), "disk%d.img", k + 1);
    vm_dir(V->name, fn, f->path, sizeof(f->path));
    g_filling = 1; g_fill_done = 0; g_fill_total = f->bytes;
    set_str(g_fill_vm, sizeof(g_fill_vm), V->name);
    if (!task_spawn_kernel("vm-disk", fill_task, f)) { g_filling = 0; kfree(f); return "cannot start the task"; }
    return 0;
}

// ---------------------------------------------------------------- SVM here?
static int svm_check(char *why, int cap) {
    uint32_t a, bx, cx, d;
    __asm__ __volatile__("cpuid" : "=a"(a), "=b"(bx), "=c"(cx), "=d"(d) : "a"(0x80000000u), "c"(0));
    uint32_t maxext = a;
    __asm__ __volatile__("cpuid" : "=a"(a), "=b"(bx), "=c"(cx), "=d"(d) : "a"(0x80000001u), "c"(0));
    if (maxext < 0x8000000Au || !(cx & (1u << 2))) {
        // v5.7: Intel VT-x with EPT does it too (srv_vmx.c)
        int x = vmx_check(why, cap);
        if (x > 0) { g_vmx = 1; return 1; }
        if (x == 0) ksnprintf(why, cap, "the processor has neither AMD-V (SVM) nor Intel VT-x (VMX): in Proxmox, set the CPU type to host and turn nested virtualization on");
        return 0;
    }
    __asm__ __volatile__("cpuid" : "=a"(a), "=b"(bx), "=c"(cx), "=d"(d) : "a"(0x8000000Au), "c"(0));
    if (!(d & 1)) { ksnprintf(why, cap, "the processor has AMD-V but no nested paging (NPT): in Proxmox, set the CPU type to host"); return 0; }
    if (rdmsr(MSR_VM_CR) & (1u << 4)) { ksnprintf(why, cap, "AMD-V is turned off in the firmware (VM_CR.SVMDIS)"); return 0; }
    ksnprintf(why, cap, "AMD-V with nested paging");
    return 1;
}
static int svm_ok(void) {
    if (g_svm < 0) g_svm = svm_check(g_svm_why, sizeof(g_svm_why));
    return g_svm;
}
// a reserved core no VM uses, -1 if none
static int free_core(void) {
    for (int c = smp_cores() - 1; c > 0; c--) {
        if (cpu_mode(c) != 2) continue;
        int used = 0;
        for (int i = 0; i < VM_MAX; i++) if (g_vm[i] && (g_vm[i]->running || g_vm[i]->starting) && g_vm[i]->core == c) used = 1;
        if (!used) return c;
    }
    return -1;
}
static int reserved_cores(void) { int n = 0; for (int c = 1; c < smp_cores(); c++) n += cpu_mode(c) == 2; return n; }

// VMRUN for the probe: interrupts stay off (no sti), the guest touches
// none of the state VMLOAD/VMSAVE switch
static void probe_run(uint64_t vmcb) {
    __asm__ __volatile__(
        "push %%rbx; push %%rbp; push %%r12; push %%r13; push %%r14; push %%r15\n\t"
        "clgi\n\t"
        "vmrun %%rax\n\t"
        "stgi\n\t"
        "pop %%r15; pop %%r14; pop %%r13; pop %%r12; pop %%rbp; pop %%rbx"
        : "+a"(vmcb) : : "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "memory", "cc");
}

// the first VMRUN: a tiny guest adds 1 to 0x1234, calls the hypervisor
// (VMMCALL, the result in RAX) and halts, all with interrupts off here
static void probe(cmd_ctx_t *c) {
    char b[200];
    int ok = svm_ok();
    ksnprintf(b, sizeof(b), "svm=%s", ok ? "yes" : "no"); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "svm_text=%s", g_svm_why); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "reserved_cores=%d", reserved_cores()); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "free_core=%d", free_core()); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "free_mib=%lu", (unsigned long)(mem_available_frames() / 256)); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "hv=%s", !ok ? "none" : g_vmx ? "VT-x" : "AMD-V"); cmd_out(c, b);
    if (!ok) { cmd_out(c, "probe=failed"); return; }
    if (g_vmx) { vmx_probe(c, 0); return; }            // v5.7: Intel VT-x (srv_vmx.c)
    vm_t *V = (vm_t *)kzalloc(sizeof(vm_t));
    uint64_t guest = pmm_alloc_contig(8), pt = pmm_alloc_frame();
    const char *err = V && guest && pt ? 0 : "not enough memory";
    if (!err) {
        V->vmcb = pmm_alloc_frame(); V->hostarea = pmm_alloc_frame(); V->hsave = pmm_alloc_frame();
        V->iopm = pmm_alloc_contig(3); V->msrpm = pmm_alloc_contig(2);
        for (int i = 0; i < 3; i++) V->npt[i] = pmm_alloc_frame();
        if (!V->vmcb || !V->hostarea || !V->hsave || !V->iopm || !V->msrpm || !V->npt[0] || !V->npt[1] || !V->npt[2]) err = "not enough memory";
    }
    uint64_t codes[4] = { 0 }, rax[4] = { 0 };
    int n = 0;
    if (!err) {
        memset((void *)(uintptr_t)V->iopm, 0, 3 * PAGE_SIZE);
        memset((void *)(uintptr_t)V->msrpm, 0, 2 * PAGE_SIZE);
        memset((void *)(uintptr_t)guest, 0, 8 * PAGE_SIZE);
        uint64_t *P4 = (uint64_t *)(uintptr_t)V->npt[0], *P3 = (uint64_t *)(uintptr_t)V->npt[1];
        uint64_t *P2 = (uint64_t *)(uintptr_t)V->npt[2], *P1 = (uint64_t *)(uintptr_t)pt;
        P4[0] = V->npt[1] | 7; P3[0] = V->npt[2] | 7; P2[0] = pt | 7;
        for (int i = 0; i < 8; i++) P1[i] = (guest + (uint64_t)i * PAGE_SIZE) | 7;
        static const uint8_t code[] = { 0xB8, 0x34, 0x12, 0x00, 0x00, 0x05, 0x01, 0x00, 0x00, 0x00, 0x0F, 0x01, 0xD9, 0xF4, 0xEB, 0xFE };
        uint8_t *g = (uint8_t *)(uintptr_t)guest;
        memcpy(g + 0x1000, code, sizeof(code));
        uint64_t *g4 = (uint64_t *)(g + 0x2000), *g3 = (uint64_t *)(g + 0x3000), *g2 = (uint64_t *)(g + 0x4000);
        g4[0] = 0x3000 | 3; g3[0] = 0x4000 | 3; g2[0] = 0x83;
        uint8_t *v = VC(V);
        memset(v, 0, PAGE_SIZE);
        w32(V, C_MISC1, (1u << 0) | (1u << 24) | (1u << 31));
        w32(V, C_MISC2, (1u << 0) | (1u << 1));
        w64(V, C_IOPM, V->iopm); w64(V, C_MSRPM, V->msrpm);
        w32(V, C_ASID, 1); v[C_TLBCTL] = 1;
        w64(V, C_INTCTL, 1ull << 24);
        w64(V, C_NPEN, 1); w64(V, C_NCR3, V->npt[0]);
        seg(V, S_CS, 0x08, 0x029B, 0xFFFFFFFF, 0);
        seg(V, S_DS, 0x10, 0x0093, 0xFFFFFFFF, 0); seg(V, S_ES, 0x10, 0x0093, 0xFFFFFFFF, 0);
        seg(V, S_SS, 0x10, 0x0093, 0xFFFFFFFF, 0); seg(V, S_FS, 0x10, 0x0093, 0xFFFFFFFF, 0); seg(V, S_GS, 0x10, 0x0093, 0xFFFFFFFF, 0);
        seg(V, S_LDTR, 0, 0x0082, 0, 0); seg(V, S_TR, 0, 0x008B, 0x67, 0);
        w64(V, S_EFER, EFER_SVME | (1ull << 8) | (1ull << 10));
        w64(V, S_CR0, 0x80000031ull); w64(V, S_CR3, 0x2000); w64(V, S_CR4, 0x20);
        w64(V, S_DR6, 0xFFFF0FF0); w64(V, S_DR7, 0x400); w64(V, S_RFLAGS, 2);
        w64(V, S_RIP, 0x1000); w64(V, S_RSP, 0x7FF0);
        w64(V, S_GPAT, 0x0007040600070406ull);
        uint64_t fl = irq_save_cli();
        uint64_t efer = rdmsr(MSR_EFER);
        wrmsr(MSR_EFER, efer | EFER_SVME);
        wrmsr(MSR_VM_HSAVE, V->hsave);
        for (; n < 4; n++) {
            probe_run(V->vmcb);
            codes[n] = r64(V, C_EXITCODE); rax[n] = r64(V, S_RAX);
            v[C_TLBCTL] = 0;
            if (codes[n] == 0x81) { w64(V, S_RIP, r64(V, S_RIP) + 3); continue; }
            break;
        }
        wrmsr(MSR_VM_HSAVE, 0);
        wrmsr(MSR_EFER, efer);
        irq_restore(fl);
    }
    int passed = !err && n >= 1 && codes[0] == 0x81 && (rax[0] & 0xFFFF) == 0x1235 && n < 4 && codes[n] == 0x78;
    ksnprintf(b, sizeof(b), "probe=%s", passed ? "passed" : "failed"); cmd_out(c, b);
    ksnprintf(b, sizeof(b), passed ? "probe_text=a test guest ran, called the hypervisor with the right answer and stopped"
                                   : "probe_text=%s (first exit 0x%lx, AX 0x%lx)",
              err ? err : "the test guest did not run as it should", (unsigned long)codes[0], (unsigned long)(rax[0] & 0xFFFF));
    cmd_out(c, b);
    kprintf("[vm] probe %s\n", passed ? "passed" : "FAILED");
    if (V) {
        uint64_t one[] = { V->vmcb, V->hostarea, V->hsave, V->npt[0], V->npt[1], V->npt[2] };
        for (unsigned i = 0; i < 6; i++) if (one[i]) pmm_free_frame(one[i]);
        if (V->iopm) pmm_free_contig(V->iopm, 3);
        if (V->msrpm) pmm_free_contig(V->msrpm, 2);
        kfree(V);
    }
    if (guest) pmm_free_contig(guest, 8);
    if (pt) pmm_free_frame(pt);
}

// ---------------------------------------------------------------- Container Manager
// One VM called "containers": Alpine 3.24.2's netboot kernel and initramfs
// (the web admin downloads them into its folder with `fetch`, over plain
// HTTP: they are used only when their SHA-256 is the one pinned here),
// Container Manager's settings appended as a second initrd (srv_ct_ovl.h,
// made by tools/mk_ct_ovl.py), a data disk for Docker, the bridged network.
// The guest fetches its kernel modules (modloop) and packages from the
// Alpine mirror itself. The web admin talks to Docker through the agent on
// the VM's COM2 (vm agent / vm agenttype).
#include "srv_ct_ovl.h"
#define CT_NAME "containers"
#define CT_URL  "http://dl-cdn.alpinelinux.org/alpine/v3.24/releases/x86_64/netboot-3.24.2/"
#define CT_CMDLINE "console=ttyS0 ip=dhcp alpine_repo=http://dl-cdn.alpinelinux.org/alpine/v3.24/main " \
                   "modloop=" CT_URL "modloop-virt apkovl=/smolos/containers.apkovl.tar.gz"
static const struct { const char *key, *file, *sha; uint64_t size; } g_ct_files[2] = {
    { "kernel", "vmlinuz-virt", "40f620bc8c93d952e57dd8dfc0f94fca1759d192a4fc4a260705d50ca378559c", 12608512 },
    { "initrd", "initramfs-virt", "c990c63e4602aa84b92d7df54fd180cb0e56590d61b71221ba6d60e913d26357", 9654237 },
};
static uint64_t num(const char *s);
static int ct_poweroff(vm_t *V);
static const char *ct_pin(const char *path) {
    if (!own_file(CT_NAME, path)) return 0;
    const char *f = path + strlen(VM_DIR "/" CT_NAME "/");
    for (int i = 0; i < 2; i++) {
        const char *q = g_ct_files[i].file;
        int k = 0;
        while (q[k] && (f[k] | (f[k] >= 'A' && f[k] <= 'Z' ? 32 : 0)) == q[k]) k++;
        if (!q[k] && !f[k]) return g_ct_files[i].sha;
    }
    return 0;
}

// a file's SHA-256 in hex; 0, or -1 when it cannot be read
static int file_sha256(const char *path, char hex[65]) {
    uint8_t *b = (uint8_t *)kmalloc(65536 + 256), d[32];
    if (!b) return -1;
    int h = vfs_open(path, VFS_O_RDONLY), r = h < 0 ? -1 : 0;
    if (h >= 0) {
        void *ctx = b + 65536;
        ksha256_init(ctx);
        int64_t n;
        while ((n = vfs_read(h, b, 65536)) > 0) ksha256_add(ctx, b, (size_t)n);
        if (n < 0) r = -1;
        ksha256_end(ctx, d);
        vfs_close(h);
        for (int i = 0; i < 32; i++) ksnprintf(hex + 2 * i, 3, "%02x", d[i]);
    }
    kfree(b);
    return r;
}

static void containers(cmd_ctx_t *c, int argc, char **argv) {
    char b[300], p[VFS_PATH_MAX], dir[VFS_PATH_MAX];
    const char *sub = argc > 2 ? argv[2] : "check";
    vm_dir(CT_NAME, 0, dir, sizeof(dir));
    uint32_t old = cred_enter_system();
    vfs_mkdir_p(dir);                                    // (fetch writes into it)
    cred_leave(old);
    int good = 0;
    // (the web admin asks every few seconds: a file is hashed again only
    // when its time changed; one of another size is not hashed at all, it
    // could be anything up to 4 GiB and this runs under the shell's lock)
    static struct { uint32_t mtime; int ok; } seen[2];
    for (int i = 0; i < 2; i++) {
        char hex[65];
        vfs_stat_t fst;
        vm_dir(CT_NAME, g_ct_files[i].file, p, sizeof(p));
        old = cred_enter_system();
        int r = vfs_stat(p, &fst);                      // -> <0 missing, 0 bad, 1 ok
        if (r < 0 || fst.size != g_ct_files[i].size) seen[i].ok = 0;
        else if (seen[i].ok && seen[i].mtime == fst.mtime) r = 1;   // known good
        else {
            r = file_sha256(p, hex);
            seen[i].ok = r == 0 && !strcmp(hex, g_ct_files[i].sha);
            seen[i].mtime = fst.mtime;
            if (seen[i].ok) r = 1;
        }
        cred_leave(old);
        const char *st = r < 0 ? "missing" : r == 1 ? "ok" : "bad";
        good += st[0] == 'o';
        ksnprintf(b, sizeof(b), "%s=%s", g_ct_files[i].key, st); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "%s_url=" CT_URL "%s", g_ct_files[i].key, g_ct_files[i].file); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "%s_path=C:\\system\\vms\\" CT_NAME "\\%s", g_ct_files[i].key, g_ct_files[i].file); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "%s_size=%lu", g_ct_files[i].key, (unsigned long)g_ct_files[i].size); cmd_out(c, b);
    }
    vm_t *V = find(CT_NAME);
    ksnprintf(b, sizeof(b), "vm=%s", V ? "yes" : "no"); cmd_out(c, b);
    if (!strcmp(sub, "check")) return;
    if (strcmp(sub, "create")) { cmd_out(c, "usage: vm containers [check] | vm containers create [mem=MiB] [disk=MiB]"); return; }
    if (good < 2) { cmd_out(c, "cannot create it: the Alpine files are missing or not the pinned ones (download them first)"); return; }
    if (V) { cmd_out(c, "a virtual machine called containers exists already"); return; }
    uint32_t mem = 1024, disk = 4000;
    for (int i = 3; i < argc; i++) {
        if (!strncmp(argv[i], "mem=", 4)) mem = (uint32_t)num(argv[i] + 4) & ~1u;
        else if (!strncmp(argv[i], "disk=", 5)) disk = (uint32_t)num(argv[i] + 5);
    }
    if (mem < 512 || mem > VM_MEM_MAX) { ksnprintf(b, sizeof(b), "mem: 512 to %d MiB (Docker needs room)", VM_MEM_MAX); cmd_out(c, b); return; }
    if (disk < 1024 || disk > vm_disk_max()) { cmd_out(c, vol_c_fs() == FS_EXFAT ? "disk: 1024 to 65536 MiB" : "disk: 1024 to 4095 MiB (a FAT32 C: keeps files under 4 GiB)"); return; }
    // without its data disk Docker would keep everything in memory, lost at
    // every stop: nothing is made unless the disk can be made too
    if (g_filling) { ksnprintf(b, sizeof(b), "cannot create it now: the disk of '%s' is being made (vm list); try again when that is done", g_fill_vm); cmd_out(c, b); return; }
    if (((uint64_t)disk << 20) + (256ull << 20) > vfs_free_bytes()) { cmd_out(c, "cannot create it: not enough free space on C: for its data disk (C: keeps 256 MiB free)"); return; }
    vm_dir(CT_NAME, "smolos-ovl.cpio", p, sizeof(p));
    old = cred_enter_system();
    int r = vfs_write_file(p, g_ct_ovl, sizeof(g_ct_ovl));
    cred_leave(old);
    if (r < 0) { cmd_out(c, "cannot write its settings file on C:"); return; }
    V = slot_new(CT_NAME);
    if (!V) { ksnprintf(b, sizeof(b), "at most %d virtual machines", VM_MAX); cmd_out(c, b); return; }
    cfg_defaults(&V->cfg);
    new_mac(V);
    V->cfg.mem = mem;
    vm_dir(CT_NAME, "vmlinuz-virt", V->cfg.kernel, sizeof(V->cfg.kernel));
    vm_dir(CT_NAME, "initramfs-virt", V->cfg.initrd, sizeof(V->cfg.initrd));
    set_str(V->cfg.initrd2, sizeof(V->cfg.initrd2), p);
    set_str(V->cfg.cmdline, sizeof(V->cfg.cmdline), CT_CMDLINE);
    V->cfg.net = 1;
    V->cfg.autostart = 1;
    if (cfg_save(V) < 0) { cmd_out(c, "cannot write its folder on C:"); slot_free(V); return; }
    const char *e = disk_new(V, 0, disk);
    if (e) {                                             // (the Alpine files in its folder stay)
        vm_dir(CT_NAME, "vm.cfg", p, sizeof(p));
        old = cred_enter_system(); vfs_unlink(p); cred_leave(old);
        slot_free(V);
        ksnprintf(b, sizeof(b), "cannot create it: its data disk: %s", e); cmd_out(c, b);
        return;
    }
    char w[USER_NAME_MAX + 16];
    kprintf("[vm] %s made Container Manager's VM 'containers' (%u MiB, a %u MiB data disk)\n", who(w, sizeof(w)), mem, disk);
    ksnprintf(b, sizeof(b), "created 'containers' (%u MiB); making its data disk (%u MiB) in the background", mem, disk);
    cmd_out(c, b);
}

// ---------------------------------------------------------------- the command
static const char *state_of(const vm_t *V) {
    if (g_filling && !strcmp(g_fill_vm, V->name)) return "making-disk";
    return V->running ? "running" : V->starting ? "starting" : "stopped";
}
static uint64_t uptime_s(const vm_t *V) {
    return V->running && V->tsc_hz && V->t_start ? (rdtsc() - V->t_start) / V->tsc_hz : 0;
}
// a line whole: cmd_out cuts at 255 characters (a long command line came
// back in two pieces); no value holds a line break (text_ok)
static void out_whole(cmd_ctx_t *c, const char *s) { if (c->line) c->line(c, s); }
static void show(cmd_ctx_t *c, const vm_t *V, const char *pre) {
    char b[VM_CMDLINE + 64], d[VFS_PATH_MAX];
    const vm_cfg_t *f = &V->cfg;
#define KV(fmt, ...) do { ksnprintf(b, sizeof(b), "%s" fmt, pre, __VA_ARGS__); out_whole(c, b); } while (0)
    KV("name=%s", V->name);
    KV("state=%s", state_of(V));
    KV("mem=%u", f->mem);
    KV("core=%d", V->running || V->starting ? V->core : -1);
    KV("uptime=%lu", (unsigned long)uptime_s(V));
    vfs_display(f->kernel, d, sizeof(d)); KV("kernel=%s", f->kernel[0] ? d : "");
    vfs_display(f->initrd, d, sizeof(d)); KV("initrd=%s", f->initrd[0] ? d : "");
    vfs_display(f->initrd2, d, sizeof(d)); KV("initrd2=%s", f->initrd2[0] ? d : "");
    KV("cmdline=%s", f->cmdline);
    for (int k = 0; k < VM_DISKS; k++) {
        vfs_stat_t st;
        uint32_t old = cred_enter_system();
        int ok = f->disk[k][0] && vfs_stat(f->disk[k], &st) == 0;
        cred_leave(old);
        vfs_display(f->disk[k], d, sizeof(d));
        KV("disk%d=%s", k + 1, f->disk[k][0] ? d : "");
        KV("disk%d_mib=%lu", k + 1, ok ? (unsigned long)(st.size >> 20) : 0ul);
        KV("disk%d_ro=%d", k + 1, f->disk[k][0] ? disk_ro(V->name, f, k) : 0);
    }
    KV("net=%d", f->net);
    KV("mac=%02x:%02x:%02x:%02x:%02x:%02x", V->mac[0], V->mac[1], V->mac[2], V->mac[3], V->mac[4], V->mac[5]);
    KV("autostart=%d", f->autostart);
    KV("why=%s", V->why);
    if (g_filling && !strcmp(g_fill_vm, V->name))
        KV("disk_made_pct=%lu", (unsigned long)(g_fill_total ? g_fill_done * 100 / g_fill_total : 0));
#undef KV
}

// console / agent output from byte `pos` on, at most 16 KiB: "pos=N" (where
// to go on from), "start=N" (the VM's starts: the agent's channel is new at
// each), "lost=N" (bytes after pos the 64 KiB kept no longer hold) and the
// text in "text=..." lines of at most 240 characters (a shell's line is 255
// at most: the reader joins them), with \n for a new line, \\ for \. Left
// out, as the text reaches terminals (vm console over SSH, the serial
// console): escape sequences, control characters, UTF-8's C1 ones (its CSI
// works a terminal like ESC [), bytes that are not UTF-8. A character or an
// escape sequence the guest has not finished is read again next time.
static void read_out(cmd_ctx_t *c, const vm_t *V, vm_uart_t *u, uint64_t pos) {
    uint64_t n = __atomic_load_n(&u->out_n, __ATOMIC_ACQUIRE), lost = 0;
    uint64_t from = pos > n ? 0 : pos;                  // (past its end: it began again at a start)
    if (n - from > VM_CON) { if (pos <= n) lost = n - VM_CON - from; from = n - VM_CON; }
    if (n - from > 16384) n = from + 16384;
    char *t = (char *)kmalloc(2 * 16384 + 8);
    if (!t) return;
    int o = 0, esc = 0, need = 0, len = 0;
    uint32_t cp = 0;
    uint64_t at = from;                                 // where the character or sequence being read began
    for (uint64_t i = from; i < n; i++) {
        unsigned char ch = (unsigned char)u->out[i % VM_CON];
        if (esc == 1) { esc = ch == '[' ? 2 : 0; continue; }       // ESC x
        if (esc == 2) { if (ch >= 0x40 && ch <= 0x7E) esc = 0; continue; }   // ESC [ ... final
        if (need) {                                     // the next byte of a UTF-8 character
            if ((ch & 0xC0) == 0x80) {
                cp = cp << 6 | (ch & 0x3F);
                if (--need) continue;
                // whole: kept unless overlong, C1 (U+0080-U+009F), a surrogate or past U+10FFFF
                if (cp >= (len == 2 ? 0xA0u : len == 3 ? 0x800u : 0x10000u) && cp <= 0x10FFFF && (cp < 0xD800 || cp > 0xDFFF))
                    for (uint64_t j = at; j <= i; j++) t[o++] = u->out[j % VM_CON];
                continue;
            }
            need = 0;                                   // (cut short: dropped; this byte counts on its own)
        }
        at = i;
        if (ch == 0x1B) esc = 1;
        else if (ch >= 0xC2 && ch <= 0xF4) { len = ch >= 0xF0 ? 4 : ch >= 0xE0 ? 3 : 2; need = len - 1; cp = ch & (0x7Fu >> len); }
        else if (ch == '\n') { t[o++] = '\\'; t[o++] = 'n'; }
        else if (ch == '\\') { t[o++] = '\\'; t[o++] = '\\'; }
        else if (ch == '\t') t[o++] = ' ';
        else if (ch >= 0x20 && ch < 0x7F) t[o++] = (char)ch;
    }
    if ((need || esc) && n - at < 64) n = at;          // unfinished: from its start again next time
    char b[48];
    ksnprintf(b, sizeof(b), "pos=%lu", (unsigned long)n); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "start=%u", V->starts); cmd_out(c, b);
    if (lost) { ksnprintf(b, sizeof(b), "lost=%lu", (unsigned long)lost); cmd_out(c, b); }
    char line[248];
    for (int k = 0; k < o; k += 240) {
        int m = o - k < 240 ? o - k : 240;
        memcpy(line, "text=", 5);
        memcpy(line + 5, t + k, (size_t)m);
        line[5 + m] = 0;
        cmd_out(c, line);
    }
    kfree(t);
}
// a byte for the guest to read: 0, or -1 when VM_IN bytes wait already
static int in_put(vm_uart_t *u, char ch) {
    if (u->in_w - __atomic_load_n(&u->in_r, __ATOMIC_ACQUIRE) >= VM_IN) return -1;
    u->in[u->in_w % VM_IN] = ch;
    __atomic_add_fetch(&u->in_w, 1, __ATOMIC_RELEASE);
    return 0;
}
// an argument of the agent's protocol (base64; "-" is empty) as text for
// the log: printable ASCII, anything else as ?
static void b64_text(const char *s, char *out, int cap) {
    static const char al[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    uint32_t acc = 0;
    int bits = 0, o = 0;
    for (const char *q; *s && (q = strchr(al, *s)) && o < cap - 1; s++) {
        acc = acc << 6 | (uint32_t)(q - al);
        if ((bits += 6) >= 8) { uint8_t ch = (uint8_t)(acc >> (bits -= 8)); out[o++] = ch >= 0x20 && ch < 0x7F ? (char)ch : '?'; }
    }
    out[o] = 0;
}
// Container Manager's requests, as they are typed for its agent: who asked
// for what in the log (the container's name, the image, the port; never
// the variable, it may hold a password). Reading needs no line there.
static void ag_note(vm_t *V, char ch) {
    if (ch != '\n') { if (V->ag_n < (int)sizeof(V->ag_line) - 1) V->ag_line[V->ag_n++] = ch; return; }
    V->ag_line[V->ag_n] = 0;
    V->ag_n = 0;
    char *tok[5] = { 0 }, a[3][64], w[USER_NAME_MAX + 16];
    int nt = 0;
    for (char *s = V->ag_line; *s && nt < 5; ) {
        while (*s == ' ') s++;
        if (!*s) break;
        tok[nt++] = s;
        while (*s && *s != ' ') s++;
        if (*s) *s++ = 0;
    }
    static const char *const act[] = { "pull", "run", "start", "stop", "restart", "rm", "rmi" };
    int k = -1;
    for (int i = 0; nt >= 3 && i < 7; i++) if (!strcmp(tok[1], act[i])) k = i;
    if (k < 0) return;
    for (int i = 0; i < 3; i++) b64_text(tok[2 + i] ? tok[2 + i] : "", a[i], sizeof(a[i]));
    if (k == 1) kprintf("[vm] %s asked Container Manager: run '%s' from %s%s%s\n", who(w, sizeof(w)), a[0], a[1], a[2][0] ? ", port " : "", a[2]);
    else kprintf("[vm] %s asked Container Manager: %s %s\n", who(w, sizeof(w)), act[k], a[0]);
}
// typed for the guest on its COM1 (ch 0) or COM2 (1): 0, or -1 (no room)
static int typed(vm_t *V, int ch, char x) {
    if (in_put(&V->uart[ch], x) < 0) return -1;
    if (ch == 1 && !strcmp(V->name, CT_NAME)) ag_note(V, x);
    return 0;
}
static void type_in(vm_t *V, int ch, int argc, char **argv, int from) {
    int ctl = argc == from + 1 && argv[from][0] == '^' && argv[from][1] >= '@' && argv[from][1] <= '_' && !argv[from][2];
    if (ctl) typed(V, ch, (char)(argv[from][1] - '@'));  // ^C, ^D, ...: that control character alone
    else {
        for (int i = from; i < argc; i++) {
            for (const char *q = argv[i]; *q; q++) typed(V, ch, *q);
            if (i + 1 < argc) typed(V, ch, ' ');
        }
        typed(V, ch, '\n');
    }
    if (V->running) smp_kick(V->core);
}
static uint64_t num(const char *s) { uint64_t n = 0; while (*s >= '0' && *s <= '9') n = n * 10 + (uint64_t)(*s++ - '0'); return n; }

// "key=value" of vm create / vm set: 0, or what is wrong
static const char *apply(cmd_ctx_t *c, vm_t *V, const char *arg, uint32_t *disk_mib) {
    static char e[120];
    const char *eq = strchr(arg, '=');
    if (!eq || eq == arg || eq - arg > 12) return "use key=value";
    char k[16];
    memcpy(k, arg, (size_t)(eq - arg)); k[eq - arg] = 0;
    const char *v = eq + 1;
    if (!text_ok(v)) { ksnprintf(e, sizeof(e), "%s: no control characters (a line break, a tab...)", k); return e; }
    if (!strcmp(k, "mem")) {
        uint64_t m = num(v);
        if (m < VM_MEM_MIN || m > VM_MEM_MAX || !*v) { ksnprintf(e, sizeof(e), "mem: %d to %d MiB", VM_MEM_MIN, VM_MEM_MAX); return e; }
        V->cfg.mem = (uint32_t)m & ~1u;
    } else if (!strcmp(k, "disk") && disk_mib) {
        *disk_mib = (uint32_t)num(v);
    } else if (!strcmp(k, "kernel") || !strcmp(k, "initrd") || !strcmp(k, "initrd2") ||
               (!strncmp(k, "disk", 4) && k[4] >= '1' && k[4] <= '0' + VM_DISKS && !k[5])) {
        char p[VFS_PATH_MAX], val[VFS_PATH_MAX + 4];
        int d = k[0] == 'd', opt = 0;
        if (strlen(v) >= sizeof(val)) return "that is not a path";
        if (d) opt = disk_split(v, val, sizeof(val));    // diskN=PATH,ro / PATH,rw
        else set_str(val, sizeof(val), v);
        if (!val[0]) p[0] = 0;
        else {
            vfs_stat_t st;
            if (vfs_normalize(c->cwd, val, p, sizeof(p)) < 0) return "that is not a path";
            uint32_t old = cred_enter_system();
            int r = vfs_stat(p, &st);
            cred_leave(old);
            if (r < 0 || st.is_dir) { ksnprintf(e, sizeof(e), "%s: no such file", k); return e; }
            int w = d && (opt == DISK_RW || (!opt && own_file(V->name, p)));
            if (!vm_path_ok(p, w)) { ksnprintf(e, sizeof(e), "%s: an Administrator may not %s that file", k, w ? "read and write" : "read"); return e; }
        }
        if (d) { set_str(V->cfg.disk[k[4] - '1'], VFS_PATH_MAX, p); V->cfg.disk_opt[k[4] - '1'] = p[0] ? (uint8_t)opt : 0; }
        else cfg_line(&V->cfg, k, p);
    } else if (!strcmp(k, "cmdline")) {
        if (strlen(v) >= VM_CMDLINE) return "cmdline: too long";
        set_str(V->cfg.cmdline, sizeof(V->cfg.cmdline), v);
    } else if (!strcmp(k, "net") || !strcmp(k, "autostart")) {
        int on = !strcmp(v, "on") || !strcmp(v, "1") || !strcmp(v, "yes");
        if (!on && strcmp(v, "off") && strcmp(v, "0") && strcmp(v, "no")) { ksnprintf(e, sizeof(e), "%s: on or off", k); return e; }
        if (k[0] == 'n') V->cfg.net = on; else V->cfg.autostart = on;
    } else { ksnprintf(e, sizeof(e), "unknown setting '%s'", k); return e; }
    return 0;
}

static int start(cmd_ctx_t *c, vm_t *V) {
    char b[160];
    if (V->running || V->starting) { cmd_out(c, "it runs already"); return -1; }
    if (g_filling && !strcmp(g_fill_vm, V->name)) { cmd_out(c, "its disk is still being made: wait (vm list)"); return -1; }
    if (!svm_ok()) { ksnprintf(b, sizeof(b), "virtual machines cannot run here: %s", g_svm_why); cmd_out(c, b); return -1; }
    int core = free_core();
    if (core < 0) {
        cmd_out(c, reserved_cores() ? "every core kept free for virtual machines runs one already: stop one first"
                                    : "no core is kept free for virtual machines: Control Panel > Hardware & Power > Processor (cpu set reserve=1), then restart");
        return -1;
    }
    if (!V->tiny && !V->cfg.kernel[0]) { cmd_out(c, "no kernel set: vm set NAME kernel=PATH [initrd=PATH] [cmdline=...]"); return -1; }
    V->stop = 0; V->why[0] = 0; V->core = core;
    V->exits = V->n_io = V->n_msr = V->n_cpuid = V->n_hlt = V->n_intr = V->n_vintr = V->n_cr0 = V->n_inj = V->n_gp = V->n_pit = V->n_waits = V->n_npf = 0;
    V->n_blk = V->n_blk_err = V->n_txf = V->n_rxf = V->n_rxdrop = V->n_txdrop = 0;
    V->n_unk = V->n_unkmsr = V->n_mmio = 0;
    V->t_start = 0;
    for (int i = 0; i < 2; i++) { V->uart[i].in_r = V->uart[i].in_w = 0; }
    V->ag_n = 0;
    vm_uart_put(&V->uart[0], '\n');                      // (a fresh line in the console for the new start)
    V->uart[1].out_n = 0;                                // the agent's channel starts empty (no answer of a start before)
    V->starts++;                                         // (so its readers know: `start=` of vm agent)
    V->starting = 1;
    char tn[TASK_NAME_MAX];
    ksnprintf(tn, sizeof(tn), "vm-%s", V->name);
    V->task = task_spawn_kernel(tn, vm_task, V);
    if (!V->task) { V->starting = 0; cmd_out(c, "cannot start its task"); return -1; }
    ksnprintf(b, sizeof(b), "starting '%s' on core %d", V->name, core);
    cmd_out(c, b);
    return 0;
}

// the VM's folder and the files in it (its disks, vm.cfg, what was put there)
static void remove_files(const vm_t *V) {
    char dir[VFS_PATH_MAX], p[VFS_PATH_MAX + 80];
    vm_dir(V->name, 0, dir, sizeof(dir));
    vfs_dirent_t *de = (vfs_dirent_t *)kmalloc(sizeof(vfs_dirent_t));
    char (*nm)[64] = (char (*)[64])kmalloc(32 * 64);
    int n = 0;
    uint32_t old = cred_enter_system();
    for (uint32_t i = 0; de && nm && n < 32 && vfs_readdir(dir, i, de) == 0; i++)
        if (!de->is_dir && strlen(de->name) < 64) strcpy(nm[n++], de->name);
    for (int i = 0; i < n; i++) { ksnprintf(p, sizeof(p), "%s/%s", dir, nm[i]); vfs_unlink(p); }
    vfs_rmdir(dir);
    cred_leave(old);
    kfree(de);
    kfree(nm);
}

void vm_cmd(cmd_ctx_t *c, int argc, char **argv) {
    char b[200], w[USER_NAME_MAX + 16];                  // (w: who, for the log lines of the changes)
    if (!users_caller_is_admin()) { cmd_out(c, DENIED); return; }
    const char *sub = argc > 1 ? argv[1] : "list";
    if (!strcmp(sub, "probe")) { probe(c); return; }
    if (!strcmp(sub, "list")) {
        int n = 0;
        for (int i = 0; i < VM_MAX; i++) if (g_vm[i]) {
            ksnprintf(b, sizeof(b), "vm%d_", n++);
            show(c, g_vm[i], b);
        }
        ksnprintf(b, sizeof(b), "vms=%d", n); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "max=%d", VM_MAX); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "svm=%s", svm_ok() ? "yes" : "no"); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "svm_text=%s", g_svm_why); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "hv=%s", !svm_ok() ? "none" : g_vmx ? "VT-x" : "AMD-V"); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "reserved_cores=%d", reserved_cores()); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "free_core=%d", free_core()); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "free_mib=%lu", (unsigned long)(mem_available_frames() / 256)); cmd_out(c, b);
        return;
    }
    if (!strcmp(sub, "containers")) { containers(c, argc, argv); return; }
    if (!strcmp(sub, "create")) {
        if (argc > 2 && (!strcmp(argv[2], "tiny") || !strcmp(argv[2], CT_NAME))) {
            cmd_out(c, "that name is VM Station's own (the test guest, Container Manager)");
            return;
        }
        if (argc < 3 || !name_ok(argv[2])) {
            cmd_out(c, "usage: vm create NAME [mem=MiB] [disk=MiB] [net=on|off] [kernel=PATH] [initrd=PATH] [cmdline=TEXT]");
            cmd_out(c, "(NAME: 1 to 24 of a-z 0-9 -)");
            return;
        }
        if (find(argv[2])) { cmd_out(c, "a virtual machine of that name exists"); return; }
        vm_t *V = slot_new(argv[2]);
        if (!V) { ksnprintf(b, sizeof(b), "at most %d virtual machines", VM_MAX); cmd_out(c, b); return; }
        cfg_defaults(&V->cfg);
        new_mac(V);
        uint32_t dmib = 0;
        for (int i = 3; i < argc; i++) {                 // (every setting, before anything is made)
            const char *e = apply(c, V, argv[i], &dmib);
            if (e) { cmd_out(c, e); slot_free(V); return; }
        }
        char dir[VFS_PATH_MAX];
        vm_dir(V->name, 0, dir, sizeof(dir));
        uint32_t old = cred_enter_system();
        int r = vfs_mkdir_p(dir);
        cred_leave(old);
        if (r < 0 || cfg_save(V) < 0) { cmd_out(c, "cannot write its folder on C:"); slot_free(V); return; }
        kprintf("[vm] %s created '%s' (%u MiB)\n", who(w, sizeof(w)), V->name, V->cfg.mem);
        ksnprintf(b, sizeof(b), "created '%s': C:\\system\\vms\\%s\\vm.cfg", V->name, V->name);
        cmd_out(c, b);
        if (dmib) {
            const char *e = disk_new(V, 0, dmib);
            if (e) cmd_out(c, e);
            else { ksnprintf(b, sizeof(b), "making disk 1 (%u MiB) in the background: it starts when that is done", dmib); cmd_out(c, b); }
        }
        return;
    }
    if (!strcmp(sub, "tiny")) {
        int f = 0;
        for (unsigned i = 0; argc > 2 && i < sizeof(g_tinies) / sizeof(g_tinies[0]); i++) if (!strcmp(argv[2], g_tinies[i].name)) f = (int)i + 1;
        if (!f) { cmd_out(c, "usage: vm tiny spin|pgoff|pgoff32|triple|mmio|ifetch|msr|reset|clgi|xsetbv|vmmcall|invd"); return; }
        vm_t *V = find("tiny");
        if (V && (V->running || V->starting)) { cmd_out(c, "the test guest runs already (vm stop tiny)"); return; }
        if (!V && !(V = slot_new("tiny"))) { cmd_out(c, "no free slot"); return; }
        cfg_defaults(&V->cfg);
        V->cfg.mem = 64; V->cfg.net = 0;
        V->tiny = f;
        V->uart[0].out_n = 0;
        start(c, V);
        return;
    }
    if (argc < 3) {
        cmd_out(c, "usage: vm [list] | vm probe | vm create NAME ... | vm show|start|stop|delete|stat NAME");
        cmd_out(c, "       vm set NAME key=value... | vm disk NAME add MiB | vm disk NAME remove 1-3");
        cmd_out(c, "       vm console|agent NAME [POS] | vm send|agentsend NAME TEXT (^C alone: Ctrl+C) | vm tiny TEST");
        return;
    }
    vm_t *V = find(argv[2]);
    if (!V) { ksnprintf(b, sizeof(b), "no virtual machine called '%s' (vm list)", argv[2]); cmd_out(c, b); return; }
    if (!strcmp(sub, "show")) { show(c, V, ""); return; }
    if (!strcmp(sub, "start")) {
        if (start(c, V) == 0 && !V->tiny) kprintf("[vm] %s started '%s'\n", who(w, sizeof(w)), V->name);
        return;
    }
    if (!strcmp(sub, "shutdown")) {                      // Container Manager's VM: a clean power-off by its agent
        if (!V->running) { cmd_out(c, "it is not running"); return; }
        int ok = ct_poweroff(V);
        if (ok) kprintf("[vm] %s asked '%s' to shut down\n", who(w, sizeof(w)), V->name);
        cmd_out(c, ok ? "shutting down: it stops by itself within a minute"
                      : "only Container Manager's VM can be shut down this way: stop it (vm stop NAME) or shut it down from its console");
        return;
    }
    if (!strcmp(sub, "stop")) {
        if (!V->running && !V->starting) { cmd_out(c, "it is not running"); return; }
        if (!V->tiny) kprintf("[vm] %s stopped '%s' (like pulling the plug)\n", who(w, sizeof(w)), V->name);
        vm_stop_why(V, "stopped by an Administrator (like pulling the plug)");
        smp_kick(V->core);
        for (int t = 0; t < 300 && (V->running || V->starting); t++) task_sleep_ms(10);
        cmd_out(c, V->running || V->starting ? "stopping" : "stopped");
        return;
    }
    if (!strcmp(sub, "console") || !strcmp(sub, "agent")) { read_out(c, V, &V->uart[sub[0] == 'a'], argc > 3 ? num(argv[3]) : 0); return; }
    if (!strcmp(sub, "type") || !strcmp(sub, "agenttype")) {       // exact bytes, as hex (the web admin's console)
        if (argc < 4) { cmd_out(c, "usage: vm type NAME HEX"); return; }
        if (!V->running) { cmd_out(c, "it is not running"); return; }
        int n = 0;
        for (const char *x = argv[3]; x[0] && x[1]; x += 2) {
            int hi = hexv(x[0]), lo = hexv(x[1]);
            if (hi < 0 || lo < 0 || typed(V, sub[0] == 'a', (char)(hi * 16 + lo)) < 0) break;
            n++;
        }
        smp_kick(V->core);
        ksnprintf(b, sizeof(b), "typed=%d", n);
        cmd_out(c, b);
        return;
    }
    if (!strcmp(sub, "send") || !strcmp(sub, "agentsend")) {
        if (argc < 4) { cmd_out(c, "usage: vm send NAME TEXT"); return; }
        if (!V->running) { cmd_out(c, "it is not running"); return; }
        type_in(V, sub[0] == 'a', argc, argv, 3);
        cmd_out(c, "sent");
        return;
    }
    if (!strcmp(sub, "stat")) {
        ksnprintf(b, sizeof(b), "%s, %lu s: exits %lu (io %lu msr %lu cpuid %lu hlt %lu waits %lu intr %lu vintr %lu cr0 %lu npf %lu)",
                  state_of(V), (unsigned long)uptime_s(V), (unsigned long)V->exits, (unsigned long)V->n_io, (unsigned long)V->n_msr,
                  (unsigned long)V->n_cpuid, (unsigned long)V->n_hlt, (unsigned long)V->n_waits, (unsigned long)V->n_intr,
                  (unsigned long)V->n_vintr, (unsigned long)V->n_cr0, (unsigned long)V->n_npf);
        cmd_out(c, b);
        ksnprintf(b, sizeof(b), "injected %lu, timer %lu, #GP %lu; disk requests %lu (%lu failed); frames out %lu (%lu dropped), in %lu (%lu dropped)",
                  (unsigned long)V->n_inj, (unsigned long)V->n_pit, (unsigned long)V->n_gp, (unsigned long)V->n_blk, (unsigned long)V->n_blk_err,
                  (unsigned long)V->n_txf, (unsigned long)V->n_txdrop, (unsigned long)V->n_rxf, (unsigned long)V->n_rxdrop);
        cmd_out(c, b);
        // v5.7: where an interrupt waits (the 8259 pair: requested, in service,
        // masked) and COM1 (its interrupt enables, OUT2, its line, bytes to read)
        vm_uart_t *u = &V->uart[0];
        ksnprintf(b, sizeof(b), "8259: irr %02x %02x, isr %02x %02x, imr %02x %02x; COM1: ier %02x mcr %02x line %d, %d bytes to read, %u typed waiting",
                  V->pic[0].irr, V->pic[1].irr, V->pic[0].isr, V->pic[1].isr, V->pic[0].imr, V->pic[1].imr, u->ier, u->mcr, u->line,
                  (u->rxt - u->rxh + 64) % 64, (unsigned)(u->in_w - u->in_r));
        cmd_out(c, b);
        int o = ksnprintf(b, sizeof(b), "ports nobody answers:");
        for (int i = 0; i < V->n_unk && o < 180; i++) o += ksnprintf(b + o, sizeof(b) - o, " %x", V->unk_ports[i]);
        cmd_out(c, b);
        o = ksnprintf(b, sizeof(b), "refused MSRs:");
        for (int i = 0; i < V->n_unkmsr && o < 180; i++) o += ksnprintf(b + o, sizeof(b) - o, " %x", V->unk_msr[i]);
        cmd_out(c, b);
        o = ksnprintf(b, sizeof(b), "memory it does not have, touched:");
        for (int i = 0; i < V->n_mmio && o < 180; i++) o += ksnprintf(b + o, sizeof(b) - o, " %lx", (unsigned long)V->mmio[i]);
        cmd_out(c, b);
        if (V->why[0]) { ksnprintf(b, sizeof(b), "stopped: %s", V->why); cmd_out(c, b); }
        return;
    }
    // what follows changes a stopped VM
    if (V->running || V->starting) { cmd_out(c, "stop it first (vm stop NAME)"); return; }
    if (g_filling && !strcmp(g_fill_vm, V->name)) { cmd_out(c, "its disk is being made: wait until that is done (vm list)"); return; }
    if (!strcmp(sub, "set")) {
        if (V->tiny) { cmd_out(c, "the test guest has no settings"); return; }
        vm_cfg_t keep = V->cfg;
        int o = 0;
        for (int i = 3; i < argc; i++) {
            const char *e = apply(c, V, argv[i], 0);
            if (e) { V->cfg = keep; cmd_out(c, e); return; }
            int kl = (int)(strchr(argv[i], '=') - argv[i]);   // (the names of the settings for the log, not their values)
            if (o + kl + 2 < (int)sizeof(b)) { b[o++] = ' '; memcpy(b + o, argv[i], (size_t)kl); o += kl; b[o] = 0; }
        }
        if (cfg_save(V) < 0) { cmd_out(c, "could not save C:\\system\\vms\\...\\vm.cfg"); return; }
        kprintf("[vm] %s changed '%s':%s\n", who(w, sizeof(w)), V->name, o ? b : " nothing");
        cmd_out(c, "saved");
        return;
    }
    if (!strcmp(sub, "disk")) {
        if (argc >= 5 && !strcmp(argv[3], "add")) {
            int k = -1;
            for (int i = 0; i < VM_DISKS && k < 0; i++) if (!V->cfg.disk[i][0]) k = i;
            if (k < 0) { cmd_out(c, "it has 3 disks already"); return; }
            uint32_t mib = (uint32_t)num(argv[4]);
            const char *e = disk_new(V, k, mib);
            if (e) { cmd_out(c, e); return; }
            kprintf("[vm] %s added disk %d (%u MiB) to '%s'\n", who(w, sizeof(w)), k + 1, mib, V->name);
            ksnprintf(b, sizeof(b), "making disk %d (%u MiB) in the background", k + 1, mib); cmd_out(c, b);
            return;
        }
        if (argc >= 5 && !strcmp(argv[3], "remove")) {
            int k = (int)num(argv[4]) - 1;
            if (k < 0 || k >= VM_DISKS || !V->cfg.disk[k][0]) { cmd_out(c, "no such disk"); return; }
            // a disk file of its own folder goes; one elsewhere is only let go
            int own = own_file(V->name, V->cfg.disk[k]);
            if (own) { uint32_t old = cred_enter_system(); vfs_unlink(V->cfg.disk[k]); cred_leave(old); }
            V->cfg.disk[k][0] = 0;
            V->cfg.disk_opt[k] = 0;
            cfg_save(V);
            kprintf("[vm] %s removed disk %d of '%s' (%s)\n", who(w, sizeof(w)), k + 1, V->name, own ? "its file deleted" : "its file kept");
            cmd_out(c, own ? "disk removed and its file deleted" : "disk removed (its file stays where it is)");
            return;
        }
        cmd_out(c, "usage: vm disk NAME add MiB | vm disk NAME remove 1-3");
        return;
    }
    if (!strcmp(sub, "delete")) {
        if (!V->tiny) { remove_files(V); kprintf("[vm] %s deleted '%s' and its folder\n", who(w, sizeof(w)), V->name); }
        ksnprintf(b, sizeof(b), "deleted '%s'%s", V->name, V->tiny ? "" : " and its folder C:\\system\\vms\\NAME");
        slot_free(V);
        cmd_out(c, b);
        return;
    }
    cmd_out(c, "unknown: vm show|start|stop|set|disk|delete|console|send|agent|agentsend|stat NAME");
}

// ---------------------------------------------------------------- at start
// the machines of C:\system\vms (a folder with vm.cfg each), and those set
// to start with the server started once the services run
static void boot_task(void *arg) {
    (void)arg;
    vfs_dirent_t *de = (vfs_dirent_t *)kmalloc(sizeof(vfs_dirent_t));
    if (!de) return;
    uint32_t old = cred_enter_system();
    for (uint32_t i = 0; vfs_readdir(VM_DIR, i, de) == 0; i++) {
        if (!de->is_dir || !name_ok(de->name) || !strcmp(de->name, "tiny") || find(de->name)) continue;
        vm_cfg_t cf;
        if (cfg_load(de->name, &cf) < 0) continue;
        vm_t *V = slot_new(de->name);
        if (!V) { kprintf("[vm] more than %d virtual machines in C:\\system\\vms: '%s' left out\n", VM_MAX, de->name); continue; }
        V->cfg = cf;
        if (cf.has_mac) memcpy(V->mac, cf.mac, 6);
    }
    cred_leave(old);
    kfree(de);
    int n = 0;
    for (int i = 0; i < VM_MAX; i++) if (g_vm[i]) n++;
    if (n) kprintf("[vm] %d virtual machine%s in C:\\system\\vms\n", n, n == 1 ? "" : "s");
    task_sleep_ms(3000);
    for (int i = 0; i < VM_MAX; i++) {
        vm_t *V = g_vm[i];
        if (!V || !V->cfg.autostart) continue;
        cmd_ctx_t *c = (cmd_ctx_t *)kzalloc(sizeof(cmd_ctx_t));
        if (!c) break;
        extern void vm_log_line(cmd_ctx_t *c, const char *text);
        c->line = vm_log_line;
        strcpy(c->cwd, "/");
        start(c, V);
        kfree(c);
    }
}
void vm_log_line(cmd_ctx_t *c, const char *text) { (void)c; kprintf("[vm] %s\n", text); }

// the frames the running VMs' memory takes (`mem`, srv_mem.c)
uint64_t vm_ram_frames(void) {
    uint64_t n = 0;
    for (int i = 0; i < VM_MAX; i++) if (g_vm[i]) n += (uint64_t)g_vm[i]->nchunks * (VM_CHUNK / PAGE_SIZE);
    return n;
}

// Container Manager's VM powers itself off (its agent runs `poweroff`:
// Docker stops the containers, the data disk is unmounted): 1 if asked
static int ct_poweroff(vm_t *V) {
    if (!V->running || strcmp(V->name, CT_NAME)) return 0;
    static const char req[] = "1 poweroff\n";
    for (const char *q = req; *q; q++) in_put(&V->uart[1], *q);
    smp_kick(V->core);
    return 1;
}

// the server shuts down (shutdown.c, after the programs): Container
// Manager's VM is asked to power off (30 s at most), the others stop at once
void vm_stop_all(void) {
    int asked = 0;
    for (int i = 0; i < VM_MAX; i++) if (g_vm[i]) asked |= ct_poweroff(g_vm[i]);
    for (int t = 0; asked && t < 300; t++) {
        int left = 0;
        for (int i = 0; i < VM_MAX; i++) if (g_vm[i] && g_vm[i]->running && !strcmp(g_vm[i]->name, CT_NAME)) left = 1;
        if (!left) break;
        task_sleep_ms(100);
    }
    int any = 0;
    for (int i = 0; i < VM_MAX; i++) {
        vm_t *V = g_vm[i];
        if (!V || (!V->running && !V->starting)) continue;
        vm_stop_why(V, "the server shut down");
        smp_kick(V->core);
        any = 1;
    }
    for (int t = 0; any && t < 100; t++) {
        int left = 0;
        for (int i = 0; i < VM_MAX; i++) if (g_vm[i] && (g_vm[i]->running || g_vm[i]->starting)) left = 1;
        if (!left) break;
        task_sleep_ms(100);
    }
}
void vm_boot(void) {
    if (smp_cores() < 2) return;
    task_spawn_kernel("vm-boot", boot_task, 0);
}
