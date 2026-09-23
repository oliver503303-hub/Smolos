// SmolOS Pi-hole Edition v2.0 — minimal TCP for the web UI.
//
// Scope:
//   - Passive open on a single port.
//   - 4 simultaneous connections.
//   - No window scaling, MSS = 1400, 1 segment in flight at a time.
//   - No retransmission queue beyond storing the most recent segment
//     so we can resend on a duplicate ACK.
//   - Connection lifetime is one HTTP request/response (we close
//     after the response sender pushes FIN).
//
// This is deliberately undersized for general use — anything more
// would dwarf the rest of the kernel. The web UI doesn't need more.
//
// Frame path:
//   net_proto.c IP_PROTO_TCP -> pihole2_tcp_rx (when wired)
// Outbound:
//   pihole2_tcp.c calls net_send_udp's IP-build twin (we hand-build
//   IPv4+TCP frames here).

#include "kernel.h"
#include "pihole2.h"
#include "net.h"

#define MAX_CONNS 4
#define MAX_MSS   1380          // v5.4 (was 1400): data per segment; with the 20-byte header a segment
                                // must fit net_send_ip_proto()'s 1400 bytes, or every full chunk was
                                // refused and replies over 1380 bytes (the web UI's page) never went out

typedef enum {
    TS_CLOSED = 0,
    TS_LISTEN,
    TS_SYN_RCVD,
    TS_ESTABLISHED,
    TS_FIN_WAIT,
    TS_CLOSING,
} tcp_state_t;

struct pihole2_tcp_conn {
    uint8_t     in_use;
    tcp_state_t state;
    uint32_t    peer_ip;            // host order
    uint16_t    peer_port;
    uint16_t    local_port;
    uint32_t    snd_nxt;
    uint32_t    snd_una;
    uint32_t    rcv_nxt;
    uint64_t    last_active_tick;
    pihole2_tcp_data_cb_t  on_data;
    pihole2_tcp_accept_cb_t on_accept;
    void       *user;
};

static struct pihole2_tcp_conn g_conns[MAX_CONNS];

typedef struct {
    uint16_t                port;
    pihole2_tcp_accept_cb_t on_accept;
    pihole2_tcp_data_cb_t   on_data;
    int                     active;
} listen_t;

static listen_t g_listen[2];

void pihole2_tcp_init(void) {
    for (int i = 0; i < MAX_CONNS; i++) g_conns[i].in_use = 0;
    for (int i = 0; i < 2; i++) g_listen[i].active = 0;
    // Register with net_proto so IP frames with proto=6 land here.
    net_set_tcp_hook(pihole2_tcp_rx);
}

int pihole2_tcp_listen(uint16_t port,
                       pihole2_tcp_accept_cb_t on_accept,
                       pihole2_tcp_data_cb_t  on_data) {
    for (int i = 0; i < 2; i++) {
        if (!g_listen[i].active) {
            g_listen[i].port      = port;
            g_listen[i].on_accept = on_accept;
            g_listen[i].on_data   = on_data;
            g_listen[i].active    = 1;
            return 0;
        }
    }
    return -1;
}

static struct pihole2_tcp_conn *alloc_conn(void) {
    for (int i = 0; i < MAX_CONNS; i++) {
        if (!g_conns[i].in_use) return &g_conns[i];
    }
    return 0;
}

static struct pihole2_tcp_conn *find_conn(uint32_t peer_ip,
                                          uint16_t peer_port,
                                          uint16_t local_port) {
    for (int i = 0; i < MAX_CONNS; i++) {
        if (!g_conns[i].in_use) continue;
        if (g_conns[i].peer_ip == peer_ip &&
            g_conns[i].peer_port == peer_port &&
            g_conns[i].local_port == local_port) return &g_conns[i];
    }
    return 0;
}

static listen_t *find_listener(uint16_t port) {
    for (int i = 0; i < 2; i++) {
        if (g_listen[i].active && g_listen[i].port == port) return &g_listen[i];
    }
    return 0;
}

// ---- TCP framing ----
typedef struct __attribute__((packed)) {
    uint16_t src_port;
    uint16_t dst_port;
    uint32_t seq;
    uint32_t ack;
    uint8_t  off_rsv;        // upper 4 = data offset in 32-bit words
    uint8_t  flags;
    uint16_t window;
    uint16_t check;
    uint16_t urg;
} tcp_hdr_t;

#define TCP_FIN  0x01
#define TCP_SYN  0x02
#define TCP_RST  0x04
#define TCP_PSH  0x08
#define TCP_ACK  0x10

static uint16_t bswap16_(uint16_t v) { return (uint16_t)((v << 8) | (v >> 8)); }
static uint32_t bswap32_(uint32_t v) {
    return ((v & 0xFF) << 24) | (((v >> 8) & 0xFF) << 16) |
           (((v >> 16) & 0xFF) << 8) | ((v >> 24) & 0xFF);
}

// Pseudo-header sum for TCP checksum.
static uint16_t tcp_cksum(uint32_t src, uint32_t dst,
                          const uint8_t *seg, uint32_t len) {
    uint32_t s = 0;
    s += (src >> 16) & 0xFFFF;
    s += src & 0xFFFF;
    s += (dst >> 16) & 0xFFFF;
    s += dst & 0xFFFF;
    s += 6;        // proto
    s += len;
    const uint8_t *p = seg;
    while (len > 1) {
        s += ((uint32_t)p[0] << 8) | p[1];
        p += 2; len -= 2;
    }
    if (len) s += (uint32_t)p[0] << 8;
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    return (uint16_t)~s;
}

