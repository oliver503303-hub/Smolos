// SmolOS - CPUID-based CPU identification.

#include "kernel.h"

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
}

const char *cpu_vendor(void) { return g_vendor; }
const char *cpu_brand(void)  { return g_brand;  }

int cpu_has_sse(void)    { return (g_features_edx >> 25) & 1; }
int cpu_has_sse2(void)   { return (g_features_edx >> 26) & 1; }
int cpu_has_avx(void)    { return (g_features_ecx >> 28) & 1; }
int cpu_has_rdrand(void) { return (g_features_ecx >> 30) & 1; }
int cpu_has_hypervisor(void) { return (g_features_ecx >> 31) & 1; }
