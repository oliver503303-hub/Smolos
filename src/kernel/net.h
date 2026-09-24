// SmolOS — network public interface.
//
// Three-layer split:
//   net.c        - RTL8139 NIC driver: detect, MAC, raw frame TX/RX.
//   net_proto.c  - ARP / IPv4 / ICMP echo / UDP / DHCP / DNS.
//   app_network.c (legacy in app_explorer.c) - GUI front-end.
//
// All packets are bounce-buffered through the NIC's contiguous RX ring
// and a couple of TX descriptors.  No malloc on the hot path.

#ifndef SMOLOS_NET_H
#define SMOLOS_NET_H

#include "kernel.h"

// ----- Driver -----
int  net_init(void);                       // detects and brings up RTL8139; 0 = ok
int  net_present(void);                    // 1 if a NIC was found and powered on
const uint8_t *net_mac(void);              // 6-byte MAC, or zeroes if !present
const char    *net_chipset(void);          // human-readable chip name
int  net_send_frame(const void *data, uint32_t len);  // raw Ethernet
uint32_t net_rx_packets(void);
uint32_t net_tx_packets(void);
uint32_t net_rx_bytes(void);
uint32_t net_tx_bytes(void);
int  net_link_up(void);
int  net_irq(void);                        // v5.6: the card's interrupt line, -1 without a card
void net_irq_handler(void);                // called from irq.c on that line only
void net_poll(void);                       // drain RX ring + run protocols
// v5.6 Phase 4: the net task (kernel.c) on the network's own core naps
// in net_wait(); net_kick() (the card's interrupt, a packet to itself)
// wakes it at once
void net_set_task(task_t *t);
void net_kick(void);
void net_wait(uint32_t ms);

// ----- Protocol layer -----
void     net_proto_init(void);             // call after net_init
void     net_proto_tick(void);             // called ~10 Hz from net task
void     net_proto_rx(const uint8_t *frame, uint32_t len);

uint32_t net_local_ip(void);               // 0 until DHCP completes
int      net_rx_loopback(void);            // v5.2: the frame being handled came from our own loopback queue
uint32_t net_gateway_ip(void);
uint32_t net_subnet(void);
uint32_t net_dns_ip(void);
const char *net_status_str(void);          // "DHCP", "Up", "No link", ...

// Submit a ping. Returns 1 if queued, 0 if no link / no IP / busy.
int  net_ping(uint32_t dest_ip);
// Latest ping reply latency in ms, or 0 if no reply yet for this round.
uint32_t net_ping_last_ms(void);
// 1 if the most recent ping has received a reply since net_ping().
int  net_ping_replied(void);

// Resolve "host" via DNS (uses net_dns_ip). Returns 1 if a result is
// available in *out, 0 if still pending (repeat-call to poll), -1 if the
// resolver answered negatively (NXDOMAIN / no A record); a negative
// answer is held for ~5 s before the same name is asked again. Names
// are limited to [A-Za-z0-9.-] and 63 characters.
int  net_resolve(const char *host, uint32_t *out);

// Format dotted-quad into "1.2.3.4". Always writes a NUL terminator.
void net_ip_str(uint32_t ip, char *out, int cap);
void net_mac_str(const uint8_t *mac, char *out, int cap);
int  net_parse_ip(const char *s, uint32_t *out);

// Send a UDP datagram. Returns 0 on a queued send, -1 if no link / no IP /
// no ARP / oversize. Used by built-in UDP services (DHCP, DNS client) and
// by the Pi-hole edition's DNS responder. host order for src/dst IP.
int net_send_udp(uint32_t dst_ip, uint16_t src_port, uint16_t dst_port,
                  const void *data, uint16_t len);

// Send a raw IPv4 datagram for an arbitrary protocol number. Caller has
// already built the L4 segment (TCP / etc.) including any transport
// checksum. The IP layer adds the IPv4 header + Ethernet header and
// resolves the next hop via the existing ARP cache. Used by the v2
// pihole TCP listener for HTTP web-UI replies.
int net_send_ip_proto(uint32_t dst_ip, uint8_t proto,
                      const void *data, uint16_t len);

// Optional UDP RX hook. If non-NULL it is called for every UDP datagram
// addressed to us; if it returns non-zero the datagram is treated as
// consumed and the built-in DHCP/DNS-client handlers are skipped. Used by
// the Pi-hole edition to intercept port 53 queries and forwarder replies.
typedef int (*net_udp_hook_t)(uint32_t src_ip, uint16_t src_port,
                              uint16_t dst_port,
                              const uint8_t *body, uint32_t len);
void net_set_udp_hook(net_udp_hook_t hook);

// Optional TCP RX hook. Called for every IPv4 frame with proto=6
// addressed to us. Set by pihole2_tcp_init() in the pihole flavour;
// unused by the desktop flavour. The hook return value is ignored
// (the segment is always considered consumed).
typedef int (*net_tcp_hook_t)(uint32_t src_ip, const uint8_t *seg,
                              uint32_t len);
void net_set_tcp_hook(net_tcp_hook_t hook);

#endif
