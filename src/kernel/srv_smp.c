// SmolOS Server — more than one core (v5.6).
//
// Phase 1 (docs/SERVER_V56_PLAN.md): the cores start and sleep. At boot,
// once C: is up (C:\system\cpu.cfg may say how many cores to use), the
// ACPI MADT lists the machine's cores. At most SMP_MAX (8) of them run;
// the rest are never started, so a VM given more costs its host nothing.
// Each other core gets a startup page at 0x7000 (ap_boot.asm) that takes
// it to long mode on the kernel's page tables; ap_main() then loads its
// own TSS (the core's number: cpu_id()) and the IDT, turns on its local
// APIC and the FPU, and switches to its idle task (task.c), which sleeps
// in HLT. Phase 2: the scheduler wakes a core with an inter-core
// interrupt (VEC_WAKE, smp_kick) when there is work for it; the core
// then looks again at what to run. A panic stops the other cores with
// an NMI (smp_stop_others).
//
// The devices' interrupts stay as they were in v5.5: the 8259 PIC,
// through core 0's local APIC (LINT0 as ExtINT, the "virtual wire"). With
// one core, or cores=1 in cpu.cfg, none of this runs and the machine
// works exactly as v5.5 did. Programs and kernel work move to the other
// cores in the next phases.
#include "kernel.h"
#include "io.h"
#include "vfs.h"
#include "cmdshell.h"
#include "users.h"
#include "spinlock.h"
#include "net.h"

#define LAPIC_ID       0x020
#define LAPIC_TPR      0x080
#define LAPIC_EOI      0x0B0
#define LAPIC_SVR      0x0F0
#define LAPIC_ESR      0x280
#define LAPIC_ICR_LO   0x300
#define LAPIC_ICR_HI   0x310
#define LAPIC_LVT_TMR  0x320
#define LAPIC_LINT0    0x350
#define LAPIC_LINT1    0x360
#define LAPIC_LVT_ERR  0x370
#define LAPIC_TMR_INIT 0x380
#define LAPIC_TMR_CUR  0x390
#define LAPIC_TMR_DIV  0x3E0

#define LVT_MASKED     0x10000u
#define ICR_PENDING    (1u << 12)
#define ICR_INIT       0x0000C500u         // INIT, level triggered, assert
#define ICR_INIT_DE    0x00008500u         // INIT, level triggered, de-assert
#define ICR_STARTUP    0x00004600u         // Startup IPI | the page number
#define ICR_FIXED      0x00004000u         // fixed | vector
#define ICR_NMI_OTHERS 0x000C4400u         // NMI to every core but this one

#define VEC_WAKE       0xF0                // wake a sleeping core (`cpu ping` counts them)
#define VEC_TIMER      0xF1                // a core's own timer (core 0 keeps the PIT's tick)
#define VEC_TLB        0xF2                // drop cached translations (TLB shootdown)
#define VEC_SPURIOUS   0xFF

#define TRAMP_BASE     0x7000              // the startup page (ap_boot.asm)
#define AP_STACK       (16 * 1024)
#define CFG_PATH       "/system/cpu.cfg"

typedef struct { uint64_t cr3, efer, stack, core, entry; } ap_params_t;   // ap_boot.asm's block
extern uint8_t ap_tramp_start[], ap_tramp_end[], ap_tramp_params[];
extern const void *acpi_table(const char *sig, uint32_t *len);            // acpi.c
extern void cpu_init_ap(void);                                           // cpu.c
extern void idle_task(void *);                                           // kernel.c
void task_drop_idle(int core);                                           // task.c

static volatile uint32_t *g_lapic;          // the local APIC's registers (xAPIC; each core reaches its own)
static int      g_ncores = 1;               // cores running
static int      g_machine = 1;              // cores the machine has (enabled in the MADT)
static int      g_limit;                    // cpu.cfg: at most this many (0 = as many as there are)
static uint8_t  g_apic[SMP_MAX];            // core -> local APIC id
static volatile int      g_up[SMP_MAX];     // 1: the core started (ap_main); -1: core 0 gave up on it; 0: neither yet
static volatile uint64_t g_wakes[SMP_MAX];  // VEC_WAKE interrupts it took
static volatile uint64_t g_tlb_acks[SMP_MAX]; // VEC_TLB flushes it made
static uint32_t g_ioapic_pa, g_ioapic_gsi;  // the I/O APIC (Phase 4)
static int      g_overrides;                // interrupt source overrides in the MADT
static uint64_t g_timer_hz;                 // the local APIC timer's rate, divide by 16 (Phase 3 uses it)
static volatile int g_multi;                // core 0's local APIC is on: inter-core interrupts work
static int      g_tmr_on[SMP_MAX];          // the core's timer runs (only that core changes it)
static int      g_cfg_net = 1;              // cpu.cfg: net=0 keeps the network on core 0
static int      g_cfg_ioapic = 1;           // cpu.cfg: ioapic=off keeps the 8259 PIC (Phase 4)
volatile int    g_net_core;                 // v5.6 Phase 4: the network's core (0: core 0, with the rest)
static volatile uint64_t g_gate_hops;       // network gates that moved a task to the network's core
static volatile uint64_t g_net_off;         // network code that ran off its core (must stay 0)

int smp_cores(void) { return g_ncores; }
int smp_machine_cores(void) { return g_machine; }

// srv_ioapic.c
void ioapic_note(uint32_t pa, uint32_t gsi_base);
void ioapic_note_override(uint8_t bus, uint8_t src, uint32_t gsi, uint16_t flags);
int  ioapic_switch(int net_irq, int net_core, uint8_t net_apic, uint8_t apic0);
extern volatile int g_ioapic_on;

