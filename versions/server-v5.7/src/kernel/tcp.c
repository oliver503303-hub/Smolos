// SmolOS — TCP (v5.0, roadmap item 5).
//
// A real, if modest, TCP: the full state machine, both active and
// passive opens, an 8 KiB send buffer and an 8 KiB receive window per
// connection, retransmission with exponential back-off, RST on closed
// ports, TIME_WAIT. Simplifications: no out-of-order reassembly (a
// segment beyond rcv_nxt is dropped and the sender retransmits), no
// congestion window beyond a fixed 4-segment flight, MSS 1380 (the IP
// layer sends at most 1400 bytes per datagram), no options but MSS.
//
// Threading: every entry point disables interrupts for its duration
// (the tables are shared between the net task, which runs tcp_rx and
// tcp_tick, and the tasks calling the API). Blocking calls park the
// caller with task_block_current() and are woken by the net task.
// Frames are handed to net_send_ip_proto() while IRQs are off; the
// virtio driver only touches its rings there.

#include "kernel.h"
#include "net_own.h"          // v5.6 Phase 4: the gates to the network's core
#ifndef HOST_FUZZ
#include "io.h"
#endif
#include "net.h"
#include "tcp.h"

#define TCP_BUF        8192
#ifdef SERVER_BUILD
// v5.7: a 32 KiB receive window (Server Edition): uploads (File Station,
// SMB, SFTP) were held at about 0.2 MB/s by 8 KiB a round trip
#define TCP_RBUF       32768
#else
#define TCP_RBUF       TCP_BUF
#endif
#define TCP_MSS        1380
#define TCP_FLIGHT_MAX 4
#define RTO_MIN_TICKS  30            // 300 ms (PIT ticks are 10 ms)
#define RTO_MAX_TICKS  800
#define RTX_MAX        6
#define TIME_WAIT_TICKS 200          // 2 s
#define SYN_RCVD_TIMEOUT 1000        // 10 s
#define HALF_OPEN_PER_LISTENER 16    // v5.4: SYN_RCVD connections of one listener
#define HALF_OPEN_MAX    32          // ... and of all listeners together
#define HALF_OPEN_MIN_AGE 100        // ticks (1 s) before one may be pushed out for a new SYN

#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10

typedef struct __attribute__((packed)) {
    uint16_t sport, dport;
    uint32_t seq, ack;
    uint8_t  off;            // data offset << 4
    uint8_t  flags;
    uint16_t win, check, urg;
} tcp_hdr_t;

// v5.6: a task waiting for news of a connection or listener, with its
// number: the task may be ended while it waits and its slot given to a
// new task, which must not be woken by mistake (task_wake_id)
typedef struct { task_t *t; int id; } waiter_t;

typedef struct {
    int      used, state;
    uint32_t rip;  uint16_t rport, lport;
    uint32_t snd_una, snd_nxt, snd_wnd;
    uint32_t rcv_nxt;
    uint8_t *rx, *tx;
    uint32_t rx_len;         // bytes received, in order, not yet read
    uint32_t tx_len;         // bytes queued; tx[0] <-> snd_una
    uint32_t tx_sent;        // of those, bytes already transmitted (snd_nxt - snd_una, minus SYN/FIN)
    int      fin_sent, fin_acked, fin_rcvd, app_closed;
    int      err;            // pending error for the application (errno)
    uint64_t rtx_deadline; uint32_t rto; int rtx_count;
    uint64_t expire;         // TIME_WAIT / SYN_RCVD deadline
    int      listener;       // -1 or the listener that spawned us (until accepted)
    int      accepted;
    waiter_t waiter;
    uint32_t peer_mss;
    uint64_t last_challenge; // v5.4: tick of the last challenge ACK (RFC 5961), at most 10 a second
} conn_t;

typedef struct {
    int      used;
    uint16_t port;
    int      backlog;
    int      queue[16]; int qh, qn;
    waiter_t waiter;
    uint32_t gen;            // v5.1: part of the listener id handed out
} listener_t;

static conn_t     g_c[TCP_MAX_CONNS];
static listener_t g_l[TCP_MAX_LISTEN];
static uint16_t   g_next_port = 49152;
static uint32_t   g_stat_rx, g_stat_tx, g_stat_rst, g_stat_rtx;

static inline uint16_t tbs16(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }
static inline uint32_t tbs32(uint32_t v) { return ((v >> 24) & 0xFF) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24); }
static int seq_lt(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }
static int seq_le(uint32_t a, uint32_t b) { return (int32_t)(a - b) <= 0; }

static uint16_t tcp_csum(const uint8_t *p, uint32_t len, uint32_t sum) {
    while (len > 1) { sum += ((uint32_t)p[0] << 8) | p[1]; p += 2; len -= 2; }
    if (len) sum += (uint32_t)p[0] << 8;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}
static uint32_t tcp_pseudo(uint32_t src, uint32_t dst, uint32_t len) {
    return (src >> 16) + (src & 0xFFFF) + (dst >> 16) + (dst & 0xFFFF) + 6 + len;
}

