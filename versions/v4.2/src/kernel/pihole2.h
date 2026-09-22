// SmolOS Pi-hole Edition v2.0 — public interface for the v2 subsystems.
//
// v2.0 is a major release that layers a real DNS resolver, a TCP/IP
// hardening pass, a DHCP server, a web UI, and an operational layer
// (audit + policy + query DB + blocklist updates) on top of the
// existing v1.x sinkhole. The v1 forwarder in pihole.c still exists and
// still handles the UDP/53 hot path; the v2 modules wrap it for cache,
// CNAME chasing, EDNS, NXDOMAIN/NODATA semantics, and the new admin
// surface.
//
// Wiring rules:
//   - Every v2 module is independent. Each `*_init()` is idempotent and
//     can be skipped without breaking the rest. kmain's PIHOLE_BUILD
//     branch calls `pihole_v2_init()` after `pihole_init()`, which fans
//     out to the per-module inits in the right order.
//   - Hot-path code never allocates. Static rings + bounded loops only.
//   - Public state is read-only volatile across tasks; mutations go
//     through the audit log so a runtime change is visible on serial.
//
// Honest limitations (documented per-module):
//   - DNSSEC validation is a stub: parses the DO bit + OPT, never
//     verifies signatures, returns AD=0.
//   - DoH/DoT upstream clients are scaffolded but not wired — they
//     require a TLS implementation we don't ship.
//   - IPv6 is minimal: NS/NA/RA are answered, no routing.
//   - TLS for the web UI is a stub: HTTP-only listener, the TLS hook
//     is in place for a future fix.

#ifndef SMOLOS_PIHOLE2_H
#define SMOLOS_PIHOLE2_H

#include "kernel.h"

// ----- master init -----
// Initialise every v2 subsystem. Safe to call once after pihole_init().
// Spawns no tasks itself; tasks are spawned by kmain.
void pihole_v2_init(void);

// Per-task entrypoints spawned by kmain. Each is "task_spawn_kernel"
// safe — they never return, and any allocation failures degrade to
// stub behaviour rather than panicking.
void pihole2_webui_task(void *arg);
void pihole2_dhcpd_task(void *arg);
void pihole2_audit_task(void *arg);
void pihole2_resolver_task(void *arg);

// ----- pihole2_cache.c -----
// DNS positive + negative cache. Look up by (qname, qtype, qclass).
// Uses min(SOA negative TTL, RR TTL) per RFC 2308 for negative caching.
typedef struct {
    char     name[96];          // lowercased qname
    uint16_t qtype;
    uint16_t qclass;
    uint8_t  rcode;             // 0=NOERROR (positive or NODATA), 3=NXDOMAIN
    uint8_t  has_data;          // 1 = answer rdata present
    uint16_t rdlen;
    uint8_t  rdata[64];         // up to 4 A or 1 AAAA + alignment
    uint32_t ttl_secs;
    uint64_t expire_tick;
} pihole2_cache_entry_t;

void     pihole2_cache_init(void);
int      pihole2_cache_lookup(const char *name, uint16_t qtype,
                              uint16_t qclass, pihole2_cache_entry_t *out);
void     pihole2_cache_insert(const pihole2_cache_entry_t *e);
void     pihole2_cache_flush(void);
uint32_t pihole2_cache_size(void);
uint32_t pihole2_cache_capacity(void);
uint64_t pihole2_cache_hits(void);
uint64_t pihole2_cache_misses(void);
uint64_t pihole2_cache_evictions(void);

// ----- pihole2_resolver.c -----
// Resolver shim that wraps the v1 UDP/53 hook with cache + CNAME
// chasing + NXDOMAIN/NODATA discipline + EDNS pass-through.
//
// Returns 1 if the packet was handled (sent reply, queued forward,
// dropped); 0 if the v1 hook should keep going.
void pihole2_resolver_init(void);
int  pihole2_resolver_query(uint32_t src_ip, uint16_t src_port,
                            const uint8_t *body, uint32_t len);
uint64_t pihole2_resolver_qcount(void);
uint64_t pihole2_resolver_cache_hits(void);
uint64_t pihole2_resolver_cname_hops(void);

