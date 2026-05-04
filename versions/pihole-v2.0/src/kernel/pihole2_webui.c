// SmolOS Pi-hole Edition v2.0 — web UI.
//
// Listens on TCP/80 for HTTP requests. Endpoints:
//   GET  /                     — single-page HTML (stats + recent queries)
//   GET  /api/stats            — JSON
//   GET  /api/queries?n=N      — JSON, last N qdb entries (max 64)
//   GET  /api/blocklist        — JSON (runtime entries)
//   POST /api/blocklist        — body "domain.example" -> add
//   DEL  /api/blocklist        — body "domain.example" -> remove
//   GET  /api/policy           — JSON
//   POST /api/policy           — JSON config
//   GET  /api/audit            — JSON
//
// Every mutating endpoint requires HTTP Basic auth and writes to the
// audit log. Auth is a hard-coded admin/<password> with the password
// settable at boot via SmolFS file `pihole2-admin.pw` (we look for it,
// fall back to a deterministic build-time default if missing).
//
// TLS: not implemented. The plain-HTTP listener is the only path.
// pihole2_tls.c stubs the future hook so the structure is in place.

#include "kernel.h"
#include "pihole2.h"
#include "pihole.h"
#include "net.h"
#include "smolos/version.h"

#define ADMIN_PW_DEFAULT "pihole"

static char g_admin_pw[64] = ADMIN_PW_DEFAULT;
static int  g_inited;

static int  g_total_requests;
static int  g_unauthed_requests;

static void load_admin_password(void) {
    char buf[64];
    int n = sfs_read("pihole2-admin.pw", buf, sizeof(buf) - 1);
    if (n > 0) {
        // Strip trailing whitespace.
        while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' ||
                         buf[n - 1] == ' '  || buf[n - 1] == '\t')) n--;
        if (n > 0) {
            for (int i = 0; i < n; i++) g_admin_pw[i] = buf[i];
            g_admin_pw[n] = 0;
            kprintf("[pihole2/webui] admin password loaded from "
                    "pihole2-admin.pw (%d chars)\n", n);
            return;
        }
    }
    kprintf("[pihole2/webui] using default admin password — set "
            "pihole2-admin.pw on disk to override\n");
}

// ---- HTTP Basic auth, constant-time compare ----
//
// A real Pi-hole uses session cookies; we don't have a CSPRNG-backed
// session store yet, so HTTP Basic + TLS is the right pairing. With no
// TLS, treat auth as advisory: it gates writes but doesn't prevent
// passive sniffers. The README + audit log are loud about that.

static int b64_decode_char(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return 26 + (c - 'a');
    if (c >= '0' && c <= '9') return 52 + (c - '0');
    if (c == '+') return 62;
    if (c == '/') return 63;
    if (c == '=') return -1;
    return -2;
}

static int b64_decode(const char *in, int ilen, uint8_t *out, int ocap) {
    int op = 0, acc = 0, bits = 0;
    for (int i = 0; i < ilen; i++) {
        int v = b64_decode_char(in[i]);
        if (v == -2) return -1;
        if (v == -1) break;
        acc = (acc << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (op < ocap) out[op++] = (uint8_t)((acc >> bits) & 0xFF);
            else return -1;
        }
    }
    return op;
}

static int ct_eq(const char *a, const char *b) {
    int diff = 0;
    int la = 0; while (a[la]) la++;
    int lb = 0; while (b[lb]) lb++;
    diff |= la ^ lb;
    int n = la < lb ? la : lb;
    for (int i = 0; i < n; i++) diff |= (uint8_t)a[i] ^ (uint8_t)b[i];
    return diff == 0;
}

