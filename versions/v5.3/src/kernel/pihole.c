// SmolOS — Pi-hole Edition.
//
// A headless DNS sinkhole that ships in the same kernel binary as a
// SmolOS desktop build but is only activated when kmain (compiled with
// -DPIHOLE_BUILD) calls pihole_init() instead of bringing up the WM.
//
// Design goals — in order:
//   1. Reliability. The hot path never allocates, never blocks, and
//      every DNS-message read is bounds-checked. Forward state is a
//      32-slot fixed table; a packet that would exceed that just gets
//      a synthesised NXDOMAIN. A watchdog task panics-then-resets if
//      the main loop's heartbeat stops advancing.
//   2. Headless operation. All status reaches the operator over COM1
//      serial, AND a bare framebuffer status panel is drawn for the
//      Proxmox console viewer.
//   3. Suffix-matched blocklist. "ads.example.com" matches an entry
//      "example.com". Comparison is ASCII-case-insensitive.
//   4. Forwarding. Non-blocked queries are relayed verbatim to the
//      upstream resolver from net_dns_ip() out of an ephemeral port
//      reserved per slot. The reply is relayed back unchanged (so the
//      client gets the upstream's TTL and answer set).
//
// Wire-format references: RFC 1035 (DNS) + RFC 4291 (IPv6 :: literal).
// We do not implement EDNS0, DNSSEC, or any TCP fallback — UDP-only is
// the SmolOS network stack's hard limit.

#include "kernel.h"
#include "net.h"
#include "pihole.h"
#include "pihole2.h"
#include "io.h"
#include "pihole_blocklist.h"
#include "smolos/version.h"

// ============================================================
// Blocklist.
//
// Sourced upstream from a real Pi-hole-style hosts list (StevenBlack)
// and folded down to registrable parent domains by
// scripts/gen_blocklist.py at build time. The generator emits
// pihole_blocklist.h, a flat NUL-separated blob terminated by an
// extra NUL. Lookups are O(N) suffix matches case-insensitive — so
// a single entry "example.com" blocks every subdomain of it.
// ============================================================
#define BLOCKLIST_N PIHOLE_BLOCKLIST_COUNT

uint32_t pihole_blocklist_size(void) { return BLOCKLIST_N; }

// ============================================================
// Forward state — 32 outstanding upstream queries.
// Local ephemeral ports 50000..50031 (slot index = port - PIHOLE_PORT_BASE).
// ============================================================
#define PIHOLE_PORT_BASE 50000
#define FORWARD_N        32
#define FORWARD_TIMEOUT_TICKS 300   // PIT @ 100 Hz -> 3.0 s

typedef struct {
    uint8_t  active;
    uint16_t original_id;
    uint16_t client_port;
    uint32_t client_ip;          // host order
    uint64_t expire_tick;
    char     qname[96];
    uint8_t  qtype;
} forward_slot_t;

static forward_slot_t g_fwd[FORWARD_N];

// ============================================================
// Stats + log.
// ============================================================
static volatile uint64_t g_q_total;
static volatile uint64_t g_q_blocked;
static volatile uint64_t g_q_forwarded;
static volatile uint64_t g_q_failed;
static uint64_t          g_start_tick;

static volatile uint64_t g_heartbeat;       // bumped each main-task loop

#define LOG_N 16
static pihole_log_t g_log[LOG_N];
static int          g_log_head;             // next write index
static int          g_log_filled;           // 0..LOG_N

static void log_push(const char *name, uint8_t blocked, uint8_t qtype,
                     uint32_t client_ip) {
    cli();
    pihole_log_t *e = &g_log[g_log_head];
    int i = 0;
    while (name[i] && i < (int)sizeof(e->name) - 1) {
        e->name[i] = name[i]; i++;
    }
    e->name[i] = 0;
    e->blocked   = blocked;
    e->qtype     = qtype;
    e->client_ip = client_ip;
    e->when_tick = pit_ticks();
    g_log_head = (g_log_head + 1) % LOG_N;
    if (g_log_filled < LOG_N) g_log_filled++;
    sti();
}

