// SmolOS Pi-hole Edition v2.0 — DHCP server.
//
// Coexistence rules:
//   - The kernel's own DHCP *client* (in net_proto.c) runs unchanged
//     and acquires our address from QEMU's slirp / a real DHCP server.
//   - This DHCP *server* is OFF by default. The admin enables it via
//     the web UI when they want pihole to be authoritative on a LAN
//     segment that has no other server.
//   - The two never speak: client uses xid/MAC matching to ignore
//     replies, and the server only answers requests targeted at us
//     (chaddr != our MAC).
//
// State: a 32-slot lease table keyed by MAC. Address assignment is
// linear within the configured pool. Timeouts are soft — an expired
// lease can be reclaimed but we only do the sweep when handing out a
// new lease (no background task needed).
//
// Wire format: standard BOOTP/DHCP, options 51 (lease), 53 (msg type),
// 54 (server-id), 1 (subnet), 3 (router), 6 (DNS).

#include "kernel.h"
#include "pihole2.h"
#include "net.h"

#define LEASES_N 32

static pihole2_dhcpd_cfg_t   g_cfg;
static pihole2_dhcpd_lease_t g_leases[LEASES_N];
static int                   g_enabled;
static int                   g_configured;

void pihole2_dhcpd_init(void) {
    g_enabled    = 0;
    g_configured = 0;
    for (int i = 0; i < LEASES_N; i++) g_leases[i].in_use = 0;
    g_cfg.pool_lo    = 0;
    g_cfg.pool_hi    = 0;
    g_cfg.lease_secs = 86400;
    g_cfg.subnet     = 0xFFFFFF00;       // /24
    g_cfg.gateway    = 0;
    g_cfg.dns        = 0;
    g_cfg.domain     = 0;
}

int pihole2_dhcpd_configure(const pihole2_dhcpd_cfg_t *cfg) {
    if (!cfg) return -1;
    if (cfg->pool_hi < cfg->pool_lo) return -1;
    g_cfg = *cfg;
    if (g_cfg.lease_secs == 0) g_cfg.lease_secs = 86400;
    g_configured = 1;
    pihole2_audit_log("system", "dhcpd_configure", "");
    return 0;
}

int pihole2_dhcpd_enable(int yes) {
    if (yes && !g_configured) return -1;
    g_enabled = yes ? 1 : 0;
    pihole2_audit_log("admin", yes ? "dhcpd_enable" : "dhcpd_disable", "");
    return 0;
}

int pihole2_dhcpd_enabled(void) { return g_enabled; }

int pihole2_dhcpd_lease_count(void) {
    int n = 0;
    for (int i = 0; i < LEASES_N; i++) if (g_leases[i].in_use) n++;
    return n;
}

int pihole2_dhcpd_lease_at(int idx, pihole2_dhcpd_lease_t *out) {
    int seen = 0;
    for (int i = 0; i < LEASES_N; i++) {
        if (!g_leases[i].in_use) continue;
        if (seen == idx) { *out = g_leases[i]; return 1; }
        seen++;
    }
    return 0;
}

static int mac_eq(const uint8_t *a, const uint8_t *b) {
    for (int i = 0; i < 6; i++) if (a[i] != b[i]) return 0;
    return 1;
}

static pihole2_dhcpd_lease_t *find_or_alloc(const uint8_t *mac) {
    uint64_t now = pit_ticks();
    pihole2_dhcpd_lease_t *expired = 0;
    pihole2_dhcpd_lease_t *free    = 0;
    for (int i = 0; i < LEASES_N; i++) {
        pihole2_dhcpd_lease_t *l = &g_leases[i];
        if (l->in_use && mac_eq(l->mac, mac)) return l;
        if (l->in_use) {
            uint64_t age = (now - l->bound_tick) / 100;
            if (age > l->lease_secs && !expired) expired = l;
        } else if (!free) {
            free = l;
        }
    }
    if (free) return free;
    if (expired) { expired->in_use = 0; return expired; }
    return 0;
}

// Return the next free pool address, optionally re-using an existing
// lease's IP.
static uint32_t pick_address(const pihole2_dhcpd_lease_t *existing,
                             const uint8_t *mac) {
    (void)mac;
    if (existing && existing->in_use) return existing->ip;
    for (uint32_t ip = g_cfg.pool_lo; ip <= g_cfg.pool_hi; ip++) {
        int taken = 0;
        for (int j = 0; j < LEASES_N; j++) {
            if (g_leases[j].in_use && g_leases[j].ip == ip) { taken = 1; break; }
        }
        if (!taken) return ip;
    }
    return 0;
}

// Walk options. Returns 1 if a usable msg-type was found.
static int parse_opts(const uint8_t *opts, uint32_t olen,
                      uint8_t *msg_type, uint32_t *requested_ip,
                      uint32_t *server_id, char *hostname, int hncap) {
    *msg_type     = 0;
    *requested_ip = 0;
    *server_id    = 0;
    if (hncap > 0) hostname[0] = 0;
    uint32_t i = 0;
    while (i < olen) {
        uint8_t code = opts[i++];
        if (code == 0) continue;
        if (code == 255) break;
        if (i >= olen) break;
        uint8_t len = opts[i++];
        if (i + len > olen) break;
        switch (code) {
            case 12: {       // hostname
                int n = (len < hncap - 1) ? len : hncap - 1;
                for (int k = 0; k < n; k++) hostname[k] = (char)opts[i + k];
                if (hncap > 0) hostname[n] = 0;
                break;
            }
            case 50:
                if (len == 4)
                    *requested_ip = ((uint32_t)opts[i] << 24)
                                  | ((uint32_t)opts[i + 1] << 16)
                                  | ((uint32_t)opts[i + 2] <<  8)
                                  |  (uint32_t)opts[i + 3];
                break;
            case 53:
                if (len == 1) *msg_type = opts[i];
                break;
            case 54:
                if (len == 4)
                    *server_id = ((uint32_t)opts[i] << 24)
                               | ((uint32_t)opts[i + 1] << 16)
                               | ((uint32_t)opts[i + 2] <<  8)
                               |  (uint32_t)opts[i + 3];
                break;
            default: break;
        }
        i += len;
    }
    return *msg_type != 0;
}