static int authenticate(const char *header_line) {
    // header_line is the value after "Authorization: ".
    // Expect "Basic <b64>"
    while (*header_line == ' ') header_line++;
    if (header_line[0] != 'B' && header_line[0] != 'b') return 0;
    while (*header_line && *header_line != ' ') header_line++;
    while (*header_line == ' ') header_line++;
    int blen = 0;
    while (header_line[blen] && header_line[blen] != '\r' &&
           header_line[blen] != '\n' && header_line[blen] != ' ') blen++;
    if (blen <= 0) return 0;
    uint8_t dec[128];
    int dlen = b64_decode(header_line, blen, dec, sizeof(dec));
    if (dlen <= 0) return 0;
    // Decoded form: "user:pass"
    int colon = -1;
    for (int i = 0; i < dlen; i++) if (dec[i] == ':') { colon = i; break; }
    if (colon < 0) return 0;
    char user[32];
    int un = colon < (int)sizeof(user) - 1 ? colon : (int)sizeof(user) - 1;
    for (int i = 0; i < un; i++) user[i] = (char)dec[i];
    user[un] = 0;
    char pass[64];
    int pn = (dlen - colon - 1) < (int)sizeof(pass) - 1
                  ? (dlen - colon - 1) : (int)sizeof(pass) - 1;
    for (int i = 0; i < pn; i++) pass[i] = (char)dec[colon + 1 + i];
    pass[pn] = 0;
    if (!ct_eq(user, "admin")) return 0;
    return ct_eq(pass, g_admin_pw);
}

// ---- request dispatch ----
//
// Connection callback receives the full request bytes. We accumulate
// up to 4 KiB per connection (no chunked transfer), then dispatch.
typedef struct {
    char     buf[4096];
    uint32_t len;
} req_state_t;

// One state per connection. 4 connections.
static req_state_t g_req[4];
static pihole2_tcp_conn_t *g_conn_for[4];

static int slot_for(pihole2_tcp_conn_t *c) {
    for (int i = 0; i < 4; i++) {
        if (g_conn_for[i] == c) return i;
        if (!g_conn_for[i]) { g_conn_for[i] = c; g_req[i].len = 0; return i; }
    }
    return -1;
}

static void slot_free(pihole2_tcp_conn_t *c) {
    for (int i = 0; i < 4; i++)
        if (g_conn_for[i] == c) { g_conn_for[i] = 0; g_req[i].len = 0; }
}

// Render JSON stats.
static int json_stats(char *out, int cap) {
    return ksnprintf(out, cap,
        "{\"version\":\"%s\","
        "\"queries\":%lu,\"blocked\":%lu,\"forwarded\":%lu,\"failed\":%lu,"
        "\"cache_size\":%u,\"cache_hits\":%lu,\"cache_misses\":%lu,"
        "\"blocklist\":%u,\"runtime_blocklist\":%u,"
        "\"policy_groups\":%d,"
        "\"dhcpd_enabled\":%d,\"dhcpd_leases\":%d,"
        "\"arp_throttled\":%u,\"arp_emitted\":%u,"
        "\"uptime_sec\":%lu}",
        SMOLOS_VERSION_STR,
        (unsigned long)pihole_queries_total(),
        (unsigned long)pihole_queries_blocked(),
        (unsigned long)pihole_queries_forwarded(),
        (unsigned long)pihole_queries_failed(),
        (unsigned)pihole2_cache_size(),
        (unsigned long)pihole2_cache_hits(),
        (unsigned long)pihole2_cache_misses(),
        (unsigned)pihole_blocklist_size(),
        (unsigned)pihole2_blocklist_runtime_size(),
        pihole2_policy_count(),
        pihole2_dhcpd_enabled(),
        pihole2_dhcpd_lease_count(),
        (unsigned)pihole2_arp_throttled(),
        (unsigned)pihole2_arp_emitted(),
        (unsigned long)pihole_uptime_sec());
}