int pihole_log_count(void) { return g_log_filled; }
int pihole_log_get(int idx, pihole_log_t *out) {
    if (!out) return 0;
    if (idx < 0 || idx >= g_log_filled) return 0;
    cli();
    int start = (g_log_head - g_log_filled + LOG_N) % LOG_N;
    int real  = (start + idx) % LOG_N;
    *out = g_log[real];
    sti();
    return 1;
}

uint64_t pihole_queries_total(void)     { return g_q_total; }
uint64_t pihole_queries_blocked(void)   { return g_q_blocked; }
uint64_t pihole_queries_forwarded(void) { return g_q_forwarded; }
uint64_t pihole_queries_failed(void)    { return g_q_failed; }
uint64_t pihole_uptime_sec(void) {
    uint64_t now = pit_ticks();
    if (now < g_start_tick) return 0;
    return (now - g_start_tick) / 100;       // PIT @ 100 Hz
}

// ============================================================
// Helpers: case-insensitive ASCII compare, suffix match.
// ============================================================
static char tolower_ascii(char c) {
    if (c >= 'A' && c <= 'Z') return (char)(c - 'A' + 'a');
    return c;
}

static int eq_icase(const char *a, const char *b, int n) {
    for (int i = 0; i < n; i++) {
        char ca = tolower_ascii(a[i]);
        char cb = tolower_ascii(b[i]);
        if (ca != cb) return 0;
        if (!ca) return 1;
    }
    return 1;
}

static int strlen_(const char *s) { int n = 0; while (s[n]) n++; return n; }

// True if `name` ends in `suffix` on a label boundary. So
// "ads.example.com" matches suffix "example.com" but "myexample.com"
// does NOT.
static int suffix_match(const char *name, const char *suffix) {
    int nl = strlen_(name), sl = strlen_(suffix);
    if (sl == 0 || nl < sl) return 0;
    int off = nl - sl;
    if (off > 0 && name[off - 1] != '.') return 0;
    return eq_icase(name + off, suffix, sl);
}

static int blocklist_match(const char *name) {
    // Walk the flat NUL-separated blob. Two consecutive NULs (i.e.
    // *p == 0 at the start of an entry) is the end-of-list sentinel.
    const char *p = pihole_blocklist_blob;
    while (*p) {
        if (suffix_match(name, p)) return 1;
        // Skip past this entry's terminator.
        while (*p) p++;
        p++;
    }
    return 0;
}

// ============================================================
// DNS parsing — bounds-checked and pointer-loop safe.
// ============================================================
//
// Decode the QNAME at offset `off` of `pkt[0..len)` into `out`.
// Returns the number of bytes consumed in pkt for the QNAME *itself*
// (so the question continues at off + return), or 0 on parse error.
// Writes a NUL terminator into out. Refuses pointers in the question
// section (we don't expect compression there) — defensive.
static int dns_decode_qname(const uint8_t *pkt, uint32_t len, uint32_t off,
                            char *out, int out_cap) {
    int wp = 0;
    uint32_t start = off;
    int first_label = 1;
    while (off < len) {
        uint8_t b = pkt[off];
        if (b == 0) {
            off++;
            if (wp < out_cap) out[wp] = 0;
            else if (out_cap > 0) out[out_cap - 1] = 0;
            return (int)(off - start);
        }
        if ((b & 0xC0) == 0xC0) {
            // Pointer in question. Don't follow.
            return 0;
        }
        if (b > 63) return 0;
        if (off + 1u + b > len) return 0;
        if (!first_label) {
            if (wp < out_cap - 1) out[wp++] = '.';
            else return 0;
        }
        for (uint8_t i = 0; i < b; i++) {
            char c = (char)pkt[off + 1 + i];
            if (c < 0x20 || c == 0x7F) return 0;
            if (wp < out_cap - 1) out[wp++] = c;
            else return 0;
        }
        first_label = 0;
        off += 1u + b;
        if (wp > 253) return 0;     // RFC 1035 §2.3.4
    }
    return 0;
}

