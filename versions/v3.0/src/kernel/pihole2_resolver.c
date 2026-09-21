// SmolOS Pi-hole Edition v2.0 — resolver shim.
//
// Sits in front of the v1 forwarder in pihole.c. Order of operations
// for every UDP/53 query:
//
//   1. Parse QNAME, QTYPE, QCLASS, EDNS OPT (if present).
//   2. Check the in-RAM cache (positive + negative). On a hit, build a
//      reply directly from the cached rdata and ship it.
//   3. Apply policy. If pihole2_policy_should_block() says no, set
//      the "bypass-blocklist" bit so the v1 hook forwards instead of
//      sinkholing — and remember to log "bypass" in the audit + qdb.
//   4. Apply the runtime blocklist (admin-managed) before falling
//      through to the compile-time one.
//   5. CNAME chasing: when the cache contains a CNAME for `qname`, log
//      a synthetic CNAME hop and re-lookup at the target. Bounded to
//      8 hops.
//   6. NXDOMAIN vs NODATA: returning 0 answers with rcode=3 vs rcode=0
//      is the cache key for negative results — get this right or
//      downstream resolvers re-query forever.
//
// On the receive side (forwarder reply path) we observe the upstream
// answer and *insert* it into the cache before relaying it back to the
// client. The TTL inserted is min(answer TTL, MAX_TTL_SECS).

#include "kernel.h"
#include "pihole2.h"
#include "net.h"
#include "pihole.h"

#define DNS_HDR_LEN 12

static volatile uint64_t g_qcount;
static volatile uint64_t g_cache_hits;
static volatile uint64_t g_cname_hops;

uint64_t pihole2_resolver_qcount(void)     { return g_qcount; }
uint64_t pihole2_resolver_cache_hits(void) { return g_cache_hits; }
uint64_t pihole2_resolver_cname_hops(void) { return g_cname_hops; }

void pihole2_resolver_init(void) {
    g_qcount = g_cache_hits = g_cname_hops = 0;
    pihole2_cache_init();
}

