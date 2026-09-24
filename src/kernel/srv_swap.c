// SmolOS Server v5.6 Phase 6: the encrypted swap file.
//
// When memory runs short, the pager (a kernel task on core 0) moves pages
// of programs that were not used lately to C:\system\swapfile, and a page
// comes back when its program touches it again (its page fault, or a
// system call's pointer check: srv_mm.c).
//
// The file is made (or used again) once C: is up: its clusters are
// allocated without being written (fat_prealloc) and nobody may open,
// delete or rename it (vfs.c); from then on the swap reads and writes its
// sectors itself, never through the FAT code. Its size comes from
// C:\system\memory.cfg: swap=auto (the default: as much as the memory,
// 64 MiB to 1 GiB, at most a quarter of C:'s free space, and C: keeps at
// least a tenth of itself and 256 MiB free), swap=off, or swap=N (MiB).
//
// Every page is sealed before it is written: ChaCha20 with a key drawn
// from the kernel's random generator at every start (so what an earlier
// start wrote cannot be read), the nonce being the slot's number and a
// count of the writes to that slot (never used twice), and a Poly1305 tag
// kept in memory: a page that comes back changed (a disk error, or someone
// writing to the file from outside) is found out, and its program is ended
// instead of running on with the wrong page. The ChaCha20 and Poly1305 are
// OpenSSH's, as in its chacha20-poly1305 cipher (lib/crypto/openssh,
// unchanged).
//
// A page leaves memory like this (the pager, with the program's mm_lock):
// the clock hand passes the program's pages; one used since the last pass
// (the Accessed bit) gets another round, one not used is a victim unless it
// is pinned (a system call is using it) or shared; its page-table entry is
// swapped for "on its way" with a compare-and-swap (a pin in between wins),
// every core drops its cached copy of the entry (smp_tlb_shootdown), the
// page is sealed and written, and only then is the frame freed and the
// entry made to name the slot. A write that fails puts the page back.
// Nothing here allocates memory, and the pager never waits for memory,
// for vlock or for another program's lock (it only tries them).
#include "kernel.h"
#include "proc_int.h"
#include "spinlock.h"
#include "vfs.h"
#include "fat32.h"
#include "mm.h"
#include "bcache.h"
#include "includes.h"
#include "openbsd-compat/chacha_private.h"
#include "poly1305.h"

#define PG          4096ULL
#define SLOT_SECS   8
#define EXT_MAX     64
#define BATCH       16
#define CHUNK       256                     // slots a metadata chunk covers
#define SCAN        512                     // entries the clock hand passes under one lock
#define SWAP_MAX_MIB 1024
#define NONE        (~0ULL)

#define PTE_P      0x001ULL
#define PTE_RW     0x002ULL
#define PTE_US     0x004ULL
#define PTE_A      0x020ULL
#define PTE_D      0x040ULL
#define PTE_SHARED (1ULL << 9)
#define PTE_PIN    (1ULL << 10)
#define PTE_SWAP   (1ULL << 11)
#define PTE_NX     (1ULL << 63)
#define PTE_ADDR   0x000FFFFFFFFFF000ULL
#define SLOT_OF(e) (((e) >> 12) & 0xFFFFFFFFULL)
#define KEEP_BITS  (PTE_RW | PTE_US | PTE_NX)   // what a page in the swap file keeps of its entry

typedef struct { uint32_t gen[CHUNK]; uint8_t tag[CHUNK][16]; } meta_t;

static spinlock_t g_slock = SPINLOCK_INIT("swap");     // (a leaf: the slot maps and counts)
static volatile int g_on;
static char     g_why[160] = "it has not started yet";
static int      g_cfg = -1;                 // memory.cfg: -1 auto, 0 off, else MiB
static fat_extent_t g_ext[EXT_MAX];
static uint64_t g_ext_start[EXT_MAX];       // each run's first sector in the file
static int      g_next;
static uint64_t g_slots, g_nused, g_nbad, g_cursor;
static uint8_t *g_used, *g_bad;             // a bit per slot
static meta_t **g_meta;
static uint8_t  g_key[32];
static uint8_t *g_bounce;                   // BATCH pages (the pager's; the self-check's before it runs)
static task_t  *g_pager;
static volatile int g_want;
static uint64_t g_outs, g_ins, g_errors, g_damaged;
static int      g_err_row;
static int      g_hand_proc;                // the clock hand: which program ...
static uint64_t g_hand_va;                  // ... and where in it