// ---------------------------------------------------------------- send
static void wake_w(const waiter_t *w) { if (w->t) task_wake_id(w->t, w->id); }
static void wake(conn_t *c) { wake_w(&c->waiter); }

// Build and send one segment. data may be NULL.
static int emit(uint32_t rip, uint16_t rport, uint16_t lport, uint32_t seq, uint32_t ack,
                uint8_t flags, uint16_t win, const uint8_t *data, uint32_t dlen, int with_mss) {
    static uint8_t seg[20 + 4 + TCP_MSS];
    uint32_t lip = net_local_ip();
    if (!lip) return -1;
    tcp_hdr_t *h = (tcp_hdr_t *)seg;
    uint32_t hl = 20 + (with_mss ? 4 : 0);
    h->sport = tbs16(lport); h->dport = tbs16(rport);
    h->seq = tbs32(seq); h->ack = tbs32(ack);
    h->off = (uint8_t)((hl / 4) << 4); h->flags = flags;
    h->win = tbs16(win); h->check = 0; h->urg = 0;
    if (with_mss) { seg[20] = 2; seg[21] = 4; seg[22] = (uint8_t)(TCP_MSS >> 8); seg[23] = (uint8_t)TCP_MSS; }
    if (dlen) memcpy(seg + hl, data, dlen);
    h->check = tbs16(tcp_csum(seg, hl + dlen, tcp_pseudo(lip, rip, hl + dlen)));
    g_stat_tx++;
    return net_send_ip_proto(rip, 6, seg, (uint16_t)(hl + dlen));
}

static void send_rst_for(uint32_t rip, const tcp_hdr_t *h, uint32_t dlen) {
    uint32_t seq = tbs32(h->seq), ack = tbs32(h->ack);
    uint8_t fl = h->flags;
    g_stat_rst++;
    if (fl & F_ACK) emit(rip, tbs16(h->sport), tbs16(h->dport), ack, 0, F_RST, 0, 0, 0, 0);
    else emit(rip, tbs16(h->sport), tbs16(h->dport), 0, seq + dlen + ((fl & F_SYN) ? 1 : 0) + ((fl & F_FIN) ? 1 : 0), F_RST | F_ACK, 0, 0, 0, 0);
}

static uint16_t rwin(conn_t *c) { return (uint16_t)(TCP_RBUF - c->rx_len); }

static void send_ack(conn_t *c) {
    emit(c->rip, c->rport, c->lport, c->snd_nxt, c->rcv_nxt, F_ACK, rwin(c), 0, 0, 0);
}

static void arm_rtx(conn_t *c) {
    if (!c->rtx_deadline) { c->rtx_deadline = pit_ticks() + c->rto; }
}

// Push unsent data (and the FIN when the app closed) within the window.
static void output(conn_t *c) {
    if (c->state != TCPS_ESTABLISHED && c->state != TCPS_CLOSE_WAIT) return;
    uint32_t inflight = c->tx_sent;
    uint32_t wnd = c->snd_wnd;
    int segs = 0;
    while (c->tx_sent < c->tx_len && segs < TCP_FLIGHT_MAX) {
        if (inflight >= wnd) break;
        uint32_t n = c->tx_len - c->tx_sent;
        uint32_t mss = c->peer_mss ? c->peer_mss : TCP_MSS;
        if (mss > TCP_MSS) mss = TCP_MSS;
        if (n > mss) n = mss;
        if (n > wnd - inflight) n = wnd - inflight;
        if (n == 0) break;
        uint8_t fl = F_ACK | ((c->tx_sent + n == c->tx_len) ? F_PSH : 0);
        if (emit(c->rip, c->rport, c->lport, c->snd_nxt, c->rcv_nxt, fl, rwin(c), c->tx + c->tx_sent, n, 0) < 0) break;
        c->snd_nxt += n; c->tx_sent += n; inflight += n; segs++;
        arm_rtx(c);
    }
    if (c->app_closed && !c->fin_sent && c->tx_sent == c->tx_len) {
        if (emit(c->rip, c->rport, c->lport, c->snd_nxt, c->rcv_nxt, F_FIN | F_ACK, rwin(c), 0, 0, 0) == 0 || 1) {
            c->fin_sent = 1; c->snd_nxt++;
            c->state = (c->state == TCPS_CLOSE_WAIT) ? TCPS_LAST_ACK : TCPS_FIN_WAIT_1;
            arm_rtx(c);
        }
    }
}