static uint32_t lapic_rd(uint32_t r) { return g_lapic[r / 4]; }
static void lapic_wr(uint32_t r, uint32_t v) { g_lapic[r / 4] = v; }
void lapic_eoi(void) { if (g_lapic) lapic_wr(LAPIC_EOI, 0); }
// v5.6 Phase 4: core 0's wire from the 8259 PIC: ExtINT (1) or masked (0,
// once the I/O APIC delivers: srv_ioapic.c)
void smp_lint0(int extint) { if (g_lapic) lapic_wr(LAPIC_LINT0, extint ? 0x700 : LVT_MASKED); }

// an inter-core interrupt to the core with that APIC id
static void ipi(uint8_t apic, uint32_t lo) {
    uint64_t fl = irq_save_cli();
    for (int i = 0; i < 1000000 && (lapic_rd(LAPIC_ICR_LO) & ICR_PENDING); i++) __asm__ __volatile__("pause");
    lapic_wr(LAPIC_ICR_HI, (uint32_t)apic << 24);
    lapic_wr(LAPIC_ICR_LO, lo);
    irq_restore(fl);
}

// v5.6: wake core `core`: it looks again at what to run (task.c). Any
// core may call it, also with the scheduler's lock held (sending waits
// only for this core's own local APIC). Nothing to do with one core, for
// a core that is not running, or for this core itself.
void smp_kick(int core) {
    if (!g_multi || core < 0 || core >= SMP_MAX || core == cpu_id()) return;
    if (core && g_up[core] != 1) return;
    ipi(g_apic[core], ICR_FIXED | VEC_WAKE);
}

// v5.6 Phase 2: this core's local APIC timer, 100 Hz, while it runs a
// task other than its idle task (task.c's switch_to, interrupts off): it
// shares the core between the tasks meant for it, as core 0's PIT tick
// does there. Off while the core sleeps, so an idle core costs its host
// nothing. Not on core 0 (the PIT).
void smp_timer(int on) {
    int me = cpu_id();
    if (!me || me >= SMP_MAX || !g_multi || !g_timer_hz || g_tmr_on[me] == on) return;
    g_tmr_on[me] = on;
    if (on) {
        lapic_wr(LAPIC_TMR_DIV, 0x3);                           // divide by 16, as calibrated
        lapic_wr(LAPIC_LVT_TMR, (1u << 17) | VEC_TIMER);       // periodic
        lapic_wr(LAPIC_TMR_INIT, (uint32_t)(g_timer_hz / 100));
    } else {
        lapic_wr(LAPIC_TMR_INIT, 0);                            // stops it
        lapic_wr(LAPIC_LVT_TMR, LVT_MASKED);
    }
}

// v5.6: TLB shootdown. After changing the page tables of an address space
// another core may be running (the window manager moving a program's
// window buffer; swap), the cores that have it loaded drop their cached
// translations (they reload CR3) before the old pages are given back.
// Waits for each core's answer (one with interrupts off answers when it
// turns them on); 0 when all answered, -1 if one did not within about a
// second: then the caller must not reuse the old pages.
int smp_tlb_shootdown(uint64_t pml4) {
    if (!g_multi) return 0;
    unsigned m = sched_cores_with_pml4(pml4);
    if (!m) return 0;
    uint64_t before[SMP_MAX];
    for (int c = 0; c < SMP_MAX; c++) {
        if (!(m & (1u << c))) continue;
        before[c] = g_tlb_acks[c];
        ipi(g_apic[c], ICR_FIXED | VEC_TLB);
    }
    int ok = 0;
    for (int c = 0; c < SMP_MAX; c++) {
        if (!(m & (1u << c))) continue;
        // about a second: the PIT's ticks, and a spin limit in case they
        // stand still (core 0 waiting with interrupts off)
        uint64_t end = pit_ticks() + 100;
        for (long i = 0; g_tlb_acks[c] == before[c] && pit_ticks() < end && i < 400000000L; i++)
            __asm__ __volatile__("pause");
        if (g_tlb_acks[c] == before[c]) { kprintf("[smp] core %d did not answer a TLB shootdown\n", c); ok = -1; }
    }
    return ok;
}

// v5.6: a panic (panic.c) stops the other cores: an NMI gets through
// even with interrupts off, and isr.c halts a core whose NMI finds a
// panic under way
void smp_stop_others(void) {
    if (g_multi) ipi(0, ICR_NMI_OTHERS);
}

static void wait_ticks(uint64_t t) {
    uint64_t end = pit_ticks() + t;
    while (pit_ticks() < end) __asm__ __volatile__("pause");
}
// The local APIC timer's rate (divide by 16), measured against the PIT
// over 100 ms on core 0 (the timer stays masked: nothing fires).
static void timer_calibrate(void) {
    lapic_wr(LAPIC_LVT_TMR, LVT_MASKED);
    lapic_wr(LAPIC_TMR_DIV, 0x3);                          // divide by 16
    uint64_t t = pit_ticks();
    while (pit_ticks() == t) __asm__ __volatile__("pause");   // start on a tick
    lapic_wr(LAPIC_TMR_INIT, 0xFFFFFFFFu);
    t = pit_ticks();
    while (pit_ticks() < t + 10) __asm__ __volatile__("pause");
    uint32_t left = lapic_rd(LAPIC_TMR_CUR);
    lapic_wr(LAPIC_TMR_INIT, 0);                           // stop it
    g_timer_hz = (uint64_t)(0xFFFFFFFFu - left) * 10;      // counts in 100 ms -> per second
}

static int wait_up(int n, uint64_t ticks) {
    uint64_t end = pit_ticks() + ticks;
    while (g_up[n] != 1 && pit_ticks() < end) __asm__ __volatile__("pause");
    return g_up[n] == 1;
}