// ============================================================
// Reply builders.
// ============================================================
//
// Both build-on-top-of the original query so the question section is
// echoed verbatim and we use a name pointer (0xC0 0x0C) to refer back
// to it for the answer's NAME — this is the universal compression
// trick that every recursive parser handles.

#define DNS_HDR_LEN 12

// Compute the byte length of [header + question]. Assumes the query
// passed our parser, so QNAME is well-formed and a single QD entry.
static uint32_t dns_question_end(const uint8_t *pkt, uint32_t len) {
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
    return off + 4;       // include QTYPE+QCLASS
}

// Synthesise a sinkhole reply. For QTYPE=A (1) -> 0.0.0.0. For
// QTYPE=AAAA (28) -> :: (16 zero bytes). For everything else we set
// ANCOUNT=0 and rcode=0 (NOERROR/NODATA), which "successfully" tells
// the resolver we have nothing.
static int build_sinkhole_reply(const uint8_t *q, uint32_t qlen,
                                uint16_t qtype,
                                uint8_t *out, uint32_t cap) {
    uint32_t qend = dns_question_end(q, qlen);
    if (!qend || qend > cap) return -1;

    for (uint32_t i = 0; i < qend; i++) out[i] = q[i];

    // Flags: QR=1, OPCODE preserved, AA=1, RD preserved, RA=1, RCODE=0
    uint8_t flags1 = (uint8_t)(0x80 | (q[2] & 0x78) | 0x04 | (q[2] & 0x01));
    uint8_t flags2 = 0x80;     // RA=1, Z=0, RCODE=0
    out[2] = flags1;
    out[3] = flags2;

    int ancount = 0;
    uint32_t p = qend;

    if (qtype == 1) {
        // A record, 0.0.0.0
        if (p + 16 > cap) return -1;
        out[p++] = 0xC0; out[p++] = 0x0C;       // NAME pointer to QNAME
        out[p++] = 0x00; out[p++] = 0x01;       // TYPE A
        out[p++] = 0x00; out[p++] = 0x01;       // CLASS IN
        out[p++] = 0x00; out[p++] = 0x00;       // TTL hi
        out[p++] = 0x00; out[p++] = 0x3C;       //   = 60
        out[p++] = 0x00; out[p++] = 0x04;       // RDLEN
        out[p++] = 0x00; out[p++] = 0x00; out[p++] = 0x00; out[p++] = 0x00;
        ancount = 1;
    } else if (qtype == 28) {
        // AAAA record, ::
        if (p + 28 > cap) return -1;
        out[p++] = 0xC0; out[p++] = 0x0C;
        out[p++] = 0x00; out[p++] = 0x1C;       // TYPE AAAA
        out[p++] = 0x00; out[p++] = 0x01;
        out[p++] = 0x00; out[p++] = 0x00;
        out[p++] = 0x00; out[p++] = 0x3C;
        out[p++] = 0x00; out[p++] = 0x10;       // RDLEN 16
        for (int i = 0; i < 16; i++) out[p++] = 0;
        ancount = 1;
    }
    // (else: NODATA, ANCOUNT=0)

    out[6] = (uint8_t)(ancount >> 8);
    out[7] = (uint8_t)(ancount & 0xFF);
    out[8] = 0; out[9] = 0;       // NSCOUNT
    out[10] = 0; out[11] = 0;     // ARCOUNT
    return (int)p;
}

