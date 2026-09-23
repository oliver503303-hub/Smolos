// SmolOS — sockets (v5.0): the kernel object behind a process's socket
// fd, and the UDP port registry used by kernel services (NTP).
#ifndef SMOLOS_SOCKET_H
#define SMOLOS_SOCKET_H
#include <stdint.h>

#define SOCK_STREAM_T 1
#define SOCK_DGRAM_T  2
#define SOCK_MAX      64            // v5.4: 32 before; the three servers at their limits need 36
#define SOCK_FD_BASE  0x10000          // fd table values >= this are sockets

typedef struct { uint32_t ip; uint16_t port; } sock_addr_t;

void sock_init(void);
int  sock_create(int type);                                  // socket index or -errno
int  sock_close(int s);
int  sock_bind(int s, uint16_t port);
int  sock_listen(int s, int backlog);
int  sock_accept(int s, sock_addr_t *peer, int block);       // new socket index
int  sock_connect(int s, uint32_t ip, uint16_t port, int block);
int  sock_send(int s, const void *buf, uint32_t n, int block);
int  sock_recv(int s, void *buf, uint32_t n, int block);     // 0 = peer closed
int  sock_sendto(int s, const void *buf, uint32_t n, uint32_t ip, uint16_t port);
int  sock_recvfrom(int s, void *buf, uint32_t n, sock_addr_t *from, int block);
int  sock_peer(int s, sock_addr_t *peer);
int  sock_type(int s);
#define SOCK_POLL_IN  1
#define SOCK_POLL_OUT 4
#define SOCK_POLL_HUP 16
int  sock_poll(int s);                                       // v5.1: readiness bits

// UDP delivery from net_proto.c (returns 1 when consumed).
int  udp_deliver(uint32_t src_ip, uint16_t sport, uint16_t dport, const uint8_t *body, uint32_t len);
// Kernel-side UDP listener (NTP): the callback runs on the net task.
typedef void (*udp_cb_t)(uint32_t src_ip, uint16_t sport, const uint8_t *body, uint32_t len, void *user);
int  udp_register(uint16_t port, udp_cb_t cb, void *user);
void udp_unregister(uint16_t port);
#endif