// BOOTP/DHCP message header layout — must match net_proto.c's struct.
typedef struct __attribute__((packed)) {
    uint8_t  op, htype, hlen, hops;
    uint32_t xid;
    uint16_t secs, flags;
    uint32_t ciaddr, yiaddr, siaddr, giaddr;
    uint8_t  chaddr[16];
    uint8_t  sname[64];
    uint8_t  file[128];
    uint32_t magic;
    uint8_t  options[312];
} dhcpd_msg_t;

#define DHCP_MAGIC_BE 0x63538263u    // 0x63825363 in net order

static void put_u32_be(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFF);
    p[1] = (uint8_t)((v >> 16) & 0xFF);
    p[2] = (uint8_t)((v >>  8) & 0xFF);
    p[3] = (uint8_t)( v        & 0xFF);
}

// Build OFFER or ACK reply.
static int build_reply(const dhcpd_msg_t *req, uint8_t reply_type,
                       uint32_t yiaddr, dhcpd_msg_t *out) {
    for (size_t i = 0; i < sizeof(*out); i++) ((uint8_t *)out)[i] = 0;
    out->op    = 2;       // BOOTREPLY
    out->htype = 1;
    out->hlen  = 6;
    out->xid   = req->xid;
    out->yiaddr = (uint32_t)((yiaddr & 0xFF) << 24)
                | (uint32_t)((yiaddr & 0xFF00) << 8)
                | (uint32_t)((yiaddr & 0xFF0000) >> 8)
                | (uint32_t)((yiaddr & 0xFF000000) >> 24);
    for (int i = 0; i < 16; i++) out->chaddr[i] = req->chaddr[i];
    out->magic = DHCP_MAGIC_BE;

    uint8_t *o = out->options;
    int p = 0;
    // 53: msg-type
    o[p++] = 53; o[p++] = 1; o[p++] = reply_type;
    // 54: server-id (= our IP, the kernel's local address)
    uint32_t our_ip = net_local_ip();
    o[p++] = 54; o[p++] = 4; put_u32_be(o + p, our_ip); p += 4;
    // 51: lease time
    o[p++] = 51; o[p++] = 4; put_u32_be(o + p, g_cfg.lease_secs); p += 4;
    // 1: subnet
    if (g_cfg.subnet) {
        o[p++] = 1; o[p++] = 4; put_u32_be(o + p, g_cfg.subnet); p += 4;
    }
    // 3: router
    if (g_cfg.gateway) {
        o[p++] = 3; o[p++] = 4; put_u32_be(o + p, g_cfg.gateway); p += 4;
    }
    // 6: DNS = ourselves (the whole point of the box)
    {
        o[p++] = 6; o[p++] = 4; put_u32_be(o + p, our_ip); p += 4;
    }
    o[p++] = 255;
    return p;
}

int pihole2_dhcpd_handle(uint32_t src_ip, uint16_t src_port,
                        const uint8_t *body, uint32_t len) {
    (void)src_ip;
    (void)src_port;
    if (!g_enabled) return 0;
    if (len < sizeof(dhcpd_msg_t)) return 0;

    const dhcpd_msg_t *req = (const dhcpd_msg_t *)body;
    if (req->op != 1) return 0;       // not a request

    char hostname[32];
    uint8_t  msg_type = 0;
    uint32_t requested_ip = 0, server_id = 0;
    if (!parse_opts(req->options, sizeof(req->options),
                    &msg_type, &requested_ip, &server_id,
                    hostname, sizeof(hostname))) return 0;

    pihole2_dhcpd_lease_t *l = find_or_alloc(req->chaddr);
    if (!l) return 0;       // table full

    uint32_t pick = pick_address(l, req->chaddr);
    if (!pick) return 0;

    dhcpd_msg_t reply;
    uint8_t reply_type = 0;
    if (msg_type == 1) {                 // DISCOVER -> OFFER
        reply_type = 2;
    } else if (msg_type == 3) {          // REQUEST -> ACK
        reply_type = 5;
    } else if (msg_type == 7) {          // RELEASE
        if (l->in_use) {
            l->in_use = 0;
            pihole2_audit_log("dhcpd", "lease_release", "");
        }
        return 1;
    } else {
        return 0;
    }

    int olen = build_reply(req, reply_type, pick, &reply);
    if (olen <= 0) return 1;

    // Bind on ACK.
    if (reply_type == 5) {
        l->in_use     = 1;
        l->ip         = pick;
        l->lease_secs = g_cfg.lease_secs;
        l->bound_tick = pit_ticks();
        for (int i = 0; i < 6; i++) l->mac[i] = req->chaddr[i];
        for (int i = 0; i < (int)sizeof(l->hostname); i++)
            l->hostname[i] = (i < (int)sizeof(hostname)) ? hostname[i] : 0;
        pihole2_audit_log("dhcpd", "lease_ack", hostname);
    }

    // Send back to broadcast — the client doesn't yet have a usable
    // unicast address.
    uint32_t reply_len = (uint32_t)((uint8_t *)reply.options - (uint8_t *)&reply) +
                        (uint32_t)olen;
    if (reply_len > sizeof(reply)) reply_len = sizeof(reply);
    net_send_udp(0xFFFFFFFFu, 67, 68, &reply, (uint16_t)reply_len);
    return 1;
}