// Synthesise a NXDOMAIN reply. Used for forward timeouts and for the
// no-upstream case.
static int build_nxdomain_reply(const uint8_t *q, uint32_t qlen,
                                uint8_t *out, uint32_t cap) {
    uint32_t qend = dns_question_end(q, qlen);
    if (!qend || qend > cap) return -1;
    for (uint32_t i = 0; i < qend; i++) out[i] = q[i];
    out[2] = (uint8_t)(0x80 | (q[2] & 0x78) | (q[2] & 0x01));    // QR=1
    out[3] = (uint8_t)(0x80 | 0x03);                              // RA=1, RCODE=3
    out[6] = 0; out[7] = 0;
    out[8] = 0; out[9] = 0;
    out[10] = 0; out[11] = 0;
    return (int)qend;
}

// ============================================================
// Forward table.
// ============================================================
static int fwd_alloc_slot(void) {
    uint64_t now = pit_ticks();
    int chosen = -1;
    uint64_t oldest = (uint64_t)-1;
    for (int i = 0; i < FORWARD_N; i++) {
        if (!g_fwd[i].active) return i;
        if (g_fwd[i].expire_tick < oldest) {
            oldest = g_fwd[i].expire_tick;
            chosen = i;
        }
    }
    // All busy: evict oldest. The evicted client just gets nothing —
    // their resolver will retry with a fresh UDP transaction id.
    if (chosen >= 0 && now > g_fwd[chosen].expire_tick) {
        g_q_failed++;
        g_fwd[chosen].active = 0;
        return chosen;
    }
    return -1;
}

static void fwd_expire_tick(void) {
    uint64_t now = pit_ticks();
    for (int i = 0; i < FORWARD_N; i++) {
        if (g_fwd[i].active && now > g_fwd[i].expire_tick) {
            // Build NXDOMAIN reply manually (we don't have the original
            // query bytes any more) — synthesize a minimal one.
            uint8_t rep[64];
            int p = 0;
            rep[p++] = (uint8_t)(g_fwd[i].original_id >> 8);
            rep[p++] = (uint8_t)(g_fwd[i].original_id & 0xFF);
            rep[p++] = 0x81;          // QR=1, RD=1
            rep[p++] = 0x83;          // RA=1, RCODE=3 (NXDOMAIN)
            rep[p++] = 0; rep[p++] = 1;     // QDCOUNT=1
            rep[p++] = 0; rep[p++] = 0;
            rep[p++] = 0; rep[p++] = 0;
            rep[p++] = 0; rep[p++] = 0;
            // Re-encode QNAME from g_fwd[i].qname
            int label_start = 0;
            int rp = 0;
            while (1) {
                char c = g_fwd[i].qname[rp];
                if (c == '.' || c == 0) {
                    int slen = rp - label_start;
                    if (slen < 0 || slen > 63) { p = 0; break; }
                    if (p + 1 + slen > (int)sizeof(rep) - 4) { p = 0; break; }
                    rep[p++] = (uint8_t)slen;
                    for (int k = 0; k < slen; k++)
                        rep[p++] = (uint8_t)g_fwd[i].qname[label_start + k];
                    label_start = rp + 1;
                    if (c == 0) break;
                }
                rp++;
                if (rp > 250) { p = 0; break; }
            }
            if (p) {
                rep[p++] = 0;
                rep[p++] = 0; rep[p++] = (uint8_t)(g_fwd[i].qtype ? g_fwd[i].qtype : 1);
                rep[p++] = 0; rep[p++] = 1;
                net_send_udp(g_fwd[i].client_ip, 53, g_fwd[i].client_port,
                             rep, (uint16_t)p);
            }
            g_q_failed++;
            g_fwd[i].active = 0;
        }
    }
}