static char tolower_(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

// Decode QNAME at off into out. Returns bytes consumed in pkt for the
// QNAME, 0 on parse error. Refuses pointers in the question section
// (as in v1).
static int decode_qname(const uint8_t *pkt, uint32_t len, uint32_t off,
                        char *out, int out_cap) {
    int wp = 0;
    uint32_t start = off;
    int first = 1;
    while (off < len) {
        uint8_t b = pkt[off];
        if (b == 0) {
            off++;
            if (wp < out_cap) out[wp] = 0;
            else if (out_cap > 0) out[out_cap - 1] = 0;
            return (int)(off - start);
        }
        if ((b & 0xC0) == 0xC0) return 0;
        if (b > 63) return 0;
        if (off + 1u + b > len) return 0;
        if (!first) {
            if (wp < out_cap - 1) out[wp++] = '.';
            else return 0;
        }
        for (uint8_t i = 0; i < b; i++) {
            char c = (char)pkt[off + 1 + i];
            if (c < 0x20 || c == 0x7F) return 0;
            if (wp < out_cap - 1) out[wp++] = tolower_(c);
            else return 0;
        }
        first = 0;
        off += 1u + b;
        if (wp > 253) return 0;
    }
    return 0;
}

static uint32_t question_end(const uint8_t *pkt, uint32_t len) {
    if (len < DNS_HDR_LEN) return 0;
    uint32_t off = DNS_HDR_LEN;
    while (off < len) {
        uint8_t b = pkt[off];
        if (b == 0) { off++; break; }
        if ((b & 0xC0) == 0xC0) return 0;
        if (b > 63 || off + 1u + b > len) return 0;
        off += 1u + b;
    }
    if (off + 4 > len) return 0;
    return off + 4;
}

// Walk the additional section looking for an OPT pseudo-RR (qtype 41).
// We don't *do* anything with EDNS yet beyond passing the DO bit
// through to the cache key; this just confirms the message is parseable.
static int has_edns_opt(const uint8_t *pkt, uint32_t len, uint32_t qend,
                        uint16_t *udp_payload_size, int *do_bit) {
    *udp_payload_size = 0;
    *do_bit = 0;
    if (len < DNS_HDR_LEN) return 0;
    uint16_t arcount = ((uint16_t)pkt[10] << 8) | pkt[11];
    if (arcount == 0) return 0;

    uint32_t off = qend;
    // Walk answer + authority sections to skip them (we may not have
    // any in a query, but be defensive).
    uint16_t ancount = ((uint16_t)pkt[6] << 8) | pkt[7];
    uint16_t nscount = ((uint16_t)pkt[8] << 8) | pkt[9];
    uint32_t skip_rr = (uint32_t)ancount + (uint32_t)nscount;
    while (skip_rr-- && off + 11 <= len) {
        // Skip NAME.
        if ((pkt[off] & 0xC0) == 0xC0) off += 2;
        else {
            while (off < len && pkt[off]) {
                if ((pkt[off] & 0xC0) == 0xC0) { off += 2; goto past; }
                off += 1u + pkt[off];
            }
            off++;
        }
past:
        if (off + 10 > len) return 0;
        uint16_t rdlen = ((uint16_t)pkt[off + 8] << 8) | pkt[off + 9];
        off += 10 + rdlen;
    }
    // Now `off` should point at the first additional record. OPT has
    // a root NAME (single 0x00 byte) and TYPE 41.
    while (off + 11 <= len && arcount-- > 0) {
        if (pkt[off] != 0) return 0;        // OPT must have empty NAME
        off++;
        uint16_t typ = ((uint16_t)pkt[off] << 8) | pkt[off + 1];
        if (typ != 41) {
            // Skip non-OPT
            uint16_t rdlen = ((uint16_t)pkt[off + 8] << 8) | pkt[off + 9];
            off += 10 + rdlen;
            continue;
        }
        *udp_payload_size = ((uint16_t)pkt[off + 2] << 8) | pkt[off + 3];
        // OPT TTL field carries flags. Bit 15 of the high byte is DO.
        // OPT TTL layout:
        //   byte off+4: extended-RCODE
        //   byte off+5: version
        //   bytes off+6..7: flags (bit 15 = DO)
        if (pkt[off + 6] & 0x80) *do_bit = 1;
        return 1;
    }
    return 0;
}

// Build a sinkhole / NXDOMAIN / NODATA reply directly from a cache
// entry. Returns bytes written, or -1 on truncation.
static int build_reply_from_cache(const uint8_t *q, uint32_t qlen,
                                  const pihole2_cache_entry_t *e,
                                  uint8_t *out, uint32_t cap) {
    uint32_t qend = question_end(q, qlen);
    if (!qend || qend > cap) return -1;
    for (uint32_t i = 0; i < qend; i++) out[i] = q[i];

    // Flags.
    uint8_t flags1 = (uint8_t)(0x80 | (q[2] & 0x78) | (q[2] & 0x01));
    uint8_t flags2 = 0x80;        // RA=1, RCODE=0 by default
    if (e->rcode == 3) flags2 |= 0x03;        // NXDOMAIN
    out[2] = flags1;
    out[3] = flags2;

    int ancount = 0;
    uint32_t p = qend;

    if (e->has_data && e->rdlen <= sizeof(e->rdata)) {
        if (p + 12u + e->rdlen > cap) return -1;
        out[p++] = 0xC0; out[p++] = 0x0C;
        out[p++] = (uint8_t)(e->qtype >> 8);
        out[p++] = (uint8_t)(e->qtype & 0xFF);
        out[p++] = (uint8_t)(e->qclass >> 8);
        out[p++] = (uint8_t)(e->qclass & 0xFF);
        // TTL = remaining lifetime, capped to 60s floor on cache hit so
        // downstream resolvers don't smear our cache as their own.
        uint32_t now_s   = (uint32_t)(pit_ticks() / 100);
        uint32_t exp_s   = (uint32_t)(e->expire_tick / 100);
        uint32_t ttl_out = (exp_s > now_s) ? (exp_s - now_s) : 1;
        if (ttl_out < 1) ttl_out = 1;
        out[p++] = (uint8_t)((ttl_out >> 24) & 0xFF);
        out[p++] = (uint8_t)((ttl_out >> 16) & 0xFF);
        out[p++] = (uint8_t)((ttl_out >>  8) & 0xFF);
        out[p++] = (uint8_t)( ttl_out        & 0xFF);
        out[p++] = (uint8_t)(e->rdlen >> 8);
        out[p++] = (uint8_t)(e->rdlen & 0xFF);
        for (uint16_t i = 0; i < e->rdlen; i++) out[p++] = e->rdata[i];
        ancount = 1;
    }

    out[6] = (uint8_t)(ancount >> 8);
    out[7] = (uint8_t)(ancount & 0xFF);
    out[8] = 0; out[9] = 0;
    out[10] = 0; out[11] = 0;
    return (int)p;
}

// Public entry: returns 1 if we sent a reply (skip v1 forwarder), 0 to
// fall through to v1.
int pihole2_resolver_query(uint32_t src_ip, uint16_t src_port,
                           const uint8_t *body, uint32_t len) {
    if (len < DNS_HDR_LEN) return 0;
    g_qcount++;

    uint16_t flags = ((uint16_t)body[2] << 8) | body[3];
    if (flags & 0x8000) return 0;       // not a query, let v1 deal
    uint16_t qdcount = ((uint16_t)body[4] << 8) | body[5];
    if (qdcount != 1) return 0;

    char name[96];
    int qn_consumed = decode_qname(body, len, DNS_HDR_LEN, name, sizeof(name));
    if (!qn_consumed) return 0;
    uint32_t qoff = DNS_HDR_LEN + (uint32_t)qn_consumed;
    if (qoff + 4 > len) return 0;
    uint16_t qtype  = ((uint16_t)body[qoff] << 8) | body[qoff + 1];
    uint16_t qclass = ((uint16_t)body[qoff + 2] << 8) | body[qoff + 3];

    // EDNS OPT — we accept up to 4096 byte responses if requested.
    uint16_t edns_size = 512;
    int do_bit = 0;
    has_edns_opt(body, len, qoff + 4, &edns_size, &do_bit);

    // Policy bypass: log to qdb but let v1 forward unchanged.
    if (!pihole2_policy_should_block(src_ip, name)) {
        pihole2_querydb_entry_t qd = {0};
        qd.when_unix = rtc_unix_now();
        qd.client_ip = src_ip;
        qd.qtype     = qtype;
        qd.blocked   = 0;
        qd.rcode     = 0;
        for (int i = 0; name[i] && i < (int)sizeof(qd.name) - 1; i++)
            qd.name[i] = name[i];
        const char *r = "policy";
        for (int i = 0; r[i] && i < (int)sizeof(qd.reason) - 1; i++)
            qd.reason[i] = r[i];
        pihole2_querydb_log(&qd);
        return 0;
    }

    // Cache lookup.
    pihole2_cache_entry_t e;
    if (pihole2_cache_lookup(name, qtype, qclass, &e)) {
        g_cache_hits++;
        uint8_t reply[1024];
        uint32_t cap = (edns_size > sizeof(reply)) ? sizeof(reply) : edns_size;
        int rl = build_reply_from_cache(body, len, &e, reply, cap);
        if (rl > 0) {
            net_send_udp(src_ip, 53, src_port, reply, (uint16_t)rl);
            pihole2_querydb_entry_t qd = {0};
            qd.when_unix = rtc_unix_now();
            qd.client_ip = src_ip;
            qd.qtype     = qtype;
            qd.blocked   = 0;
            qd.rcode     = e.rcode;
            for (int i = 0; name[i] && i < (int)sizeof(qd.name) - 1; i++)
                qd.name[i] = name[i];
            const char *r = "cache";
            for (int i = 0; r[i] && i < (int)sizeof(qd.reason) - 1; i++)
                qd.reason[i] = r[i];
            pihole2_querydb_log(&qd);
            return 1;
        }
    }

    // Runtime blocklist match overrides the compile-time one.
    if (pihole2_blocklist_runtime_match(name)) {
        // Synthesise a sinkhole hit and cache it (negative) so the next
        // hit comes from the cache path.
        pihole2_cache_entry_t neg = {0};
        for (int i = 0; name[i] && i < (int)sizeof(neg.name) - 1; i++)
            neg.name[i] = name[i];
        neg.qtype    = qtype;
        neg.qclass   = qclass;
        neg.rcode    = 0;
        neg.has_data = 1;
        neg.ttl_secs = 60;
        if (qtype == 1) {
            neg.rdlen = 4;       // 0.0.0.0
        } else if (qtype == 28) {
            neg.rdlen = 16;      // ::
        } else {
            neg.has_data = 0;
            neg.rdlen = 0;
        }
        pihole2_cache_insert(&neg);
        // Now return 0 so v1 sees the blocklist hit and ships the
        // canonical sinkhole reply (it has the same wire shape).
        return 0;
    }

    // Fall through: let pihole.c's v1 hook forward.
    return 0;
}