// Resend from snd_una: the first unacked segment (or SYN / FIN).
static void retransmit(conn_t *c) {
    g_stat_rtx++;
    if (c->state == TCPS_SYN_SENT) { emit(c->rip, c->rport, c->lport, c->snd_una, 0, F_SYN, rwin(c), 0, 0, 1); return; }
    if (c->state == TCPS_SYN_RCVD) { emit(c->rip, c->rport, c->lport, c->snd_una, c->rcv_nxt, F_SYN | F_ACK, rwin(c), 0, 0, 1); return; }
    if (c->tx_sent > 0) {
        uint32_t n = c->tx_sent;
        uint32_t mss = c->peer_mss ? c->peer_mss : TCP_MSS; if (mss > TCP_MSS) mss = TCP_MSS;
        if (n > mss) n = mss;
        emit(c->rip, c->rport, c->lport, c->snd_una, c->rcv_nxt, F_ACK | F_PSH, rwin(c), c->tx, n, 0);
    } else if (c->fin_sent && !c->fin_acked) {
        emit(c->rip, c->rport, c->lport, c->snd_nxt - 1, c->rcv_nxt, F_FIN | F_ACK, rwin(c), 0, 0, 0);
    }
}

static void release(conn_t *c) {
    if (c->rx) kfree(c->rx);
    if (c->tx) kfree(c->tx);
    memset(c, 0, sizeof(*c));
    c->listener = -1;
}

// The connection is over (error or fully closed). Keep the slot for the
// application until it closes its side; if it already did, free now.
static void finish(conn_t *c, int err) {
    if (err && !c->err) c->err = err;
    c->state = TCPS_CLOSED;
    c->rtx_deadline = 0;
    wake(c);
    // wake the listener too (a SYN_RCVD that died)
    if (c->listener >= 0 && g_l[c->listener].used) wake_w(&g_l[c->listener].waiter);
    if (c->app_closed || (c->listener >= 0 && !c->accepted)) release(c);
}

static conn_t *alloc_conn(void) {
    for (int i = 0; i < TCP_MAX_CONNS; i++) if (!g_c[i].used) {
        conn_t *c = &g_c[i];
        memset(c, 0, sizeof(*c));
        c->rx = (uint8_t *)kmalloc(TCP_RBUF); c->tx = (uint8_t *)kmalloc(TCP_BUF);
        if (!c->rx || !c->tx) { if (c->rx) kfree(c->rx); if (c->tx) kfree(c->tx); memset(c, 0, sizeof(*c)); return 0; }
        c->used = 1; c->listener = -1; c->rto = RTO_MIN_TICKS; c->snd_wnd = TCP_BUF;
        return c;
    }
    return 0;
}

static conn_t *find_conn(uint32_t rip, uint16_t rport, uint16_t lport) {
    for (int i = 0; i < TCP_MAX_CONNS; i++) {
        conn_t *c = &g_c[i];
        if (c->used && c->state != TCPS_CLOSED && c->rip == rip && c->rport == rport && c->lport == lport) return c;
    }
    return 0;
}
static listener_t *find_listener(uint16_t port) {
    for (int i = 0; i < TCP_MAX_LISTEN; i++) if (g_l[i].used && g_l[i].port == port) return &g_l[i];
    return 0;
}
static int port_in_use(uint16_t port) {
    if (find_listener(port)) return 1;
    for (int i = 0; i < TCP_MAX_CONNS; i++) if (g_c[i].used && g_c[i].lport == port) return 1;
    return 0;
}
static uint16_t ephemeral(void) {
    for (int i = 0; i < 16384; i++) {
        uint16_t p = g_next_port++;
        if (g_next_port < 49152) g_next_port = 49152;
        if (!port_in_use(p)) return p;
    }
    return 0;
}

// ---------------------------------------------------------------- receive
static void parse_mss(conn_t *c, const uint8_t *opt, uint32_t olen) {
    uint32_t i = 0;
    while (i < olen) {
        uint8_t k = opt[i];
        if (k == 0) break;
        if (k == 1) { i++; continue; }
        if (i + 1 >= olen) break;
        uint8_t l = opt[i + 1];
        if (l < 2 || i + l > olen) break;
        if (k == 2 && l == 4) c->peer_mss = ((uint32_t)opt[i + 2] << 8) | opt[i + 3];
        i += l;
    }
}