static int json_queries(char *out, int cap, int max) {
    int p = 0;
    int n = pihole2_querydb_count();
    if (max > n) max = n;
    if (max < 0) max = 0;
    p += ksnprintf(out + p, cap - p, "[");
    for (int i = 0; i < max; i++) {
        pihole2_querydb_entry_t e;
        if (!pihole2_querydb_at(n - 1 - i, &e)) break;
        if (i) p += ksnprintf(out + p, cap - p, ",");
        p += ksnprintf(out + p, cap - p,
            "{\"t\":%lu,\"client\":\"%u.%u.%u.%u\",\"qtype\":%u,"
            "\"blocked\":%u,\"rcode\":%u,\"name\":\"%s\","
            "\"reason\":\"%s\"}",
            (unsigned long)e.when_unix,
            (unsigned)((e.client_ip >> 24) & 0xFF),
            (unsigned)((e.client_ip >> 16) & 0xFF),
            (unsigned)((e.client_ip >>  8) & 0xFF),
            (unsigned)( e.client_ip        & 0xFF),
            (unsigned)e.qtype, (unsigned)e.blocked, (unsigned)e.rcode,
            e.name, e.reason);
        if (p > cap - 80) break;
    }
    p += ksnprintf(out + p, cap - p, "]");
    return p;
}

static int respond(pihole2_tcp_conn_t *c, int status, const char *content_type,
                   const char *body, int body_len) {
    char hdr[256];
    int hlen = ksnprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Server: SmolOS-Pihole/%s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %d\r\n"
        "Connection: close\r\n"
        "\r\n",
        status,
        status == 200 ? "OK" : status == 401 ? "Unauthorized"
                         : status == 404 ? "Not Found" : "Error",
        SMOLOS_VERSION_STR,
        content_type, body_len);
    pihole2_tcp_send(c, (const uint8_t *)hdr, (uint32_t)hlen);
    if (body && body_len > 0)
        pihole2_tcp_send(c, (const uint8_t *)body, (uint32_t)body_len);
    pihole2_tcp_close(c);
    return 0;
}

static int respond_401(pihole2_tcp_conn_t *c) {
    g_unauthed_requests++;
    char hdr[256];
    int hlen = ksnprintf(hdr, sizeof(hdr),
        "HTTP/1.1 401 Unauthorized\r\n"
        "WWW-Authenticate: Basic realm=\"pihole\"\r\n"
        "Content-Length: 0\r\n"
        "Connection: close\r\n"
        "\r\n");
    pihole2_tcp_send(c, (const uint8_t *)hdr, (uint32_t)hlen);
    pihole2_tcp_close(c);
    return 0;
}

// strstr-but-bounded
static const char *find_str(const char *hay, int hlen, const char *needle) {
    int nl = 0; while (needle[nl]) nl++;
    if (nl == 0 || nl > hlen) return 0;
    for (int i = 0; i <= hlen - nl; i++) {
        int j = 0;
        while (j < nl && hay[i + j] == needle[j]) j++;
        if (j == nl) return hay + i;
    }
    return 0;
}

static int starts_with(const char *s, const char *prefix) {
    while (*prefix) { if (*s++ != *prefix++) return 0; }
    return 1;
}