// The MADT: the enabled cores' local APIC ids (the boot core first, at
// most max), the machine's core count, the I/O APIC. 0 without a MADT.
static int madt_read(uint8_t *ids, int max, uint8_t boot) {
    uint32_t len = 0;
    const uint8_t *m = (const uint8_t *)acpi_table("APIC", &len);
    if (!m || len < 44) return 0;
    int n = 0, total = 0, seen_boot = 0;
    ids[n++] = boot;
    for (uint32_t o = 44; o + 2 <= len; ) {
        uint8_t type = m[o], l = m[o + 1];
        if (l < 2 || o + l > len) break;
        if (type == 0 && l >= 8) {                          // a core (xAPIC)
            uint32_t fl;
            memcpy(&fl, m + o + 4, 4);
            if (fl & 1) {                                   // enabled (not only "can be added later")
                total++;
                if (m[o + 3] == boot) seen_boot = 1;
                else if (n < max) ids[n++] = m[o + 3];
            }
        } else if (type == 9 && l >= 16) {                  // a core with an x2APIC id: counted, not used
            uint32_t fl;
            memcpy(&fl, m + o + 8, 4);
            if (fl & 1) total++;
        } else if (type == 1 && l >= 12 && !g_ioapic_pa) {  // the (first) I/O APIC
            memcpy(&g_ioapic_pa, m + o + 4, 4);
            memcpy(&g_ioapic_gsi, m + o + 8, 4);
            ioapic_note(g_ioapic_pa, g_ioapic_gsi);
        } else if (type == 2 && l >= 10) {                  // an interrupt source override
            uint32_t gsi; uint16_t fl;
            memcpy(&gsi, m + o + 4, 4);
            memcpy(&fl, m + o + 8, 2);
            ioapic_note_override(m[o + 2], m[o + 3], gsi, fl);
            g_overrides++;
        }
        o += l;
    }
    g_machine = total + (seen_boot ? 0 : 1);
    return n;
}

// C:\system\cpu.cfg: "cores=N" (1..8) or "cores=all" (the default)
// C:\system\cpu.cfg, read once at boot: "cores=N" (at most N cores run;
// 1 = one core, as v5.5), "net=0" (the network stays on core 0) and
// "ioapic=off" (the devices' interrupts stay on the 8259 PIC). A line it
// cannot read is left out: the file can never stop a start.
static void cfg_load(void) {
    char buf[256];
    uint32_t old = cred_enter_system();
    int64_t n = vfs_read_file(CFG_PATH, buf, sizeof(buf) - 1);
    cred_leave(old);
    if (n <= 0) return;
    buf[n] = 0;
    for (char *p = buf; *p; ) {
        char *e = p;
        while (*e && *e != '\n') e++;
        if (!strncmp(p, "cores=", 6)) {
            int v = 0;
            for (char *q = p + 6; q < e && *q >= '0' && *q <= '9' && v < 1000; q++) v = v * 10 + (*q - '0');
            g_limit = v >= 1 && v <= SMP_MAX ? v : 0;
        } else if (!strncmp(p, "net=0", 5)) g_cfg_net = 0;
        else if (!strncmp(p, "ioapic=off", 10)) g_cfg_ioapic = 0;
        p = *e ? e + 1 : e;
    }
}

// one setting of cpu.cfg changed, the others kept: 0, or -1 if the file
// could not be written
static int cfg_save(const char *key, const char *value) {
    char in[256], out[320];
    uint32_t old = cred_enter_system();
    int64_t n = vfs_read_file(CFG_PATH, in, sizeof(in) - 1);
    if (n < 0) n = 0;
    in[n] = 0;
    int o = 0, kl = (int)strlen(key);
    for (char *p = in; *p; ) {
        char *e = p;
        while (*e && *e != '\n') e++;
        int len = (int)(e - p);
        if (len && !(len > kl && !strncmp(p, key, kl) && p[kl] == '=') && o + len + 2 < (int)sizeof(out)) {
            memcpy(out + o, p, len); o += len; out[o++] = '\n';
        }
        p = *e ? e + 1 : e;
    }
    o += ksnprintf(out + o, sizeof(out) - o, "%s=%s\n", key, value);
    int r = vfs_write_file(CFG_PATH, out, (uint32_t)o);
    cred_leave(old);
    return r < 0 ? -1 : 0;
}

// ---------------------------------------------------------------------
// v5.6 Phase 4: the network's own core (net_own.h)
// ---------------------------------------------------------------------
int net_core(void) { return g_net_core; }

// the calling task goes to the network's core; -1 if it is there already
// (or the network has no core of its own, or the scheduler has not
// started: the boot runs everything on core 0)
int net_gate_enter(void) {
    int n = g_net_core;
    if (!n || !sched_started()) return -1;
    int me = cpu_id();
    if (me == n) return -1;
    uint64_t rf;
    __asm__ __volatile__("pushfq; pop %0" : "=r"(rf));
    if (!(rf & 0x200) || spin_held_here()) panic("network gate with interrupts off or a lock held");
    task_hop(n);
    __atomic_fetch_add(&g_gate_hops, 1, __ATOMIC_RELAXED);
    return me;
}
void net_gate_leave(int back) { task_hop(back); }

// network code that must run on the network's core: counted when it does
// not (and logged once per function), `cpu` shows the count
void net_owned_check(const char *fn) {
    int n = g_net_core;
    if (!n || !sched_started() || cpu_id() == n) return;
    if (__atomic_fetch_add(&g_net_off, 1, __ATOMIC_RELAXED) < 8)
        kprintf("[net] BUG: %s ran on core %d, not on the network's core %d\n", fn, cpu_id(), n);
}

