// SmolOS — network settings (v5.5): DHCP or a fixed address, the
// fallback address, and the mDNS name. Kept in C:\system\network.cfg:
//
//   mode=dhcp            or   mode=fixed
//   ip=192.168.1.20           (fixed only)
//   mask=255.255.255.0
//   gateway=192.168.1.1
//   dns=192.168.1.1
//   fallback=192.168.1.250/24 or  fallback=off
//   mdns=1
//
// The Server edition starts with DHCP, the fallback 192.168.1.250/24
// after 60 seconds without a DHCP answer, and mDNS on (it must be
// reachable to be set up); the Desktop Edition with DHCP only.
// The Terminal's `net` command shows and changes them (Administrators).
#include "kernel.h"
#include "vfs.h"
#include "net.h"
#include "users.h"
#include "netcfg.h"

#define CFG "/system/network.cfg"

static struct {
    int fixed;
    uint32_t ip, mask, gw, dns;
    uint32_t fb_ip, fb_mask;
    int mdns;
} g;

extern void net_set_fixed(uint32_t ip, uint32_t mask, uint32_t gw, uint32_t dns);
extern void net_set_fallback(uint32_t ip, uint32_t mask, uint32_t after_secs);

static void defaults(void) {
    memset(&g, 0, sizeof(g));
#ifdef SERVER_BUILD
    g.fb_ip = 0xC0A801FA;                 // 192.168.1.250
    g.fb_mask = 0xFFFFFF00;
    g.mdns = 1;
#endif
}

static uint32_t prefix_mask(int bits) { return bits <= 0 ? 0 : bits >= 32 ? 0xFFFFFFFFu : ~((1u << (32 - bits)) - 1); }
static int mask_bits(uint32_t m) { int n = 0; while (n < 32 && (m & (0x80000000u >> n))) n++; return n; }
static int mask_ok(uint32_t m) { return m && prefix_mask(mask_bits(m)) == m && mask_bits(m) <= 30; }
static int host_ok(uint32_t ip, uint32_t mask) {
    if (!ip || (ip >> 28) >= 0xE || (ip >> 24) == 127 || (ip >> 24) == 0) return 0;
    if (mask && ((ip & ~mask) == 0 || (ip & ~mask) == ~mask)) return 0;   // network / broadcast address
    return 1;
}

// "a.b.c.d/nn" or "a.b.c.d" (mask from `defmask`)
static int parse_cidr(const char *s, uint32_t *ip, uint32_t *mask, uint32_t defmask) {
    char b[32];
    int n = 0;
    while (s[n] && s[n] != '/' && n < 31) { b[n] = s[n]; n++; }
    b[n] = 0;
    if (!net_parse_ip(b, ip)) return 0;
    if (s[n] == '/') {
        int bits = 0, d = 0;
        for (const char *p = s + n + 1; *p; p++) { if (*p < '0' || *p > '9' || ++d > 2) return 0; bits = bits * 10 + (*p - '0'); }
        if (!d || bits < 8 || bits > 30) return 0;
        *mask = prefix_mask(bits);
    } else *mask = defmask;
    return 1;
}

static void apply(void) {
    if (g.fixed) net_set_fixed(g.ip, g.mask, g.gw, g.dns);
    else net_set_fixed(0, 0, 0, 0);
    net_set_fallback(g.fixed ? 0 : g.fb_ip, g.fb_mask, 0);
    mdns_set_enabled(g.mdns);
}

static void parse(char *text) {
    char *save = 0;
    for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(0, "\n", &save)) {
        int l = (int)strlen(line);
        while (l && (line[l - 1] == '\r' || line[l - 1] == ' ')) line[--l] = 0;
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#') continue;
        *eq = 0;
        const char *k = line, *v = eq + 1;
        uint32_t a = 0, m = 0;
        if (!strcmp(k, "mode")) g.fixed = !strcmp(v, "fixed") || !strcmp(v, "static");
        else if (!strcmp(k, "ip") && net_parse_ip(v, &a)) g.ip = a;
        else if (!strcmp(k, "mask") && net_parse_ip(v, &a) && mask_ok(a)) g.mask = a;
        else if (!strcmp(k, "gateway")) g.gw = net_parse_ip(v, &a) ? a : 0;
        else if (!strcmp(k, "dns")) g.dns = net_parse_ip(v, &a) ? a : 0;
        else if (!strcmp(k, "fallback")) {
            if (!strcmp(v, "off")) g.fb_ip = g.fb_mask = 0;
            else if (parse_cidr(v, &a, &m, 0xFFFFFF00) && host_ok(a, m)) { g.fb_ip = a; g.fb_mask = m; }
        } else if (!strcmp(k, "mdns")) g.mdns = v[0] == '1';
    }
    if (g.fixed && (!host_ok(g.ip, g.mask) || !mask_ok(g.mask))) {
        kprintf("[netcfg] the fixed address in network.cfg is not usable: using DHCP\n");
        g.fixed = 0;
    }
}

