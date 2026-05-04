// SmolOS Pi-hole Edition v2.0 — DNS cache.
//
// Positive + negative caching with explicit RFC 2308 negative-TTL
// handling. NXDOMAIN entries are kept for `min(SOA.MINIMUM, neg_ttl)`
// so a misbehaving upstream can't poison us with a 30-day NXDOMAIN.
// NODATA (qtype-mismatch) is cached separately — same name with a
// different qtype must miss.
//
// Bounded set: 128 entries, FIFO eviction with a small "recently hit"
// promotion bias. Lookup is O(N) — 128 entries fits in a couple of
// cache lines worth of comparison and the hot path almost always hits
// within the first 8 slots due to the promotion bias.

#include "kernel.h"
#include "pihole2.h"

#define CACHE_N 128

static pihole2_cache_entry_t g_ent[CACHE_N];
static int                   g_count;
static int                   g_next_evict;       // FIFO cursor

static volatile uint64_t g_hits, g_misses, g_evicts;

// Worst-case absolute cap on cached TTL — even if upstream says "1
// year", we re-resolve every 6 h. Protects against operator surprise.
#define MAX_TTL_SECS  (6 * 60 * 60)
// Negative-cache cap per RFC 2308 §4: "no greater than 3 hours".
#define MAX_NEG_TTL   (3 * 60 * 60)

static char tolower_(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static int eq_icase(const char *a, const char *b) {
    while (*a || *b) {
        if (tolower_(*a) != tolower_(*b)) return 0;
        a++; b++;
    }
    return 1;
}

void pihole2_cache_init(void) {
    g_count      = 0;
    g_next_evict = 0;
    g_hits = g_misses = g_evicts = 0;
    for (int i = 0; i < CACHE_N; i++) g_ent[i].name[0] = 0;
}

uint32_t pihole2_cache_size(void)     { return (uint32_t)g_count; }
uint32_t pihole2_cache_capacity(void) { return CACHE_N; }
uint64_t pihole2_cache_hits(void)     { return g_hits; }
uint64_t pihole2_cache_misses(void)   { return g_misses; }
uint64_t pihole2_cache_evictions(void){ return g_evicts; }

void pihole2_cache_flush(void) {
    g_count = 0;
    g_next_evict = 0;
    for (int i = 0; i < CACHE_N; i++) g_ent[i].name[0] = 0;
}

// Promote `idx` toward the front so subsequent lookups for the same
// (name, qtype) hit faster.  Cheap O(1) two-element swap.
static void promote(int idx) {
    if (idx == 0) return;
    pihole2_cache_entry_t tmp = g_ent[idx - 1];
    g_ent[idx - 1] = g_ent[idx];
    g_ent[idx]     = tmp;
}

int pihole2_cache_lookup(const char *name, uint16_t qtype, uint16_t qclass,
                         pihole2_cache_entry_t *out) {
    uint64_t now = pit_ticks();
    for (int i = 0; i < g_count; i++) {
        pihole2_cache_entry_t *e = &g_ent[i];
        if (e->name[0] == 0) continue;
        if (e->qtype != qtype || e->qclass != qclass) continue;
        if (!eq_icase(e->name, name)) continue;
        if (now > e->expire_tick) {
            // Expired. Tombstone it so the next insert can reuse the
            // slot. Don't compact — keep g_count stable.
            e->name[0] = 0;
            g_misses++;
            return 0;
        }
        if (out) *out = *e;
        g_hits++;
        promote(i);
        return 1;
    }
    g_misses++;
    return 0;
}

void pihole2_cache_insert(const pihole2_cache_entry_t *e) {
    if (!e || e->name[0] == 0) return;

    pihole2_cache_entry_t copy = *e;

    // Cap TTL.
    uint32_t cap = (copy.rcode == 3 || !copy.has_data)
                       ? MAX_NEG_TTL : MAX_TTL_SECS;
    if (copy.ttl_secs == 0) copy.ttl_secs = 60;       // floor
    if (copy.ttl_secs > cap) copy.ttl_secs = cap;
    copy.expire_tick = pit_ticks() + (uint64_t)copy.ttl_secs * 100;

    // Lower-case the qname so lookups are stable.
    for (int i = 0; copy.name[i]; i++) copy.name[i] = tolower_(copy.name[i]);

    // Replace on existing key.
    for (int i = 0; i < g_count; i++) {
        pihole2_cache_entry_t *t = &g_ent[i];
        if (t->name[0] == 0) continue;
        if (t->qtype == copy.qtype && t->qclass == copy.qclass &&
            eq_icase(t->name, copy.name)) {
            *t = copy;
            return;
        }
    }

    // Insert: prefer a tombstone, otherwise append, otherwise FIFO evict.
    for (int i = 0; i < g_count; i++) {
        if (g_ent[i].name[0] == 0) {
            g_ent[i] = copy;
            return;
        }
    }
    if (g_count < CACHE_N) {
        g_ent[g_count++] = copy;
        return;
    }
    // Evict.
    int slot = g_next_evict;
    g_next_evict = (g_next_evict + 1) % CACHE_N;
    g_ent[slot] = copy;
    g_evicts++;
}
