// SmolOS - random number generator. Uses RDRAND when available, falls
// back to a 64-bit LCG seeded from the RTC + PIT.

#include "kernel.h"

extern int cpu_has_rdrand(void);

static uint64_t g_state = 0x9E3779B97F4A7C15ULL;

static int rdrand64(uint64_t *out) {
    uint64_t v;
    uint8_t  ok;
    __asm__ __volatile__("rdrand %0; setc %1"
                         : "=r"(v), "=qm"(ok));
    if (!ok) return 0;
    *out = v;
    return 1;
}

void rand_seed(uint64_t s) {
    g_state ^= s + 0x9E3779B97F4A7C15ULL + (g_state << 6) + (g_state >> 2);
    if (g_state == 0) g_state = 0xDEADBEEFCAFEBABEULL;
}

uint64_t rand64(void) {
    uint64_t v;
    if (cpu_has_rdrand() && rdrand64(&v)) return v;
    g_state ^= g_state << 13;
    g_state ^= g_state >> 7;
    g_state ^= g_state << 17;
    return g_state;
}

uint32_t rand32(void) {
    return (uint32_t)(rand64() >> 11);
}

uint32_t rand_range(uint32_t lo, uint32_t hi) {
    if (hi <= lo) return lo;
    return lo + (rand32() % (hi - lo));
}

void rand_init(void) {
    rtc_time_t t;
    rtc_read(&t);
    uint64_t s = ((uint64_t)t.year << 48) ^ ((uint64_t)t.month << 40) ^
                 ((uint64_t)t.day << 32)  ^ ((uint64_t)t.hour << 24) ^
                 ((uint64_t)t.minute << 16) ^ ((uint64_t)t.second << 8) ^
                 pit_ticks();
    rand_seed(s);
    kprintf("[rand] seeded (rdrand=%d)\n", cpu_has_rdrand());
}