// ============================================================
// UDP RX hook — entry point from net_proto.c.
// ============================================================
static int pihole_udp_hook(uint32_t src_ip, uint16_t src_port,
                           uint16_t dst_port,
                           const uint8_t *body, uint32_t len) {
    // Forwarder reply path: upstream answered our query on our
    // ephemeral port. Match the slot, relay the reply to the client.
    if (dst_port >= PIHOLE_PORT_BASE &&
        dst_port < PIHOLE_PORT_BASE + FORWARD_N) {
        int slot = (int)(dst_port - PIHOLE_PORT_BASE);
        forward_slot_t *s = &g_fwd[slot];
        if (!s->active) return 1;       // stale; consumed but dropped
        if (len < DNS_HDR_LEN) { s->active = 0; return 1; }
        if (src_ip != net_dns_ip()) return 1;       // not from upstream
        // Relay verbatim — the original transaction id is still in place.
        if (len > 1400) { s->active = 0; g_q_failed++; return 1; }
        net_send_udp(s->client_ip, 53, s->client_port, body, (uint16_t)len);
        s->active = 0;
        return 1;
    }

    // Client query path.
    if (dst_port != 53) return 0;
    if (len < DNS_HDR_LEN) { g_q_failed++; return 1; }

    // v2.0: let the resolver shim see the query first. If it answers
    // from cache or applies a policy bypass, it returns 1 and we skip
    // the v1 forwarder. Otherwise fall through unchanged.
    if (pihole2_resolver_query(src_ip, src_port, body, len)) return 1;

    g_q_total++;
    uint16_t flags  = ((uint16_t)body[2] << 8) | body[3];
    uint16_t qdcount = ((uint16_t)body[4] << 8) | body[5];
    if ((flags & 0x8000) != 0) { g_q_failed++; return 1; }   // not a query
    if (qdcount != 1)          { g_q_failed++; return 1; }

    char name[96];
    int qn_consumed = dns_decode_qname(body, len, DNS_HDR_LEN,
                                       name, sizeof(name));
    if (!qn_consumed) { g_q_failed++; return 1; }
    uint32_t qoff = DNS_HDR_LEN + (uint32_t)qn_consumed;
    if (qoff + 4 > len) { g_q_failed++; return 1; }
    uint16_t qtype  = ((uint16_t)body[qoff] << 8) | body[qoff + 1];
    // qclass = body[qoff+2..3]; we ignore — only IN is in the wild.

    int blocked = blocklist_match(name);
    log_push(name, (uint8_t)blocked, (uint8_t)qtype, src_ip);

    if (blocked) {
        uint8_t reply[256];
        int rl = build_sinkhole_reply(body, len, qtype, reply, sizeof(reply));
        if (rl > 0) {
            net_send_udp(src_ip, 53, src_port, reply, (uint16_t)rl);
            g_q_blocked++;
        } else {
            g_q_failed++;
        }
        return 1;
    }

    // Forwarding path: pick a slot and relay upstream.
    uint32_t upstream = net_dns_ip();
    if (!upstream) {
        // No upstream — best we can do is NXDOMAIN.
        uint8_t reply[256];
        int rl = build_nxdomain_reply(body, len, reply, sizeof(reply));
        if (rl > 0) net_send_udp(src_ip, 53, src_port, reply, (uint16_t)rl);
        g_q_failed++;
        return 1;
    }

    int slot = fwd_alloc_slot();
    if (slot < 0) {
        // Table saturated — drop on the floor; client will retry.
        g_q_failed++;
        return 1;
    }
    forward_slot_t *s = &g_fwd[slot];
    s->active       = 1;
    s->original_id  = ((uint16_t)body[0] << 8) | body[1];
    s->client_port  = src_port;
    s->client_ip    = src_ip;
    s->qtype        = (uint8_t)qtype;
    s->expire_tick  = pit_ticks() + FORWARD_TIMEOUT_TICKS;
    int j = 0;
    while (name[j] && j < (int)sizeof(s->qname) - 1) {
        s->qname[j] = name[j]; j++;
    }
    s->qname[j] = 0;

    if (len > 1400) {
        s->active = 0;
        g_q_failed++;
        return 1;
    }
    int rc = net_send_udp(upstream,
                          (uint16_t)(PIHOLE_PORT_BASE + slot), 53,
                          body, (uint16_t)len);
    if (rc < 0) {
        // ARP not warm yet, etc. Slot stays active so the next tick
        // retries via the timeout path -> NXDOMAIN to client.
    }
    g_q_forwarded++;
    return 1;
}

