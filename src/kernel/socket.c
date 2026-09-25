// SmolOS — sockets (v5.0, roadmap item 5). See socket.h.
//
// A stream socket wraps a TCP connection (or a listener once listen()
// was called); a datagram socket owns a UDP port and a small queue of
// received datagrams. Datagram sockets and kernel UDP listeners share
// one registry that net_proto.c consults for every UDP packet.

#include "kernel.h"
#include "net_own.h"          // v5.6 Phase 4: the gates to the network's core
#include "io.h"
#include "net.h"
#include "tcp.h"
#include "socket.h"

#define DG_QUEUE 4
#define DG_MAX   1472

typedef struct {
    int      used, type, refs;
    int      cid, lid;                // tcp connection / listener (-1)
    uint16_t lport;
    struct { uint32_t ip; uint16_t port, len; uint8_t data[DG_MAX]; } q[DG_QUEUE];
    int      qh, qn;
    task_t  *waiter;                  // in recvfrom(); v5.6: woken only while
    int      waiter_id;               // its slot still holds that task (task_wake_id)
} sock_t;

static sock_t g_s[SOCK_MAX];
static struct { int used; uint16_t port; udp_cb_t cb; void *user; } g_ureg[8];
static uint16_t g_next_udp = 50000;

void sock_init(void) { memset(g_s, 0, sizeof(g_s)); memset(g_ureg, 0, sizeof(g_ureg)); }

static sock_t *S(int s) { return (s >= 0 && s < SOCK_MAX && g_s[s].used) ? &g_s[s] : 0; }

static int udp_port_used(uint16_t port) {
    for (int i = 0; i < SOCK_MAX; i++) if (g_s[i].used && g_s[i].type == SOCK_DGRAM_T && g_s[i].lport == port) return 1;
    for (int i = 0; i < 8; i++) if (g_ureg[i].used && g_ureg[i].port == port) return 1;
    return 0;
}

int sock_create(int type) {
    NET_GATE(int, sock_create(type));
    if (type != SOCK_STREAM_T && type != SOCK_DGRAM_T) return -TCP_EINVAL;
    uint64_t irq = irq_save_cli();
    for (int i = 0; i < SOCK_MAX; i++) if (!g_s[i].used) {
        memset(&g_s[i], 0, sizeof(g_s[i]));
        g_s[i].used = 1; g_s[i].type = type; g_s[i].refs = 1; g_s[i].cid = -1; g_s[i].lid = -1;
        irq_restore(irq);
        return i;
    }
    irq_restore(irq);
    return -TCP_ENOMEM;
}

// v5.6: one interrupts-off section from the slot to its connection: a
// program is ended only at an interrupt or a switch, so a kill cannot
// fall in between and leave the connection with no socket to close it.
int sock_close(int s) {
    NET_GATE(int, sock_close(s));
    uint64_t irq = irq_save_cli();
    sock_t *k = S(s);
    if (!k) { irq_restore(irq); return -TCP_EINVAL; }
    if (--k->refs > 0) { irq_restore(irq); return 0; }
    int cid = k->cid, lid = k->lid;
    task_t *w = k->waiter;
    int wid = k->waiter_id;
    memset(k, 0, sizeof(*k));
    if (cid >= 0) tcp_close(cid);
    if (lid >= 0) tcp_listen_close(lid);
    task_wake_id(w, wid);
    irq_restore(irq);
    return 0;
}

int sock_bind(int s, uint16_t port) {
    NET_GATE(int, sock_bind(s, port));
    sock_t *k = S(s);
    if (!k) return -TCP_EINVAL;
    if (k->type == SOCK_DGRAM_T) {
        uint64_t irq = irq_save_cli();
        if (port && udp_port_used(port)) { irq_restore(irq); return -TCP_EADDRINUSE; }
        if (!port) { for (int i = 0; i < 4096; i++) { uint16_t p = g_next_udp++; if (g_next_udp < 50000) g_next_udp = 50000; if (!udp_port_used(p)) { port = p; break; } } }
        k->lport = port;
        irq_restore(irq);
        return port ? 0 : -TCP_EADDRINUSE;
    }
    k->lport = port;
    return 0;
}

int sock_listen(int s, int backlog) {
    NET_GATE(int, sock_listen(s, backlog));
    sock_t *k = S(s);
    if (!k || k->type != SOCK_STREAM_T || k->cid >= 0) return -TCP_EINVAL;
    if (k->lid >= 0) return 0;
    if (!k->lport) return -TCP_EINVAL;
    int lid = tcp_listen(k->lport, backlog);
    if (lid < 0) return lid;
    k->lid = lid;
    return 0;
}

