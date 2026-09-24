// SmolOS — minimal protocol stack on top of the virtio-net driver.
//
// What's here:
//   - Ethernet framing
//   - ARP request/reply + a tiny 8-entry table
//   - IPv4 send + receive
//   - ICMPv4 echo (we reply to pings, and we can ping)
//   - UDP send/recv (used by DHCP and DNS clients)
//   - DHCP client (acquires IP/netmask/gateway/DNS from QEMU's built-in
//     server at 10.0.2.2)
//   - DNS resolver (A queries to net_dns_ip)
//
// What's not:
//   - TCP. There's no socket layer. This is enough to ping the Internet
//     and resolve hostnames; a port of TCP would be a separate project.
//
// All packets are big-endian on the wire. We do hand-rolled htons/ntohl
// to keep the code dependency-free.

#include "kernel.h"
#include "net_own.h"          // v5.6 Phase 4: the gates to the network's core
#include "net.h"

// v5.0: provided by socket.c / tcp.c / services.c in the desktop flavour;
// weak so the Pi-hole kernel (which has its own TCP) links without them.
int  udp_deliver(uint32_t src_ip, uint16_t sport, uint16_t dport, const uint8_t *body, uint32_t len) __attribute__((weak));
void tcp_tick(void) __attribute__((weak));
int  services_icmp_enabled(void) __attribute__((weak));

#ifndef HOST_FUZZ
#include "io.h"          // irq_save_cli / irq_restore
#endif

// ---------- byte-order helpers ----------
static inline uint16_t bswap16(uint16_t v) { return (uint16_t)((v << 8) | (v >> 8)); }
static inline uint32_t bswap32(uint32_t v) {
    return ((v & 0xFF) << 24) | (((v >> 8) & 0xFF) << 16) |
           (((v >> 16) & 0xFF) << 8) | ((v >> 24) & 0xFF);
}
#define htons(x) bswap16(x)
#define ntohs(x) bswap16(x)
#define htonl(x) bswap32(x)
#define ntohl(x) bswap32(x)

// ---------- packed protocol structs ----------
typedef struct __attribute__((packed)) {
    uint8_t  dst[6];
    uint8_t  src[6];
    uint16_t ethertype;
} eth_hdr_t;

#define ETH_TYPE_IP   0x0800
#define ETH_TYPE_ARP  0x0806

typedef struct __attribute__((packed)) {
    uint16_t htype;
    uint16_t ptype;
    uint8_t  hlen;
    uint8_t  plen;
    uint16_t op;
    uint8_t  sha[6];
    uint32_t spa;       // big-endian
    uint8_t  tha[6];
    uint32_t tpa;       // big-endian
} arp_pkt_t;

#define ARP_OP_REQUEST 1
#define ARP_OP_REPLY   2

typedef struct __attribute__((packed)) {
    uint8_t  ver_ihl;
    uint8_t  tos;
    uint16_t total_len;
    uint16_t id;
    uint16_t flags_frag;
    uint8_t  ttl;
    uint8_t  proto;
    uint16_t check;
    uint32_t src;
    uint32_t dst;
} ip_hdr_t;

#define IP_PROTO_ICMP 1
#define IP_PROTO_TCP  6
#define IP_PROTO_UDP  17

typedef struct __attribute__((packed)) {
    uint8_t  type;
    uint8_t  code;
    uint16_t check;
    uint16_t id;
    uint16_t seq;
} icmp_echo_t;

typedef struct __attribute__((packed)) {
    uint16_t src_port;
    uint16_t dst_port;
    uint16_t length;
    uint16_t check;
} udp_hdr_t;

// ---------- state ----------
static const uint8_t BCAST_MAC[6] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};

static uint32_t g_ip;        // host order
static uint32_t g_netmask;
static uint32_t g_gateway;
static uint32_t g_dns;
static int      g_dhcp_state;     // 0 = init, 1 = discover sent, 2 = request sent, 3 = bound
static uint32_t g_dhcp_xid;
static uint64_t g_dhcp_last_send_tick;
static uint32_t g_dhcp_offered_ip;
static uint32_t g_dhcp_server_ip;
static int      g_dhcp_attempts;
// v1.2: track the lease and the last seen link state so we can rebind
// after a carrier transition or refresh before the lease expires.
// Without this the box would happily run on a stale lease for the
// whole uptime — fine on QEMU's user-mode (which never expires the
// lease anyway), but real-world DHCP servers do recycle.
static uint64_t g_dhcp_lease_tick;          // tick at bind time
static uint32_t g_dhcp_lease_secs;          // most-recent lease length, default 3600
static int      g_link_was_up;              // last seen link_up() value
#ifndef PIHOLE_BUILD
// v5.5: a fixed address instead of DHCP, and a fallback address used when
// no DHCP server has answered for a while (netcfg.c sets both from
// C:\system\network.cfg). DHCP keeps asking while the fallback is in
// use and takes over when a server answers.
static int      g_fixed;                    // 1: g_ip.. are fixed, DHCP is off
static uint32_t g_fb_ip, g_fb_mask;         // 0 = no fallback
static uint32_t g_fb_after_ticks = 6000;    // 60 s without a lease
static int      g_on_fallback;
static uint64_t g_link_up_tick;
#endif

// ARP cache: 8 entries, round-robin eviction that never evicts the
// gateway. Entries learned passively (from IP traffic or unsolicited
// ARP) can only FILL a slot; they never overwrite an existing binding.
// Overwrites are accepted only from ARP replies to a request we sent
// within the last ARP_PENDING_TICKS — that closes the classic
// "spoof the gateway's IP, receive everyone's traffic" hole.
typedef struct { uint32_t ip; uint8_t mac[6]; uint8_t valid; } arp_ent_t;
#define ARP_N 8
#define ARP_PENDING_TICKS 300
static arp_ent_t g_arp[ARP_N];
static int      g_arp_evict_next;
static uint32_t g_arp_pending_ip;         // IP we last asked for
static uint64_t g_arp_pending_tick;
static uint64_t g_arp_last_req_tick;      // rate-limit outgoing requests

// Ping state (one outstanding query at a time).
static uint16_t g_ping_id, g_ping_seq;
static uint32_t g_ping_target;
static uint64_t g_ping_send_tick;
static uint32_t g_ping_last_ms;
static int      g_ping_outstanding;
static int      g_ping_replied;
static int      g_ping_sent;       // 0 while the echo is still waiting on ARP
static uint64_t g_ping_retry_tick;

// DNS state (one outstanding query).
static char     g_dns_q_name[64];
static uint16_t g_dns_q_id;
static uint16_t g_dns_q_port;      // our ephemeral source port for this query
static uint32_t g_dns_result_ip;
static int      g_dns_state;       // 0 idle, 1 sent, 2 done
static uint64_t g_dns_done_tick;   // when state became 2 (negative-cache hold)
#define DNS_NEG_HOLD_TICKS 500     // 5 s before re-asking for a failed name

extern uint32_t rand32(void);