// ============================================================
// Public init.
// ============================================================
void pihole_init(void) {
    g_q_total = g_q_blocked = g_q_forwarded = g_q_failed = 0;
    g_log_head = g_log_filled = 0;
    g_heartbeat = 0;
    for (int i = 0; i < FORWARD_N; i++) g_fwd[i].active = 0;
    g_start_tick = pit_ticks();
    net_set_udp_hook(pihole_udp_hook);
    kprintf("[pihole] init: blocklist=%u entries, forward slots=%d\n",
            (unsigned)BLOCKLIST_N, FORWARD_N);
}

// ============================================================
// Headless framebuffer status panel.
// ============================================================
static void draw_panel(void) {
    int W = (int)gfx_w(), H = (int)gfx_h();
    gfx_clear(COL_AUBERGINE);
    gfx_fill(0, 0, W, 32, COL_AUBERGINE_DARK);
    gfx_text(20, 12,
             SMOLOS_NAME " " SMOLOS_EDITION_PIHOLE " " SMOLOS_VERSION_TAG,
             COL_WHITE, COL_AUBERGINE_DARK, 1);
    gfx_fill(W - 160, 0, 160, 32, COL_UBUNTU_ORANGE);
    gfx_text(W - 150, 12, "DNS sinkhole", COL_WHITE, COL_UBUNTU_ORANGE, 1);

    // Network block.
    char ip[24], gw[24], dns[24];
    net_ip_str(net_local_ip(), ip, sizeof(ip));
    net_ip_str(net_gateway_ip(), gw, sizeof(gw));
    net_ip_str(net_dns_ip(), dns, sizeof(dns));
    char line[96];

    int y = 56;
    ksnprintf(line, sizeof(line), "Status:   %s", net_status_str());
    gfx_text(24, y, line, COL_WHITE, COL_AUBERGINE, 1); y += 18;
    ksnprintf(line, sizeof(line), "IP:       %s", ip);
    gfx_text(24, y, line, COL_WHITE, COL_AUBERGINE, 1); y += 18;
    ksnprintf(line, sizeof(line), "Gateway:  %s", gw);
    gfx_text(24, y, line, COL_WHITE, COL_AUBERGINE, 1); y += 18;
    ksnprintf(line, sizeof(line), "Upstream: %s", dns);
    gfx_text(24, y, line, COL_WHITE, COL_AUBERGINE, 1); y += 18;
    ksnprintf(line, sizeof(line), "Uptime:   %us",
              (unsigned)pihole_uptime_sec());
    gfx_text(24, y, line, COL_WHITE, COL_AUBERGINE, 1); y += 28;

    // Stats block.
    gfx_fill(20, y - 4, W - 40, 2, COL_UBUNTU_ORANGE);
    y += 8;

    uint64_t total = g_q_total;
    uint64_t blocked = g_q_blocked;
    uint32_t pct = total ? (uint32_t)((blocked * 100) / total) : 0;

    ksnprintf(line, sizeof(line), "Queries:    %lu",
              (unsigned long)total);
    gfx_text(24, y, line, COL_WHITE, COL_AUBERGINE, 2); y += 24;
    ksnprintf(line, sizeof(line), "Blocked:    %lu  (%u%%)",
              (unsigned long)blocked, (unsigned)pct);
    gfx_text(24, y, line, COL_UBUNTU_ORANGE_LT, COL_AUBERGINE, 2); y += 24;
    ksnprintf(line, sizeof(line), "Forwarded:  %lu",
              (unsigned long)g_q_forwarded);
    gfx_text(24, y, line, COL_WHITE, COL_AUBERGINE, 2); y += 24;
    ksnprintf(line, sizeof(line), "Failed:     %lu",
              (unsigned long)g_q_failed);
    gfx_text(24, y, line, COL_COOL_GREY, COL_AUBERGINE, 2); y += 24;
    ksnprintf(line, sizeof(line), "Blocklist:  %u entries (+%u runtime)",
              (unsigned)BLOCKLIST_N,
              (unsigned)pihole2_blocklist_runtime_size());
    gfx_text(24, y, line, COL_WHITE, COL_AUBERGINE, 1); y += 18;
    ksnprintf(line, sizeof(line), "Cache:      %u/%u  hits=%lu",
              (unsigned)pihole2_cache_size(),
              (unsigned)pihole2_cache_capacity(),
              (unsigned long)pihole2_cache_hits());
    gfx_text(24, y, line, COL_WHITE, COL_AUBERGINE, 1); y += 24;

    // Recent queries.
    gfx_fill(20, y - 4, W - 40, 2, COL_UBUNTU_ORANGE);
    y += 8;
    gfx_text(24, y, "Recent queries", COL_UBUNTU_ORANGE_LT,
             COL_AUBERGINE, 1);
    y += 18;

    int n = pihole_log_count();
    int show = n > 12 ? 12 : n;
    for (int i = 0; i < show; i++) {
        pihole_log_t e;
        if (!pihole_log_get(n - 1 - i, &e)) break;
        char cli[24];
        net_ip_str(e.client_ip, cli, sizeof(cli));
        const char *tag = e.blocked ? "BLOCK " : "fwd   ";
        char ln[120];
        ksnprintf(ln, sizeof(ln), "%s %s  %s", tag, cli, e.name);
        gfx_text_clip(24, y, W - 48, ln,
                      e.blocked ? COL_UBUNTU_ORANGE_LT : COL_WHITE,
                      COL_AUBERGINE, 1);
        y += 14;
        if (y > H - 20) break;
    }
}