// v5.6: from tcp_accept's taking the connection off the queue to its new
// socket in one interrupts-off section (tcp_accept's wait turns them on,
// before it takes anything): a kill cannot fall in between.
int sock_accept(int s, sock_addr_t *peer, int block) {
    NET_GATE(int, sock_accept(s, peer, block));
    uint64_t irq = irq_save_cli();
    sock_t *k = S(s);
    if (!k || k->lid < 0) { irq_restore(irq); return -TCP_EINVAL; }
    int cid = tcp_accept(k->lid, block);
    if (cid < 0) { irq_restore(irq); return cid; }
    int ns = sock_create(SOCK_STREAM_T);
    if (ns < 0) { tcp_abort(cid); irq_restore(irq); return ns; }
    g_s[ns].cid = cid; g_s[ns].lport = k->lport;
    if (peer) { uint32_t ip; uint16_t port; tcp_peer(cid, &ip, &port); peer->ip = ip; peer->port = port; }
    irq_restore(irq);
    return ns;
}

// v5.2: block = 0 starts the handshake and returns at once; poll() reports
// OUT when it is established, HUP|IN when it failed (recv gives the error).
int sock_connect(int s, uint32_t ip, uint16_t port, int block) {
    NET_GATE(int, sock_connect(s, ip, port, block));
    sock_t *k = S(s);
    if (!k) return -TCP_EINVAL;
    if (k->type == SOCK_DGRAM_T) {
        // "connected" datagram socket: remember the default peer in slot 0 of the queue header
        if (!k->lport && sock_bind(s, 0) < 0) return -TCP_EADDRINUSE;
        k->q[0].ip = ip; k->q[0].port = port;      // default destination (queue entries are re-filled on receive)
        return 0;
    }
    if (k->cid >= 0 || k->lid >= 0) return -TCP_EINVAL;
    // v5.2: 127.x.x.x is this computer: our own address, over the loopback path
    if ((ip >> 24) == 127) { ip = net_local_ip(); if (!ip) return -TCP_ENETDOWN; }
    // v5.6: the connection is the socket's before the wait, in one
    // interrupts-off section: a program ended while it waits here has its
    // sockets closed, and this one now closes the connection too (it was
    // left in SYN_SENT, then CLOSED, for good). A failed one is released
    // and forgotten in the same section.
    uint64_t irq = irq_save_cli();
    int cid = tcp_connect(ip, port, 0);
    if (cid < 0) { irq_restore(irq); return cid; }
    k->cid = cid; k->lport = (uint16_t)tcp_local_port(cid);
    int r = block ? tcp_wait_connected(cid) : 0;    // waits with interrupts on
    if (r < 0) k->cid = -1;
    irq_restore(irq);
    return r;
}

int sock_send(int s, const void *buf, uint32_t n, int block) {
    NET_GATE(int, sock_send(s, buf, n, block));
    sock_t *k = S(s);
    if (!k) return -TCP_EINVAL;
    if (k->type == SOCK_DGRAM_T) return sock_sendto(s, buf, n, k->q[0].ip, k->q[0].port);
    if (k->cid < 0) return -TCP_ENOTCONN;
    return tcp_send(k->cid, buf, n, block);
}

int sock_recv(int s, void *buf, uint32_t n, int block) {
    NET_GATE(int, sock_recv(s, buf, n, block));
    sock_t *k = S(s);
    if (!k) return -TCP_EINVAL;
    if (k->type == SOCK_DGRAM_T) return sock_recvfrom(s, buf, n, 0, block);
    if (k->cid < 0) return -TCP_ENOTCONN;
    return tcp_recv(k->cid, buf, n, block);
}

int sock_sendto(int s, const void *buf, uint32_t n, uint32_t ip, uint16_t port) {
    NET_GATE(int, sock_sendto(s, buf, n, ip, port));
    sock_t *k = S(s);
    if (!k || k->type != SOCK_DGRAM_T) return -TCP_EINVAL;
    if (!ip || !port) return -TCP_EINVAL;
    if (n > DG_MAX) return -TCP_EINVAL;
    if (!k->lport && sock_bind(s, 0) < 0) return -TCP_EADDRINUSE;
    if (!net_local_ip()) return -TCP_ENETDOWN;
    // net_send_udp copies the payload; an ARP miss queues the request
    // and drops this datagram (UDP semantics: the caller may retry).
    if (net_send_udp(ip, k->lport, port, buf, (uint16_t)n) < 0) return -TCP_ENETDOWN;
    return (int)n;
}

