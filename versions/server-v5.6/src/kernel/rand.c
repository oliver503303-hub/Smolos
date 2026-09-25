// SmolOS — kernel random numbers (v5.1: a real CSPRNG).
//
// Before v5.1 rand64() was RDRAND when the CPU had it and otherwise a
// xorshift seeded from the RTC: predictable to anyone who knew the boot
// time. That was fine for games; it is not fine for SSH host keys, NTLM
// challenges or TCP initial sequence numbers.
//
// Now:
//   entropy pool  a SHA-512 state (OpenBSD sha2.c, vendored from OpenSSH).
//                 Fed at boot with TSC jitter around port I/O, the RTC,
//                 RDRAND/RDSEED when present; afterwards with the TSC of
//                 every hardware interrupt (a lock-free ring per core
//                 filled in IRQ context, folded into the pool from task
//                 context).
//   generator     the construction of OpenBSD's arc4random(): ChaCha20
//                 (the same chacha_private.h) keystream in a 1 KiB buffer,
//                 re-keyed from its own output after every refill ("fast
//                 key erasure": a later compromise does not reveal earlier
//                 output), re-stirred from the pool after ~1 MiB or 10 s.
//
// rand_entropy_ready() says whether the pool has seen enough unpredictable
// input for long-term keys (RDRAND, or 64 non-timer interrupts).
//
// v5.6 Phase 4: any core may ask for random bytes (the network's core for
// TCP sequence numbers and IP ids, core 0 for password salts and
// getrandom), so the pool and the generator are used only under the
// spinlock "rand" (interrupts off on this core while it is held; two
// cores must never hand out the same keystream). It is a leaf: nothing
// under it takes another lock. An interrupt only writes its own core's
// ring (no lock); the count of interrupts is atomic. tools/test_rand_mt.c
// runs this file on the host with real threads under ThreadSanitizer.

#include "kernel.h"
#include "io.h"
#include "spinlock.h"
#include "includes.h"                        // lib/crypto/compat: SHA2 + explicit_bzero
#include "openbsd-compat/chacha_private.h"   // static ChaCha20, as in arc4random.c

extern int cpu_has_rdrand(void);

#define KEYSZ   32
#define IVSZ    8
#define RSBUFSZ (16 * 64)
#define REKEY_BASE (1024 * 1024)

static SHA2_CTX   g_pool;
static chacha_ctx g_cc;
static uint8_t    g_buf[RSBUFSZ];
static size_t     g_have;               // unused keystream bytes at the end of g_buf
static size_t     g_count;              // bytes until the next stir
static uint64_t   g_last_stir_tick;
static int        g_ready;              // generator keyed
static int        g_pool_ok;            // SHA512Init done (callers before rand_init() still get a sane pool)
static spinlock_t g_rand_lock = SPINLOCK_INIT("rand");   // v5.6: all of the above

// IRQ-context entropy: a ring of 32-bit words per core that its IRQ path
// XORs into (v5.6: one writer each, the core's own interrupts; read with
// relaxed atomics, which cost nothing on x86).
static uint32_t   g_ring[SMP_MAX][16];
static uint32_t   g_ri[SMP_MAX];
static uint32_t   g_events;             // non-timer interrupts seen (atomic: every core adds)
static uint32_t   g_folded;             // events already folded into the pool (under the lock)

static inline uint64_t rdtsc(void) {
    uint32_t lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}
static int rdrand64(uint64_t *out) {
    uint64_t v; uint8_t ok;
    __asm__ __volatile__("rdrand %0; setc %1" : "=r"(v), "=qm"(ok));
    if (!ok) return 0;
    *out = v;
    return 1;
}