// ----- pihole2_dnssec.c -----
// DNSSEC validation entry point. Stub — always returns
// PIHOLE2_DNSSEC_INDETERMINATE.
typedef enum {
    PIHOLE2_DNSSEC_SECURE      = 1,
    PIHOLE2_DNSSEC_INSECURE    = 2,
    PIHOLE2_DNSSEC_BOGUS       = 3,
    PIHOLE2_DNSSEC_INDETERMINATE = 4,
} pihole2_dnssec_result_t;
void                    pihole2_dnssec_init(void);
pihole2_dnssec_result_t pihole2_dnssec_validate(const char *qname,
                                                uint16_t qtype,
                                                const uint8_t *rrset,
                                                uint32_t rrset_len);

// ----- pihole2_doh.c / pihole2_dot.c -----
// Encrypted upstream client scaffolds. Both are gated by tls_ready();
// kmain leaves them disabled until the TLS layer is wired.
int  pihole2_doh_send(const char *qname, uint16_t qtype,
                      uint8_t *out, uint32_t cap);
int  pihole2_dot_send(const char *qname, uint16_t qtype,
                      uint8_t *out, uint32_t cap);

// ----- pihole2_arp.c -----
// ARP storm protection on top of net_proto's tiny 8-entry table.
// Tracks request-emission rate per target IP and rate-limits if the
// upstream link triggers an ARP storm (cf. virtio-net under load,
// QEMU's slirp during DHCP+DNS bursts).
void     pihole2_arp_init(void);
void     pihole2_arp_observe_request(uint32_t target_ip);
int      pihole2_arp_should_emit(uint32_t target_ip);
uint32_t pihole2_arp_throttled(void);
uint32_t pihole2_arp_emitted(void);

// ----- pihole2_udpfrag.c -----
// Fragmented IPv4 reassembly slot. Real LANs (PMTUD, oversized DNS
// over UDP that the upstream sends without TC) eventually deliver a
// fragmented response. Without this every fragment burst would land in
// net_proto_rx() and immediately get rejected.
void pihole2_udpfrag_init(void);
int  pihole2_udpfrag_observe(uint32_t src_ip, uint16_t ip_id,
                             uint16_t flags_frag, const uint8_t *frag,
                             uint32_t frag_len, uint8_t *out,
                             uint32_t cap, uint32_t *assembled);

// ----- pihole2_ipv6.c -----
// Minimal IPv6 — link-local SLAAC, NS/NA, ICMPv6 echo. AAAA queries
// are answered by the resolver path with sinkhole :: when blocked,
// otherwise forwarded. Full RA / routing / DHCPv6 / MLD are out of
// scope.
void pihole2_ipv6_init(void);
int  pihole2_ipv6_present(void);
const uint8_t *pihole2_ipv6_link_local(void);

// ----- pihole2_dhcpd.c -----
// DHCP server. Hands out leases on a configured pool. Coexists with
// the v1 DHCP *client*: the server only ever responds when the
// kernel's own client is bound (so the box has its own IP) and the
// admin has called pihole2_dhcpd_enable().
typedef struct {
    uint32_t pool_lo;       // host order, inclusive
    uint32_t pool_hi;       // host order, inclusive
    uint32_t lease_secs;    // typically 86400
    uint32_t subnet;
    uint32_t gateway;
    uint32_t dns;
    uint32_t domain;        // 0 if unset
} pihole2_dhcpd_cfg_t;

typedef struct {
    uint32_t ip;
    uint8_t  mac[6];
    uint32_t lease_secs;
    uint64_t bound_tick;
    char     hostname[32];
    uint8_t  in_use;
} pihole2_dhcpd_lease_t;

void pihole2_dhcpd_init(void);
int  pihole2_dhcpd_configure(const pihole2_dhcpd_cfg_t *cfg);
int  pihole2_dhcpd_enable(int yes);
int  pihole2_dhcpd_enabled(void);
int  pihole2_dhcpd_lease_count(void);
int  pihole2_dhcpd_lease_at(int idx, pihole2_dhcpd_lease_t *out);
// Receive hook — called by net_proto's UDP dispatch for src_port=68
// dst_port=67. Returns 1 if consumed.
int  pihole2_dhcpd_handle(uint32_t src_ip, uint16_t src_port,
                          const uint8_t *body, uint32_t len);