// ---------------------------------------------------------------- slots
static int bit(const uint8_t *m, uint64_t i) { return (m[i >> 3] >> (i & 7)) & 1; }
static void bit_set(uint8_t *m, uint64_t i) { m[i >> 3] |= (uint8_t)(1u << (i & 7)); }
static void bit_clr(uint8_t *m, uint64_t i) { m[i >> 3] &= (uint8_t)~(1u << (i & 7)); }

static uint64_t slot_alloc(void) {
    uint64_t fl = spin_lock_irqsave(&g_slock);
    for (uint64_t n = 0; n < g_slots; n++) {
        uint64_t s = (g_cursor + n) % g_slots;
        if (!bit(g_used, s) && !bit(g_bad, s)) {
            bit_set(g_used, s);
            g_nused++;
            g_cursor = s + 1;
            spin_unlock_irqrestore(&g_slock, fl);
            return s;
        }
    }
    spin_unlock_irqrestore(&g_slock, fl);
    return NONE;
}
static void slot_free(uint64_t s) {
    if (s >= g_slots) return;
    uint64_t fl = spin_lock_irqsave(&g_slock);
    if (bit(g_used, s)) { bit_clr(g_used, s); g_nused--; }
    spin_unlock_irqrestore(&g_slock, fl);
}
// never used again this start (a write failed on it, it came back damaged,
// or its write count would wrap)
static void slot_retire(uint64_t s) {
    if (s >= g_slots) return;
    uint64_t fl = spin_lock_irqsave(&g_slock);
    if (bit(g_used, s)) { bit_clr(g_used, s); g_nused--; }
    if (!bit(g_bad, s)) { bit_set(g_bad, s); g_nbad++; }
    spin_unlock_irqrestore(&g_slock, fl);
}
static meta_t *meta(uint64_t s) { return g_meta[s / CHUNK]; }

// the disk sectors of slot s: up to SLOT_SECS pieces (a slot may span two
// runs of the file). How many, or -1.
static int slot_pieces(uint64_t s, uint32_t lba[SLOT_SECS], uint32_t cnt[SLOT_SECS]) {
    uint64_t fs = s * SLOT_SECS;
    int i = 0, n = 0;
    uint32_t done = 0;
    while (i < g_next && g_ext_start[i] + g_ext[i].sectors <= fs) i++;
    while (done < SLOT_SECS && i < g_next) {
        uint64_t off = fs + done - g_ext_start[i];
        uint32_t k = (uint32_t)(g_ext[i].sectors - off);
        if (k > SLOT_SECS - done) k = SLOT_SECS - done;
        lba[n] = g_ext[i].lba + (uint32_t)off;
        cnt[n] = k;
        n++;
        done += k;
        i++;
    }
    return done == SLOT_SECS ? n : -1;
}
static int slot_io(uint64_t s, uint8_t *buf, int write) {
    uint32_t lba[SLOT_SECS], cnt[SLOT_SECS];
    int n = slot_pieces(s, lba, cnt);
    if (n < 0) return -1;
    for (int k = 0, off = 0; k < n; off += (int)cnt[k] * 512, k++) {
        int r = write ? ata_write_sectors_noflush(lba[k], cnt[k], buf + off) : ata_read_sectors(lba[k], cnt[k], buf + off);
        if (r != (int)cnt[k]) return -1;
    }
    return 0;
}

