// SmolOS — Pi-hole Edition public interface.
//
// A headless, single-task DNS sinkhole. Listens on UDP/53, replies
// 0.0.0.0 / TTL 60 for any name whose suffix matches the in-memory
// blocklist, otherwise forwards the query upstream to net_dns_ip()
// and relays the reply back to the original client. NXDOMAIN on a
// 3-second forward timeout. Hardened against the obvious DNS-parsing
// pitfalls (label-pointer loops, oversized labels, truncated headers).
//
// Linked into every kernel build but only *enabled* when kmain calls
// pihole_init() (the PIHOLE_BUILD path). In a normal SmolOS build the
// hook is never installed and net_proto.c's UDP dispatch behaves as
// before.

#ifndef SMOLOS_PIHOLE_H
#define SMOLOS_PIHOLE_H

#include "kernel.h"

// Install the UDP/53 hook + reset stats. Must be called once after
// net_proto_init() and before pihole_main_task starts.
void pihole_init(void);

// Headless main task — owns the framebuffer status panel and the
// rolling stats line on serial. Safe to spawn before the NIC has a
// DHCP lease; the task waits.
void pihole_main_task(void *arg);

// Watchdog task: panics (and reboots, since panic() halts and the
// triple-fault path resets in QEMU/KVM) if the main task's heartbeat
// doesn't advance for 30 s. Spawn alongside pihole_main_task.
void pihole_watchdog_task(void *arg);

// ----- read-only stats (volatile reads ok from any task) -----
uint64_t pihole_queries_total(void);
uint64_t pihole_queries_blocked(void);
uint64_t pihole_queries_forwarded(void);
uint64_t pihole_queries_failed(void);
uint64_t pihole_uptime_sec(void);
uint32_t pihole_blocklist_size(void);

// Rolling 16-entry recent-query log.
typedef struct {
    char     name[96];
    uint8_t  blocked;       // 1 = sinkhole, 0 = forwarded / passthrough
    uint8_t  qtype;         // 1 = A, 28 = AAAA, other = other
    uint32_t client_ip;     // host order
    uint64_t when_tick;     // pit_ticks() at receipt
} pihole_log_t;
int pihole_log_count(void);
int pihole_log_get(int idx, pihole_log_t *out);

#endif