static int save(void) {
    char buf[400], a[20], b[20], c[20], d[20], f[24];
    net_ip_str(g.ip, a, sizeof(a)); net_ip_str(g.mask, b, sizeof(b));
    net_ip_str(g.gw, c, sizeof(c)); net_ip_str(g.dns, d, sizeof(d));
    if (g.fb_ip) { char t[20]; net_ip_str(g.fb_ip, t, sizeof(t)); ksnprintf(f, sizeof(f), "%s/%d", t, mask_bits(g.fb_mask)); }
    else strcpy(f, "off");
    ksnprintf(buf, sizeof(buf), "# SmolOS network settings (the Terminal's `net` command changes them)\n"
              "mode=%s\nip=%s\nmask=%s\ngateway=%s\ndns=%s\nfallback=%s\nmdns=%d\n",
              g.fixed ? "fixed" : "dhcp", g.ip ? a : "", g.mask ? b : "", g.gw ? c : "", g.dns ? d : "", f, g.mdns);
    uint32_t old = cred_enter_system();
    vfs_mkdir_p("/system");
    int r = vfs_write_file(CFG, buf, strlen(buf)) < 0 ? -1 : 0;
    cred_leave(old);
    return r;
}

void netcfg_init(void) {
    defaults();
    static char buf[1024];
    uint32_t old = cred_enter_system();
    int64_t n = vfs_read_file(CFG, buf, sizeof(buf) - 1);
    cred_leave(old);
    if (n > 0) { buf[n] = 0; parse(buf); }
    char fb[20]; net_ip_str(g.fb_ip, fb, sizeof(fb));
    kprintf("[netcfg] %s, fallback %s, mDNS %s%s\n", g.fixed ? "fixed address" : "DHCP", g.fb_ip ? fb : "off",
            g.mdns ? "on" : "off", n > 0 ? "" : " [defaults: no network.cfg]");
    apply();
}

int netcfg_mdns(void) { return g.mdns; }

// ---- the Terminal's `net` command ----
static void out(cmd_ctx_t *c, const char *s) { cmd_out(c, s); }
static void show(cmd_ctx_t *c, int raw) {
    char b[160], ip[20], mk[20], gw[20], dn[20], fb[20];
    net_ip_str(net_local_ip(), ip, sizeof(ip)); net_ip_str(net_subnet(), mk, sizeof(mk));
    net_ip_str(net_gateway_ip(), gw, sizeof(gw)); net_ip_str(net_dns_ip(), dn, sizeof(dn));
    net_ip_str(g.fb_ip, fb, sizeof(fb));
    char mac[24]; net_mac_str(net_mac(), mac, sizeof(mac));
    extern uint32_t net_addr_source(void);
    static const char *const src[] = { "none", "dhcp", "fixed", "fallback" };
    uint32_t s = net_addr_source();
    if (raw) {
        ksnprintf(b, sizeof(b), "mode=%s", g.fixed ? "fixed" : "dhcp"); out(c, b);
        char a[20];
        net_ip_str(g.ip, a, sizeof(a)); ksnprintf(b, sizeof(b), "cfg_ip=%s", g.ip ? a : ""); out(c, b);
        net_ip_str(g.mask, a, sizeof(a)); ksnprintf(b, sizeof(b), "cfg_mask=%s", g.mask ? a : ""); out(c, b);
        net_ip_str(g.gw, a, sizeof(a)); ksnprintf(b, sizeof(b), "cfg_gateway=%s", g.gw ? a : ""); out(c, b);
        net_ip_str(g.dns, a, sizeof(a)); ksnprintf(b, sizeof(b), "cfg_dns=%s", g.dns ? a : ""); out(c, b);
        if (g.fb_ip) ksnprintf(b, sizeof(b), "fallback=%s/%d", fb, mask_bits(g.fb_mask)); else ksnprintf(b, sizeof(b), "fallback=off");
        out(c, b);
        ksnprintf(b, sizeof(b), "mdns=%d", g.mdns); out(c, b);
        ksnprintf(b, sizeof(b), "mdns_name=%s", mdns_name()); out(c, b);
        ksnprintf(b, sizeof(b), "source=%s", src[s < 4 ? s : 0]); out(c, b);
        ksnprintf(b, sizeof(b), "ip=%s", net_local_ip() ? ip : ""); out(c, b);
        ksnprintf(b, sizeof(b), "mask=%s", net_subnet() ? mk : ""); out(c, b);
        ksnprintf(b, sizeof(b), "gateway=%s", net_gateway_ip() ? gw : ""); out(c, b);
        ksnprintf(b, sizeof(b), "dns=%s", net_dns_ip() ? dn : ""); out(c, b);
        ksnprintf(b, sizeof(b), "mac=%s", net_present() ? mac : ""); out(c, b);
        ksnprintf(b, sizeof(b), "link=%d", net_present() && net_link_up()); out(c, b);
        ksnprintf(b, sizeof(b), "status=%s", net_status_str()); out(c, b);
        return;
    }
    ksnprintf(b, sizeof(b), "  status    %s", net_status_str()); out(c, b);
    ksnprintf(b, sizeof(b), "  address   %s  mask %s  (%s)", net_local_ip() ? ip : "-", net_subnet() ? mk : "-", src[s < 4 ? s : 0]); out(c, b);
    ksnprintf(b, sizeof(b), "  gateway   %s   DNS %s", net_gateway_ip() ? gw : "-", net_dns_ip() ? dn : "-"); out(c, b);
    ksnprintf(b, sizeof(b), "  settings  %s", g.fixed ? "fixed address" : "DHCP"); out(c, b);
    if (g.fb_ip) ksnprintf(b, sizeof(b), "  fallback  %s/%d when no DHCP server answers", fb, mask_bits(g.fb_mask));
    else ksnprintf(b, sizeof(b), "  fallback  off");
    out(c, b);
    ksnprintf(b, sizeof(b), "  mDNS      %s%s", g.mdns ? "on: " : "off", g.mdns ? mdns_name() : ""); out(c, b);
    ksnprintf(b, sizeof(b), "  MAC       %s", net_present() ? mac : "(no network card)"); out(c, b);
}