// Called for every hardware interrupt (irq.c), IRQs off. Cheap by design.
// v5.6: into this core's ring (SPIN_CPU(): cpu_id(), a thread in the host
// test); interrupts are off, so the core stays the same throughout.
void rand_add_irq(uint32_t irq) {
    uint64_t t = rdtsc();
    int c = SPIN_CPU();
    uint32_t i = __atomic_load_n(&g_ri[c], __ATOMIC_RELAXED);
    __atomic_store_n(&g_ri[c], i + 1, __ATOMIC_RELAXED);
    uint32_t v = (uint32_t)t ^ (uint32_t)(t >> 29) ^ (irq << 24);
    uint32_t w = __atomic_load_n(&g_ring[c][i & 15], __ATOMIC_RELAXED);
    __atomic_store_n(&g_ring[c][i & 15], ((w << 7) | (w >> 25)) ^ (v * 0x9E3779B1u), __ATOMIC_RELAXED);
    if (irq != 0) __atomic_fetch_add(&g_events, 1, __ATOMIC_RELAXED);
}

// (under the lock)
static void pool_init_once(void) { if (!g_pool_ok) { SHA512Init(&g_pool); g_pool_ok = 1; } }

void rand_add(const void *data, size_t n) {
    uint64_t fl = spin_lock_irqsave(&g_rand_lock);
    pool_init_once();
    SHA512Update(&g_pool, (const uint8_t *)data, n);
    spin_unlock_irqrestore(&g_rand_lock, fl);
}

// Fold interrupt entropy (v5.6: every core's ring), the TSC and RDRAND
// into the pool. Under the lock.
static void harvest(void) {
    pool_init_once();
    uint32_t ring[16];
    uint64_t ri = 0;
    for (int c = 0; c < SMP_MAX; c++) {
        for (int i = 0; i < 16; i++) ring[i] = __atomic_load_n(&g_ring[c][i], __ATOMIC_RELAXED);
        SHA512Update(&g_pool, (const uint8_t *)ring, sizeof(ring));
        ri += __atomic_load_n(&g_ri[c], __ATOMIC_RELAXED);
    }
    uint32_t ev = __atomic_load_n(&g_events, __ATOMIC_RELAXED);
    uint64_t extra[6];
    extra[0] = rdtsc(); extra[1] = ri; extra[2] = ev; extra[3] = pit_ticks();
    extra[4] = extra[5] = 0;
    if (cpu_has_rdrand()) { rdrand64(&extra[4]); rdrand64(&extra[5]); }
    SHA512Update(&g_pool, (const uint8_t *)extra, sizeof(extra));
    g_folded = ev;
    explicit_bzero(ring, sizeof(ring));
}

// arc4random's _rs_rekey: refill the buffer, XOR in optional data, take
// the first KEYSZ+IVSZ bytes as the next key and erase them.
static void rekey(const uint8_t *dat, size_t datlen) {
    memset(g_buf, 0, sizeof(g_buf));
    chacha_encrypt_bytes(&g_cc, g_buf, g_buf, sizeof(g_buf));
    if (dat) {
        size_t m = datlen < KEYSZ + IVSZ ? datlen : KEYSZ + IVSZ;
        for (size_t i = 0; i < m; i++) g_buf[i] ^= dat[i];
    }
    chacha_keysetup(&g_cc, g_buf, KEYSZ * 8);
    chacha_ivsetup(&g_cc, g_buf + KEYSZ);
    memset(g_buf, 0, KEYSZ + IVSZ);
    g_have = sizeof(g_buf) - KEYSZ - IVSZ;
}