int tcp_rx(uint32_t src_ip, const uint8_t *seg, uint32_t len) {
    NET_OWNED();
    if (len < 20) return 1;
    const tcp_hdr_t *h = (const tcp_hdr_t *)seg;
    uint32_t hl = (uint32_t)(h->off >> 4) * 4;
    if (hl < 20 || hl > len) return 1;
    uint32_t lip = net_local_ip();
    if (!lip) return 1;
    // Reject reflection sources. Our own address is only valid on a
    // segment we sent to ourselves (v5.2 loopback), never from the wire.
    if (src_ip == 0 || src_ip == 0xFFFFFFFF || (src_ip >> 28) >= 0xE || (src_ip == lip && !net_rx_loopback())) return 1;
    if (tcp_csum(seg, len, tcp_pseudo(src_ip, lip, len)) != 0) return 1;
    g_stat_rx++;
    uint16_t sport = tbs16(h->sport), dport = tbs16(h->dport);
    uint32_t seq = tbs32(h->seq), ack = tbs32(h->ack);
    uint8_t fl = h->flags;
    const uint8_t *data = seg + hl; uint32_t dlen = len - hl;

    uint64_t irq = irq_save_cli();
    conn_t *c = find_conn(src_ip, sport, dport);
    if (!c) {
        listener_t *l = (fl & F_SYN) && !(fl & F_ACK) ? find_listener(dport) : 0;
        if (!l || (fl & F_RST)) {
            if (!(fl & F_RST)) send_rst_for(src_ip, h, dlen);
            irq_restore(irq);
            return 1;
        }
        // passive open
        if (l->qn >= l->backlog) { irq_restore(irq); return 1; }     // backlog full: let them retry
        // v5.4: half-open connections are limited per listener and in all,
        // so a flood of SYNs cannot take every connection in the table. At
        // the limit, a half-open connection older than a second (a real
        // client finishes its handshake in one round trip) makes room;
        // otherwise this SYN is dropped and the client sends it again.
        {
            int mine = 0, all = 0, ls = (int)(l - g_l);
            conn_t *old_mine = 0, *old_all = 0;
            for (int i = 0; i < TCP_MAX_CONNS; i++) {
                conn_t *o = &g_c[i];
                if (!o->used || o->state != TCPS_SYN_RCVD) continue;
                all++;
                if (!old_all || o->expire < old_all->expire) old_all = o;
                if (o->listener == ls) { mine++; if (!old_mine || o->expire < old_mine->expire) old_mine = o; }
            }
            conn_t *victim = mine >= HALF_OPEN_PER_LISTENER ? old_mine : all >= HALF_OPEN_MAX ? old_all : 0;
            if (victim) {
                if (victim->expire - SYN_RCVD_TIMEOUT + HALF_OPEN_MIN_AGE > pit_ticks()) { irq_restore(irq); return 1; }
                release(victim);
            }
        }
        c = alloc_conn();
        if (!c) { send_rst_for(src_ip, h, dlen); irq_restore(irq); return 1; }
        c->rip = src_ip; c->rport = sport; c->lport = dport;
        c->listener = (int)(l - g_l);
        c->rcv_nxt = seq + 1;
        c->snd_una = rand32(); c->snd_nxt = c->snd_una + 1;
        c->snd_wnd = tbs16(h->win);
        parse_mss(c, seg + 20, hl - 20);
        c->state = TCPS_SYN_RCVD;
        c->expire = pit_ticks() + SYN_RCVD_TIMEOUT;
        emit(c->rip, c->rport, c->lport, c->snd_una, c->rcv_nxt, F_SYN | F_ACK, rwin(c), 0, 0, 1);
        arm_rtx(c);
        irq_restore(irq);
        return 1;
    }

    if (fl & F_RST) {
        // v5.4 (RFC 5961 3.2): only a reset at exactly the next expected
        // sequence number ends the connection; one elsewhere in the window
        // gets a "challenge" ACK, which a real peer answers with an exact
        // reset. A blind attacker must now guess the number exactly.
        if (c->state == TCPS_SYN_SENT) { if (ack == c->snd_nxt) finish(c, TCP_ECONNREFUSED); }
        else if (seq == c->rcv_nxt) finish(c, TCP_ECONNRESET);
        else if (seq_lt(c->rcv_nxt, seq) && seq_lt(seq, c->rcv_nxt + TCP_RBUF + 1) &&
                 c->state != TCPS_SYN_RCVD && c->state != TCPS_CLOSED && pit_ticks() - c->last_challenge >= 10) {
            c->last_challenge = pit_ticks();
            send_ack(c);
        }
        irq_restore(irq);
        return 1;
    }

    if (c->state == TCPS_SYN_SENT) {
        if (!(fl & F_SYN) || !(fl & F_ACK) || ack != c->snd_nxt) {
            emit(c->rip, c->rport, c->lport, ack, 0, F_RST, 0, 0, 0, 0);
            irq_restore(irq); return 1;
        }
        c->rcv_nxt = seq + 1; c->snd_una = ack; c->snd_wnd = tbs16(h->win);
        parse_mss(c, seg + 20, hl - 20);
        c->state = TCPS_ESTABLISHED; c->rtx_deadline = 0; c->rtx_count = 0; c->rto = RTO_MIN_TICKS;
        send_ack(c);
        wake(c);
        irq_restore(irq);
        return 1;
    }

    // Everything below needs ACK set
    if (!(fl & F_ACK)) { irq_restore(irq); return 1; }

    if (c->state == TCPS_SYN_RCVD) {
        if (ack != c->snd_nxt) { send_rst_for(src_ip, h, dlen); irq_restore(irq); return 1; }
        c->snd_una = ack; c->snd_wnd = tbs16(h->win);
        c->state = TCPS_ESTABLISHED; c->rtx_deadline = 0; c->rtx_count = 0; c->expire = 0;
        listener_t *l = c->listener >= 0 ? &g_l[c->listener] : 0;
        if (l && l->used && l->qn < 16) { l->queue[(l->qh + l->qn) % 16] = (int)(c - g_c); l->qn++; wake_w(&l->waiter); }
        else { finish(c, 0); irq_restore(irq); return 1; }
        // fall through: the ACK may carry data
    }

    // ACK processing
    if (seq_lt(c->snd_una, ack) && seq_le(ack, c->snd_nxt)) {
        uint32_t acked = ack - c->snd_una;
        // FIN counts as one sequence number after the data
        uint32_t data_acked = acked;
        if (c->fin_sent && ack == c->snd_nxt) { data_acked = acked - 1; c->fin_acked = 1; }
        if (data_acked > c->tx_sent) data_acked = c->tx_sent;
        if (data_acked) {
            memmove(c->tx, c->tx + data_acked, c->tx_len - data_acked);
            c->tx_len -= data_acked; c->tx_sent -= data_acked;
        }
        c->snd_una = ack;
        c->rtx_count = 0; c->rto = RTO_MIN_TICKS;
        c->rtx_deadline = (c->tx_sent || (c->fin_sent && !c->fin_acked)) ? pit_ticks() + c->rto : 0;
        wake(c);                                   // room in the send buffer
        if (c->fin_acked) {
            if (c->state == TCPS_FIN_WAIT_1) c->state = TCPS_FIN_WAIT_2;
            else if (c->state == TCPS_CLOSING) { c->state = TCPS_TIME_WAIT; c->expire = pit_ticks() + TIME_WAIT_TICKS; }
            else if (c->state == TCPS_LAST_ACK) { finish(c, 0); irq_restore(irq); return 1; }
        }
    }
    c->snd_wnd = tbs16(h->win);

    // Data
    int need_ack = 0;
    if (dlen && (c->state == TCPS_ESTABLISHED || c->state == TCPS_FIN_WAIT_1 || c->state == TCPS_FIN_WAIT_2)) {
        if (seq_lt(seq, c->rcv_nxt)) {                // partly old: trim
            uint32_t skip = c->rcv_nxt - seq;
            if (skip >= dlen) { dlen = 0; } else { data += skip; dlen -= skip; seq = c->rcv_nxt; }
        }
        if (dlen && seq == c->rcv_nxt) {
            uint32_t room = TCP_RBUF - c->rx_len;
            uint32_t take = dlen < room ? dlen : room;
            memcpy(c->rx + c->rx_len, data, take);
            c->rx_len += take; c->rcv_nxt += take;
            if (take < dlen) fl &= (uint8_t)~F_FIN;            // FIN not yet in sequence
            wake(c);
        }
        need_ack = 1;                                           // in-order, dup or out-of-order: ack what we have
    } else if (dlen) need_ack = 1;

    if ((fl & F_FIN) && seq + dlen == c->rcv_nxt) {
        if (!c->fin_rcvd) {
            c->fin_rcvd = 1; c->rcv_nxt++;
            if (c->state == TCPS_ESTABLISHED) c->state = TCPS_CLOSE_WAIT;
            else if (c->state == TCPS_FIN_WAIT_1) { c->state = c->fin_acked ? TCPS_TIME_WAIT : TCPS_CLOSING; if (c->fin_acked) c->expire = pit_ticks() + TIME_WAIT_TICKS; }
            else if (c->state == TCPS_FIN_WAIT_2) { c->state = TCPS_TIME_WAIT; c->expire = pit_ticks() + TIME_WAIT_TICKS; }
            wake(c);
        }
        need_ack = 1;
    }
    if (need_ack) send_ack(c);
    output(c);
    irq_restore(irq);
    return 1;
}

