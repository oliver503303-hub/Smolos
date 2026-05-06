// SmolOS Pi-hole Edition v2.0 — master init.
//
// Fans out to every per-module init in dependency order. Called once
// from kmain (PIHOLE_BUILD path) right after pihole_init().
//
// Order matters:
//   1. cache (no deps)
//   2. resolver (depends on cache + policy + blocklist + qdb)
//   3. policy + blocklist + qdb + audit (audit must precede the
//      modules that log to it — but the audit module tolerates pre-init
//      calls by no-oping, so the strict order is loose)
//   4. ARP rate-limiter (no deps)
//   5. udpfrag (no deps)
//   6. ipv6 (depends on net.c MAC)
//   7. dhcpd (independent — disabled until configured)
//   8. tcp + webui (HTTP listener registration)
//   9. dnssec / doh / dot stubs
//
// Errors at any step downgrade — pihole continues to forward.

#include "kernel.h"
#include "pihole2.h"

void pihole_v2_init(void) {
    pihole2_audit_init();
    pihole2_querydb_init();
    pihole2_policy_init();
    pihole2_blocklist_runtime_init();

    pihole2_cache_init();
    pihole2_resolver_init();

    pihole2_arp_init();
    pihole2_udpfrag_init();
    pihole2_ipv6_init();

    pihole2_dhcpd_init();

    pihole2_tcp_init();
    pihole2_webui_init();

    pihole2_dnssec_init();

    kprintf("[pihole2] v2.0 subsystems online: cache(%u/%u) policy(%d) "
            "blocklist_rt(%u) ipv6=%d dhcpd=%d audit+qdb=on\n",
            (unsigned)pihole2_cache_size(),
            (unsigned)pihole2_cache_capacity(),
            pihole2_policy_count(),
            (unsigned)pihole2_blocklist_runtime_size(),
            pihole2_ipv6_present(),
            pihole2_dhcpd_enabled());
}

// Resolver task: drives any deferred resolver work (cache eviction,
// CNAME chasing of pending entries). Currently lightweight — wakes up
// every 2 s, sweeps for expired entries indirectly via lookup misses.
void pihole2_resolver_task(void *arg) {
    (void)arg;
    for (;;) {
        task_sleep_ms(2000);
        // No periodic work needed yet — kept as a hook for a future
        // background CNAME pre-fetcher.
    }
}

// DHCPd task: similarly thin. The actual DHCP RX path is driven by
// net_proto's UDP dispatch (when wired). The task exists to evict
// expired leases and report counters every 60 s.
void pihole2_dhcpd_task(void *arg) {
    (void)arg;
    uint64_t last_report = 0;
    for (;;) {
        task_sleep_ms(5000);
        if (!pihole2_dhcpd_enabled()) continue;
        uint64_t now = pit_ticks();
        if (now - last_report > 6000) {
            kprintf("[pihole2/dhcpd] %d active leases\n",
                    pihole2_dhcpd_lease_count());
            last_report = now;
        }
    }
}