int sock_recvfrom(int s, void *buf, uint32_t n, sock_addr_t *from, int block) {
    NET_GATE(int, sock_recvfrom(s, buf, n, from, block));
    uint64_t irq = irq_save_cli();
    sock_t *k = S(s);
    if (!k || k->type != SOCK_DGRAM_T) { irq_restore(irq); return -TCP_EINVAL; }
    for (;;) {
        if (k->qn > 0) {
            int i = k->qh;
            uint32_t len = k->q[i].len < n ? k->q[i].len : n;
            memcpy(buf, k->q[i].data, len);
            if (from) { from->ip = k->q[i].ip; from->port = k->q[i].port; }
            k->qh = (k->qh + 1) % DG_QUEUE; k->qn--;
            irq_restore(irq);
            return (int)len;
        }
        if (!block) { irq_restore(irq); return -TCP_EAGAIN; }
        k->waiter = task_current();
        k->waiter_id = task_id(k->waiter);
        task_block_current();
        __asm__ __volatile__("sti");
        sched_yield();
        __asm__ __volatile__("cli");
        if (!k->used) { irq_restore(irq); return -TCP_EINVAL; }
        k->waiter = 0; k->waiter_id = 0;
    }
}

int sock_peer(int s, sock_addr_t *peer) {
    NET_GATE(int, sock_peer(s, peer));
    sock_t *k = S(s);
    if (!k || k->cid < 0) return -TCP_ENOTCONN;
    uint32_t ip; uint16_t port; tcp_peer(k->cid, &ip, &port);
    peer->ip = ip; peer->port = port;
    return 0;
}
int sock_type(int s) { sock_t *k = S(s); return k ? k->type : -1; }

// v5.1 (SYS_POLL): readiness bits SOCK_POLL_IN / OUT / HUP.
int sock_poll(int s) {
    NET_GATE(int, sock_poll(s));
    uint64_t irq = irq_save_cli();
    sock_t *k = S(s);
    int m = 0;
    if (!k) m = SOCK_POLL_HUP;
    else if (k->type == SOCK_DGRAM_T) m = (k->qn ? SOCK_POLL_IN : 0) | SOCK_POLL_OUT;
    else if (k->lid >= 0) { int n = tcp_listen_pending(k->lid); m = n > 0 ? SOCK_POLL_IN : n < 0 ? SOCK_POLL_HUP : 0; }
    else if (k->cid >= 0) {
        int st = tcp_state(k->cid);
        int r = tcp_readable(k->cid), w = tcp_writable(k->cid);
        if (r > 0) m |= SOCK_POLL_IN;
        if (w > 0) m |= SOCK_POLL_OUT;
        if (r < 0 || st == TCPS_CLOSED || st == TCPS_CLOSE_WAIT || st == TCPS_TIME_WAIT || st == TCPS_LAST_ACK || st == TCPS_CLOSING)
            m |= SOCK_POLL_HUP | SOCK_POLL_IN;       // recv() returns 0 / the error at once
    }
    irq_restore(irq);
    return m;
}

// ---- UDP registry (called from the net task with IRQs enabled) ----
int udp_deliver(uint32_t src_ip, uint16_t sport, uint16_t dport, const uint8_t *body, uint32_t len) {
    for (int i = 0; i < 8; i++)
        if (g_ureg[i].used && g_ureg[i].port == dport) { g_ureg[i].cb(src_ip, sport, body, len, g_ureg[i].user); return 1; }
    uint64_t irq = irq_save_cli();
    for (int i = 0; i < SOCK_MAX; i++) {
        sock_t *k = &g_s[i];
        if (!k->used || k->type != SOCK_DGRAM_T || k->lport != dport) continue;
        if (k->qn < DG_QUEUE && len <= DG_MAX) {
            int j = (k->qh + k->qn) % DG_QUEUE;
            k->q[j].ip = src_ip; k->q[j].port = sport; k->q[j].len = (uint16_t)len;
            memcpy(k->q[j].data, body, len);
            k->qn++;
            task_wake_id(k->waiter, k->waiter_id);
        }
        irq_restore(irq);
        return 1;
    }
    irq_restore(irq);
    return 0;
}

int udp_register(uint16_t port, udp_cb_t cb, void *user) {
    NET_GATE(int, udp_register(port, cb, user));
    uint64_t irq = irq_save_cli();
    if (udp_port_used(port)) { irq_restore(irq); return -TCP_EADDRINUSE; }
    for (int i = 0; i < 8; i++) if (!g_ureg[i].used) { g_ureg[i].used = 1; g_ureg[i].port = port; g_ureg[i].cb = cb; g_ureg[i].user = user; irq_restore(irq); return 0; }
    irq_restore(irq);
    return -TCP_ENOMEM;
}
void udp_unregister(uint16_t port) {
    NET_GATE_V(udp_unregister(port));
    uint64_t irq = irq_save_cli();
    for (int i = 0; i < 8; i++) if (g_ureg[i].used && g_ureg[i].port == port) g_ureg[i].used = 0;
    irq_restore(irq);
}