// ---------------------------------------------------------------- timers
void tcp_tick(void) {
    NET_OWNED();
    uint64_t irq = irq_save_cli();
    uint64_t now = pit_ticks();
    for (int i = 0; i < TCP_MAX_CONNS; i++) {
        conn_t *c = &g_c[i];
        if (!c->used) continue;
        if (c->state == TCPS_TIME_WAIT && now >= c->expire) { finish(c, 0); continue; }
        if (c->state == TCPS_SYN_RCVD && c->expire && now >= c->expire) { finish(c, TCP_ETIMEDOUT); continue; }
        if (c->rtx_deadline && now >= c->rtx_deadline) {
            if (++c->rtx_count > RTX_MAX) {
                finish(c, c->state == TCPS_SYN_SENT ? TCP_ETIMEDOUT : TCP_ETIMEDOUT);
                continue;
            }
            retransmit(c);
            c->rto *= 2; if (c->rto > RTO_MAX_TICKS) c->rto = RTO_MAX_TICKS;
            c->rtx_deadline = now + c->rto;
        }
        if (c->state == TCPS_ESTABLISHED || c->state == TCPS_CLOSE_WAIT) output(c);
    }
    irq_restore(irq);
}

// ---------------------------------------------------------------- API
static void park(waiter_t *slot) {
    // Called with IRQs off: register, block, yield with IRQs on, return with IRQs off again.
    slot->t = task_current();
    slot->id = task_id(slot->t);
    task_block_current();
    __asm__ __volatile__("sti");
    sched_yield();
    __asm__ __volatile__("cli");
    slot->t = 0; slot->id = 0;
}

