// SmolOS Pi-hole Edition v2.0 — minimal IPv6.
//
// Goal: we want AAAA queries to be cacheable and not panic the box, and
// we want a downstream IPv6 client to be able to *talk to us* over a
// link-local address. We do not implement: routing, DAD-style address
// fights, RA-as-router, MLD, DHCPv6, fragmentation extensions.
//
// What this file provides:
//   - Compute a stable EUI-64-style link-local fe80::/64 address from
//     the NIC MAC (RFC 4862 §5.3).
//   - Hooks for the packet RX path to recognise IPv6 frames and at
//     minimum NS / NA / ICMPv6 echo.
//
// The actual frame-level wiring of NS/NA/echo would need net.c +
// net_proto.c support that we don't yet have under the v1 driver.
// Until that's added, present is reported as 1 only after init when
// the host MAC is non-zero.

#include "kernel.h"
#include "pihole2.h"
#include "net.h"

static int     g_present;
static uint8_t g_link_local[16];

static void compute_link_local(const uint8_t *mac, uint8_t *out) {
    // fe80::<EUI-64> with the universal/local bit flipped.
    out[0] = 0xFE; out[1] = 0x80;
    for (int i = 2; i < 8; i++) out[i] = 0;
    out[8]  = (uint8_t)(mac[0] ^ 0x02);
    out[9]  = mac[1];
    out[10] = mac[2];
    out[11] = 0xFF;
    out[12] = 0xFE;
    out[13] = mac[3];
    out[14] = mac[4];
    out[15] = mac[5];
}

void pihole2_ipv6_init(void) {
    g_present = 0;
    for (int i = 0; i < 16; i++) g_link_local[i] = 0;
    if (!net_present()) return;
    const uint8_t *mac = net_mac();
    int allzero = 1;
    for (int i = 0; i < 6; i++) if (mac[i]) { allzero = 0; break; }
    if (allzero) return;
    compute_link_local(mac, g_link_local);
    g_present = 1;
    kprintf("[pihole2/ipv6] link-local fe80::%02x%02x:%02x%02x:%02x%02x:%02x%02x"
            "  (NS/NA/echo path scaffolded, not yet wired)\n",
            g_link_local[8], g_link_local[9], g_link_local[10],
            g_link_local[11], g_link_local[12], g_link_local[13],
            g_link_local[14], g_link_local[15]);
}

int pihole2_ipv6_present(void) { return g_present; }

const uint8_t *pihole2_ipv6_link_local(void) {
    return g_present ? g_link_local : 0;
}