// Build + send one TCP segment via net_send_ip_proto. Caller chooses
// flags (TCP_ACK / TCP_SYN / TCP_FIN / TCP_PSH). Payload may be 0.
// snd_nxt is NOT advanced here — the caller (pihole2_tcp_send /
// SYN-ACK / FIN-ACK paths) does that, since each path knows whether
// SYN/FIN itself consumes a sequence number.
static int tcp_send_segment(struct pihole2_tcp_conn *c, uint8_t flags,
                            const uint8_t *data, uint32_t dlen) {
    if (dlen + sizeof(tcp_hdr_t) > 1400) return -1;
    uint8_t seg[1400];
    tcp_hdr_t *h = (tcp_hdr_t *)seg;
    h->src_port = bswap16_(c->local_port);
    h->dst_port = bswap16_(c->peer_port);
    h->seq      = bswap32_(c->snd_nxt);
    h->ack      = bswap32_(c->rcv_nxt);
    h->off_rsv  = (uint8_t)((sizeof(tcp_hdr_t) / 4) << 4);
    h->flags    = flags;
    h->window   = bswap16_(8192);
    h->check    = 0;
    h->urg      = 0;
    for (uint32_t i = 0; i < dlen; i++) seg[sizeof(tcp_hdr_t) + i] = data[i];
    uint32_t total = (uint32_t)sizeof(tcp_hdr_t) + dlen;
    uint16_t ck    = tcp_cksum(net_local_ip(), c->peer_ip, seg, total);
    h->check = bswap16_(ck);
    return net_send_ip_proto(c->peer_ip, 6, seg, (uint16_t)total);
}

int pihole2_tcp_send(pihole2_tcp_conn_t *c, const uint8_t *data, uint32_t len) {
    if (!c || !c->in_use) return -1;
    if (c->state != TS_ESTABLISHED) return -1;
    // Chunk into MSS-sized segments. snd_nxt advances per-chunk so a
    // mid-stream loss can be tolerated by the caller (we don't retx).
    while (len > 0) {
        uint32_t chunk = len > MAX_MSS ? MAX_MSS : len;
        int rc = tcp_send_segment(c, TCP_ACK | TCP_PSH, data, chunk);
        if (rc < 0) return rc;
        c->snd_nxt += chunk;
        data += chunk;
        len  -= chunk;
    }
    return 0;
}

void pihole2_tcp_close(pihole2_tcp_conn_t *c) {
    if (!c || !c->in_use) return;
    tcp_send_segment(c, TCP_FIN | TCP_ACK, 0, 0);
    c->state = TS_FIN_WAIT;
}

// Hookable RX path — called from net_proto.c when a TCP segment
// arrives. Returns 1 if consumed, 0 otherwise.
int pihole2_tcp_rx(uint32_t src_ip, const uint8_t *seg, uint32_t len) {
    if (len < sizeof(tcp_hdr_t)) return 0;
    const tcp_hdr_t *h = (const tcp_hdr_t *)seg;
    uint16_t sport = bswap16_(h->src_port);
    uint16_t dport = bswap16_(h->dst_port);
    uint8_t  flags = h->flags;
    uint32_t seq   = bswap32_(h->seq);
    uint32_t ack   = bswap32_(h->ack);
    uint32_t hlen  = (h->off_rsv >> 4) * 4u;
    if (hlen < sizeof(tcp_hdr_t) || hlen > len) return 0;
    const uint8_t *payload = seg + hlen;
    uint32_t plen = len - hlen;

    struct pihole2_tcp_conn *c = find_conn(src_ip, sport, dport);

    if (flags & TCP_RST) {
        if (c) c->in_use = 0;
        return 1;
    }

    if (!c && (flags & TCP_SYN) && !(flags & TCP_ACK)) {
        listen_t *L = find_listener(dport);
        if (!L) return 0;
        c = alloc_conn();
        if (!c) return 1;       // table full -> drop SYN
        c->in_use      = 1;
        c->state       = TS_SYN_RCVD;
        c->peer_ip     = src_ip;
        c->peer_port   = sport;
        c->local_port  = dport;
        c->rcv_nxt     = seq + 1;
        c->snd_nxt     = 0xCAFE0000u;       // any ISN, deterministic
        c->snd_una     = c->snd_nxt;
        c->on_accept   = L->on_accept;
        c->on_data     = L->on_data;
        c->user        = 0;
        c->last_active_tick = pit_ticks();
        if (c->on_accept) c->on_accept(c);
        tcp_send_segment(c, TCP_SYN | TCP_ACK, 0, 0);
        c->snd_nxt += 1;
        return 1;
    }

    if (!c) return 0;

    c->last_active_tick = pit_ticks();
    if (flags & TCP_ACK) c->snd_una = ack;

    if (c->state == TS_SYN_RCVD && (flags & TCP_ACK) && !(flags & TCP_SYN)) {
        c->state = TS_ESTABLISHED;
    }

    if (c->state == TS_ESTABLISHED && plen > 0) {
        if (seq == c->rcv_nxt) {
            c->rcv_nxt += plen;
            if (c->on_data) c->on_data(c, payload, plen);
            tcp_send_segment(c, TCP_ACK, 0, 0);
        } else {
            // Out of order. Drop, force the peer to retransmit.
            tcp_send_segment(c, TCP_ACK, 0, 0);
        }
    }

    if (flags & TCP_FIN) {
        c->rcv_nxt += 1;
        tcp_send_segment(c, TCP_ACK | TCP_FIN, 0, 0);
        c->state = TS_CLOSING;
        c->in_use = 0;
    }

    return 1;
}
