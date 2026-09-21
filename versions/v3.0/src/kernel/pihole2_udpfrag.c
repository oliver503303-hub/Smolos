// SmolOS Pi-hole Edition v2.0 — fragmented UDP reassembly.
//
// IPv4 fragmentation is rare on a healthy LAN but absolutely real:
// big DNS-over-UDP responses (DNSSEC, ANY, oversized TXT) routinely
// exceed the path MTU and arrive as multiple fragments unless the
// upstream resolver sets the TC bit. Without reassembly, every such
// response gets dropped and the client retries forever.
//
// Strategy: 4 reassembly slots, keyed by (src_ip, ip_id). A fragment's
// MORE_FRAGMENTS flag + offset tells us where to splice it. When the
// last fragment arrives we copy the assembled payload out into the
// caller's buffer. Slots time out after 5 seconds (RFC 791 says 60-120
// in theory, but for a hobby DNS box we don't care about waiting that
// long for a missing fragment).
//
// Hard limit: assembled packet ≤ 4096 bytes. EDNS0 max is also typically
// 4096 so this is the right ceiling for our use case.

#include "kernel.h"
#include "pihole2.h"

#define SLOTS        4
#define MAX_BYTES    4096
#define TIMEOUT_TICK 500       // 5 s

typedef struct {
    uint8_t  in_use;
    uint32_t src_ip;
    uint16_t ip_id;
    uint16_t expected_len;       // 0 until last frag seen
    uint16_t high_water;
    uint64_t expire_tick;
    uint8_t  buf[MAX_BYTES];
    uint8_t  frag_seen[MAX_BYTES / 8 / 8 + 1];   // bitmap of 8-byte units present
} reasm_slot_t;

static reasm_slot_t g_slots[SLOTS];

void pihole2_udpfrag_init(void) {
    for (int i = 0; i < SLOTS; i++) g_slots[i].in_use = 0;
}

static reasm_slot_t *find_slot(uint32_t src_ip, uint16_t ip_id) {
    uint64_t now = pit_ticks();
    reasm_slot_t *free = 0;
    for (int i = 0; i < SLOTS; i++) {
        reasm_slot_t *s = &g_slots[i];
        if (s->in_use && now > s->expire_tick) s->in_use = 0;
        if (s->in_use && s->src_ip == src_ip && s->ip_id == ip_id) return s;
        if (!s->in_use && !free) free = s;
    }
    if (!free) {
        // Evict slot 0.
        free = &g_slots[0];
        free->in_use = 0;
    }
    free->in_use     = 1;
    free->src_ip     = src_ip;
    free->ip_id      = ip_id;
    free->expected_len = 0;
    free->high_water = 0;
    free->expire_tick = now + TIMEOUT_TICK;
    for (size_t k = 0; k < sizeof(free->frag_seen); k++) free->frag_seen[k] = 0;
    return free;
}

// flags_frag is the 16-bit field from the IPv4 header in host order.
//   bit 13 = DF
//   bit 14 = MF
// frag offset is the lower 13 bits, in 8-byte units.
//
// Returns 1 if the packet is now fully assembled (writes to out + sets
// *assembled), 0 if more fragments are still needed, -1 on overflow.
int pihole2_udpfrag_observe(uint32_t src_ip, uint16_t ip_id,
                            uint16_t flags_frag, const uint8_t *frag,
                            uint32_t frag_len, uint8_t *out,
                            uint32_t cap, uint32_t *assembled) {
    if (assembled) *assembled = 0;
    int more   = (flags_frag & 0x2000) != 0;
    uint32_t off = (flags_frag & 0x1FFF) * 8u;

    if (off + frag_len > MAX_BYTES) return -1;

    reasm_slot_t *s = find_slot(src_ip, ip_id);
    if (!s) return -1;

    for (uint32_t i = 0; i < frag_len; i++) s->buf[off + i] = frag[i];

    // Mark the 8-byte units we've seen.
    uint32_t unit_lo = off / 8u;
    uint32_t unit_hi = (off + frag_len + 7u) / 8u;
    for (uint32_t u = unit_lo; u < unit_hi; u++) {
        s->frag_seen[u >> 3] |= (uint8_t)(1u << (u & 7));
    }
    if (off + frag_len > s->high_water) s->high_water = (uint16_t)(off + frag_len);
    if (!more) s->expected_len = (uint16_t)(off + frag_len);

    if (s->expected_len == 0) return 0;       // last fragment hasn't arrived

    // Verify all units up to expected_len are seen.
    uint32_t need = (uint32_t)((s->expected_len + 7u) / 8u);
    for (uint32_t u = 0; u < need; u++) {
        if ((s->frag_seen[u >> 3] & (uint8_t)(1u << (u & 7))) == 0) return 0;
    }

    if (s->expected_len > cap) { s->in_use = 0; return -1; }
    for (uint16_t i = 0; i < s->expected_len; i++) out[i] = s->buf[i];
    if (assembled) *assembled = s->expected_len;
    s->in_use = 0;
    return 1;
}