// Listener ids carry a generation (id = gen * TCP_MAX_LISTEN + slot), so
// an id stays dead after tcp_listen_close() even when the slot is reused
// at once. Without it a task blocked in accept() on a closed listener
// woke up, found the slot in use again (a restart on another port) and
// kept serving it: every web-server restart leaked a task.
static uint32_t g_lgen = 1;

static listener_t *listener_of(int lid, int *slot) {
    if (lid < TCP_MAX_LISTEN) return 0;
    int i = lid % TCP_MAX_LISTEN;
    uint32_t gen = (uint32_t)(lid / TCP_MAX_LISTEN);
    listener_t *l = &g_l[i];
    if (!l->used || l->gen != gen) return 0;
    if (slot) *slot = i;
    return l;
}

int tcp_listen(uint16_t port, int backlog) {
    NET_GATE(int, tcp_listen(port, backlog));
    if (port == 0) return -TCP_EINVAL;
    uint64_t irq = irq_save_cli();
    if (find_listener(port)) { irq_restore(irq); return -TCP_EADDRINUSE; }
    for (int i = 0; i < TCP_MAX_LISTEN; i++) if (!g_l[i].used) {
        memset(&g_l[i], 0, sizeof(g_l[i]));
        g_l[i].used = 1; g_l[i].port = port; g_l[i].backlog = backlog < 1 ? 1 : backlog > 16 ? 16 : backlog;
        if (++g_lgen >= (1u << 20)) g_lgen = 1;
        g_l[i].gen = g_lgen;
        irq_restore(irq);
        return (int)(g_lgen * TCP_MAX_LISTEN) + i;
    }
    irq_restore(irq);
    return -TCP_ENOMEM;
}

void tcp_listen_close(int lid) {
    NET_GATE_V(tcp_listen_close(lid));
    uint64_t irq = irq_save_cli();
    int slot;
    listener_t *l = listener_of(lid, &slot);
    if (l) {
        // abort queued and half-open connections of this listener
        for (int i = 0; i < TCP_MAX_CONNS; i++) {
            conn_t *c = &g_c[i];
            if (c->used && c->listener == slot && !c->accepted) {
                emit(c->rip, c->rport, c->lport, c->snd_nxt, c->rcv_nxt, F_RST | F_ACK, 0, 0, 0, 0);
                release(c);
            }
        }
        waiter_t w = l->waiter;             // woken: its accept() fails now
        memset(l, 0, sizeof(*l));           // (the waiter is cleared with it)
        wake_w(&w);
    }
    irq_restore(irq);
}

int tcp_accept(int lid, int block) {
    NET_GATE(int, tcp_accept(lid, block));
    uint64_t irq = irq_save_cli();
    for (;;) {
        int slot;
        listener_t *l = listener_of(lid, &slot);
        if (!l) { irq_restore(irq); return -TCP_EINVAL; }
        if (l->qn > 0) {
            int cid = l->queue[l->qh]; l->qh = (l->qh + 1) % 16; l->qn--;
            conn_t *c = &g_c[cid];
            if (c->used && c->listener == slot) { c->accepted = 1; c->listener = -1; irq_restore(irq); return cid; }
            continue;
        }
        if (!block) { irq_restore(irq); return -TCP_EAGAIN; }
        park(&l->waiter);
    }
}

int tcp_connect(uint32_t ip, uint16_t port, int block) {
    NET_GATE(int, tcp_connect(ip, port, block));
    if (!ip || !port) return -TCP_EINVAL;
    if (!net_local_ip()) return -TCP_ENETDOWN;
    uint64_t irq = irq_save_cli();
    conn_t *c = alloc_conn();
    if (!c) { irq_restore(irq); return -TCP_ENOMEM; }
    c->rip = ip; c->rport = port; c->lport = ephemeral();
    c->accepted = 1;
    c->snd_una = rand32(); c->snd_nxt = c->snd_una + 1;
    c->state = TCPS_SYN_SENT;
    emit(c->rip, c->rport, c->lport, c->snd_una, 0, F_SYN, rwin(c), 0, 0, 1);
    c->rtx_deadline = pit_ticks() + c->rto;
    int cid = (int)(c - g_c);
    int r = block ? tcp_wait_connected(cid) : 0;
    irq_restore(irq);
    return r < 0 ? r : cid;
}

static conn_t *get(int cid) { return (cid >= 0 && cid < TCP_MAX_CONNS && g_c[cid].used) ? &g_c[cid] : 0; }