// ---------- checksums ----------
static uint16_t cksum16(const void *data, uint32_t len, uint32_t init) {
    const uint8_t *p = data;
    uint32_t sum = init;
    while (len > 1) { sum += ((uint32_t)p[0] << 8) | p[1]; p += 2; len -= 2; }
    if (len) sum += (uint32_t)p[0] << 8;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

// ---------- ARP cache ----------
static const uint8_t *arp_lookup(uint32_t ip) {
    for (int i = 0; i < ARP_N; i++)
        if (g_arp[i].valid && g_arp[i].ip == ip) return g_arp[i].mac;
    return 0;
}

static int mac_is_usable(const uint8_t *mac) {
    int allz = 1, allf = 1;
    for (int j = 0; j < 6; j++) { if (mac[j]) allz = 0; if (mac[j] != 0xFF) allf = 0; }
    if (allz || allf) return 0;
    if (mac[0] & 1) return 0;                 // multicast bit: never a host
    const uint8_t *me = net_mac();
    int mine = 1;
    for (int j = 0; j < 6; j++) if (mac[j] != me[j]) mine = 0;
    return !mine;
}

// `trusted` = reply to our own request; only then may an existing
// binding be replaced.
static void arp_insert(uint32_t ip, const uint8_t *mac, int trusted) {
    if (!ip || ip == 0xFFFFFFFF || ip == g_ip || !mac_is_usable(mac)) return;
    for (int i = 0; i < ARP_N; i++)
        if (g_arp[i].valid && g_arp[i].ip == ip) {
            if (!trusted) return;             // passive info can't rebind
            for (int j = 0; j < 6; j++) g_arp[i].mac[j] = mac[j];
            return;
        }
    for (int i = 0; i < ARP_N; i++)
        if (!g_arp[i].valid) {
            g_arp[i].valid = 1;
            g_arp[i].ip = ip;
            for (int j = 0; j < 6; j++) g_arp[i].mac[j] = mac[j];
            return;
        }
    // Full: evict round-robin, skipping the gateway's slot.
    for (int tries = 0; tries < ARP_N; tries++) {
        int i = g_arp_evict_next;
        g_arp_evict_next = (g_arp_evict_next + 1) % ARP_N;
        if (g_gateway && g_arp[i].ip == g_gateway) continue;
        g_arp[i].ip = ip;
        for (int j = 0; j < 6; j++) g_arp[i].mac[j] = mac[j];
        return;
    }
}

// ---------- low-level send ----------
static void eth_build(uint8_t *buf, const uint8_t *dst, uint16_t type) {
    eth_hdr_t *e = (eth_hdr_t *)buf;
    for (int i = 0; i < 6; i++) e->dst[i] = dst[i];
    const uint8_t *src = net_mac();
    for (int i = 0; i < 6; i++) e->src[i] = src[i];
    e->ethertype = htons(type);
}

static void send_arp(uint16_t op, const uint8_t *target_mac, uint32_t target_ip) {
    uint8_t buf[42];
    eth_build(buf, target_mac, ETH_TYPE_ARP);
    arp_pkt_t *a = (arp_pkt_t *)(buf + sizeof(eth_hdr_t));
    a->htype = htons(1);
    a->ptype = htons(ETH_TYPE_IP);
    a->hlen  = 6;
    a->plen  = 4;
    a->op    = htons(op);
    const uint8_t *src = net_mac();
    for (int i = 0; i < 6; i++) a->sha[i] = src[i];
    a->spa = htonl(g_ip);
    for (int i = 0; i < 6; i++) a->tha[i] = target_mac[i];
    a->tpa = htonl(target_ip);
    net_send_frame(buf, sizeof(buf));
}

static void send_arp_request(uint32_t target_ip) {
    // At most one request per 10 ticks (100 ms) per target: every
    // dropped datagram used to fire its own request (and the old code
    // also sent a second copy to a 00:00:00:00:00:00 destination).
    uint64_t now = pit_ticks();
    if (target_ip == g_arp_pending_ip && now - g_arp_last_req_tick < 10) return;
    g_arp_pending_ip   = target_ip;
    g_arp_pending_tick = now;
    g_arp_last_req_tick = now;
    // Ethernet dest must be broadcast for requests.
    uint8_t buf[42];
    eth_build(buf, BCAST_MAC, ETH_TYPE_ARP);
    arp_pkt_t *a = (arp_pkt_t *)(buf + sizeof(eth_hdr_t));
    a->htype = htons(1);
    a->ptype = htons(ETH_TYPE_IP);
    a->hlen  = 6;
    a->plen  = 4;
    a->op    = htons(ARP_OP_REQUEST);
    const uint8_t *src = net_mac();
    for (int i = 0; i < 6; i++) a->sha[i] = src[i];
    a->spa = htonl(g_ip);
    for (int i = 0; i < 6; i++) a->tha[i] = 0;
    a->tpa = htonl(target_ip);
    net_send_frame(buf, sizeof(buf));
}

// Build IPv4 header; returns checksum-correct hdr. payload_len is L4 size.
static void ip_build(ip_hdr_t *ip, uint8_t proto, uint32_t src, uint32_t dst,
                     uint16_t payload_len) {
    ip->ver_ihl    = 0x45;
    ip->tos        = 0;
    ip->total_len  = htons((uint16_t)(20 + payload_len));
    ip->id         = htons((uint16_t)(rand32() & 0xFFFF));
    ip->flags_frag = 0;
    ip->ttl        = 64;
    ip->proto      = proto;
    ip->check      = 0;
    ip->src        = htonl(src);
    ip->dst        = htonl(dst);
    ip->check      = htons(cksum16(ip, 20, 0));
}

// Pseudo-header sum (used for UDP and ICMP-over-IPv6, but we only need
// it for UDP). Returns sum in network byte order pre-folded.
static uint32_t pseudo_sum(uint32_t src, uint32_t dst, uint8_t proto, uint16_t len) {
    uint32_t s = 0;
    s += (src >> 16) & 0xFFFF;
    s += src & 0xFFFF;
    s += (dst >> 16) & 0xFFFF;
    s += dst & 0xFFFF;
    s += proto;
    s += len;
    return s;
}

// Resolve and queue an Ethernet send for a destination IP. If the ARP
// entry is missing, queues an ARP request and drops the packet.
// v5.2: loopback. A datagram to our own address never reaches the wire:
// it is queued here and handed to the receive path by the net task
// (net_proto_tick), so programs can talk to this computer's own servers
// (the browser opening the web site this computer hosts). Called with
// IRQs on or off; the queue is guarded by irq_save_cli.
#define LOOP_SLOTS 64
#define LOOP_MAX   1536
static struct { uint32_t len; uint8_t data[LOOP_MAX]; } g_loop[LOOP_SLOTS];
static uint32_t g_loop_head, g_loop_count, g_loop_drops;
static int g_in_loopback;           // net_proto_rx is handling a looped-back frame
int net_rx_loopback(void) { return g_in_loopback; }
static int loopback_queue(uint8_t *buf, uint32_t len) {
    if (len > LOOP_MAX) return -1;
    eth_build(buf, net_mac(), ETH_TYPE_IP);
    uint64_t irq = irq_save_cli();
    if (g_loop_count >= LOOP_SLOTS) { g_loop_drops++; irq_restore(irq); return -1; }   // TCP sends it again
    uint32_t slot = (g_loop_head + g_loop_count) % LOOP_SLOTS;
    memcpy(g_loop[slot].data, buf, len);
    g_loop[slot].len = len;
    g_loop_count++;
    irq_restore(irq);
#if defined(SERVER_BUILD) && !defined(HOST_FUZZ)
    net_kick();                         // v5.6 Phase 4: the net task delivers it soon
#endif
    return 0;
}
static void loopback_drain(void) {
    static uint8_t frame[LOOP_MAX];
    for (int budget = 0; budget < LOOP_SLOTS; budget++) {
        uint64_t irq = irq_save_cli();
        if (!g_loop_count) { irq_restore(irq); return; }
        uint32_t len = g_loop[g_loop_head].len;
        memcpy(frame, g_loop[g_loop_head].data, len);
        g_loop_head = (g_loop_head + 1) % LOOP_SLOTS;
        g_loop_count--;
        irq_restore(irq);
        g_in_loopback = 1;
        net_proto_rx(frame, len);
        g_in_loopback = 0;
    }
}

static int eth_send_ip(uint32_t dst_ip, uint8_t *buf, uint32_t len) {
    if (g_ip && dst_ip == g_ip) return loopback_queue(buf, len);
    uint32_t next_hop = dst_ip;
    if (g_netmask) {
        if ((dst_ip & g_netmask) != (g_ip & g_netmask) && g_gateway)
            next_hop = g_gateway;
    } else if (g_gateway) {
        next_hop = g_gateway;
    }
    const uint8_t *mac = arp_lookup(next_hop);
    if (!mac) {
        send_arp_request(next_hop);
        return -1;
    }
    eth_build(buf, mac, ETH_TYPE_IP);
    return net_send_frame(buf, len);
}

// ---------- ICMP ----------
static int send_ping(uint32_t dst_ip, uint16_t id, uint16_t seq) {
    uint8_t buf[14 + 20 + 8 + 32];
    ip_hdr_t *ip = (ip_hdr_t *)(buf + 14);
    icmp_echo_t *icmp = (icmp_echo_t *)(buf + 14 + 20);
    uint8_t *payload = buf + 14 + 20 + 8;
    for (int i = 0; i < 32; i++) payload[i] = (uint8_t)('a' + (i % 26));
    icmp->type  = 8;            // echo request
    icmp->code  = 0;
    icmp->id    = htons(id);
    icmp->seq   = htons(seq);
    icmp->check = 0;
    icmp->check = htons(cksum16(icmp, 8 + 32, 0));
    ip_build(ip, IP_PROTO_ICMP, g_ip, dst_ip, 8 + 32);
    return eth_send_ip(dst_ip, buf, sizeof(buf));
}

static void handle_icmp(const ip_hdr_t *ip, const uint8_t *payload, uint32_t plen) {
    if (plen < sizeof(icmp_echo_t)) return;
    const icmp_echo_t *icmp = (const icmp_echo_t *)payload;
    uint32_t src_ip = ntohl(ip->src);

    // Never answer echo requests whose source is not a plausible unicast
    // host (0.0.0.0, broadcast, multicast 224/4, our own address): those
    // are the classic amplification / reflection patterns.
    if (icmp->type == 8 && (src_ip == 0 || src_ip == 0xFFFFFFFF ||
                            (src_ip >> 28) >= 0xE || src_ip == g_ip)) return;
    if (icmp->type == 8 && services_icmp_enabled && !services_icmp_enabled()) return;   // v5.0: switched off in Network Services
    if (icmp->type == 8) {
        // Reply to ping.
        uint8_t buf[14 + 20 + 1500];
        if (plen > 1500) plen = 1500;
        icmp_echo_t *r = (icmp_echo_t *)(buf + 14 + 20);
        for (uint32_t i = 0; i < plen; i++) ((uint8_t *)r)[i] = payload[i];
        r->type  = 0;       // echo reply
        r->check = 0;
        r->check = htons(cksum16(r, plen, 0));
        ip_build((ip_hdr_t *)(buf + 14), IP_PROTO_ICMP, g_ip, src_ip, (uint16_t)plen);
        eth_send_ip(src_ip, buf, 14 + 20 + plen);
        return;
    }
    if (icmp->type == 0 && g_ping_outstanding) {
        // Echo reply for our outstanding ping. Match id, seq AND source —
        // otherwise a stale reply from a previous burst (or another
        // host on the LAN happening to echo our id) would close out the
        // current request with a bogus RTT.
        if (ntohs(icmp->id) == g_ping_id &&
            ntohs(icmp->seq) == g_ping_seq &&
            src_ip == g_ping_target) {
            uint64_t now = pit_ticks();
            uint64_t elapsed = now - g_ping_send_tick;
            g_ping_last_ms = (uint32_t)(elapsed * 10);   // PIT @ 100 Hz
            g_ping_outstanding = 0;
            g_ping_replied = 1;
        }
    }
}

// ---------- UDP ----------
int net_send_udp(uint32_t dst_ip, uint16_t src_port, uint16_t dst_port,
                 const void *data, uint16_t len) {
    NET_GATE(int, net_send_udp(dst_ip, src_port, dst_port, data, len));
    if (len > 1400) return -1;
    if (!g_ip) return -1;
    uint8_t buf[14 + 20 + 8 + 1400];
    ip_hdr_t  *ip  = (ip_hdr_t *)(buf + 14);
    udp_hdr_t *udp = (udp_hdr_t *)(buf + 14 + 20);
    uint8_t   *pl  = buf + 14 + 20 + 8;
    for (uint16_t i = 0; i < len; i++) pl[i] = ((const uint8_t *)data)[i];

    udp->src_port = htons(src_port);
    udp->dst_port = htons(dst_port);
    udp->length   = htons((uint16_t)(8 + len));
    udp->check    = 0;
    uint32_t init = pseudo_sum(g_ip, dst_ip, IP_PROTO_UDP, (uint16_t)(8 + len));
    udp->check = htons(cksum16(udp, 8 + len, init));
    if (udp->check == 0) udp->check = 0xFFFF;

    ip_build(ip, IP_PROTO_UDP, g_ip, dst_ip, (uint16_t)(8 + len));
    return eth_send_ip(dst_ip, buf, (uint32_t)(14 + 20 + 8 + len));
}

// Backwards-compatible alias for the rest of this file.
static inline int send_udp(uint32_t dst_ip, uint16_t src_port, uint16_t dst_port,
                           const void *data, uint16_t len) {
    return net_send_udp(dst_ip, src_port, dst_port, data, len);
}

// Optional UDP RX hook — wired by pihole.c when running in DNS-server mode.
static net_udp_hook_t g_udp_hook;
void net_set_udp_hook(net_udp_hook_t hook) { g_udp_hook = hook; }

// Optional TCP RX hook — wired by pihole2_tcp.c when running the
// Pi-hole edition's web UI. Desktop builds never set it.
static net_tcp_hook_t g_tcp_hook;
void net_set_tcp_hook(net_tcp_hook_t hook) { g_tcp_hook = hook; }

// Send a raw IPv4 datagram with an arbitrary protocol number. Used by
// pihole2_tcp.c to ship HTTP replies. Returns 0 on a queued send, -1
// if no link / no IP / no ARP / oversize.
int net_send_ip_proto(uint32_t dst_ip, uint8_t proto,
                      const void *data, uint16_t len) {
    if (len > 1400) return -1;
    if (!g_ip) return -1;
    uint8_t buf[14 + 20 + 1400];
    ip_hdr_t *ip = (ip_hdr_t *)(buf + 14);
    uint8_t  *pl = buf + 14 + 20;
    for (uint16_t i = 0; i < len; i++) pl[i] = ((const uint8_t *)data)[i];
    ip_build(ip, proto, g_ip, dst_ip, len);
    return eth_send_ip(dst_ip, buf, (uint32_t)(14 + 20 + len));
}

// Forward to whichever subsystem expects UDP.
static void handle_udp(const ip_hdr_t *ip, const uint8_t *upayload, uint32_t plen);

// ---------- IPv4 ----------
static void handle_ip(const uint8_t *frame, uint32_t flen) {
    if (flen < sizeof(eth_hdr_t) + 20) return;
    const eth_hdr_t *eth = (const eth_hdr_t *)frame;
    const ip_hdr_t *ip = (const ip_hdr_t *)(frame + sizeof(eth_hdr_t));
    if ((ip->ver_ihl >> 4) != 4) return;
    uint32_t hlen = (ip->ver_ihl & 0xF) * 4;
    if (hlen < 20) return;
    uint16_t total = ntohs(ip->total_len);
    if (total < hlen) return;
    if (sizeof(eth_hdr_t) + total > flen) return;
    // Header checksum: a corrupted header can point the parser at the
    // wrong protocol/length, so verify it before trusting any field.
    if (cksum16(ip, hlen, 0) != 0) return;
    // No reassembly: drop anything that is a fragment (offset != 0 or
    // More Fragments set). Parsing a fragment as a whole datagram
    // would hand a truncated UDP/ICMP body to the handlers.
    if (ntohs(ip->flags_frag) & 0x3FFF) return;

    uint32_t dst = ntohl(ip->dst);
#ifndef PIHOLE_BUILD
    // v5.5: mDNS (224.0.0.251, UDP only) for the <name>.local responder
    if (dst == 0xE00000FB && ip->proto != IP_PROTO_UDP) return;
    if (g_ip && dst != g_ip && dst != 0xFFFFFFFF && dst != 0xE00000FB) return;
#else
    if (g_ip && dst != g_ip && dst != 0xFFFFFFFF) {
        // Not for us and not a broadcast.
        return;
    }
#endif

    // Passive ARP learning. If the source IP is on our subnet, drop the
    // sender's MAC into the ARP cache so a reactive responder (the
    // Pi-hole edition's DNS server) can ship the first reply without
    // first having to do its own ARP request — which eth_send_ip would
    // otherwise drop the packet for. We only learn for in-subnet IPs to
    // avoid mixing up off-LAN addresses with the gateway's MAC.
    uint32_t src = ntohl(ip->src);
    if (g_ip && g_netmask && src &&
        (src & g_netmask) == (g_ip & g_netmask)) {
        arp_insert(src, eth->src, 0);      // fill-only, never rebind
    }

    const uint8_t *payload = frame + sizeof(eth_hdr_t) + hlen;
    uint32_t plen = (uint32_t)total - hlen;

    switch (ip->proto) {
        case IP_PROTO_ICMP: handle_icmp(ip, payload, plen); break;
        case IP_PROTO_UDP:  handle_udp(ip,  payload, plen); break;
        case IP_PROTO_TCP:
            if (g_tcp_hook) g_tcp_hook(src, payload, plen);
            break;
        default: break;
    }
}

static void handle_arp(const uint8_t *frame, uint32_t flen) {
    if (flen < sizeof(eth_hdr_t) + sizeof(arp_pkt_t)) return;
    const arp_pkt_t *a = (const arp_pkt_t *)(frame + sizeof(eth_hdr_t));
    if (ntohs(a->htype) != 1 || ntohs(a->ptype) != ETH_TYPE_IP) return;
    if (a->hlen != 6 || a->plen != 4) return;

    uint32_t spa = ntohl(a->spa);
    uint16_t op  = ntohs(a->op);
    // Address conflict: someone else claims our IP. Log it, don't learn.
    if (g_ip && spa == g_ip) {
        static uint64_t last_warn;
        if (pit_ticks() - last_warn > 1000) {
            last_warn = pit_ticks();
            kprintf("[net] WARN: ARP conflict — another host claims our IP\n");
        }
        return;
    }
    // A reply is trusted (may overwrite) only if it answers a request we
    // sent recently for exactly that IP. Everything else — gratuitous
    // replies, requests from strangers — may only fill an empty slot.
    int trusted = (op == ARP_OP_REPLY && spa == g_arp_pending_ip &&
                   pit_ticks() - g_arp_pending_tick <= ARP_PENDING_TICKS);
    arp_insert(spa, a->sha, trusted);
    if (trusted) g_arp_pending_ip = 0;

    if (op == ARP_OP_REQUEST) {
        uint32_t tpa = ntohl(a->tpa);
        if (g_ip && tpa == g_ip && mac_is_usable(a->sha))
            send_arp(ARP_OP_REPLY, a->sha, spa);
    }
}

void net_proto_rx(const uint8_t *frame, uint32_t len) {
    NET_OWNED();
    if (len < sizeof(eth_hdr_t)) return;
    const eth_hdr_t *e = (const eth_hdr_t *)frame;
    uint16_t et = ntohs(e->ethertype);
    if (et == ETH_TYPE_ARP) handle_arp(frame, len);
    else if (et == ETH_TYPE_IP) handle_ip(frame, len);
}

// ---------- DHCP client ----------
//
// Walks the four-state Discover/Offer/Request/Ack handshake against
// QEMU's built-in DHCP server (10.0.2.2 in the user-mode network
// default). On success populates g_ip / g_netmask / g_gateway / g_dns.

#define DHCP_OP_REQUEST 1
#define DHCP_OP_REPLY   2

typedef struct __attribute__((packed)) {
    uint8_t  op, htype, hlen, hops;
    uint32_t xid;
    uint16_t secs, flags;
    uint32_t ciaddr, yiaddr, siaddr, giaddr;
    uint8_t  chaddr[16];
    uint8_t  sname[64];
    uint8_t  file[128];
    uint32_t magic;
    uint8_t  options[312];
} dhcp_msg_t;

#define DHCP_MAGIC 0x63825363

static void dhcp_send(uint8_t type, uint32_t requested_ip, uint32_t server_ip) {
    dhcp_msg_t m;
    for (size_t i = 0; i < sizeof(m); i++) ((uint8_t *)&m)[i] = 0;
    m.op    = DHCP_OP_REQUEST;
    m.htype = 1;
    m.hlen  = 6;
    m.xid   = htonl(g_dhcp_xid);
    m.flags = 0;
    const uint8_t *mac = net_mac();
    for (int i = 0; i < 6; i++) m.chaddr[i] = mac[i];
    m.magic = htonl(DHCP_MAGIC);

    // options: type, [requested-ip, server-id], param-request-list, end
    int o = 0;
    m.options[o++] = 53; m.options[o++] = 1; m.options[o++] = type;
    if (requested_ip) {
        m.options[o++] = 50; m.options[o++] = 4;
        m.options[o++] = (uint8_t)((requested_ip >> 24) & 0xFF);
        m.options[o++] = (uint8_t)((requested_ip >> 16) & 0xFF);
        m.options[o++] = (uint8_t)((requested_ip >>  8) & 0xFF);
        m.options[o++] = (uint8_t)((requested_ip      ) & 0xFF);
    }
    if (server_ip) {
        m.options[o++] = 54; m.options[o++] = 4;
        m.options[o++] = (uint8_t)((server_ip >> 24) & 0xFF);
        m.options[o++] = (uint8_t)((server_ip >> 16) & 0xFF);
        m.options[o++] = (uint8_t)((server_ip >>  8) & 0xFF);
        m.options[o++] = (uint8_t)((server_ip      ) & 0xFF);
    }
    // Param request list: subnet, router, DNS.
    m.options[o++] = 55; m.options[o++] = 3;
    m.options[o++] = 1; m.options[o++] = 3; m.options[o++] = 6;
    m.options[o++] = 255;

    // DHCP sends to broadcast L2 + L3 0.0.0.0 -> 255.255.255.255 over UDP 68->67.
    // Hand-build the frame because eth_send_ip can't broadcast.
    uint8_t frame[14 + 20 + 8 + sizeof(dhcp_msg_t)];
    eth_build(frame, BCAST_MAC, ETH_TYPE_IP);
    ip_hdr_t  *ip  = (ip_hdr_t *)(frame + 14);
    udp_hdr_t *udp = (udp_hdr_t *)(frame + 14 + 20);
    uint8_t   *pl  = frame + 14 + 20 + 8;

    for (size_t i = 0; i < sizeof(m); i++) pl[i] = ((uint8_t *)&m)[i];

    udp->src_port = htons(68);
    udp->dst_port = htons(67);
    udp->length   = htons((uint16_t)(8 + sizeof(m)));
    udp->check    = 0;          // optional in IPv4 UDP
    ip->ver_ihl    = 0x45;
    ip->tos        = 0;
    ip->total_len  = htons((uint16_t)(20 + 8 + sizeof(m)));
    ip->id         = htons((uint16_t)(rand32() & 0xFFFF));
    ip->flags_frag = 0;
    ip->ttl        = 64;
    ip->proto      = IP_PROTO_UDP;
    ip->check      = 0;
    ip->src        = 0;
    ip->dst        = 0xFFFFFFFF;
    ip->check      = htons(cksum16(ip, 20, 0));

    net_send_frame(frame, sizeof(frame));
}

static inline uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int dhcp_parse(const uint8_t *opts, uint32_t olen,
                      uint8_t *out_type, uint32_t *out_subnet,
                      uint32_t *out_router, uint32_t *out_dns,
                      uint32_t *out_server, uint32_t *out_lease) {
    *out_type = 0;
    uint32_t i = 0;
    while (i < olen) {
        uint8_t code = opts[i++];
        if (code == 0) continue;
        if (code == 255) break;
        if (i >= olen) break;
        uint8_t len = opts[i++];
        if (i + len > olen) break;
        switch (code) {
            case 1:  if (len == 4) *out_subnet = be32(opts + i); break;
            case 3:  if (len >= 4) *out_router = be32(opts + i); break;
            case 6:  if (len >= 4) *out_dns    = be32(opts + i); break;
            case 51: if (len == 4) *out_lease  = be32(opts + i); break;
            case 53: if (len == 1) *out_type   = opts[i]; break;
            case 54: if (len == 4) *out_server = be32(opts + i); break;
            default: break;
        }
        i += len;
    }
    return *out_type != 0;
}

static void handle_dhcp_reply(const uint8_t *upayload, uint32_t plen) {
    // Only the fixed BOOTP header + magic (240 bytes) is mandatory; the
    // options field is variable-length on the wire. Requiring the full
    // sizeof(dhcp_msg_t) (552, i.e. our own padded 312-byte options)
    // silently dropped every real reply — QEMU's slirp OFFER carries
    // 308 option bytes and most real DHCP servers send even less, so
    // the client could never leave the discover state.
    const uint32_t fixed = __builtin_offsetof(dhcp_msg_t, options);
    if (plen < fixed + 1) return;
    const dhcp_msg_t *m = (const dhcp_msg_t *)upayload;
    if (m->op != DHCP_OP_REPLY) return;
    if (ntohl(m->xid) != g_dhcp_xid) return;
    if (ntohl(m->magic) != DHCP_MAGIC) return;

    uint32_t olen = plen - fixed;
    if (olen > sizeof(m->options)) olen = sizeof(m->options);

    uint8_t  type = 0;
    uint32_t subnet = 0, router = 0, dns = 0, server = 0, lease = 0;
    if (!dhcp_parse(m->options, olen,
                    &type, &subnet, &router, &dns, &server, &lease)) return;

    uint32_t yiaddr = ntohl(m->yiaddr);
    // The offered/acked address must be a plausible unicast host address.
    int addr_ok = yiaddr != 0 && yiaddr != 0xFFFFFFFF && (yiaddr >> 28) < 0xE;

    if (type == 2 /* OFFER */ && g_dhcp_state == 1) {
        if (!addr_ok) return;
        g_dhcp_offered_ip = yiaddr;
        g_dhcp_server_ip  = server;
        dhcp_send(3 /* REQUEST */, yiaddr, server);
        g_dhcp_state = 2;
        g_dhcp_last_send_tick = pit_ticks();
    } else if (type == 6 /* NAK */ && (g_dhcp_state == 2 || g_dhcp_state == 4)) {
        // Server refused our (re)request: start over from DISCOVER
        // instead of re-sending the same REQUEST every 2 s forever.
        kprintf("[net] DHCP NAK — restarting discovery\n");
        if (g_dhcp_state == 4) g_ip = g_netmask = g_gateway = g_dns = 0;
        g_dhcp_state = 0;
        g_dhcp_xid = rand32();
        g_dhcp_attempts = 0;
        g_dhcp_last_send_tick = 0;
    } else if (type == 5 /* ACK */ && (g_dhcp_state == 2 || g_dhcp_state == 4)) {
        if (!addr_ok) return;
        if (g_dhcp_state == 4 && yiaddr != g_ip) {
            // A renew that hands us a different address: our ARP cache
            // and any in-flight conversation are stale. Rebind cleanly.
            for (int i = 0; i < ARP_N; i++) g_arp[i].valid = 0;
        }
#ifndef PIHOLE_BUILD
        if (g_fixed) return;                          // switched to a fixed address meanwhile
        if (g_on_fallback) {
            kprintf("[net] a DHCP server answered: leaving the fallback address\n");
            g_on_fallback = 0;
            for (int i = 0; i < ARP_N; i++) g_arp[i].valid = 0;
        }
#endif
        g_ip      = yiaddr;
        g_netmask = subnet;
        g_gateway = router;
        g_dns     = dns;
        g_dhcp_state = 3;
        g_dhcp_attempts = 0;
        g_dhcp_lease_tick = pit_ticks();
        // Lease time from option 51, clamped to something sane; default
        // to an hour when the server didn't say.
        if (lease < 60) lease = 60;
        if (lease > 7 * 24 * 3600) lease = 7 * 24 * 3600;
        g_dhcp_lease_secs = lease ? lease : 3600;
        char ips[24], gws[24], dns_s[24];
        net_ip_str(g_ip, ips, sizeof(ips));
        net_ip_str(g_gateway, gws, sizeof(gws));
        net_ip_str(g_dns, dns_s, sizeof(dns_s));
        kprintf("[net] DHCP bound: ip=%s gw=%s dns=%s lease=%us\n",
                ips, gws, dns_s, (unsigned)g_dhcp_lease_secs);
    }
}

// ---------- DNS ----------
static int dns_encode_qname(const char *host, uint8_t *out, int cap) {
    int wp = 0;
    int label_start = 0;
    int rp = 0;
    while (1) {
        char c = host[rp];
        if (c == '.' || c == 0) {
            int len = rp - label_start;
            if (len < 0 || len > 63) return -1;
            if (wp + 1 + len > cap - 1) return -1;
            out[wp++] = (uint8_t)len;
            for (int i = 0; i < len; i++) out[wp++] = (uint8_t)host[label_start + i];
            label_start = rp + 1;
            if (c == 0) break;
        }
        rp++;
        if (rp > 250) return -1;
    }
    if (wp >= cap) return -1;
    out[wp++] = 0;
    return wp;
}

static void dns_send_query(const char *host) {
    if (!g_dns) return;
    uint8_t pkt[256];
    g_dns_q_id = (uint16_t)(rand32() & 0xFFFF);

    pkt[0] = (uint8_t)(g_dns_q_id >> 8);
    pkt[1] = (uint8_t)(g_dns_q_id & 0xFF);
    pkt[2] = 0x01;       // RD=1, opcode standard query
    pkt[3] = 0x00;
    pkt[4] = 0; pkt[5] = 1;     // QDCOUNT=1
    pkt[6] = 0; pkt[7] = 0;
    pkt[8] = 0; pkt[9] = 0;
    pkt[10] = 0; pkt[11] = 0;

    int qn_len = dns_encode_qname(host, pkt + 12, (int)sizeof(pkt) - 12 - 4);
    if (qn_len < 0) return;
    int p = 12 + qn_len;
    pkt[p++] = 0; pkt[p++] = 1;     // QTYPE = A
    pkt[p++] = 0; pkt[p++] = 1;     // QCLASS = IN

    // Random source port + random ID: a reply must match both (and come
    // from the configured resolver) to be accepted.
    g_dns_q_port = (uint16_t)(49152 + (rand32() & 0x3FFF));
    send_udp(g_dns, g_dns_q_port, 53, pkt, (uint16_t)p);
}

static void dns_finish(void) {
    g_dns_state = 2;
    g_dns_done_tick = pit_ticks();
}

static void dns_handle_reply(const uint8_t *p, uint32_t len) {
    if (len < 12) return;
    uint16_t id = ((uint16_t)p[0] << 8) | p[1];
    if (id != g_dns_q_id) return;
    if (!(p[2] & 0x80)) return;                 // QR=0: a query, not a reply
    uint8_t rcode = p[3] & 0x0F;
    uint16_t qdcount = ((uint16_t)p[4] << 8) | p[5];
    uint16_t ancount = ((uint16_t)p[6] << 8) | p[7];
    if (rcode != 0 || ancount == 0 || qdcount == 0) { dns_finish(); return; }
    // Skip QNAME.
    uint32_t off = 12;
    while (off < len && p[off] != 0) {
        if ((p[off] & 0xC0) == 0xC0) { off += 2; goto past_qname; }
        off += (uint32_t)p[off] + 1;
    }
    off++;     // null
past_qname:
    off += 4;     // QTYPE+QCLASS
    // Read first answer.
    while (off + 12 <= len && ancount > 0) {
        // Skip NAME (might be a pointer).
        if (off + 2 > len) return;
        if ((p[off] & 0xC0) == 0xC0) off += 2;
        else {
            while (off < len && p[off] != 0) {
                if ((p[off] & 0xC0) == 0xC0) { off += 2; goto skipped; }
                off += (uint32_t)p[off] + 1;
            }
            off++;
        }
skipped:
        if (off + 10 > len) return;
        uint16_t type = ((uint16_t)p[off] << 8) | p[off + 1];
        uint16_t rdlen = ((uint16_t)p[off + 8] << 8) | p[off + 9];
        off += 10;
        if (off + rdlen > len) return;
        if (type == 1 && rdlen == 4) {
            uint32_t ipa = ((uint32_t)p[off] << 24) | ((uint32_t)p[off+1] << 16)
                         | ((uint32_t)p[off+2] << 8) | p[off+3];
            // Refuse answers that can't be a remote unicast host.
            if (ipa != 0 && ipa != 0xFFFFFFFF && (ipa >> 28) < 0xE) {
                g_dns_result_ip = ipa;
                dns_finish();
                return;
            }
        }
        off += rdlen;
        ancount--;
    }
    dns_finish();
}

// ---------- UDP dispatch ----------
static void handle_udp(const ip_hdr_t *ip, const uint8_t *upayload, uint32_t plen) {
    if (plen < sizeof(udp_hdr_t)) return;
    const udp_hdr_t *udp = (const udp_hdr_t *)upayload;
    uint16_t sport = ntohs(udp->src_port);
    uint16_t dport = ntohs(udp->dst_port);
    uint16_t ulen  = ntohs(udp->length);
    if (ulen < sizeof(udp_hdr_t) || ulen > plen) return;
    const uint8_t *body = upayload + sizeof(udp_hdr_t);
    uint32_t blen = (uint32_t)(ulen - sizeof(udp_hdr_t));

    // Pi-hole edition installs a hook that grabs port 53 + ephemeral
    // forwarder replies. If it consumes the packet we stop here so the
    // built-in DNS *client* doesn't also try to interpret it.
    if (g_udp_hook && g_udp_hook(ntohl(ip->src), sport, dport, body, blen)) {
        return;
    }
    // v5.0: datagram sockets and kernel UDP listeners (desktop flavour).
    if (udp_deliver && dport != 68 && udp_deliver(ntohl(ip->src), sport, dport, body, blen)) return;

    if (dport == 68) {
        handle_dhcp_reply(body, blen);
    } else if (g_dns_state == 1 && dport == g_dns_q_port && sport == 53 &&
               ntohl(ip->src) == g_dns) {
        // Only the configured resolver, answering on the exact port we
        // asked from, with the right transaction ID (checked inside).
        dns_handle_reply(body, blen);
    }
}

// ---------- public state queries ----------
uint32_t net_local_ip(void)   { return g_ip; }
uint32_t net_gateway_ip(void) { return g_gateway; }
uint32_t net_subnet(void)     { return g_netmask; }
uint32_t net_dns_ip(void)     { return g_dns; }

const char *net_status_str(void) {
    if (!net_present()) return "no NIC";
    if (!net_link_up()) return "no link";
#ifndef PIHOLE_BUILD
    if (g_fixed) return "online (fixed address)";
    if (g_on_fallback) return "online (fallback address, no DHCP server)";
#endif
    switch (g_dhcp_state) {
        case 0: return "DHCP init";
        case 1: return "DHCP discover";
        case 2: return "DHCP request";
        case 3: return "online";
    }
    return "?";
}

#ifndef PIHOLE_BUILD
// v5.5 (netcfg.c): ip 0 = back to DHCP.
void net_set_fixed(uint32_t ip, uint32_t mask, uint32_t gw, uint32_t dns) {
    NET_GATE_V(net_set_fixed(ip, mask, gw, dns));
    uint64_t fl = irq_save_cli();
    for (int i = 0; i < ARP_N; i++) g_arp[i].valid = 0;
    if (ip) {
        g_fixed = 1; g_on_fallback = 0;
        g_ip = ip; g_netmask = mask; g_gateway = gw; g_dns = dns;
        g_dhcp_state = 0;
    } else {
        int was = g_fixed;
        g_fixed = 0;
        if (was) { g_ip = g_netmask = g_gateway = g_dns = 0; g_on_fallback = 0; }
        g_dhcp_state = 0; g_dhcp_xid = rand32(); g_dhcp_attempts = 0; g_dhcp_last_send_tick = 0;
        g_link_up_tick = pit_ticks();
    }
    irq_restore(fl);
}
void net_set_fallback(uint32_t ip, uint32_t mask, uint32_t after_secs) {
    NET_GATE_V(net_set_fallback(ip, mask, after_secs));
    uint64_t fl = irq_save_cli();
    if (g_on_fallback && (ip != g_fb_ip || mask != g_fb_mask)) {   // move to the new one (or none)
        g_ip = ip; g_netmask = mask;
        if (!ip) { g_on_fallback = 0; g_gateway = g_dns = 0; }
    }
    g_fb_ip = ip; g_fb_mask = mask;
    if (after_secs) g_fb_after_ticks = after_secs * 100;
    irq_restore(fl);
}
// 0 none, 1 DHCP, 2 fixed, 3 fallback
uint32_t net_addr_source(void) {
    if (!g_ip) return 0;
    return g_fixed ? 2 : g_on_fallback ? 3 : 1;
}

// v5.5: one UDP datagram to a multicast group (mDNS), TTL 255 as RFC 6762 asks.
int net_send_udp_mcast(uint32_t group, uint16_t sport, uint16_t dport, const void *data, uint16_t len) {
    NET_GATE(int, net_send_udp_mcast(group, sport, dport, data, len));
    if (len > 1400 || !g_ip || !net_present()) return -1;
    uint8_t buf[14 + 20 + 8 + 1400];
    uint8_t mac[6] = { 0x01, 0x00, 0x5E, (uint8_t)((group >> 16) & 0x7F), (uint8_t)(group >> 8), (uint8_t)group };
    eth_build(buf, mac, ETH_TYPE_IP);
    ip_hdr_t  *ip  = (ip_hdr_t *)(buf + 14);
    udp_hdr_t *udp = (udp_hdr_t *)(buf + 14 + 20);
    memcpy(buf + 14 + 20 + 8, data, len);
    udp->src_port = htons(sport);
    udp->dst_port = htons(dport);
    udp->length   = htons((uint16_t)(8 + len));
    udp->check    = 0;
    udp->check    = htons(cksum16(udp, 8 + len, pseudo_sum(g_ip, group, IP_PROTO_UDP, (uint16_t)(8 + len))));
    if (udp->check == 0) udp->check = 0xFFFF;
    ip_build(ip, IP_PROTO_UDP, g_ip, group, (uint16_t)(8 + len));
    ip->ttl = 255;
    ip->check = 0;
    ip->check = htons(cksum16(ip, 20, 0));
    return net_send_frame(buf, (uint32_t)(14 + 20 + 8 + len));
}
#endif

int net_ping(uint32_t dest_ip) {
    NET_GATE(int, net_ping(dest_ip));
    if (!net_present() || !net_link_up() || !g_ip) return 0;
    if (dest_ip == 0 || dest_ip == 0xFFFFFFFF || (dest_ip >> 28) >= 0xE) return 0;
    uint64_t fl = irq_save_cli();          // net task may be mid-reply
    g_ping_id      = (uint16_t)(rand32() & 0xFFFF);
    g_ping_seq    += 1;
    g_ping_target  = dest_ip;
    g_ping_send_tick = pit_ticks();
    g_ping_retry_tick = g_ping_send_tick;
    g_ping_last_ms = 0;
    g_ping_outstanding = 1;
    g_ping_replied = 0;
    g_ping_sent = 0;
    irq_restore(fl);
    // The first echo to a host whose MAC we don't know yet is dropped by
    // eth_send_ip (it fires the ARP request instead). That is not a
    // failure: net_proto_tick re-sends the echo once ARP has answered,
    // and the RTT clock starts at the real send.
    if (send_ping(dest_ip, g_ping_id, g_ping_seq) > 0) {
        g_ping_sent = 1;
        g_ping_send_tick = pit_ticks();
    }
    return 1;
}

uint32_t net_ping_last_ms(void) { return g_ping_last_ms; }
int      net_ping_replied(void) { return g_ping_replied; }

static int host_name_ok(const char *host) {
    int n = 0;
    for (; host[n]; n++) {
        char c = host[n];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '-' || c == '.';
        if (!ok) return 0;
    }
    return n > 0 && n < (int)sizeof(g_dns_q_name);
}

int net_resolve(const char *host, uint32_t *out) {
    NET_GATE(int, net_resolve(host, out));
    // Already an IP literal?
    if (net_parse_ip(host, out)) return 1;
    // Names longer than our query buffer used to be truncated for the
    // retries and the cache compare but sent whole the first time, so
    // they could never match and re-queried on every call.
    if (!host_name_ok(host)) return 0;
    int same = (strcmp(host, g_dns_q_name) == 0);
    if (g_dns_state == 2 && same) {
        if (g_dns_result_ip) { *out = g_dns_result_ip; return 1; }
        // Negative answer (NXDOMAIN / no A record): report it and hold
        // it for a while instead of re-asking on every 100 ms tick.
        if (pit_ticks() - g_dns_done_tick < DNS_NEG_HOLD_TICKS) return -1;
    }
    // Start a new query if idle (or a new name).
    if (g_dns_state != 1 || !same) {
        uint64_t fl = irq_save_cli();      // net task reads these in its tick
        strcpy(g_dns_q_name, host);
        g_dns_result_ip = 0;
        g_dns_state = 1;
        irq_restore(fl);
        dns_send_query(g_dns_q_name);
    }
    return 0;
}

// ---------- init + tick ----------
void net_proto_init(void) {
    g_ip = 0; g_gateway = 0; g_netmask = 0; g_dns = 0;
    g_dhcp_xid = rand32();
    g_dhcp_state = 0;
    g_dhcp_last_send_tick = 0;
    g_dhcp_attempts = 0;
    for (int i = 0; i < ARP_N; i++) g_arp[i].valid = 0;
    g_arp_evict_next = 0;
    g_arp_pending_ip = 0;
    g_dns_state = 0;
    g_dns_q_name[0] = 0;
    g_dhcp_lease_secs = 0;
    g_dhcp_lease_tick = 0;
    g_link_was_up = net_present() ? net_link_up() : 0;
}

void net_proto_tick(void) {
    NET_OWNED();
    loopback_drain();
    if (!net_present()) return;
    if (tcp_tick) tcp_tick();                 // v5.0: retransmits, TIME_WAIT (desktop flavour)

    int link = net_link_up();
    // Carrier transition handling. Two cases:
    //   - link went down: drop the bound state so a future link-up
    //     restarts DHCP from scratch instead of running with a stale
    //     IP. Without this a brief NIC reset on QEMU leaves the box
    //     thinking it still owns its old address.
    //   - link came back up: kick DHCP off again immediately.
    if (link != g_link_was_up) {
        if (!link) {
            kprintf("[net] link down\n");
#ifndef PIHOLE_BUILD
            if (!g_fixed && (g_dhcp_state == 3 || g_on_fallback)) {
                kprintf("[net] dropping the address (link lost)\n");
                g_ip = g_netmask = g_gateway = g_dns = 0;
                g_on_fallback = 0;
            }
            g_link_up_tick = 0;
#else
            if (g_dhcp_state == 3) {
                kprintf("[net] dropping DHCP lease (link lost)\n");
                g_ip = g_netmask = g_gateway = g_dns = 0;
            }
#endif
            g_dhcp_state = 0;
        } else {
            kprintf("[net] link up\n");
            g_dhcp_state = 0;
            g_dhcp_xid = rand32();
            g_dhcp_last_send_tick = 0;
        }
        g_link_was_up = link;
    }
    if (!link) return;

    uint64_t now = pit_ticks();
#ifndef PIHOLE_BUILD
    if (link && !g_link_up_tick) g_link_up_tick = now ? now : 1;
    if (g_fixed) goto after_dhcp;
    if (g_dhcp_state != 3 && g_dhcp_state != 4 && !g_on_fallback && g_fb_ip &&
        now - g_link_up_tick > g_fb_after_ticks) {
        g_ip = g_fb_ip; g_netmask = g_fb_mask; g_gateway = 0; g_dns = 0;
        g_on_fallback = 1;
        char ips[24]; net_ip_str(g_ip, ips, sizeof(ips));
        kprintf("[net] no DHCP server answered: using the fallback address %s\n", ips);
    }
#endif

    // DHCP state machine. PIT @ 100 Hz, so 200 ticks = 2 s.
    // States: 0 init, 1 discover sent, 2 request sent (offer phase),
    //         3 bound, 4 renewing.
    if (g_dhcp_state != 3) {
        // Exponential backoff: 2, 4, 8, 16 s (cap) between retransmits
        // so an absent server isn't spammed forever at 2 s.
        uint64_t gap = 200;
        int e = g_dhcp_attempts < 3 ? g_dhcp_attempts : 3;
        gap <<= e;
        // A renew that never gets answered: once the whole lease has
        // run out we no longer own the address. Drop it and rediscover.
        if (g_dhcp_state == 4 && g_dhcp_lease_secs &&
            now - g_dhcp_lease_tick > (uint64_t)g_dhcp_lease_secs * 100) {
            kprintf("[net] DHCP lease expired without renewal — dropping IP\n");
            g_ip = g_netmask = g_gateway = g_dns = 0;
            g_dhcp_state = 0;
            g_dhcp_xid = rand32();
            g_dhcp_attempts = 0;
            g_dhcp_last_send_tick = 0;
        }
        if (now - g_dhcp_last_send_tick > gap || g_dhcp_state == 0) {
            if (g_dhcp_state == 0 || g_dhcp_state == 1) {
                dhcp_send(1 /* DISCOVER */, 0, 0);
                g_dhcp_state = 1;
            } else if (g_dhcp_state == 2) {
                dhcp_send(3 /* REQUEST */, g_dhcp_offered_ip, g_dhcp_server_ip);
            } else if (g_dhcp_state == 4) {
                dhcp_send(3 /* REQUEST */, g_ip, g_dhcp_server_ip);
            }
            g_dhcp_last_send_tick = now;
            g_dhcp_attempts++;
        }
    } else {
        // Bound. RFC 2131 says renew at 50% of lease (T1). PIT @ 100 Hz
        // -> ticks per second is 100. Trigger the renew once the
        // halfway point has passed.
        uint64_t half_ticks = (uint64_t)g_dhcp_lease_secs * 100 / 2;
        if (g_dhcp_lease_secs > 0 &&
            now - g_dhcp_lease_tick > half_ticks) {
            kprintf("[net] DHCP renewing (lease half elapsed)\n");
            g_dhcp_state = 4;
            g_dhcp_last_send_tick = 0;     // force next tick to send REQUEST
        }
    }

#ifndef PIHOLE_BUILD
after_dhcp:
#endif
    // Ping: re-send while ARP was unresolved (every 200 ms), time out
    // 3 s after the echo actually left.
    if (g_ping_outstanding && !g_ping_sent && now - g_ping_retry_tick >= 20) {
        g_ping_retry_tick = now;
        if (send_ping(g_ping_target, g_ping_id, g_ping_seq) > 0) {
            g_ping_sent = 1;
            g_ping_send_tick = now;
        }
    }
    if (g_ping_outstanding && now - g_ping_send_tick > 300) {
        g_ping_outstanding = 0;
        g_ping_last_ms = 0;
    }

    // DNS retry: 2 s.
    static uint64_t s_dns_last;
    if (g_dns_state == 1 && now - s_dns_last > 200) {
        dns_send_query(g_dns_q_name);
        s_dns_last = now;
    }
}