// arc4random's _rs_stir, with the pool standing in for getentropy().
static void stir(void) {
    harvest();
    SHA2_CTX snap = g_pool;
    uint8_t digest[64];
    SHA512Final(digest, &snap);
    // chain the pool so the next digest depends on this one
    SHA512Update(&g_pool, digest, sizeof(digest));
    if (!g_ready) {
        chacha_keysetup(&g_cc, digest, KEYSZ * 8);
        chacha_ivsetup(&g_cc, digest + KEYSZ);
        g_ready = 1;
    }
    rekey(digest, KEYSZ + IVSZ);
    explicit_bzero(digest, sizeof(digest));
    explicit_bzero(&snap, sizeof(snap));
    g_have = 0;
    memset(g_buf, 0, sizeof(g_buf));
    uint32_t fuzz = 0;
    chacha_encrypt_bytes(&g_cc, (uint8_t *)&fuzz, (uint8_t *)&fuzz, sizeof(fuzz));
    g_count = REKEY_BASE + (fuzz % REKEY_BASE);
    g_last_stir_tick = pit_ticks();
}

void rand_bytes(void *out, size_t n) {
    uint8_t *p = (uint8_t *)out;
    uint64_t fl = spin_lock_irqsave(&g_rand_lock);
    if (!g_ready || g_count <= n || pit_ticks() - g_last_stir_tick > 1000 ||
        (__atomic_load_n(&g_events, __ATOMIC_RELAXED) - g_folded) >= 64)
        stir();
    g_count = g_count > n ? g_count - n : 0;
    while (n > 0) {
        if (g_have > 0) {
            size_t m = n < g_have ? n : g_have;
            uint8_t *ks = g_buf + sizeof(g_buf) - g_have;
            memcpy(p, ks, m);
            memset(ks, 0, m);
            p += m; n -= m; g_have -= m;
        }
        if (g_have == 0) rekey(0, 0);
    }
    spin_unlock_irqrestore(&g_rand_lock, fl);
}

uint64_t rand64(void) { uint64_t v; rand_bytes(&v, sizeof(v)); return v; }
uint32_t rand32(void) { uint32_t v; rand_bytes(&v, sizeof(v)); return v; }

// Unbiased: reject the top sliver of the 32-bit range (arc4random_uniform).
uint32_t rand_range(uint32_t lo, uint32_t hi) {
    if (hi <= lo) return lo;
    uint32_t span = hi - lo, min = (uint32_t)(-span) % span, r;
    do r = rand32(); while (r < min);
    return lo + r % span;
}

// Kept for old callers: extra (non-secret) input.
void rand_seed(uint64_t s) { rand_add(&s, sizeof(s)); }

// For the vendored crypto code (crypto_api.h's randombytes).
void arc4random_buf(void *buf, size_t n) { rand_bytes(buf, n); }
uint32_t arc4random(void) { return rand32(); }

int rand_entropy_ready(void) { return cpu_has_rdrand() || __atomic_load_n(&g_events, __ATOMIC_RELAXED) >= 64; }
uint32_t rand_irq_events(void) { return __atomic_load_n(&g_events, __ATOMIC_RELAXED); }

void rand_init(void) {
    rtc_time_t t;
    rtc_read(&t);
    rand_add(&t, sizeof(t));
    uint64_t v = rdtsc();
    rand_add(&v, sizeof(v));
    // TSC jitter: time 1024 slow port reads (CMOS status, keyboard
    // controller). On hardware and under emulation their latency varies
    // from read to read; every delta goes into the pool.
    for (int i = 0; i < 1024; i++) {
        uint64_t a = rdtsc();
        outb(0x70, 0x0A); (void)inb(0x71);
        (void)inb(0x64);
        uint64_t b = rdtsc();
        uint64_t d[2] = { b - a, b };
        rand_add(d, sizeof(d));
    }
    int hw = 0;
    if (cpu_has_rdrand()) {
        for (int i = 0; i < 16; i++) if (rdrand64(&v)) { rand_add(&v, sizeof(v)); hw++; }
    }
    uint64_t fl = spin_lock_irqsave(&g_rand_lock);
    stir();
    spin_unlock_irqrestore(&g_rand_lock, fl);
    kprintf("[rand] ChaCha20 CSPRNG seeded (rdrand=%d, %d hw words, TSC jitter x1024)\n", cpu_has_rdrand(), hw);
}
