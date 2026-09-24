// SmolOS — TCP (v5.0, roadmap item 5). Connections and listeners are
// small integers; blocking calls park the calling task until the
// network task wakes it. All entry points are safe from any task.
#ifndef SMOLOS_TCP_H
#define SMOLOS_TCP_H
#include <stdint.h>

#define TCP_MAX_CONNS   64            // v5.4: 32 before; the web servers keep up to 16 each
#define TCP_MAX_LISTEN  8

enum {
    TCPS_CLOSED = 0, TCPS_LISTEN, TCPS_SYN_SENT, TCPS_SYN_RCVD, TCPS_ESTABLISHED,
    TCPS_FIN_WAIT_1, TCPS_FIN_WAIT_2, TCPS_CLOSE_WAIT, TCPS_CLOSING, TCPS_LAST_ACK, TCPS_TIME_WAIT
};

// errors (negative), libc errno numbers
#define TCP_EAGAIN       11
#define TCP_ECONNRESET   104
#define TCP_ETIMEDOUT    110
#define TCP_ECONNREFUSED 111
#define TCP_ENOTCONN     107
#define TCP_EADDRINUSE   98
#define TCP_ENETDOWN     100
#define TCP_EINVAL       22
#define TCP_ENOMEM       12

void tcp_init(void);
void tcp_tick(void);                                     // 10 Hz from net_proto_tick
int  tcp_rx(uint32_t src_ip, const uint8_t *seg, uint32_t len);   // the net_proto TCP hook

int  tcp_listen(uint16_t port, int backlog);             // listener id or -errno
void tcp_listen_close(int lid);
int  tcp_accept(int lid, int block);                     // conn id, -EAGAIN, or -errno
int  tcp_connect(uint32_t ip, uint16_t port, int block); // conn id (established) or -errno
int  tcp_wait_connected(int cid);                        // v5.6: 0 once established; if it failed, released and -errno
int  tcp_send(int cid, const void *buf, uint32_t n, int block);   // bytes queued, -EAGAIN, -errno
int  tcp_recv(int cid, void *buf, uint32_t n, int block);         // bytes, 0 = peer closed, -EAGAIN, -errno
void tcp_close(int cid);                                 // graceful; the id is released when done
void tcp_abort(int cid);                                 // RST + release
int  tcp_state(int cid);
int  tcp_peer(int cid, uint32_t *ip, uint16_t *port);
int  tcp_local_port(int cid);
int  tcp_readable(int cid);                              // bytes waiting (or 1 when the peer closed)
int  tcp_writable(int cid);                              // free send-buffer bytes
int  tcp_conn_count(void);
const char *tcp_state_name(int st);
// for netstat: fill one row (index over the table). 0 ok, -1 none.
int  tcp_info(int idx, int *cid, int *state, uint32_t *rip, uint16_t *rport, uint16_t *lport, uint32_t *rxq, uint32_t *txq);
int  tcp_listen_pending(int lid);                // v5.1: queued connections, -1 = dead id
void tcp_watch(int cid, int on);                 // v5.4: task_wake() the caller when the connection has news
void tcp_listen_watch(int lid, int on);          // v5.4: ... or when the listener has a new connection
int  tcp_listen_info(int idx, uint16_t *port, int *queued);
void tcp_counts(int *conns, int *listens);    // v5.6 Phase 4: both counts at once
#endif
