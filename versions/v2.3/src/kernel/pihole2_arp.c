// SmolOS Pi-hole Edition v2.0 — ARP storm protection.
//
// QEMU's slirp NAT and busy LANs can trigger ARP request bursts when a
// new client sprays DNS at us before its first ARP reply lands. The
// v1 kernel just emits a request whenever the resolver is missing a
// next-hop MAC — under load that becomes a request per ingress packet.
// This module gates emission with a per-target leaky bucket: at most
// 1 request per 250 ms, with bursts of 4. Anything beyond that is
// suppressed (not queued — the next request will succeed once the
// bucket refills).
//
// Tracking is a simple hash slab keyed by the low byte of the IP. Hash
// collisions just share a bucket — that's a feature, since the storm
// usually targets one hot IP and we want to clamp the *aggregate* rate.

#include "kernel.h"
#include "pihole2.h"

#define BUCKETS       16
#define BUCKET_BURST  4
#define BUCKET_REFILL_TICKS 25     // PIT @ 100 Hz -> 250 ms

typedef struct {
    uint32_t target;
    int      tokens;
    uint64_t last_refill_tick;
} arp_bucket_t;

static arp_bucket_t      g_buckets[BUCKETS];
static volatile uint32_t g_throttled;
static volatile uint32_t g_emitted;

void pihole2_arp_init(void) {
    g_throttled = 0;
    g_emitted   = 0;
    uint64_t now = pit_ticks();
    for (int i = 0; i < BUCKETS; i++) {
        g_buckets[i].target = 0;
        g_buckets[i].tokens = BUCKET_BURST;
        g_buckets[i].last_refill_tick = now;
    }
}

uint32_t pihole2_arp_throttled(void) { return g_throttled; }
uint32_t pihole2_arp_emitted(void)   { return g_emitted; }

static arp_bucket_t *bucket_for(uint32_t target_ip) {
    uint32_t h = (target_ip ^ (target_ip >> 16)) & (BUCKETS - 1);
    return &g_buckets[h];
}

// Refill tokens. Called on every observe/should_emit so the bucket
// catches up without a separate timer.
static void refill(arp_bucket_t *b) {
    uint64_t now = pit_ticks();
    if (now <= b->last_refill_tick) return;
    uint64_t elapsed = now - b->last_refill_tick;
    int gained = (int)(elapsed / BUCKET_REFILL_TICKS);
    if (gained > 0) {
        b->tokens += gained;
        if (b->tokens > BUCKET_BURST) b->tokens = BUCKET_BURST;
        b->last_refill_tick = now;
    }
}

void pihole2_arp_observe_request(uint32_t target_ip) {
    arp_bucket_t *b = bucket_for(target_ip);
    if (b->target != target_ip) {
        b->target = target_ip;
        b->tokens = BUCKET_BURST;
        b->last_refill_tick = pit_ticks();
    }
}

int pihole2_arp_should_emit(uint32_t target_ip) {
    arp_bucket_t *b = bucket_for(target_ip);
    if (b->target != target_ip) {
        b->target = target_ip;
        b->tokens = BUCKET_BURST;
        b->last_refill_tick = pit_ticks();
    }
    refill(b);
    if (b->tokens <= 0) {
        g_throttled++;
        return 0;
    }
    b->tokens--;
    g_emitted++;
    return 1;
}