// ---------------------------------------------------------------- sealing
// ChaCha20 keyed with this start's key, nonce = slot || its write count;
// the first 64 bytes of key stream give Poly1305's one-time key and the
// page is encrypted from the next block on (as OpenSSH's
// chacha20-poly1305). seal: the page encrypted in place and its tag.
static void stream_setup(chacha_ctx *c, uint64_t s, uint32_t gen, uint8_t polykey[64]) {
    uint8_t iv[8];
    uint32_t s32 = (uint32_t)s;
    memcpy(iv, &s32, 4);
    memcpy(iv + 4, &gen, 4);
    chacha_keysetup(c, g_key, 256);
    chacha_ivsetup(c, iv);
    memset(polykey, 0, 64);
    chacha_encrypt_bytes(c, polykey, polykey, 64);
}
static void seal(uint64_t s, uint32_t gen, uint8_t *page, uint8_t tag[16]) {
    chacha_ctx c;
    uint8_t pk[64];
    stream_setup(&c, s, gen, pk);
    chacha_encrypt_bytes(&c, page, page, PG);
    poly1305_auth(tag, page, PG, pk);
    explicit_bzero(pk, sizeof(pk));
    explicit_bzero(&c, sizeof(c));
}
// the page checked against its tag and decrypted in place; -1: it changed
static int unseal(uint64_t s, uint32_t gen, uint8_t *page, const uint8_t tag[16]) {
    chacha_ctx c;
    uint8_t pk[64], t[16];
    stream_setup(&c, s, gen, pk);
    poly1305_auth(t, page, PG, pk);
    int bad = timingsafe_bcmp(t, tag, 16) != 0;
    if (!bad) chacha_encrypt_bytes(&c, page, page, PG);
    explicit_bzero(pk, sizeof(pk));
    explicit_bzero(&c, sizeof(c));
    return bad ? -1 : 0;
}

// ---------------------------------------------------------------- public
int swap_on(void) { return g_on; }
uint64_t swap_total_slots(void) { return g_on ? g_slots - g_nbad : 0; }
uint64_t swap_used_slots(void) { return g_nused; }
void swap_set_config(int mib) { g_cfg = mib; }

void swap_free_entry(uint64_t pte) {
    if (!g_on || (pte & PTE_P) || !(pte & PTE_SWAP)) return;
    slot_free(SLOT_OF(pte));
}

void swap_wake_pager(void) {
    g_want = 1;
    if (g_pager && g_on) task_wake(g_pager);
}

// (srv_mm.c, mm_lock, core 0) the page of p at va, in slot SLOT_OF(*pte),
// back into a frame. 1 done; -1 no memory now; -2 it came back damaged
// (its program is ended when the call or fault ends).
int swap_in_locked(proc_t *p, uint64_t va, uint64_t *pte, int pin) {
    uint64_t e = __atomic_load_n(pte, __ATOMIC_ACQUIRE);
    uint64_t s = SLOT_OF(e);
    if (!g_on || s >= g_slots || bit(g_bad, s) || !bit(g_used, s)) {
        kprintf("[swap] '%s' pid=%d: its page at %p is in no usable slot: the program is ended\n", p->name, p->pid, (void *)va);
        proc_kill(p->pid);
        return -2;
    }
    uint64_t r;
    pmm_marks(&r, 0, 0, 0);
    if (mem_available_frames() <= r) return -1;
    uint64_t pa = pmm_alloc_frame_user();
    if (!pa) return -1;
    uint8_t *page = (uint8_t *)pmm_p2v(pa);
    int bad = slot_io(s, page, 0) < 0 ? 1 : unseal(s, meta(s)->gen[s % CHUNK], page, meta(s)->tag[s % CHUNK]) < 0 ? 2 : 0;
    if (bad) {
        pmm_free_frame(pa);
        slot_retire(s);
        g_damaged++;
        kprintf("[swap] a page of '%s' pid=%d came back damaged (%s): the program is ended\n",
                p->name, p->pid, bad == 1 ? "the disk could not read it" : "it changed on the disk");
        proc_kill(p->pid);
        return -2;
    }
    __atomic_store_n(pte, pa | (e & KEEP_BITS) | PTE_P | PTE_A | PTE_D | (pin ? PTE_PIN : 0), __ATOMIC_RELEASE);
    __asm__ __volatile__("invlpg (%0)" : : "r"(va) : "memory");
    slot_free(s);
    mm_frames_add(p, 1);
    if (p->swapped) p->swapped--;
    g_ins++;
    return 1;
}