// v5.6: wait while connection `cid` (tcp_connect with block = 0) is
// being set up: 0 once it is established; if it failed, the connection is
// released and the error returned. The caller keeps the id where a kill
// finds it before it waits (sock_connect): a program ended while it waited
// here used to leave the connection behind for good.
int tcp_wait_connected(int cid) {
    uint64_t irq = irq_save_cli();
    conn_t *c = get(cid);
    if (!c) { irq_restore(irq); return -TCP_EINVAL; }
    while (c->used && c->state == TCPS_SYN_SENT) park(&c->waiter);
    int r = 0;
    if (!c->used || c->state == TCPS_CLOSED) { r = -(c->err ? c->err : TCP_ECONNREFUSED); if (c->used) release(c); }
    irq_restore(irq);
    return r;
}

int tcp_send(int cid, const void *buf, uint32_t n, int block) {
    NET_GATE(int, tcp_send(cid, buf, n, block));
    uint64_t irq = irq_save_cli();
    conn_t *c = get(cid);
    if (!c) { irq_restore(irq); return -TCP_EINVAL; }
    uint32_t done = 0;
    const uint8_t *p = (const uint8_t *)buf;
    while (done < n) {
        if (c->state != TCPS_ESTABLISHED && c->state != TCPS_CLOSE_WAIT) { int e = c->err ? c->err : TCP_ENOTCONN; irq_restore(irq); return done ? (int)done : -e; }
        uint32_t room = TCP_BUF - c->tx_len;
        if (room == 0) {
            if (!block) break;
            park(&c->waiter);
            continue;
        }
        uint32_t k = n - done < room ? n - done : room;
        memcpy(c->tx + c->tx_len, p + done, k);
        c->tx_len += k; done += k;
        output(c);
    }
    irq_restore(irq);
    if (done == 0 && n) return -TCP_EAGAIN;
    return (int)done;
}

int tcp_recv(int cid, void *buf, uint32_t n, int block) {
    NET_GATE(int, tcp_recv(cid, buf, n, block));
    uint64_t irq = irq_save_cli();
    conn_t *c = get(cid);
    if (!c) { irq_restore(irq); return -TCP_EINVAL; }
    for (;;) {
        if (c->rx_len) {
            uint32_t k = n < c->rx_len ? n : c->rx_len;
            memcpy(buf, c->rx, k);
            memmove(c->rx, c->rx + k, c->rx_len - k);
            c->rx_len -= k;
            // window opened: tell the peer if it was closed
            if (c->state == TCPS_ESTABLISHED && c->rx_len + k >= TCP_RBUF - 2 * TCP_MSS) send_ack(c);
            irq_restore(irq);
            return (int)k;
        }
        if (c->fin_rcvd || c->state == TCPS_CLOSED || c->state == TCPS_TIME_WAIT || c->state == TCPS_CLOSE_WAIT || c->state == TCPS_LAST_ACK || c->state == TCPS_CLOSING) {
            int e = c->err;
            irq_restore(irq);
            return e ? -e : 0;
        }
        if (c->state == TCPS_SYN_SENT || c->state == TCPS_SYN_RCVD) { irq_restore(irq); return -TCP_ENOTCONN; }
        if (!block) { irq_restore(irq); return -TCP_EAGAIN; }
        park(&c->waiter);
    }
}

void tcp_close(int cid) {
    NET_GATE_V(tcp_close(cid));
    uint64_t irq = irq_save_cli();
    conn_t *c = get(cid);
    if (!c) { irq_restore(irq); return; }
    c->app_closed = 1;
    // v5.6: nobody waits on it any more (the closer owned it; a program
    // ended while it waited left itself here)
    c->waiter.t = 0; c->waiter.id = 0;
    if (c->state == TCPS_CLOSED || c->state == TCPS_SYN_SENT || c->state == TCPS_SYN_RCVD) {
        if (c->state != TCPS_CLOSED) emit(c->rip, c->rport, c->lport, c->snd_nxt, c->rcv_nxt, F_RST | F_ACK, 0, 0, 0, 0);
        release(c);
    } else if (c->state == TCPS_TIME_WAIT) {
        // keep until it expires
    } else {
        output(c);           // sends the FIN once the data is out
    }
    irq_restore(irq);
}

void tcp_abort(int cid) {
    NET_GATE_V(tcp_abort(cid));
    uint64_t irq = irq_save_cli();
    conn_t *c = get(cid);
    if (c) {
        if (c->state != TCPS_CLOSED) emit(c->rip, c->rport, c->lport, c->snd_nxt, c->rcv_nxt, F_RST | F_ACK, 0, 0, 0, 0);
        release(c);                         // (clears the waiter too)
    }
    irq_restore(irq);
}

