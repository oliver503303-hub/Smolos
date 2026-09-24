// SmolOS Server — more than one core (v5.6).
//
// Phase 1 (docs/SERVER_V56_PLAN.md): the cores start and sleep. At boot,
// once C: is up (C:\system\cpu.cfg may say how many cores to use), the
// ACPI MADT lists the machine's cores. At most SMP_MAX (8) of them run;
// the rest are never started, so a VM given more costs its host nothing.
// Each other core gets a startup page at 0x7000 (ap_boot.asm) that takes
// it to long mode on the kernel's page tables; ap_main() then loads its
// own TSS (the core's number: cpu_id()) and the IDT, turns on its local
// APIC and sleeps in HLT. An inter-core interrupt (VEC_WAKE) wakes it.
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

#define VEC_WAKE       0xF0                // wake a sleeping core (`cpu ping` counts them)
#define VEC_SPURIOUS   0xFF

#define TRAMP_BASE     0x7000              // the startup page (ap_boot.asm)
#define AP_STACK       (16 * 1024)
#define CFG_PATH       "/system/cpu.cfg"

typedef struct { uint64_t cr3, efer, stack, core, entry; } ap_params_t;   // ap_boot.asm's block
extern uint8_t ap_tramp_start[], ap_tramp_end[], ap_tramp_params[];
extern const void *acpi_table(const char *sig, uint32_t *len);            // acpi.c
extern void cpu_init_ap(void);                                           // cpu.c

static volatile uint32_t *g_lapic;          // the local APIC's registers (xAPIC; each core reaches its own)
static int      g_ncores = 1;               // cores running
static int      g_machine = 1;              // cores the machine has (enabled in the MADT)
static int      g_limit;                    // cpu.cfg: at most this many (0 = as many as there are)
static uint8_t  g_apic[SMP_MAX];            // core -> local APIC id
static volatile int      g_up[SMP_MAX];     // the core reached ap_main
static volatile uint64_t g_wakes[SMP_MAX];  // VEC_WAKE interrupts it took
static uint32_t g_ioapic_pa, g_ioapic_gsi;  // the I/O APIC (Phase 4)
static int      g_overrides;                // interrupt source overrides in the MADT
static uint64_t g_timer_hz;                 // the local APIC timer's rate, divide by 16 (Phase 3 uses it)

int smp_cores(void) { return g_ncores; }
int smp_machine_cores(void) { return g_machine; }

static uint32_t lapic_rd(uint32_t r) { return g_lapic[r / 4]; }
static void lapic_wr(uint32_t r, uint32_t v) { g_lapic[r / 4] = v; }
void lapic_eoi(void) { if (g_lapic) lapic_wr(LAPIC_EOI, 0); }

// an inter-core interrupt to the core with that APIC id
static void ipi(uint8_t apic, uint32_t lo) {
    uint64_t fl = irq_save_cli();
    for (int i = 0; i < 1000000 && (lapic_rd(LAPIC_ICR_LO) & ICR_PENDING); i++) __asm__ __volatile__("pause");
    lapic_wr(LAPIC_ICR_HI, (uint32_t)apic << 24);
    lapic_wr(LAPIC_ICR_LO, lo);
    irq_restore(fl);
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
    while (!g_up[n] && pit_ticks() < end) __asm__ __volatile__("pause");
    return g_up[n];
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
        } else if (type == 2 && l >= 10) {
            g_overrides++;
        }
        o += l;
    }
    g_machine = total + (seen_boot ? 0 : 1);
    return n;
}

