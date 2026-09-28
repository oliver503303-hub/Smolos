// SmolOS Server: VM Station (srv_vm.c, srv_vm_dev.c). A virtual machine
// runs a 64-bit Linux kernel under AMD SVM with nested paging on a core of
// its own (a "reserved" core, cpu.cfg reserve=N), with a small PC made of
// I/O ports only: an 8259 pair, an 8254, two 16550 serial ports (COM1 the
// console, COM2 the agent's channel), the CMOS clock, kvmclock, PCI with
// legacy virtio disks (files on C:) and a virtio network card bridged to
// the server's own.
#ifndef SMOLOS_SRV_VM_H
#define SMOLOS_SRV_VM_H
#include "kernel.h"
#include "spinlock.h"
#include "vfs.h"

#define VM_MAX      4
#define VM_NAME     24
#define VM_DISKS    3
#define VM_CON      65536                   // console / agent output kept (bytes)
#define VM_IN       4096                    // typed input waiting
#define VM_NRING    128                     // frames queued each way
#define VM_CHUNK    0x200000ull             // guest memory comes in 2 MiB pieces
#define VM_MEM_MIN  64                      // MiB
#define VM_MEM_MAX  3072
#define VM_CMDLINE  768
#define VM_DIR      "/system/vms"           // C:\system\vms\NAME\ (Administrators only)

// (rax: Intel VT-x only; AMD-V keeps it in the VMCB)
typedef struct { uint64_t rbx, rcx, rdx, rsi, rdi, rbp, r8, r9, r10, r11, r12, r13, r14, r15, rax; } vm_gregs_t;

// v5.7: a VM on Intel VT-x (srv_vmx.c)
typedef struct {
    uint64_t vmcs, vmxon, msrbm, msrs;       // pages: the VMCS, the VMXON region, the MSR bitmap, the MSR areas
    uint64_t hrsp;                           // HOST_RSP as last written
    uint64_t cr0_shadow, cr4_shadow;         // CR0 and CR4 as the guest believes they are
    uint64_t tsc_off;                        // its TSC offset (as written to the VMCS)
    uint64_t rip0, idt_base;                 // where it starts; its IDT (a test guest's)
    uint32_t idt_lim;
    uint32_t proc;                           // the processor-based controls as written
    uint32_t reinj, reinj_err, reinj_len;    // an event an exit cut short: delivered at the next entry
    uint8_t  tpr, launched, evt;             // its CR8; VMLAUNCH done; an event is set for the next entry
} vm_vmx_t;

typedef struct {
    uint8_t irr, imr, isr, base, step, need4, read_isr, aeoi, elcr, lines;
} vm_pic_t;

typedef struct {                             // a 16550
    uint8_t ier, lcr, mcr, scr, dll, dlm, fcr, thre;
    uint8_t rx[64];
    int rxh, rxt, line, irq;
    char out[VM_CON];                        // what the guest wrote
    volatile uint64_t out_n;
    char in[VM_IN];                          // what was typed for it
    volatile uint32_t in_w, in_r;
} vm_uart_t;

typedef struct { volatile uint32_t w, r; uint16_t len[VM_NRING]; uint8_t buf[VM_NRING][1536]; } vm_ring_t;

#define VM_RUNS     64                      // runs of disk sectors a disk file may have for the direct way
typedef struct vm_disk {
    int      h;                              // vfs handle (-1: none)
    uint64_t size;                           // bytes
    int      ro;
    int      nrun;                           // >0: its sectors read and written directly (vfs_vm_disk)
    fat_extent_t run[VM_RUNS];
    char     path[VFS_PATH_MAX];             // the file pinned (let go at the stop)
} vm_disk_t;

typedef struct vdev {
    uint16_t id, iobase, iosize;
    uint8_t  line;
    uint32_t bar_probe;
    uint16_t cmd;
    uint32_t host_feat, guest_feat;
    uint16_t qsel;
    uint8_t  status, isr;
    struct { uint32_t pfn; uint16_t num, last; } q[2];
    int      nq;
    int      disk;                           // virtio-blk: which of the VM's disks
    int      more;                           // virtio-blk: requests may wait (vmdev_work)
} vm_vdev_t;

// C:\system\vms\NAME\vm.cfg (paths canonical: "/a/b")
#define DISK_RO 1                            // diskN=PATH,ro
#define DISK_RW 2                            // diskN=PATH,rw (else read-write only in the VM's own folder)
typedef struct {
    uint32_t mem;                            // MiB
    char kernel[VFS_PATH_MAX], initrd[VFS_PATH_MAX], initrd2[VFS_PATH_MAX];
    char cmdline[VM_CMDLINE];
    char disk[VM_DISKS][VFS_PATH_MAX];
    uint8_t disk_opt[VM_DISKS];              // 0, DISK_RO or DISK_RW
    int  net;                                // 1: bridged to the server's network card
    int  autostart;                          // 1: started with the server
    uint8_t mac[6];                          // mac= (has_mac): VMs made before it have their name's
    int  has_mac;
} vm_cfg_t;