// ---------------------------------------------------------------- page-out
// (mm_lock(p), core 0) up to n pages of p out to the swap file; how many
static int evict(proc_t *p, const uint64_t *vas, int n) {
    uint64_t old[BATCH], slot[BATCH], va[BATCH];
    uint64_t *ptes[BATCH];
    int k = 0;
    for (int i = 0; i < n && k < BATCH; i++) {
        uint64_t *pte = vmm_pte(p->pml4, vas[i]);
        if (!pte) continue;
        uint64_t e = __atomic_load_n(pte, __ATOMIC_ACQUIRE);
        if (!(e & PTE_P) || !(e & PTE_US) || (e & (PTE_PIN | PTE_SHARED))) continue;
        uint64_t s = slot_alloc();
        if (s == NONE) break;
        // "on its way": not present, the frame kept in the entry (only the
        // pager sees this state: everyone else takes mm_lock first)
        uint64_t pending = (e & ~PTE_P) | PTE_PIN | PTE_SWAP;
        if (!__atomic_compare_exchange_n(pte, &e, pending, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) { slot_free(s); continue; }
        old[k] = e; slot[k] = s; va[k] = vas[i]; ptes[k] = pte; k++;
    }
    if (!k) return 0;
    // no core may go on using a copy of the old entries (a write that
    // lands before this returns is in the frame, and so in what is sealed)
    if (smp_tlb_shootdown(p->pml4) != 0) {
        for (int j = 0; j < k; j++) { __atomic_store_n(ptes[j], old[j], __ATOMIC_RELEASE); slot_free(slot[j]); }
        return 0;
    }
    int done = 0;
    for (int j = 0; j < k; j++) {
        uint64_t s = slot[j], frame = old[j] & PTE_ADDR;
        uint8_t *b = g_bounce + (uint64_t)j * PG;
        meta_t *m = meta(s);
        if (m->gen[s % CHUNK] == 0xFFFFFFFFu) {         // (its nonce would repeat: never again)
            slot_retire(s);
            __atomic_store_n(ptes[j], old[j], __ATOMIC_RELEASE);
            continue;
        }
        uint32_t gen = ++m->gen[s % CHUNK];
        memcpy(b, pmm_p2v(frame), PG);
        uint8_t tag[16];
        seal(s, gen, b, tag);
        if (slot_io(s, b, 1) < 0) {
            slot_retire(s);
            __atomic_store_n(ptes[j], old[j], __ATOMIC_RELEASE);
            g_errors++;
            if (++g_err_row == 8) kprintf("[swap] 8 writes in a row failed: no more pages go out this start\n");
            continue;
        }
        g_err_row = 0;
        memcpy(m->tag[s % CHUNK], tag, 16);
        __atomic_store_n(ptes[j], PTE_SWAP | (s << 12) | (old[j] & KEEP_BITS), __ATOMIC_RELEASE);
        __asm__ __volatile__("invlpg (%0)" : : "r"(va[j]) : "memory");
        pmm_free_frame(frame);
        mm_frames_add(p, -1);
        p->swapped++;
        g_outs++;
        done++;
    }
    return done;
}

// the clock hand's next stretch of program p (mm_lock): pages used since
// the last pass lose their Accessed bit, the others are victims. How many
// pages went out; *scanned the entries looked at.
static int scan(proc_t *p, int *scanned) {
    uint64_t heap_hi = (p->brk + PG - 1) & ~(PG - 1);
    uint64_t slo = SMOL_USER_STACK_TOP - SMOL_USER_STACK_SIZE;
    if (g_hand_va < SMOL_USER_BASE) g_hand_va = SMOL_USER_BASE;
    uint64_t vas[BATCH];
    int nv = 0, cleared = 0, looked = 0;
    while (looked < SCAN && nv < BATCH) {
        uint64_t va = g_hand_va;
        if (va >= heap_hi && va < slo) va = g_hand_va = slo;
        if (va >= SMOL_USER_STACK_TOP) break;               // (the end of this program)
        uint64_t *pte = vmm_pte(p->pml4, va);
        if (!pte) {                                         // (no table: the next 2 MiB)
            g_hand_va = (va | ((1ULL << 21) - 1)) + 1;
            looked += 16;
            continue;
        }
        g_hand_va = va + PG;
        looked++;
        uint64_t e = __atomic_load_n(pte, __ATOMIC_ACQUIRE);
        if (!(e & PTE_P) || !(e & PTE_US) || (e & (PTE_PIN | PTE_SHARED))) continue;
        if (e & PTE_A) { __atomic_and_fetch(pte, ~PTE_A, __ATOMIC_ACQ_REL); cleared++; continue; }
        vas[nv++] = va;
    }
    *scanned = looked;
    // the Accessed bits now mean "since this pass" on every core
    if (cleared) smp_tlb_shootdown(p->pml4);
    return nv ? evict(p, vas, nv) : 0;
}

// one step of the pager: the next program's next stretch. Pages out, or -1
// when the hand went round all programs without anything to look at.
static int pager_step(void) {
    for (int tries = 0; tries < PROC_MAX; tries++) {
        proc_t *p = proc_slot(g_hand_proc);
        // a program being started (no task yet) or ended is not touched
        if (!p || p->state != P_RUNNING || !p->task || !p->pml4 || !mm_trylock(p)) {
            g_hand_proc = (g_hand_proc + 1) % PROC_MAX;
            g_hand_va = 0;
            continue;
        }
        int scanned = 0;
        int n = scan(p, &scanned);
        int end = g_hand_va >= SMOL_USER_STACK_TOP;
        mm_unlock(p);
        if (end) { g_hand_proc = (g_hand_proc + 1) % PROC_MAX; g_hand_va = 0; }
        if (n || scanned) return n;
    }
    return -1;
}

// ---------------------------------------------------------------- start
static const char *setup(void) {
    static char why[160];
    if (!ata_present() || !vfs_uses_disk()) return "C: is not on a disk";
    if (g_cfg == 0) return "swap=off in C:\\system\\memory.cfg";
    uint64_t total = vfs_total_bytes(), free = vfs_free_bytes();
    vfs_stat_t st;
    if (vfs_stat("/system/swapfile", &st) == 0 && !st.is_dir) free += st.size;   // (the old file's room is ours)
    uint64_t mib = 1ULL << 20, want, keep_min;
    if (g_cfg > 0) {
        want = (uint64_t)g_cfg * mib;
        keep_min = total / 10 > 64 * mib ? total / 10 : 64 * mib;
    } else {
        uint64_t ram = pmm_total_frames() * PG;
        want = ram < (uint64_t)SWAP_MAX_MIB * mib ? ram : (uint64_t)SWAP_MAX_MIB * mib;
        if (want > free / 4) want = free / 4;
        keep_min = total / 10 > 256 * mib ? total / 10 : 256 * mib;
    }
    if (want > (uint64_t)SWAP_MAX_MIB * mib) want = (uint64_t)SWAP_MAX_MIB * mib;
    want &= ~(mib - 1);
    if (want < 64 * mib || free < want + keep_min) {
        ksnprintf(why, sizeof(why), "C: has too little free space (%lu MiB free: it keeps %lu MiB free, and swap needs at least 64 MiB)",
                  (unsigned long)(free >> 20), (unsigned long)(keep_min >> 20));
        return why;
    }
    // the random generator must be ready: the key is this start's secret
    for (int i = 0; i < 600 && !rand_entropy_ready(); i++) task_sleep_ms(100);
    if (!rand_entropy_ready()) kprintf("[swap] WARN: the random generator is not fully ready after 60 s; going on\n");
    rand_bytes(g_key, sizeof(g_key));
    int r = vfs_swap_prepare(want, g_ext, EXT_MAX, &g_next);
    if (r < 0) {
        ksnprintf(why, sizeof(why), "C:\\system\\swapfile could not be made (%s)",
                  r == -VFS_ENOSPC ? "no room for it in at most 64 pieces" : "a disk error");
        return why;
    }
    uint64_t secs = 0;
    for (int i = 0; i < g_next; i++) { g_ext_start[i] = secs; secs += g_ext[i].sectors; }
    g_slots = secs / SLOT_SECS;
    if (g_slots > want / PG) g_slots = want / PG;
    if (g_slots < 2) return "the file came out too small";
    uint64_t chunks = (g_slots + CHUNK - 1) / CHUNK;
    g_used = (uint8_t *)kmalloc(g_slots / 8 + 1);
    g_bad = (uint8_t *)kmalloc(g_slots / 8 + 1);
    g_meta = (meta_t **)kmalloc(chunks * sizeof(meta_t *));
    uint64_t bpa = pmm_alloc_contig(BATCH);
    if (!g_used || !g_bad || !g_meta || !bpa) return "no memory for its tables";
    for (uint64_t c = 0; c < chunks; c++) if (!(g_meta[c] = (meta_t *)kmalloc(sizeof(meta_t)))) return "no memory for its tables";
    g_bounce = (uint8_t *)(uintptr_t)bpa;
    // the self-check: a random page sealed, written to the first and the
    // last slot, read back and opened
    uint64_t test[2] = { 0, g_slots - 1 };
    for (int t = 0; t < 2; t++) {
        uint8_t *a = g_bounce, *b = g_bounce + PG, *plain = g_bounce + 2 * PG, tag[16];
        rand_bytes(a, PG);
        memcpy(plain, a, PG);
        uint64_t s = test[t];
        uint32_t gen = ++meta(s)->gen[s % CHUNK];
        seal(s, gen, a, tag);
        if (slot_io(s, a, 1) < 0 || ata_flush() < 0) return "the self-check could not write to it";
        memset(b, 0, PG);
        if (slot_io(s, b, 0) < 0) return "the self-check could not read it back";
        if (unseal(s, gen, b, tag) < 0 || memcmp(b, plain, PG)) return "the self-check read back other data";
    }
    return 0;
}

static void swap_task(void *arg) {
    (void)arg;
    const char *why = setup();
    if (why) {
        strncpy(g_why, why, sizeof(g_why) - 1);
        kprintf("[swap] off: %s\n", g_why);
        task_exit();
    }
    g_why[0] = 0;
    g_on = 1;
    kprintf("[swap] on: %lu MiB in C:\\system\\swapfile (%d piece%s), each page encrypted and checked (ChaCha20-Poly1305, a new key every start)\n",
            (unsigned long)(g_slots * PG >> 20), g_next, g_next == 1 ? "" : "s");
    uint64_t lowm, high;
    pmm_marks(0, &lowm, &high, 0);
    for (;;) {
        if (!g_want && mem_available_frames() >= lowm) { task_nap_ms(250); continue; }
        g_want = 0;
        if (g_err_row >= 8) { task_nap_ms(1000); continue; }
        // first the disk cache (it costs nothing to give back), then pages
        if (bcache_frames()) bcache_shrink(bcache_frames());
        int idle_rounds = 0;
        while (mem_available_frames() < high && idle_rounds < 2 * PROC_MAX && g_err_row < 8) {
            int n = pager_step();
            if (n < 0) break;
            idle_rounds = n ? 0 : idle_rounds + 1;
            sched_yield();
        }
    }
}

void swap_start(void) {
    g_pager = task_spawn_kernel("swap", swap_task, 0);
    if (!g_pager) kprintf("[swap] off: its task could not start\n");
}

// `swap` (Terminal)
void swap_status(char *out, int cap) {
    if (!g_on) { ksnprintf(out, cap, "swap: off (%s)", g_why); return; }
    ksnprintf(out, cap, "swap: %lu MiB in C:\\system\\swapfile, %lu KiB in use; pages out %lu, back in %lu; write errors %lu, damaged %lu",
              (unsigned long)(g_slots * PG >> 20), (unsigned long)(g_nused * 4), (unsigned long)g_outs,
              (unsigned long)g_ins, (unsigned long)g_errors, (unsigned long)g_damaged);
}
// `swap tamper PID` (a test, Administrators): the tag of one of that
// program's pages in the swap file changed, as if the file had been
// written from outside: the program must end when it touches that page.
// 1 done; 0 none of its pages is out; -1 no such program.
int swap_tamper(int pid) {
    if (!g_on) return 0;
    for (int i = 0; i < PROC_MAX; i++) {
        proc_t *p = proc_slot(i);
        if (!p || p->state != P_RUNNING || p->pid != pid || !p->pml4) continue;
        mm_lock(p);
        int done = 0;
        uint64_t hi = (p->brk + PG - 1) & ~(PG - 1);
        for (uint64_t va = SMOL_USER_BASE; va < hi && !done; va += PG) {
            uint64_t *pte = vmm_pte(p->pml4, va);
            if (!pte) { va = (va | ((1ULL << 21) - 1)) + 1 - PG; continue; }
            uint64_t e = *pte;
            if ((e & PTE_P) || !(e & PTE_SWAP) || SLOT_OF(e) >= g_slots) continue;
            uint64_t sl = SLOT_OF(e);
            meta(sl)->tag[sl % CHUNK][0] ^= 1;
            kprintf("[swap] test: the tag of '%s' pid=%d's page at %p (slot %lu) changed\n", p->name, p->pid, (void *)va, (unsigned long)sl);
            done = 1;
        }
        mm_unlock(p);
        return done;
    }
    return -1;
}