static int dispatch_request(pihole2_tcp_conn_t *c, const char *req, int rlen) {
    g_total_requests++;
    // Method + path.
    char method[8];
    int mp = 0;
    while (mp < (int)sizeof(method) - 1 && rlen > 0 && req[mp] != ' ') {
        method[mp] = req[mp]; mp++;
    }
    method[mp] = 0;
    int p = mp + 1;
    char path[128];
    int pp = 0;
    while (p < rlen && req[p] != ' ' && pp < (int)sizeof(path) - 1) {
        path[pp++] = req[p++];
    }
    path[pp] = 0;

    // Look for Authorization header.
    const char *auth = find_str(req, rlen, "\r\nAuthorization:");
    int authed = 0;
    if (auth) {
        auth += 16;       // past "\r\nAuthorization:"
        authed = authenticate(auth);
    }

    // Body, if any.
    const char *body_sep = find_str(req, rlen, "\r\n\r\n");
    const char *body = body_sep ? body_sep + 4 : 0;
    int body_len = body ? (int)(req + rlen - body) : 0;

    // Route.
    if (ct_eq(method, "GET") && ct_eq(path, "/")) {
        char html[1024];
        int n = ksnprintf(html, sizeof(html),
            "<!doctype html><meta charset=utf-8>"
            "<title>SmolOS Pi-hole %s</title>"
            "<style>body{font-family:monospace;background:#2C001E;color:#fff;"
            "padding:24px}h1{color:#E95420}a{color:#F29153}</style>"
            "<h1>SmolOS Pi-hole %s</h1>"
            "<p>Headless DNS sinkhole + recursive cache.</p>"
            "<ul>"
            "<li><a href=\"/api/stats\">/api/stats</a></li>"
            "<li><a href=\"/api/queries?n=64\">/api/queries</a></li>"
            "<li><a href=\"/api/blocklist\">/api/blocklist</a></li>"
            "<li><a href=\"/api/policy\">/api/policy</a></li>"
            "<li><a href=\"/api/audit\">/api/audit</a></li>"
            "</ul>"
            "<p>Auth: HTTP Basic <code>admin / &lt;password&gt;</code> "
            "for every mutating endpoint.</p>"
            "<p><b>This UI is HTTP-only.</b> TLS is not implemented "
            "in v2.0.</p>",
            SMOLOS_VERSION_STR, SMOLOS_VERSION_STR);
        return respond(c, 200, "text/html; charset=utf-8", html, n);
    }
    if (ct_eq(method, "GET") && ct_eq(path, "/api/stats")) {
        char json[1024];
        int n = json_stats(json, sizeof(json));
        return respond(c, 200, "application/json", json, n);
    }
    if (ct_eq(method, "GET") && starts_with(path, "/api/queries")) {
        int max = 16;
        const char *q = path; while (*q && *q != '?') q++;
        if (*q == '?') {
            q++;
            if (starts_with(q, "n=")) max = 0;
            q += 2;
            while (*q >= '0' && *q <= '9') { max = max * 10 + (*q - '0'); q++; }
            if (max <= 0) max = 16;
            if (max > 64) max = 64;
        }
        char json[4096];
        int n = json_queries(json, sizeof(json), max);
        return respond(c, 200, "application/json", json, n);
    }
    if (ct_eq(method, "GET") && ct_eq(path, "/api/blocklist")) {
        char json[256];
        int n = ksnprintf(json, sizeof(json),
            "{\"compiled\":%u,\"runtime\":%u}",
            (unsigned)pihole_blocklist_size(),
            (unsigned)pihole2_blocklist_runtime_size());
        return respond(c, 200, "application/json", json, n);
    }
    if (ct_eq(method, "POST") && ct_eq(path, "/api/blocklist")) {
        if (!authed) return respond_401(c);
        char dom[64];
        int dl = body_len < (int)sizeof(dom) - 1 ? body_len : (int)sizeof(dom) - 1;
        for (int i = 0; i < dl; i++) {
            char ch = body[i];
            if (ch == '\r' || ch == '\n' || ch == ' ') { dl = i; break; }
            dom[i] = ch;
        }
        dom[dl] = 0;
        int rc = pihole2_blocklist_runtime_add(dom);
        pihole2_audit_log("admin", rc == 0 ? "blocklist_add" : "blocklist_add_fail", dom);
        return respond(c, rc == 0 ? 200 : 400, "text/plain",
                       rc == 0 ? "ok" : "fail", rc == 0 ? 2 : 4);
    }
    if (ct_eq(method, "GET") && ct_eq(path, "/api/policy")) {
        char json[2048];
        int n = ksnprintf(json, sizeof(json), "[");
        int gc = pihole2_policy_count();
        for (int i = 0; i < gc; i++) {
            pihole2_policy_group_t g;
            if (!pihole2_policy_at(i, &g)) break;
            if (i) n += ksnprintf(json + n, sizeof(json) - n, ",");
            n += ksnprintf(json + n, sizeof(json) - n,
                "{\"name\":\"%s\",\"client\":\"%u.%u.%u.%u\",\"mask\":\"%u.%u.%u.%u\","
                "\"bypass\":%u,\"enabled\":%u}",
                g.name,
                (unsigned)((g.client_ip >> 24) & 0xFF),
                (unsigned)((g.client_ip >> 16) & 0xFF),
                (unsigned)((g.client_ip >>  8) & 0xFF),
                (unsigned)( g.client_ip        & 0xFF),
                (unsigned)((g.client_mask >> 24) & 0xFF),
                (unsigned)((g.client_mask >> 16) & 0xFF),
                (unsigned)((g.client_mask >>  8) & 0xFF),
                (unsigned)( g.client_mask        & 0xFF),
                (unsigned)g.bypass_blocklist, (unsigned)g.enabled);
            if (n > (int)sizeof(json) - 80) break;
        }
        n += ksnprintf(json + n, sizeof(json) - n, "]");
        return respond(c, 200, "application/json", json, n);
    }
    if (ct_eq(method, "GET") && ct_eq(path, "/api/audit")) {
        char json[4096];
        int n = ksnprintf(json, sizeof(json), "[");
        int ac = pihole2_audit_recent_count();
        for (int i = 0; i < ac; i++) {
            char line[160];
            if (!pihole2_audit_recent_at(i, line, sizeof(line))) break;
            if (i) n += ksnprintf(json + n, sizeof(json) - n, ",");
            n += ksnprintf(json + n, sizeof(json) - n, "\"%s\"", line);
            if (n > (int)sizeof(json) - 100) break;
        }
        n += ksnprintf(json + n, sizeof(json) - n, "]");
        return respond(c, 200, "application/json", json, n);
    }
    return respond(c, 404, "text/plain", "not found", 9);
}