typedef struct vm {
    int      used, slot;
    char     name[VM_NAME + 1];
    vm_cfg_t cfg;
    volatile int running, stop, starting;
    int      core;                           // the reserved core it runs on
    task_t  *task;
    uint64_t ram_size;
    uint64_t *chunk;                         // host address of each 2 MiB piece
    uint32_t nchunks;
    uint64_t vmcb, hostarea, iopm, msrpm, hsave;
    uint64_t npt[6];                         // pml4, pdpt, 4 PDs (2 MiB pages, up to 4 GiB)
    vm_gregs_t g;
    uint8_t  fx[512] __attribute__((aligned(16)));
    uint64_t tsc_hz, tsc0, wall0, t_start, t_stop;
    uint32_t kmul;
    int8_t   kshift;
    uint64_t exits, n_io, n_msr, n_cpuid, n_hlt, n_intr, n_vintr, n_cr0, n_inj, n_gp, n_pit, n_waits, n_npf;
    char     why[160];
    vm_pic_t pic[2];
    struct { uint8_t mode, access, wflip, wlow, latched, lflip; uint16_t latch; uint32_t n; int armed, periodic; uint64_t start, period, deadline; } pit;
    vm_uart_t uart[2];                       // COM1, COM2
    uint16_t unk_ports[16]; int n_unk;
    uint32_t unk_msr[16]; int n_unkmsr;
    uint64_t ones, junk;                     // unassigned guest-physical pages: all ones (read-only) / a sink
    uint64_t ptpages[64]; int nptp;
    uint64_t mmio[8]; int n_mmio;
    uint8_t  cmos_idx;
    uint32_t pci_addr;
    vm_vdev_t vd[1 + VM_DISKS + 1];          // 0 host bridge, 1..3 disks, 4 network
    vm_disk_t disk[VM_DISKS];
    uint64_t n_blk, n_blk_err, n_txf, n_rxf, n_rxdrop, n_txdrop;
    uint8_t  mac[6];
    int      net;                            // the card is there (cfg.net)
    volatile int bridged;                    // frames flow (srv_vm.c, under the bridge's lock)
    vm_ring_t *rxq, *txq;                    // the wire -> the guest, the guest -> the wire
    int      tiny;                           // a built-in test guest (vm tiny), 1-based
    uint32_t starts;                         // vm start: COM2's output begins at 0 again each time
    int      vmx;                            // v5.7: runs on Intel VT-x (srv_vmx.c), not AMD-V
    vm_vmx_t x;
    char     ag_line[256];                   // a request typed for Container Manager's agent, for the log
    int      ag_n;
} vm_t;

// srv_vm_dev.c: the devices
void     vmdev_reset(vm_t *V);
uint32_t vmdev_in(vm_t *V, uint16_t port, int size);
void     vmdev_out(vm_t *V, uint16_t port, int size, uint32_t v);
void     vmdev_tick(vm_t *V);                // before each run: timers, typed input, frames in
void     vmdev_work(vm_t *V);                // before each run, interrupts on: disk requests left waiting
int      vmdev_busy(vm_t *V);                // disk requests may still wait
int      vmdev_pending(vm_t *V);             // an interrupt waits for the guest
int      vmdev_ack(vm_t *V);                 // take it: its vector, or -1
void     vmdev_cpuid(uint32_t l, uint32_t s, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d);
// guest memory: a pointer to [gpa, gpa+len) when it lies inside one 2 MiB
// piece of the guest's RAM, else 0; vm_copy moves bytes across pieces
// (to the guest when `to`), 0 or -1 (outside its RAM)
void    *vm_gp(vm_t *V, uint64_t gpa, uint64_t len);
int      vm_copy(vm_t *V, uint64_t gpa, void *buf, uint64_t len, int to);
int      vm_ram_ok(vm_t *V, uint64_t gpa, uint64_t len);
void     vm_stop_why(vm_t *V, const char *why);
void     vm_uart_put(vm_uart_t *u, char c);
// srv_vm.c: disk I/O between a disk file and guest memory, on core 0
void     vm_blk_io(vm_t *V, int disk, int write, uint64_t off, uint64_t gpa, uint32_t len, int *err);   // (the caller is on core 0)
int      vm_blk_flush(vm_t *V, int disk);    // the guest's FLUSH: 0, or -1 (on core 0)
void     vm_net_kick(vm_t *V);               // frames wait in V->txq
// v5.7: shared with the Intel VT-x side (srv_vmx.c)
int      vm_msr_other(vm_t *V, uint32_t m, int wr, uint64_t *v);   // kvmclock and the MSRs read as 0: 0, or -1 (#GP)
int      vm_npt_map4k(vm_t *V, uint64_t gpa, uint64_t hpa, int rw); // a 4 KiB guest page outside its RAM (below 4 GiB)
void     vm_idle(vm_t *V);                   // HLT: sleep until the guest has an interrupt (or the VM stops)
int      vmx_check(char *why, int cap);      // srv_vmx.c: 1 VT-x with EPT, 0 no VT-x, -1 VT-x but not usable (why)
const char *vmx_alloc(vm_t *V);
void     vmx_free(vm_t *V);
void     vmx_setup_cpu(vm_t *V, uint64_t rip, uint64_t idt_base, uint32_t idt_lim);
void     vmx_run(vm_t *V);
struct cmd_ctx;
void     vmx_probe(struct cmd_ctx *c, const char *err);
#endif