void netcfg_command(cmd_ctx_t *c, int argc, char **argv) {
    if (argc < 2) {
        show(c, 0);
        out(c, "  usage: net dhcp | net fixed <ip>/<bits> [gateway] [dns] | net fallback <ip>/<bits>|off | net mdns on|off | net config");
        return;
    }
    if (!strcmp(argv[1], "config")) { show(c, 1); return; }
    if (!users_caller_is_admin()) { out(c, "Access is denied: only an Administrator can do that."); return; }
    const char *sub = argv[1];
    if (!strcmp(sub, "dhcp")) {
        g.fixed = 0;
    } else if (!strcmp(sub, "fixed") || !strcmp(sub, "static")) {
        uint32_t ip, mask, gw = 0, dns = 0;
        if (argc < 3 || !parse_cidr(argv[2], &ip, &mask, 0xFFFFFF00)) { out(c, "usage: net fixed <ip>/<bits> [gateway] [dns]   e.g. net fixed 192.168.1.20/24 192.168.1.1 192.168.1.1"); return; }
        if (!host_ok(ip, mask)) { out(c, "that address cannot be used for this computer"); return; }
        if (argc >= 4 && (!net_parse_ip(argv[3], &gw) || !host_ok(gw, mask) || (gw & mask) != (ip & mask) || gw == ip)) { out(c, "the gateway must be another address in the same network"); return; }
        if (argc >= 5 && (!net_parse_ip(argv[4], &dns) || !host_ok(dns, 0))) { out(c, "bad DNS server address"); return; }
        g.fixed = 1; g.ip = ip; g.mask = mask; g.gw = gw; g.dns = dns;
    } else if (!strcmp(sub, "fallback") && argc >= 3) {
        uint32_t ip, mask;
        if (!strcmp(argv[2], "off")) g.fb_ip = g.fb_mask = 0;
        else if (parse_cidr(argv[2], &ip, &mask, 0xFFFFFF00) && host_ok(ip, mask)) { g.fb_ip = ip; g.fb_mask = mask; }
        else { out(c, "usage: net fallback <ip>/<bits> | off"); return; }
    } else if (!strcmp(sub, "mdns") && argc >= 3) {
        g.mdns = !strcmp(argv[2], "on") || !strcmp(argv[2], "1");
    } else {
        out(c, "unknown: try 'net' for the usage");
        return;
    }
    apply();
    out(c, save() == 0 ? "saved to C:\\system\\network.cfg" : "applied, but C:\\system\\network.cfg could not be saved");
    kprintf("[netcfg] changed: %s, mDNS %s\n", g.fixed ? "fixed address" : "DHCP", g.mdns ? "on" : "off");
}