// ----- pihole2_tcp.c -----
// Minimal TCP stack — enough for the web UI's HTTP listener. One
// passive listening port + N concurrent connection slots. No window
// scaling, no retransmission queue beyond the most-recent segment.
typedef struct pihole2_tcp_conn pihole2_tcp_conn_t;
typedef int (*pihole2_tcp_accept_cb_t)(pihole2_tcp_conn_t *c);
typedef int (*pihole2_tcp_data_cb_t)(pihole2_tcp_conn_t *c,
                                     const uint8_t *data, uint32_t len);

void pihole2_tcp_init(void);
int  pihole2_tcp_listen(uint16_t port,
                        pihole2_tcp_accept_cb_t on_accept,
                        pihole2_tcp_data_cb_t  on_data);
int  pihole2_tcp_send(pihole2_tcp_conn_t *c, const uint8_t *data, uint32_t len);
void pihole2_tcp_close(pihole2_tcp_conn_t *c);
// Hook from net_proto for IP_PROTO_TCP frames.
int  pihole2_tcp_rx(uint32_t src_ip, const uint8_t *seg, uint32_t len);

// ----- pihole2_webui.c -----
// HTTP server + minimal admin surface. Listens on TCP/80 (TLS stub
// for /443 documented but disabled). Endpoints: /, /api/stats,
// /api/queries, /api/blocklist, /api/policy, /api/audit.
void pihole2_webui_init(void);

// ----- pihole2_querydb.c -----
// Query database: ring buffer in RAM (always-on) backed by SmolFS
// `qdb.log` for crash-safe persistence (best-effort flush every
// 30 s and on graceful shutdown).
typedef struct {
    uint64_t when_unix;
    uint32_t client_ip;
    uint16_t qtype;
    uint8_t  blocked;
    uint8_t  rcode;
    char     name[96];
    char     reason[32];        // "blocklist", "policy", "upstream", "cache"
} pihole2_querydb_entry_t;
#define PIHOLE2_QDB_RING 256
void     pihole2_querydb_init(void);
void     pihole2_querydb_log(const pihole2_querydb_entry_t *e);
int      pihole2_querydb_count(void);
int      pihole2_querydb_at(int idx, pihole2_querydb_entry_t *out);
int      pihole2_querydb_flush(void);
uint64_t pihole2_querydb_total_logged(void);

// ----- pihole2_policy.c -----
// Group/client policy. Each group has an enable bit (allow group
// bypasses blocklist) and optional per-group allowlist/blocklist
// extras. Clients are matched by IP/24 prefix or exact /32.
typedef struct {
    char     name[24];
    uint32_t client_ip;
    uint32_t client_mask;       // /32 or /24
    uint8_t  bypass_blocklist;
    uint8_t  enabled;
    uint16_t reserved;
} pihole2_policy_group_t;

void pihole2_policy_init(void);
int  pihole2_policy_add(const pihole2_policy_group_t *g);
int  pihole2_policy_remove(const char *name);
int  pihole2_policy_count(void);
int  pihole2_policy_at(int idx, pihole2_policy_group_t *out);
// Decision for a client. Returns 1 if blocklist applies, 0 if bypassed.
int  pihole2_policy_should_block(uint32_t client_ip, const char *qname);

// ----- pihole2_audit.c -----
// Append-only audit log. Every runtime change goes through here so a
// sysadmin can see who did what when. Backed by SmolFS `audit.log`.
void pihole2_audit_init(void);
void pihole2_audit_log(const char *actor, const char *action,
                       const char *detail);
int  pihole2_audit_recent_count(void);
int  pihole2_audit_recent_at(int idx, char *out, int cap);
int  pihole2_audit_flush(void);

// ----- pihole2_blocklist.c -----
// Runtime-mutable blocklist on top of the compile-time blob. Adds /
// removes are append-only on disk; merges happen at boot.
int  pihole2_blocklist_runtime_init(void);
int  pihole2_blocklist_runtime_match(const char *name);
int  pihole2_blocklist_runtime_add(const char *suffix);
int  pihole2_blocklist_runtime_remove(const char *suffix);
uint32_t pihole2_blocklist_runtime_size(void);

#endif