// C:\system\cpu.cfg: "cores=N" (1..8) or "cores=all" (the default)
static int cfg_limit(void) {
    char buf[96];
    uint32_t old = cred_enter_system();
    int64_t n = vfs_read_file(CFG_PATH, buf, sizeof(buf) - 1);
    cred_leave(old);
    if (n <= 0) return 0;
    buf[n] = 0;
    for (char *p = buf; *p; ) {
        char *e = p;
        while (*e && *e != '\n') e++;
        if (!strncmp(p, "cores=", 6)) {
            int v = 0;
            for (char *q = p + 6; q < e && *q >= '0' && *q <= '9' && v < 1000; q++) v = v * 10 + (*q - '0');
            return v >= 1 && v <= SMP_MAX ? v : 0;
        }
        p = *e ? e + 1 : e;
    }
    return 0;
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
    __sync_synchronize();
    g_up[n] = 1;
    // sleep until woken (sti takes effect after hlt begins: no lost wake-up)
    for (;;) __asm__ __volatile__("sti; hlt; cli" ::: "memory");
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
    for (int k = 0; k < 2 && !g_up[n]; k++) {
        ipi(id, ICR_STARTUP | (TRAMP_BASE >> 12));
        wait_up(n, k == 0 ? 2 : 100);                                    // 10..20 ms, then up to a second
    }
    if (g_up[n]) return 0;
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
    g_limit = cfg_limit();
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
    for (int i = 1; i < want; i++) {
        g_apic[g_ncores] = ids[i];
        if (start_core(g_ncores) == 0) {
            kprintf("[smp] core %d started (APIC id %u)\n", g_ncores, ids[i]);
            g_ncores++;
        } else {
            kprintf("[smp] the core with APIC id %u did not start: left out\n", ids[i]);
        }
    }
    kprintf("[smp] %d cores running: core 0 does the work, the other%s sleep%s until woken\n",
            g_ncores, g_ncores == 2 ? "" : "s", g_ncores == 2 ? "s" : "");
}

// From isr_dispatch: an inter-core interrupt (vectors 0xF0..0xFF), on
// whichever core took it.
void smp_ipi(uint64_t vector) {
    if (vector == VEC_SPURIOUS) return;                  // a spurious one gets no EOI
    int n = cpu_id();
    if (vector == VEC_WAKE && n < SMP_MAX) g_wakes[n]++;
    lapic_eoi();
}

// The Terminal's `cpu`: the cores; `cpu ping` wakes each and waits for
// its answer; `cpu cores N|all` (Administrators) sets how many are used
// from the next start.
void smp_cmd(cmd_ctx_t *c, int argc, char **argv) {
    char b[128];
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
    if (argc >= 2 && !strcmp(argv[1], "cores")) {
        if (argc < 3) { cmd_out(c, "usage: cpu cores 1..8 | cpu cores all  (from the next start)"); return; }
        if (!users_caller_is_admin()) { cmd_out(c, "Access is denied: only an Administrator can do that."); return; }
        int v = 0, ok = !strcmp(argv[2], "all");
        if (!ok) {
            for (const char *q = argv[2]; *q >= '0' && *q <= '9' && v < 1000; q++) v = v * 10 + (*q - '0');
            ok = v >= 1 && v <= SMP_MAX && argv[2][0] >= '0' && argv[2][0] <= '9';
        }
        if (!ok) { cmd_out(c, "usage: cpu cores 1..8 | cpu cores all  (from the next start)"); return; }
        ksnprintf(b, sizeof(b), v ? "cores=%d\n" : "cores=all\n", v);
        uint32_t old = cred_enter_system();
        int r = vfs_write_file(CFG_PATH, b, strlen(b));
        cred_leave(old);
        if (r < 0) { cmd_out(c, "could not save C:\\system\\cpu.cfg"); return; }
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
        if (n == 0) ksnprintf(b, sizeof(b), "  core 0  APIC id %-3u the kernel, the programs and the services", g_apic[0]);
        else ksnprintf(b, sizeof(b), "  core %d  APIC id %-3u sleeping (woken %lu time%s)", n, g_apic[n],
                       (unsigned long)g_wakes[n], g_wakes[n] == 1 ? "" : "s");
        cmd_out(c, b);
    }
}