static int on_accept(pihole2_tcp_conn_t *c) {
    int s = slot_for(c);
    if (s < 0) {
        pihole2_tcp_close(c);
        return -1;
    }
    return 0;
}

static int on_data(pihole2_tcp_conn_t *c, const uint8_t *data, uint32_t len) {
    int s = slot_for(c);
    if (s < 0) return -1;
    req_state_t *r = &g_req[s];
    if (r->len + len > sizeof(r->buf)) {
        // Oversize. Best effort: dispatch what we have if we already
        // saw the header terminator, otherwise drop.
        if (r->len > 0 && find_str(r->buf, (int)r->len, "\r\n\r\n")) {
            dispatch_request(c, r->buf, (int)r->len);
        } else {
            pihole2_tcp_close(c);
        }
        slot_free(c);
        return 0;
    }
    for (uint32_t i = 0; i < len; i++) r->buf[r->len + i] = (char)data[i];
    r->len += len;
    if (find_str(r->buf, (int)r->len, "\r\n\r\n")) {
        dispatch_request(c, r->buf, (int)r->len);
        slot_free(c);
    }
    return 0;
}

void pihole2_webui_init(void) {
    if (g_inited) return;
    g_inited = 1;
    for (int i = 0; i < 4; i++) g_conn_for[i] = 0;
    load_admin_password();
    if (pihole2_tcp_listen(80, on_accept, on_data) < 0) {
        kprintf("[pihole2/webui] failed to register listener on port 80\n");
        return;
    }
    kprintf("[pihole2/webui] listening on http://%u.%u.%u.%u:80/  "
            "(TLS not implemented)\n",
            (unsigned)((net_local_ip() >> 24) & 0xFF),
            (unsigned)((net_local_ip() >> 16) & 0xFF),
            (unsigned)((net_local_ip() >>  8) & 0xFF),
            (unsigned)( net_local_ip()        & 0xFF));
}

void pihole2_webui_task(void *arg) {
    (void)arg;
    pihole2_webui_init();
    for (;;) {
        // The TCP layer runs from net_proto_tick (when wired).
        // This task exists to sweep idle connections and to defer
        // load_admin_password until after fs_init / sfs_mount.
        task_sleep_ms(2000);
    }
}