int tcp_state(int cid) { conn_t *c = get(cid); return c ? c->state : TCPS_CLOSED; }
int tcp_peer(int cid, uint32_t *ip, uint16_t *port) {
    NET_GATE(int, tcp_peer(cid, ip, port));
    conn_t *c = get(cid); if (!c) return -1; if (ip) *ip = c->rip; if (port) *port = c->rport; return 0;
}
int tcp_local_port(int cid) { conn_t *c = get(cid); return c ? c->lport : -1; }
int tcp_readable(int cid) { conn_t *c = get(cid); if (!c) return -1; return c->rx_len ? (int)c->rx_len : (c->fin_rcvd || c->state == TCPS_CLOSED) ? 1 : 0; }
// v5.4: a task that serves several connections without blocking (the
// web server) is woken (task_wake, which also ends a task_nap_ms) when
// this connection or listener has news. Cleared with on = 0 and when
// the connection is released.
void tcp_watch(int cid, int on) {
    NET_GATE_V(tcp_watch(cid, on));
    uint64_t irq = irq_save_cli();
    conn_t *c = get(cid);
    if (c) { c->waiter.t = on ? task_current() : 0; c->waiter.id = task_id(c->waiter.t); }
    irq_restore(irq);
}
void tcp_listen_watch(int lid, int on) {
    NET_GATE_V(tcp_listen_watch(lid, on));
    uint64_t irq = irq_save_cli();
    listener_t *l = listener_of(lid, 0);
    if (l) { l->waiter.t = on ? task_current() : 0; l->waiter.id = task_id(l->waiter.t); }
    irq_restore(irq);
}
int tcp_writable(int cid) { conn_t *c = get(cid); if (!c) return -1; return (c->state == TCPS_ESTABLISHED || c->state == TCPS_CLOSE_WAIT) ? (int)(TCP_BUF - c->tx_len) : 0; }
int tcp_conn_count(void) { int n = 0; for (int i = 0; i < TCP_MAX_CONNS; i++) if (g_c[i].used) n++; return n; }

const char *tcp_state_name(int st) {
    static const char *n[] = { "CLOSED", "LISTEN", "SYN_SENT", "SYN_RCVD", "ESTABLISHED", "FIN_WAIT_1", "FIN_WAIT_2", "CLOSE_WAIT", "CLOSING", "LAST_ACK", "TIME_WAIT" };
    return (st >= 0 && st <= TCPS_TIME_WAIT) ? n[st] : "?";
}
int tcp_info(int idx, int *cid, int *state, uint32_t *rip, uint16_t *rport, uint16_t *lport, uint32_t *rxq, uint32_t *txq) {
    NET_GATE(int, tcp_info(idx, cid, state, rip, rport, lport, rxq, txq));
    if (idx < 0 || idx >= TCP_MAX_CONNS || !g_c[idx].used) return -1;
    conn_t *c = &g_c[idx];
    *cid = idx; *state = c->state; *rip = c->rip; *rport = c->rport; *lport = c->lport; *rxq = c->rx_len; *txq = c->tx_len;
    return 0;
}
// v5.1 (SYS_POLL): connections waiting in accept(), or -1 for a dead listener id.
int tcp_listen_pending(int lid) {
    NET_GATE(int, tcp_listen_pending(lid));
    uint64_t irq = irq_save_cli();
    listener_t *l = listener_of(lid, 0);
    int n = l ? l->qn : -1;
    irq_restore(irq);
    return n;
}

// v5.6 Phase 4: connections and listeners in use, in one visit to the
// network's core (the resource numbers: sysstat.c)
void tcp_counts(int *conns, int *listens) {
    NET_GATE_V(tcp_counts(conns, listens));
    int c = 0, l = 0;
    for (int i = 0; i < TCP_MAX_CONNS; i++) { int cid, st; uint32_t rip, rxq, txq; uint16_t rport, lport;
        if (tcp_info(i, &cid, &st, &rip, &rport, &lport, &rxq, &txq) == 0) c++; }
    for (int i = 0; i < TCP_MAX_LISTEN; i++) { uint16_t port; int q; if (tcp_listen_info(i, &port, &q) == 0) l++; }
    *conns = c; *listens = l;
}
int tcp_listen_info(int idx, uint16_t *port, int *queued) {
    NET_GATE(int, tcp_listen_info(idx, port, queued));
    if (idx < 0 || idx >= TCP_MAX_LISTEN || !g_l[idx].used) return -1;
    *port = g_l[idx].port; *queued = g_l[idx].qn;
    return 0;
}

void tcp_init(void) {
    memset(g_c, 0, sizeof(g_c)); memset(g_l, 0, sizeof(g_l));
    for (int i = 0; i < TCP_MAX_CONNS; i++) g_c[i].listener = -1;
    g_next_port = (uint16_t)(49152 + (rand32() % 8192));
    net_set_tcp_hook(tcp_rx);
#ifdef SERVER_BUILD
    kprintf("[tcp] ready: %d connections, %d listeners, MSS %d, buffers %d B (receive %d B)\n", TCP_MAX_CONNS, TCP_MAX_LISTEN, TCP_MSS, TCP_BUF, TCP_RBUF);
#else
    kprintf("[tcp] ready: %d connections, %d listeners, MSS %d, buffers %d B\n", TCP_MAX_CONNS, TCP_MAX_LISTEN, TCP_MSS, TCP_BUF);
#endif
}
