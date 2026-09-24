// SmolOS - CPUID-based CPU identification + memory protection bring-up.
//
// v1.2: cpu_init also flips on the CPU's privilege-mode safety nets:
//   - CR0.WP forbids ring 0 stores to read-only kernel pages, so a
//     kernel typo that would have silently rewritten .rodata now faults.
//   - EFER.NXE makes the page-table NX bit live; data pages can be
//     marked non-executable.
//   - CR4.SMEP traps a kernel jump into a userspace page (PTE_US=1).
//     SMAP is detected and reported but not enforced — the syscall
//     dispatcher reads userspace buffers directly and would need
//     STAC/CLAC wrappers around every access; that's a follow-up.

#include "kernel.h"
#include "io.h"

static void cpuid(uint32_t leaf, uint32_t sub,
                  uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    uint32_t ra, rb, rc, rd;
    __asm__ __volatile__("cpuid"
                         : "=a"(ra), "=b"(rb), "=c"(rc), "=d"(rd)
                         : "a"(leaf), "c"(sub));
    if (a) *a = ra;
    if (b) *b = rb;
    if (c) *c = rc;
    if (d) *d = rd;
}

static char g_vendor[13];
static char g_brand[49];
static uint32_t g_features_ecx;
static uint32_t g_features_edx;
static uint32_t g_max_ext_leaf;
static uint32_t g_features7_ebx;            // CPUID leaf 7 ECX=0 EBX
static int      g_have_smep;
static int      g_have_smap;
static int      g_have_nx;

static void put4(char *dst, uint32_t v) {
    dst[0] = (char)( v        & 0xFF);
    dst[1] = (char)((v >> 8)  & 0xFF);
    dst[2] = (char)((v >> 16) & 0xFF);
    dst[3] = (char)((v >> 24) & 0xFF);
}

void cpu_init(void) {
    uint32_t a, b, c, d;

    cpuid(0, 0, &a, &b, &c, &d);
    put4(g_vendor + 0, b);
    put4(g_vendor + 4, d);
    put4(g_vendor + 8, c);
    g_vendor[12] = 0;

    cpuid(1, 0, &a, &b, &c, &d);
    g_features_ecx = c;
    g_features_edx = d;

    cpuid(0x80000000, 0, &g_max_ext_leaf, 0, 0, 0);
    if (g_max_ext_leaf >= 0x80000004) {
        for (int i = 0; i < 3; i++) {
            cpuid(0x80000002 + i, 0, &a, &b, &c, &d);
            put4(g_brand + 16 * i + 0,  a);
            put4(g_brand + 16 * i + 4,  b);
            put4(g_brand + 16 * i + 8,  c);
            put4(g_brand + 16 * i + 12, d);
        }
        g_brand[48] = 0;
    } else {
        const char *s = "Unknown 64-bit CPU";
        int i = 0;
        while (s[i] && i < 48) { g_brand[i] = s[i]; i++; }
        g_brand[i] = 0;
    }

    // Trim leading spaces from brand (Intel pads it).
    int s = 0;
    while (g_brand[s] == ' ') s++;
    if (s > 0) {
        int j = 0;
        while (g_brand[s + j]) { g_brand[j] = g_brand[s + j]; j++; }
        g_brand[j] = 0;
    }

    kprintf("[cpu] vendor='%s' brand='%s'\n", g_vendor, g_brand);

    // CPUID leaf 0x80000001 EDX bit 20 = NX. This is universally present
    // on long-mode-capable CPUs but check anyway.
    if (g_max_ext_leaf >= 0x80000001) {
        uint32_t ea, eb, ec, ed;
        cpuid(0x80000001, 0, &ea, &eb, &ec, &ed);
        g_have_nx = (ed >> 20) & 1;
    }

    // CPUID leaf 7, sub-leaf 0: SMEP (bit 7), SMAP (bit 20).
    {
        uint32_t a7, b7 = 0, c7, d7;
        cpuid(0, 0, &a7, &b7, &c7, &d7);
        if (a7 >= 7) {
            cpuid(7, 0, &a7, &b7, &c7, &d7);
            g_features7_ebx = b7;
            g_have_smep = (b7 >> 7) & 1;
            g_have_smap = (b7 >> 20) & 1;
        }
    }

    // -------- Turn on the protections we actually want enforced. --------
    // CR0.WP: kernel writes obey page R/W bits. We map kernel pages RW
    // today, so this is a no-op in normal operation but catches typo
    // bugs that hit a future read-only mapping.
    {
        uint64_t cr0;
        __asm__ __volatile__("mov %%cr0, %0" : "=r"(cr0));
        cr0 |= (1ULL << 16);            // WP
        __asm__ __volatile__("mov %0, %%cr0" :: "r"(cr0));
    }

    // EFER.NXE: enable interpretation of the NX bit in PTEs. We don't
    // mark anything NX yet, so this just unblocks future use.
    if (g_have_nx) {
        uint64_t efer = rdmsr(0xC0000080);
        efer |= (1ULL << 11);           // NXE
        wrmsr(0xC0000080, efer);
    }

    // CR4: SMEP if available. SMAP we deliberately leave OFF — see top
    // of file: enforcing it would require STAC/CLAC around every
    // sys_write/fsread userspace buffer access, and bricking the
    // existing syscall path is a worse stability outcome than the
    // bug class SMAP catches.
    if (g_have_smep) {
        uint64_t cr4;
        __asm__ __volatile__("mov %%cr4, %0" : "=r"(cr4));
        cr4 |= (1ULL << 20);            // SMEP
        __asm__ __volatile__("mov %0, %%cr4" :: "r"(cr4));
    }

    kprintf("[cpu] prot: WP=on NXE=%s SMEP=%s SMAP=%s\n",
            g_have_nx ? "on"   : "n/a",
            g_have_smep ? "on" : "n/a",
            g_have_smap ? "detected,off" : "n/a");
}

// v5.6: on another core (srv_smp.c): the protections core 0 turned on
// (CR0.WP, SMEP); EFER.NXE came with its startup page
void cpu_init_ap(void) {
    uint64_t cr0;
    __asm__ __volatile__("mov %%cr0, %0" : "=r"(cr0));
    cr0 |= (1ULL << 16);                // WP
    __asm__ __volatile__("mov %0, %%cr0" :: "r"(cr0));
    if (g_have_smep) {
        uint64_t cr4;
        __asm__ __volatile__("mov %%cr4, %0" : "=r"(cr4));
        cr4 |= (1ULL << 20);            // SMEP
        __asm__ __volatile__("mov %0, %%cr4" :: "r"(cr4));
    }
}

const char *cpu_vendor(void) { return g_vendor; }
const char *cpu_brand(void)  { return g_brand;  }

int cpu_has_sse(void)    { return (g_features_edx >> 25) & 1; }
int cpu_has_sse2(void)   { return (g_features_edx >> 26) & 1; }
int cpu_has_avx(void)    { return (g_features_ecx >> 28) & 1; }
int cpu_has_rdrand(void) { return (g_features_ecx >> 30) & 1; }
int cpu_has_hypervisor(void) { return (g_features_ecx >> 31) & 1; }
int cpu_has_smep(void)   { return g_have_smep; }
int cpu_has_smap(void)   { return g_have_smap; }
int cpu_has_nx(void)     { return g_have_nx; }