// Runs on the new core, on its own stack, straight from the startup page.
void ap_main(uint64_t n) {
    gdt_load_cpu((int)n);
    idt_load_cpu();
    cpu_init_ap();
    uint64_t base = rdmsr(0x1B);
    if (!(base & (1ull << 11))) wrmsr(0x1B, base | (1ull << 11));
    // its local APIC: on; no PIC input and no NMI line (core 0 takes the
    // devices), only inter-core interrupts
    lapic_wr(LAPIC_SVR, 0x100 | VEC_SPURIOUS);
    lapic_wr(LAPIC_TPR, 0);
    lapic_wr(LAPIC_LINT0, LVT_MASKED);
    lapic_wr(LAPIC_LINT1, LVT_MASKED);
    lapic_wr(LAPIC_LVT_ERR, LVT_MASKED);
    lapic_wr(LAPIC_LVT_TMR, LVT_MASKED);
    lapic_wr(LAPIC_ESR, 0);
    fpu_enable();                                           // for the programs it will run
    // started, unless core 0 has given up on this core meanwhile (it took
    // too long): then it stops here, before it could take any lock, and
    // core 0 holds it in INIT
    int zero = 0;
    if (!__atomic_compare_exchange_n(&g_up[n], &zero, 1, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
        for (;;) __asm__ __volatile__("cli; hlt");
    // on to its idle task (spawned by core 0 before it started this core),
    // which sleeps until there is work here
    sched_start_core((int)n);
}

// Starts core n (APIC id g_apic[n]): INIT, then up to two Startup IPIs.
static int start_core(int n) {
    uint64_t st = pmm_alloc_contig(AP_STACK / PAGE_SIZE), df = pmm_alloc_frame();
    if (!st || !df) {
        if (st) pmm_free_contig(st, AP_STACK / PAGE_SIZE);
        if (df) pmm_free_frame(df);
        return -1;
    }
    gdt_add_cpu(n, st + AP_STACK, df + PAGE_SIZE);
    volatile ap_params_t *p = (volatile ap_params_t *)(uintptr_t)(TRAMP_BASE + (uint64_t)(ap_tramp_params - ap_tramp_start));
    p->cr3 = vmm_kernel_pml4();
    p->efer = rdmsr(0xC0000080) & ((1ull << 8) | (1ull << 11));          // LME, NXE
    p->stack = st + AP_STACK;
    p->core = (uint64_t)n;
    p->entry = (uint64_t)(uintptr_t)ap_main;
    g_up[n] = 0;
    __sync_synchronize();
    uint8_t id = g_apic[n];
    ipi(id, ICR_INIT);
    wait_ticks(2);                                                       // 10..20 ms
    ipi(id, ICR_INIT_DE);
    for (int k = 0; k < 2 && g_up[n] != 1; k++) {
        ipi(id, ICR_STARTUP | (TRAMP_BASE >> 12));
        wait_up(n, k == 0 ? 2 : 100);                                    // 10..20 ms, then up to a second
    }
    // v5.6: give up on it, unless it started right now: exactly one of the
    // two sides wins (a core that started late must not run on stacks
    // given back, or be held in INIT while it holds the scheduler's lock)
    int zero = 0;
    if (!__atomic_compare_exchange_n(&g_up[n], &zero, -1, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return 0;
    // it did not answer: hold it in INIT, so it cannot start later on these stacks
    ipi(id, ICR_INIT);
    wait_ticks(2);
    ipi(id, ICR_INIT_DE);
    pmm_free_contig(st, AP_STACK / PAGE_SIZE);
    pmm_free_frame(df);
    return -1;
}

void smp_init(void) {
    uint32_t a, b, c, d;
    __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    if (!(d & (1u << 9))) { kprintf("[smp] no local APIC: one core\n"); return; }
    uint64_t base = rdmsr(0x1B);
    uint64_t pa = base & 0xFFFFFF000ull;
    if (!pa || pa >= (4ull << 30)) { kprintf("[smp] the local APIC is outside the first 4 GiB: one core\n"); return; }
    g_lapic = (volatile uint32_t *)(uintptr_t)pa;
    if (!(base & (1ull << 11))) {
        // off: its ID register reads nothing useful yet
        g_apic[0] = (uint8_t)(b >> 24);
    } else {
        g_apic[0] = (uint8_t)(lapic_rd(LAPIC_ID) >> 24);
    }
    uint8_t ids[SMP_MAX];
    int n = madt_read(ids, SMP_MAX, g_apic[0]);
    if (n <= 0) { kprintf("[smp] no MADT (ACPI APIC table): one core\n"); return; }
    cfg_load();
    int want = n;
    if (g_limit && g_limit < want) want = g_limit;
    kprintf("[smp] the machine has %d core%s%s; I/O APIC at 0x%x (GSI %u), %d interrupt override%s\n",
            g_machine, g_machine == 1 ? "" : "s", g_machine > SMP_MAX ? " (at most 8 are used)" : "",
            g_ioapic_pa, g_ioapic_gsi, g_overrides, g_overrides == 1 ? "" : "s");
    if (want <= 1) {
        kprintf(g_limit == 1 && n > 1 ? "[smp] cpu.cfg: cores=1, the other cores are not started\n"
                                      : "[smp] one core: everything runs on it\n");
        return;
    }
    // core 0's local APIC: on (the LVTs can be written once it is); the
    // 8259 PIC's interrupts keep arriving through LINT0 (ExtINT)
    uint64_t fl = irq_save_cli();
    if (!(base & (1ull << 11))) {
        wrmsr(0x1B, base | (1ull << 11));
        g_apic[0] = (uint8_t)(lapic_rd(LAPIC_ID) >> 24);
    }
    lapic_wr(LAPIC_SVR, 0x100 | VEC_SPURIOUS);
    lapic_wr(LAPIC_TPR, 0);
    lapic_wr(LAPIC_LINT0, 0x700);                                        // ExtINT
    lapic_wr(LAPIC_LINT1, 0x400);                                        // NMI
    lapic_wr(LAPIC_LVT_ERR, LVT_MASKED);
    lapic_wr(LAPIC_LVT_TMR, LVT_MASKED);
    irq_restore(fl);
    timer_calibrate();
    kprintf("[smp] local APIC timer: %lu kHz (divided by 16)\n", (unsigned long)(g_timer_hz / 1000));
    uint64_t sz = (uint64_t)(ap_tramp_end - ap_tramp_start);
    if (sz > 0xC00) { kprintf("[smp] the startup page is too big (%lu bytes): one core\n", (unsigned long)sz); return; }
    memcpy((void *)(uintptr_t)TRAMP_BASE, ap_tramp_start, sz);
    g_multi = 1;
    for (int i = 1; i < want; i++) {
        g_apic[g_ncores] = ids[i];
        if (!task_spawn_idle(g_ncores, idle_task)) {
            kprintf("[smp] no memory for core %d's idle task: the other cores are left out\n", g_ncores);
            break;
        }
        if (start_core(g_ncores) == 0) {
            kprintf("[smp] core %d started (APIC id %u)\n", g_ncores, ids[i]);
            g_ncores++;
        } else {
            task_drop_idle(g_ncores);
            kprintf("[smp] the core with APIC id %u did not start: left out\n", ids[i]);
        }
    }
    kprintf("[smp] %d cores running: core 0 does the work, the other%s sleep%s until woken\n",
            g_ncores, g_ncores == 2 ? "" : "s", g_ncores == 2 ? "s" : "");
    // v5.6 Phase 4: the network gets core 1
    if (g_ncores >= 2 && net_present() && g_cfg_net) {
        g_net_core = 1;
        kprintf("[net] the network runs on core 1\n");
    } else if (g_ncores >= 2 && net_present()) kprintf("[net] cpu.cfg: net=0, the network stays on core 0\n");
    // v5.6 Phase 4: the devices' interrupts through the I/O APIC (the
    // network card's to its core)
    if (g_ncores < 2) return;
    if (!g_cfg_ioapic) { kprintf("[ioapic] cpu.cfg: ioapic=off, the devices' interrupts stay on the 8259 PIC\n"); return; }
    ioapic_switch(net_present() ? net_irq() : -1, g_net_core, g_apic[g_net_core], g_apic[0]);
}

// From isr_dispatch: an inter-core interrupt (vectors 0xF0..0xFF), on
// whichever core took it.
void smp_ipi(uint64_t vector) {
    if (vector == VEC_SPURIOUS) return;                  // a spurious one gets no EOI
    int n = cpu_id();
    if (vector == VEC_TLB) {                             // drop every cached translation of this address space
        uint64_t cr3;
        __asm__ __volatile__("mov %%cr3, %0; mov %0, %%cr3" : "=r"(cr3) :: "memory");
        __atomic_fetch_add(&g_tlb_acks[n], 1, __ATOMIC_RELEASE);
        lapic_eoi();
        return;
    }
    if (vector == VEC_WAKE && n < SMP_MAX) g_wakes[n]++;
    lapic_eoi();                                         // before a switch: the next task's interrupts must get through
    if (vector == VEC_WAKE || vector == VEC_TIMER)
        sched_preempt();                                 // work for this core, a task here was killed, or its turn is over
}

// ---------------------------------------------------------------------
// `cpu selftest` (Administrators): the scheduler across the cores
// (Phase 2). Kernel tasks move from core to core thousands of times in
// random order and check that each move lands where it asked; they sleep
// on the way (a sleeper is woken on core 0) and write to the kernel log
// from every core; one blocks on the last core and is woken from core 0;
// one is ended from core 0 while it spins on another core; the movers
// end on whichever core they are on. On the other cores they run only
// the scheduler, the log and their own counters: the rest of the kernel
// stays on core 0 (docs/SERVER_V56_PLAN.md, "the hop"). Phase 4: a task
// on each core also uses the kernel heap, the page allocator and the
// random numbers at the same time (they have locks of their own).
// ---------------------------------------------------------------------
#define ST_MOVERS 6
#define ST_ROUNDS 3000
static volatile int      g_st_running;
static volatile uint64_t g_st_moves, g_st_wrong, g_st_done, g_st_logged, g_st_seen;
static volatile uint64_t g_st_spins;
static volatile int      g_st_spin_core, g_st_block_core, g_st_woke_core;

static void st_mover(void *arg) {
    int id = (int)(uintptr_t)arg;
    uint32_t x = 0x9E3779B9u * (uint32_t)(id + 1);
    for (int i = 0; i < ST_ROUNDS; i++) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        int to = (int)(x % (uint32_t)g_ncores);
        task_hop(to);
        int on = cpu_id();
        if (on != to) atomic_add64(&g_st_wrong, 1);
        __atomic_fetch_or(&g_st_seen, 1ull << on, __ATOMIC_RELAXED);
        atomic_add64(&g_st_moves, 1);
        if (i % 1000 == 999) {
            kprintf("[smp] selftest: mover %d, round %d, on core %d\n", id, i + 1, on);
            atomic_add64(&g_st_logged, 1);
        }
        if (i % 1000 == 500) task_sleep_ms(10);
    }
    atomic_add64(&g_st_done, 1);                            // and it ends where it is
}

static void st_blocker(void *arg) {
    (void)arg;
    int to = g_ncores - 1;
    task_hop(to);
    // noted before it is marked: a switch may come any time after the mark
    g_st_block_core = cpu_id();
    task_block_current();
    sched_yield();                                          // until core 0 wakes it
    g_st_woke_core = cpu_id();
}

// ended from core 0 while it runs with interrupts off (the kill's
// interrupt has to wait), then it blocks and switches away: it must end
// all the same (sched_finish), not stay blocked with the kill pending
static volatile int g_st_bs_core;
static void st_blockspin(void *arg) {
    (void)arg;
    task_hop(g_ncores - 1);
    g_st_bs_core = cpu_id();
    for (;;) {
        uint64_t fl = irq_save_cli();
        for (volatile int i = 0; i < 200000; i++) ;
        task_block_current();
        sched_yield();                                      // nobody wakes it
        irq_restore(fl);
    }
}

static void st_spinner(void *arg) {
    (void)arg;
    int to = g_ncores > 2 ? g_ncores - 2 : g_ncores - 1;
    task_hop(to);
    g_st_spin_core = cpu_id();
    for (;;) atomic_add64(&g_st_spins, 1);                  // until core 0 ends it
}

// Phase 4: the kernel heap, the page allocator and the random numbers
// have locks of their own, so any core may use them. A task on each core
// takes blocks (a third of them 8 KiB, which come straight from the page
// allocator), fills them and checks them before it gives them back, takes
// and gives back frames, and draws random numbers, all at the same time.
#define ST_HEAP_ROUNDS 1500
#define ST_HEAP_KEEP   256                                  // random numbers kept per core
static volatile uint64_t g_st_heap_done, g_st_heap_bad;
static uint64_t g_st_rand[SMP_MAX][ST_HEAP_KEEP];

static void st_heap(void *arg) {
    int core = (int)(uintptr_t)arg;
    task_hop(core);
    int on = cpu_id();
    if (on != core) atomic_add64(&g_st_heap_bad, 1);
    uint8_t *blk[8] = { 0 };
    uint32_t len[8] = { 0 };
    for (int i = 0; i < ST_HEAP_ROUNDS + 8; i++) {
        int k = i & 7;
        if (blk[k]) {                                       // still as this task left it
            for (uint32_t j = 0; j < len[k]; j++)
                if (blk[k][j] != (uint8_t)(on * 37 + k + j)) { atomic_add64(&g_st_heap_bad, 1); break; }
            kfree(blk[k]);
            blk[k] = 0;
        }
        if (i >= ST_HEAP_ROUNDS) continue;                  // the last rounds only give back
        if (i < ST_HEAP_KEEP) g_st_rand[on][i] = rand64();
        uint32_t r = rand32();
        len[k] = r % 3 == 0 ? 8192 : 16 + (r >> 8) % 2000;
        blk[k] = kmalloc(len[k]);
        if (!blk[k]) { atomic_add64(&g_st_heap_bad, 1); continue; }
        for (uint32_t j = 0; j < len[k]; j++) blk[k][j] = (uint8_t)(on * 37 + k + j);
        if (i % 8 == 0) {
            uint64_t f = pmm_alloc_frame();
            if (f) pmm_free_frame(f); else atomic_add64(&g_st_heap_bad, 1);
        }
        if (spin_held_here() != 0 || cpu_id() != on) atomic_add64(&g_st_heap_bad, 1);
    }
    atomic_add64(&g_st_heap_done, 1);
}

static int st_wait(volatile uint64_t *v, uint64_t want, int ms) {
    for (int t = 0; t < ms / 10 && atomic_read64(v) < want; t++) task_sleep_ms(10);
    return atomic_read64(v) >= want;
}

static void st_run(cmd_ctx_t *c) {
    char b[200];
    int fails = 0;
    g_st_moves = g_st_wrong = g_st_done = g_st_logged = g_st_seen = g_st_spins = 0;
    g_st_spin_core = g_st_block_core = g_st_woke_core = -1;
    g_st_heap_done = g_st_heap_bad = 0;
    uint64_t t0 = pit_ticks();
    int movers = 0, heaps = 0;
    for (int i = 0; i < ST_MOVERS; i++)
        if (task_spawn_kernel("cpu-mover", st_mover, (void *)(uintptr_t)i)) movers++;
    for (int k = 0; k < g_ncores; k++)
        if (task_spawn_kernel("cpu-heap", st_heap, (void *)(uintptr_t)k)) heaps++;
    task_t *bl = task_spawn_kernel("cpu-block", st_blocker, 0);
    task_t *sp = task_spawn_kernel("cpu-spin", st_spinner, 0);
    if (movers < ST_MOVERS || heaps < g_ncores || !bl || !sp) { cmd_out(c, "selftest FAILED: could not start its tasks"); return; }

    // blocked on the last core, woken from here: it goes on where it was
    for (int t = 0; t < 1000 && !(g_st_block_core >= 0 && task_is_blocked(bl)); t++) task_sleep_ms(10);
    int blocked_on = g_st_block_core;
    task_wake(bl);
    for (int t = 0; t < 1000 && g_st_woke_core < 0; t++) task_sleep_ms(10);
    int ok = blocked_on == g_ncores - 1 && g_st_woke_core == blocked_on;
    fails += !ok;
    ksnprintf(b, sizeof(b), "blocked on core %d, woken from core 0, went on on core %d: %s",
              blocked_on, g_st_woke_core, ok ? "ok" : "WRONG");
    cmd_out(c, b);

    // spinning on another core, ended from here
    for (int t = 0; t < 1000 && !(g_st_spin_core >= 0 && atomic_read64(&g_st_spins) > 1000); t++) task_sleep_ms(10);
    int spun_on = g_st_spin_core;

    // a TLB shootdown (Phase 3): every other core on the kernel's address
    // space drops its cached translations and answers. The spinner's core
    // is asked only while the spinner runs there (a program there has its
    // own address space): up to 50 tries, each must be answered by every
    // core it asked, and one must have reached the spinner's core.
    int sd = 0, reached = g_ncores == 1;
    for (int r = 0; r < 50 && !reached && sd == 0; r++) {
        uint64_t a0 = spun_on > 0 ? g_tlb_acks[spun_on] : 0;
        sd = smp_tlb_shootdown(vmm_kernel_pml4());
        reached = spun_on > 0 && g_tlb_acks[spun_on] > a0;
        if (!reached) task_sleep_ms(10);
    }
    ok = sd == 0 && reached;
    fails += !ok;
    ksnprintf(b, sizeof(b), "a TLB shootdown: every core on the address space answered, core %d too: %s",
              spun_on, ok ? "ok" : sd ? "WRONG (a core did not answer)" : "WRONG (never reached it)");
    cmd_out(c, b);

    task_kill_other(sp);
    int dead = 0;
    for (int t = 0; t < 500 && !(dead = task_is_dead(sp)); t++) task_sleep_ms(10);
    uint64_t s1 = atomic_read64(&g_st_spins);
    task_sleep_ms(100);
    ok = dead && atomic_read64(&g_st_spins) == s1 && spun_on >= 0;
    fails += !ok;
    ksnprintf(b, sizeof(b), "a task spinning on core %d, ended from core 0: %s", spun_on,
              ok ? "ok (it stopped)" : dead ? "WRONG (it still counts)" : "WRONG (it did not end)");
    cmd_out(c, b);

    // ended while it ran with interrupts off, then it blocked
    int tries = 20, ended = 0;
    for (int r = 0; r < tries; r++) {
        g_st_bs_core = -1;
        task_t *bs = task_spawn_kernel("cpu-blockspin", st_blockspin, 0);
        if (!bs) break;
        for (int t = 0; t < 500 && g_st_bs_core < 0; t++) task_sleep_ms(10);
        task_kill_other(bs);
        int d = 0;
        for (int t = 0; t < 300 && !(d = task_is_dead(bs)); t++) task_sleep_ms(10);
        ended += d;
    }
    ok = ended == tries;
    fails += !ok;
    ksnprintf(b, sizeof(b), "a task ended while it ran with interrupts off on core %d, then blocked: %d of %d ended: %s",
              g_ncores - 1, ended, tries, ok ? "ok" : "WRONG");
    cmd_out(c, b);

    // the heap, the page allocator and the random numbers from every core
    // at once: blocks intact, no lock left held, no two cores given the
    // same random number, and the heap's walk finds nothing wrong
    int hdone = st_wait(&g_st_heap_done, (uint64_t)heaps, 120000);
    const uint64_t *rv = &g_st_rand[0][0];
    int nrv = g_ncores * ST_HEAP_KEEP, alike = 0;
    for (int i = 0; hdone && i < nrv; i++)
        for (int j = i + 1; j < nrv; j++) if (rv[i] == rv[j]) alike++;
    int hfaults = kheap_check(1);
    uint64_t hbad = atomic_read64(&g_st_heap_bad);
    ok = hdone && !hbad && !alike && !hfaults;
    fails += !ok;
    ksnprintf(b, sizeof(b), "the heap, the page allocator and random numbers on %d core%s at once: %lu wrong, %d alike, %d heap faults: %s",
              g_ncores, g_ncores == 1 ? "" : "s", (unsigned long)hbad, alike, hfaults,
              ok ? "ok" : hdone ? "WRONG" : "WRONG (not finished)");
    cmd_out(c, b);

    // the movers
    int all = st_wait(&g_st_done, ST_MOVERS, 120000);
    uint64_t ms = (pit_ticks() - t0) * 10;
    uint64_t moves = atomic_read64(&g_st_moves), wrong = atomic_read64(&g_st_wrong);
    int cores_seen = 0;
    for (int n = 0; n < SMP_MAX; n++) if (g_st_seen & (1ull << n)) cores_seen++;
    ok = all && moves == (uint64_t)ST_MOVERS * ST_ROUNDS && !wrong && cores_seen == g_ncores
         && atomic_read64(&g_st_logged) == (uint64_t)ST_MOVERS * (ST_ROUNDS / 1000);
    fails += !ok;
    ksnprintf(b, sizeof(b), "%lu moves by %d tasks between %d core%s in %lu ms, %lu on the wrong core, every core used: %s: %s",
              (unsigned long)moves, ST_MOVERS, g_ncores, g_ncores == 1 ? "" : "s", (unsigned long)ms,
              (unsigned long)wrong, cores_seen == g_ncores ? "yes" : "NO", ok ? "ok" : "WRONG");
    cmd_out(c, b);
    cmd_out(c, fails ? "selftest FAILED" : "selftest passed");
    kprintf("[smp] selftest %s: %lu moves between %d cores in %lu ms\n", fails ? "FAILED" : "passed",
            (unsigned long)moves, g_ncores, (unsigned long)ms);
}

// The Terminal's `cpu`: the cores; `cpu ping` wakes each and waits for
// its answer; `cpu cores N|all` (Administrators) sets how many are used
// from the next start; `cpu selftest` (Administrators) tests the
// scheduler across the cores.
void smp_cmd(cmd_ctx_t *c, int argc, char **argv) {
    char b[192];
    if (argc >= 2 && !strcmp(argv[1], "selftest")) {
        if (!users_caller_is_admin()) { cmd_out(c, "Access is denied: only an Administrator can do that."); return; }
        if (__atomic_exchange_n(&g_st_running, 1, __ATOMIC_ACQUIRE)) { cmd_out(c, "a selftest is running already"); return; }
        st_run(c);
        __atomic_store_n(&g_st_running, 0, __ATOMIC_RELEASE);
        return;
    }
    if (argc >= 2 && !strcmp(argv[1], "ping")) {
        if (g_ncores == 1) { cmd_out(c, "only core 0 runs: no other core to wake"); return; }
        for (int n = 1; n < g_ncores; n++) {
            uint64_t before = g_wakes[n];
            ipi(g_apic[n], ICR_FIXED | VEC_WAKE);
            for (int t = 0; t < 50 && g_wakes[n] == before; t++) task_sleep_ms(10);
            ksnprintf(b, sizeof(b), "core %d (APIC id %u): %s", n, g_apic[n], g_wakes[n] != before ? "woke up and answered" : "NO ANSWER");
            cmd_out(c, b);
        }
        return;
    }
    if (argc >= 2 && (!strcmp(argv[1], "net") || !strcmp(argv[1], "ioapic"))) {
        // v5.6 Phase 4: the network's own core, the I/O APIC (from the next start)
        int net = !strcmp(argv[1], "net");
        int on = argc >= 3 && !strcmp(argv[2], "on"), off = argc >= 3 && !strcmp(argv[2], "off");
        if (!on && !off) { cmd_out(c, net ? "usage: cpu net on|off  (the network on its own core; from the next start)"
                                          : "usage: cpu ioapic on|off  (device interrupts through the I/O APIC; from the next start)"); return; }
        if (!users_caller_is_admin()) { cmd_out(c, "Access is denied: only an Administrator can do that."); return; }
        if (cfg_save(net ? "net" : "ioapic", on ? (net ? "1" : "on") : (net ? "0" : "off")) < 0) { cmd_out(c, "could not save C:\\system\\cpu.cfg"); return; }
        kprintf("[smp] cpu.cfg: %s %s (from the next start)\n", net ? "net" : "ioapic", on ? "on" : "off");
        cmd_out(c, "saved: from the next start");
        return;
    }
    if (argc >= 2 && !strcmp(argv[1], "cores")) {
        if (argc < 3) { cmd_out(c, "usage: cpu cores 1..8 | cpu cores all  (from the next start)"); return; }
        if (!users_caller_is_admin()) { cmd_out(c, "Access is denied: only an Administrator can do that."); return; }
        int v = 0, ok = !strcmp(argv[2], "all");
        if (!ok) {
            for (const char *q = argv[2]; *q >= '0' && *q <= '9' && v < 1000; q++) v = v * 10 + (*q - '0');
            ok = v >= 1 && v <= SMP_MAX && argv[2][0] >= '0' && argv[2][0] <= '9';
        }
        if (!ok) { cmd_out(c, "usage: cpu cores 1..8 | cpu cores all  (from the next start)"); return; }
        char val[8];
        if (v) ksnprintf(val, sizeof(val), "%d", v); else strcpy(val, "all");
        if (cfg_save("cores", val) < 0) { cmd_out(c, "could not save C:\\system\\cpu.cfg"); return; }
        kprintf("[smp] cpu.cfg: %s (from the next start)\n", v ? (v == 1 ? "one core" : "fewer cores") : "all cores");
        if (v) ksnprintf(b, sizeof(b), "saved: from the next start at most %d core%s used", v, v == 1 ? " is" : "s are");
        else ksnprintf(b, sizeof(b), "saved: from the next start every core is used (at most %d)", SMP_MAX);
        cmd_out(c, b);
        return;
    }
    ksnprintf(b, sizeof(b), "%d core%s in this machine, %d running (at most %d are used; cpu.cfg: %s)",
              g_machine, g_machine == 1 ? "" : "s", g_ncores, SMP_MAX, g_limit ? (g_limit == 1 ? "cores=1" : "a limit") : "all");
    cmd_out(c, b);
    for (int n = 0; n < g_ncores; n++) {
        uint64_t sw, busy, idle;
        sched_core_stats(n, &sw, &busy, &idle);
        uint64_t all = busy + idle;
        while (all >> 53) { all >>= 1; busy >>= 1; }                   // busy * 1000 must not overflow (months of cycles)
        unsigned pm = all ? (unsigned)(busy * 1000 / all) : 0;           // busy, in tenths of a percent
        char use[64], now[TASK_NAME_MAX];
        ksnprintf(use, sizeof(use), "busy %u.%u%% since the start, %lu switches", pm / 10, pm % 10, (unsigned long)sw);
        sched_core_task(n, now, sizeof(now));
        if (n == 0) ksnprintf(b, sizeof(b), "  core 0  APIC id %-3u the kernel and the services; %s; now: %s", g_apic[0], use, now[0] ? now : "idle");
        else ksnprintf(b, sizeof(b), "  core %d  APIC id %-3u %s; woken %lu time%s; %s; took over %lu; now: %s", n, g_apic[n],
                       n != g_net_core ? "programs" : g_ncores == 2 ? "the network and programs" : "the network",
                       (unsigned long)g_wakes[n], g_wakes[n] == 1 ? "" : "s", use,
                       (unsigned long)sched_core_steals(n), now[0] ? now : "idle");
        cmd_out(c, b);
    }
    // v5.6 Phase 4
    if (g_ioapic_on) {
        int p = ksnprintf(b, sizeof(b), "interrupts (I/O APIC):");
        for (int n = 0; n < g_ncores && p < (int)sizeof(b) - 24; n++) {
            p += ksnprintf(b + p, sizeof(b) - p, " core %d", n);
            for (int irq = 0; irq < 16 && p < (int)sizeof(b) - 16; irq++) {
                uint64_t k = irq_count(n, irq);
                if (k) p += ksnprintf(b + p, sizeof(b) - p, " %d:%lu", irq, (unsigned long)k);
            }
            if (n + 1 < g_ncores) p += ksnprintf(b + p, sizeof(b) - p, ";");
        }
    } else ksnprintf(b, sizeof(b), "interrupts: the 8259 PIC, to core 0%s", g_ncores >= 2 && !g_cfg_ioapic ? " (cpu.cfg: ioapic=off)" : "");
    cmd_out(c, b);
    if (g_net_core) ksnprintf(b, sizeof(b), "network: on core %d; %lu moves through its gates; network code off its core: %lu",
                              g_net_core, (unsigned long)g_gate_hops, (unsigned long)g_net_off);
    else ksnprintf(b, sizeof(b), "network: on core 0 with everything else%s", g_ncores >= 2 && !g_cfg_net ? " (cpu.cfg: net=0)" : "");
    cmd_out(c, b);
}