// ============================================================
// Main task + watchdog.
// ============================================================
void pihole_main_task(void *arg) {
    (void)arg;
    g_start_tick = pit_ticks();

    uint64_t last_status = 0;
    uint64_t last_panel  = 0;
    for (;;) {
        g_heartbeat++;

        fwd_expire_tick();

        uint64_t now = pit_ticks();
        if (now - last_status > 500) {       // 5 s
            kprintf("[pihole] status=%s ip=%u.%u.%u.%u q=%lu blk=%lu fwd=%lu fail=%lu up=%us\n",
                    net_status_str(),
                    (unsigned)((net_local_ip() >> 24) & 0xFF),
                    (unsigned)((net_local_ip() >> 16) & 0xFF),
                    (unsigned)((net_local_ip() >>  8) & 0xFF),
                    (unsigned)( net_local_ip()        & 0xFF),
                    (unsigned long)g_q_total,
                    (unsigned long)g_q_blocked,
                    (unsigned long)g_q_forwarded,
                    (unsigned long)g_q_failed,
                    (unsigned)pihole_uptime_sec());
            last_status = now;
        }
        if (now - last_panel > 50) {          // 0.5 s redraw
            draw_panel();
            last_panel = now;
        }
        task_sleep_ms(100);
    }
}

void pihole_watchdog_task(void *arg) {
    (void)arg;
    uint64_t last_hb = 0;
    uint64_t stuck_for = 0;
    for (;;) {
        task_sleep_ms(2000);
        uint64_t hb = g_heartbeat;
        if (hb == last_hb) {
            stuck_for += 2;
            if (stuck_for >= 30) {
                kprintf("[piwd] heartbeat stalled %us — resetting\n",
                        (unsigned)stuck_for);
                power_reboot();
            }
        } else {
            stuck_for = 0;
            last_hb   = hb;
        }
    }
}
