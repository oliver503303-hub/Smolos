// SmolOS Pi-hole Edition v2.0 — web UI / setup screen.
//
// Listens on TCP/80. Single-page setup UI with form-based config so an
// admin can browse to http://<vm-ip>/ and:
//
//   - see live status (queries / blocked / cache / uptime / IP)
//   - add/remove runtime blocklist entries
//   - add/remove policy groups (per-IP/CIDR bypass)
//   - configure + enable/disable the DHCP server
//   - change the admin password (persisted to SmolFS pihole2-admin.pw)
//   - tail the recent-query log + audit log
//
// HTTP/1.1 with `Connection: close` per response. No keep-alive.
// All POST endpoints redirect 303 -> "/" so the browser re-fetches the
// page with fresh state.
//
// Auth model: HTTP Basic. GET / and the read-only JSON endpoints are
// unauthenticated (so a downstream client can scrape stats); every
// POST endpoint requires admin/<password>. Password is loaded from
// SmolFS file `pihole2-admin.pw` at boot, with a build-time default
// `pihole` if the file doesn't exist.
//
// TLS is not implemented — exposing this UI on an untrusted LAN means
// the password rides in clear. The audit log is loud about that and
// the index page carries a bold warning.

#include "kernel.h"
#include "pihole2.h"
#include "pihole.h"
#include "net.h"
#include "smolos/version.h"

static char g_admin_pw[64];                 // v5.4: set by load_admin_password (random at first start)
static int  g_inited;

static int  g_total_requests;
static int  g_unauthed_requests;

// Big render buffer — single connection renders at a time. The on_data
// callback is single-threaded under the kernel's cooperative scheduler.
static char g_page[16384];

static int strlen_(const char *s) { int n = 0; while (s[n]) n++; return n; }

static int save_admin_password(const char *pw);
static void load_admin_password(void) {
    char buf[64];
    int n = fs_read("pihole2-admin.pw", buf, sizeof(buf) - 1);
    if (n > 0) {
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
    // v5.4: no fixed default any more ("pihole" let every device on the
    // LAN reconfigure this box, DHCP server included): a random password,
    // shown on this console, kept until the admin changes it in the UI.
    static const char alpha[] = "abcdefghjkmnpqrstuvwxyz23456789";
    char pw[13];
    for (int i = 0; i < 12; i++) pw[i] = alpha[rand32() % (sizeof(alpha) - 1)];
    pw[12] = 0;
    save_admin_password(pw);
    kprintf("[pihole2/webui] admin password (user admin): %s  - change it in the web UI\n", pw);
}

static int save_admin_password(const char *pw) {
    int n = 0; while (pw[n] && n < 63) n++;
    if (n == 0) return -1;
    for (int i = 0; i < n; i++) g_admin_pw[i] = pw[i];
    g_admin_pw[n] = 0;
    if (!fs_uses_disk()) return 0;       // RAM-only ok
    return fs_write("pihole2-admin.pw", pw, (uint32_t)n);
}

// ---- HTTP Basic auth, constant-time compare ----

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
    int la = strlen_(a);
    int lb = strlen_(b);
    diff |= la ^ lb;
    int n = la < lb ? la : lb;
    for (int i = 0; i < n; i++) diff |= (uint8_t)a[i] ^ (uint8_t)b[i];
    return diff == 0;
}

static int authenticate(const char *header_line) {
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
    if (!ct_eq(user, "admin") || !g_admin_pw[0]) return 0;
    return ct_eq(pass, g_admin_pw);
}

// ---- URL-form decode ----
//
// Decode "key=val&key=val" into a mutable buffer where each call to
// form_get(name, ...) returns the matching value substring.
//
// We decode `+` -> ' ' and `%XX` -> byte in place; the original buffer
// is mutated. Caller already guaranteed the buffer is writable.
static int hexv(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static void url_decode_in_place(char *s, int n) {
    int wp = 0;
    for (int rp = 0; rp < n; rp++) {
        char c = s[rp];
        if (c == '+') { s[wp++] = ' '; continue; }
        if (c == '%' && rp + 2 < n) {
            int hi = hexv(s[rp + 1]), lo = hexv(s[rp + 2]);
            if (hi >= 0 && lo >= 0) {
                s[wp++] = (char)((hi << 4) | lo);
                rp += 2;
                continue;
            }
        }
        s[wp++] = c;
    }
    if (wp < n) s[wp] = 0;
}

// Returns 1 if found, copies value into out (NUL-terminated).
static int form_get(const char *body, int blen, const char *key,
                    char *out, int ocap) {
    int klen = strlen_(key);
    int i = 0;
    while (i < blen) {
        // key match.
        if (i + klen + 1 <= blen) {
            int ok = 1;
            for (int k = 0; k < klen; k++) if (body[i + k] != key[k]) { ok = 0; break; }
            if (ok && body[i + klen] == '=') {
                int vs = i + klen + 1;
                int ve = vs;
                while (ve < blen && body[ve] != '&') ve++;
                int copy = (ve - vs) < ocap - 1 ? (ve - vs) : ocap - 1;
                for (int k = 0; k < copy; k++) out[k] = body[vs + k];
                out[copy] = 0;
                url_decode_in_place(out, copy);
                return 1;
            }
        }
        // skip to next pair.
        while (i < blen && body[i] != '&') i++;
        i++;
    }
    if (ocap > 0) out[0] = 0;
    return 0;
}

// ---- v5.4: where a request comes from ----

// The value of header `name` (any case) in the request head [0, hl), or 0.
static int header_value(const char *req, int hl, const char *name, char *out, int cap) {
    int nl = strlen_(name);
    for (int i = 0; i + nl + 3 < hl; i++) {
        if (req[i] != '\n') continue;
        int k = 0;
        while (k < nl && (req[i + 1 + k] | 0x20) == name[k]) k++;
        if (k < nl || req[i + 1 + nl] != ':') continue;
        int v = i + 2 + nl, o = 0;
        while (v < hl && (req[v] == ' ' || req[v] == '\t')) v++;
        while (v < hl && req[v] != '\r' && req[v] != '\n' && o < cap - 1) out[o++] = req[v++];
        out[o] = 0;
        return 1;
    }
    return 0;
}
static int ieq_tail(const char *s, int n, const char *t) {
    int k = strlen_(t);
    if (n <= k) return 0;
    for (int i = 0; i < k; i++) if ((s[n - k + i] | 0x20) != t[i]) return 0;
    return 1;
}
// DNS rebinding: a hostile site's own name made to point at this box, so
// its pages count as "same site" in the visitor's browser. The Host
// header then carries that name: only an IP address or a local name
// (one word, or .local .lan .home.arpa .internal) is accepted.
static int host_allowed(const char *req, int hl) {
    char host[96];
    uint32_t ip;
    if (!header_value(req, hl, "host", host, sizeof(host))) return 1;     // HTTP/1.0 without Host
    int n = 0;
    while (host[n] && host[n] != ':') n++;
    host[n] = 0;
    if (net_parse_ip(host, &ip)) return 1;
    int dot = 0;
    for (int i = 0; i < n; i++) if (host[i] == '.') dot = 1;
    return !dot || ieq_tail(host, n, ".local") || ieq_tail(host, n, ".lan") || ieq_tail(host, n, ".home.arpa") ||
           ieq_tail(host, n, ".internal");
}
// Cross-site request forgery: browsers send the saved Basic password with
// a form any web page posts here. A POST must come from this page: the
// Origin (else Referer) a browser sends must be http://<Host>. Clients
// that send neither (curl, scripts) still need the password.
static int same_origin(const char *req, int hl) {
    char o[160], host[96];
    if (!header_value(req, hl, "origin", o, sizeof(o)) && !header_value(req, hl, "referer", o, sizeof(o))) return 1;
    if (!header_value(req, hl, "host", host, sizeof(host))) return 0;
    const char *pre = "http://";
    for (int i = 0; i < 7; i++) if ((o[i] | 0x20) != pre[i]) return 0;
    int k = strlen_(host);
    for (int i = 0; i < k; i++) if ((o[7 + i] | 0x20) != (host[i] | 0x20)) return 0;
    return o[7 + k] == 0 || o[7 + k] == '/';
}

// ---- request dispatch ----

typedef struct {
    char     buf[8192];
    uint32_t len;
} req_state_t;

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

static int respond(pihole2_tcp_conn_t *c, int status, const char *content_type,
                   const char *body, int body_len) {
    char hdr[256];
    int hlen = ksnprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Server: SmolOS-Pihole/%s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %d\r\n"
        "Connection: close\r\n"
        "Cache-Control: no-store\r\n"
        "\r\n",
        status,
        status == 200 ? "OK"
            : status == 303 ? "See Other"
            : status == 401 ? "Unauthorized"
            : status == 403 ? "Forbidden"
            : status == 404 ? "Not Found" : "Error",
        SMOLOS_VERSION_STR,
        content_type, body_len);
    pihole2_tcp_send(c, (const uint8_t *)hdr, (uint32_t)hlen);
    if (body && body_len > 0)
        pihole2_tcp_send(c, (const uint8_t *)body, (uint32_t)body_len);
    pihole2_tcp_close(c);
    return 0;
}

static int respond_redirect(pihole2_tcp_conn_t *c, const char *to) {
    char hdr[256];
    int hlen = ksnprintf(hdr, sizeof(hdr),
        "HTTP/1.1 303 See Other\r\n"
        "Location: %s\r\n"
        "Content-Length: 0\r\n"
        "Connection: close\r\n"
        "\r\n", to);
    pihole2_tcp_send(c, (const uint8_t *)hdr, (uint32_t)hlen);
    pihole2_tcp_close(c);
    return 0;
}

static int respond_401(pihole2_tcp_conn_t *c) {
    g_unauthed_requests++;
    char hdr[256];
    int hlen = ksnprintf(hdr, sizeof(hdr),
        "HTTP/1.1 401 Unauthorized\r\n"
        "WWW-Authenticate: Basic realm=\"SmolOS Pi-hole 2.0\"\r\n"
        "Content-Length: 0\r\n"
        "Connection: close\r\n"
        "\r\n");
    pihole2_tcp_send(c, (const uint8_t *)hdr, (uint32_t)hlen);
    pihole2_tcp_close(c);
    return 0;
}

static const char *find_str(const char *hay, int hlen, const char *needle) {
    int nl = strlen_(needle);
    if (nl == 0 || nl > hlen) return 0;
    for (int i = 0; i <= hlen - nl; i++) {
        int j = 0;
        while (j < nl && hay[i + j] == needle[j]) j++;
        if (j == nl) return hay + i;
    }
    return 0;
}

static int starts_with(const char *s, const char *prefix)
    __attribute__((unused));
static int starts_with(const char *s, const char *prefix) {
    while (*prefix) { if (*s++ != *prefix++) return 0; }
    return 1;
}

// ---- HTML escape (very small — handles &<>" only) ----
static int html_esc(char *out, int cap, const char *in) {
    int p = 0;
    for (; *in && p < cap - 6; in++) {
        char c = *in;
        if (c == '<')      { out[p++]='&'; out[p++]='l'; out[p++]='t'; out[p++]=';'; }
        else if (c == '>') { out[p++]='&'; out[p++]='g'; out[p++]='t'; out[p++]=';'; }
        else if (c == '&') { out[p++]='&'; out[p++]='a'; out[p++]='m'; out[p++]='p'; out[p++]=';'; }
        else if (c == '"') { out[p++]='&'; out[p++]='q'; out[p++]='u'; out[p++]='o'; out[p++]='t'; out[p++]=';'; }
        else if (c < 0x20 || c == 0x7F) { out[p++] = '?'; }
        else                { out[p++] = c; }
    }
    out[p] = 0;
    return p;
}

// ---- Index page (the setup screen) ----

static int render_index(char *out, int cap) {
    int p = 0;
    char ipbuf[24], gwbuf[24], dnsbuf[24];
    net_ip_str(net_local_ip(),   ipbuf,  sizeof(ipbuf));
    net_ip_str(net_gateway_ip(), gwbuf,  sizeof(gwbuf));
    net_ip_str(net_dns_ip(),     dnsbuf, sizeof(dnsbuf));

    p += ksnprintf(out + p, cap - p,
        "<!doctype html><html lang=en><meta charset=utf-8>"
        "<title>SmolOS Pi-hole %s — Setup</title>"
        "<meta name=viewport content=\"width=device-width,initial-scale=1\">"
        "<style>"
        "body{font-family:system-ui,-apple-system,Segoe UI,sans-serif;"
        "margin:0;background:#2C001E;color:#eee}"
        "header{background:#1F0014;padding:18px 24px;border-bottom:3px solid #E95420}"
        "header h1{margin:0;color:#fff;font-size:22px}"
        "header .ver{color:#F29153;font-weight:normal;margin-left:8px}"
        "main{max-width:960px;margin:0 auto;padding:18px;display:grid;"
        "grid-template-columns:repeat(auto-fit,minmax(min(420px,100%%),1fr));gap:16px}"
        "section{background:#3A0029;border:1px solid #5E2750;"
        "border-radius:8px;padding:14px 18px}"
        "section h2{margin:0 0 8px 0;color:#E95420;font-size:16px;"
        "border-bottom:1px solid #5E2750;padding-bottom:6px}"
        "form{display:flex;flex-direction:column;gap:6px;margin:8px 0}"
        "form .row{display:flex;flex-wrap:wrap;gap:6px;align-items:center}"
        "form input[type=text],form input[type=password],form input[type=number]"
        "{flex:1;min-width:0;background:#1F0014;color:#fff;border:1px solid #5E2750;"
        "border-radius:4px;padding:6px 8px;font-family:monospace}"
        "form button{background:#E95420;color:#fff;border:0;border-radius:4px;"
        "padding:6px 14px;cursor:pointer;font-weight:600}"
        "form button:hover{background:#F29153}"
        "form button.ghost{background:transparent;color:#aea79f;"
        "border:1px solid #5E2750}"
        "form button.ghost:hover{color:#fff;border-color:#E95420}"
        "table{width:100%%;border-collapse:collapse;font-family:monospace;"
        "font-size:12px}"
        "td,th{padding:3px 6px;border-bottom:1px solid #5E2750;text-align:left}"
        "th{color:#aea79f;font-weight:600}"
        ".kv{display:grid;grid-template-columns:140px 1fr;gap:4px 12px;"
        "font-family:monospace;font-size:13px}"
        ".kv b{color:#aea79f;font-weight:normal}"
        ".banner{background:#5E2750;color:#fff;padding:8px 12px;"
        "border-radius:4px;font-size:12px;margin:8px 0}"
        ".pill{display:inline-block;background:#E95420;color:#fff;"
        "border-radius:12px;padding:1px 8px;font-size:11px;margin-left:6px}"
        ".pill.off{background:#5E2750;color:#aea79f}"
        ".small{font-size:11px;color:#aea79f}"
        "code{background:#1F0014;padding:1px 4px;border-radius:3px}"
        "</style>"
        "<header><h1>SmolOS Pi-hole<span class=ver>v%s — setup</span></h1>"
        "<div class=small>http://%s/ &middot; status: %s &middot; "
        "tls: <span class=\"pill off\">off</span></div></header>"
        "<main>",
        SMOLOS_VERSION_STR, SMOLOS_VERSION_STR, ipbuf, net_status_str());

    // Status section
    p += ksnprintf(out + p, cap - p,
        "<section><h2>Status</h2>"
        "<div class=kv>"
        "<b>Version</b><span>%s</span>"
        "<b>IP</b><span>%s</span>"
        "<b>Gateway</b><span>%s</span>"
        "<b>Upstream DNS</b><span>%s</span>"
        "<b>Uptime</b><span>%lus</span>"
        "<b>Queries</b><span>%lu</span>"
        "<b>Blocked</b><span>%lu</span>"
        "<b>Forwarded</b><span>%lu</span>"
        "<b>Failed</b><span>%lu</span>"
        "<b>Cache</b><span>%u/%u (hits %lu, miss %lu)</span>"
        "<b>Compiled blocklist</b><span>%u</span>"
        "<b>Runtime blocklist</b><span>%u</span>"
        "<b>Policy groups</b><span>%d</span>"
        "<b>DHCP server</b><span>%s &mdash; %d active leases</span>"
        "<b>ARP throttled / emitted</b><span>%u / %u</span>"
        "</div></section>",
        SMOLOS_VERSION_STR, ipbuf, gwbuf, dnsbuf,
        (unsigned long)pihole_uptime_sec(),
        (unsigned long)pihole_queries_total(),
        (unsigned long)pihole_queries_blocked(),
        (unsigned long)pihole_queries_forwarded(),
        (unsigned long)pihole_queries_failed(),
        (unsigned)pihole2_cache_size(),
        (unsigned)pihole2_cache_capacity(),
        (unsigned long)pihole2_cache_hits(),
        (unsigned long)pihole2_cache_misses(),
        (unsigned)pihole_blocklist_size(),
        (unsigned)pihole2_blocklist_runtime_size(),
        pihole2_policy_count(),
        pihole2_dhcpd_enabled() ? "on" : "off",
        pihole2_dhcpd_lease_count(),
        (unsigned)pihole2_arp_throttled(),
        (unsigned)pihole2_arp_emitted());

    // Blocklist section
    p += ksnprintf(out + p, cap - p,
        "<section><h2>Runtime blocklist <span class=pill>%u</span></h2>"
        "<form method=POST action=\"/blocklist/add\">"
        "<div class=row>"
        "<input type=text name=domain placeholder=\"trackers.example.com\" required>"
        "<button type=submit>Add suffix</button>"
        "</div></form>",
        (unsigned)pihole2_blocklist_runtime_size());
    // (We don't expose a "list current" form here — we render the
    // entries as table rows below for clarity. They go into the
    // /api/blocklist endpoint for tooling.)
    p += ksnprintf(out + p, cap - p,
        "<form method=POST action=\"/blocklist/remove\">"
        "<div class=row>"
        "<input type=text name=domain placeholder=\"suffix to remove\">"
        "<button type=submit class=ghost>Remove</button>"
        "</div></form>"
        "<div class=small>Suffixes match label-aligned, case-insensitive. "
        "Compiled-in list (%u) is read-only.</div></section>",
        (unsigned)pihole_blocklist_size());

    // Policy section
    p += ksnprintf(out + p, cap - p,
        "<section><h2>Client policy groups <span class=pill>%d</span></h2>"
        "<form method=POST action=\"/policy/add\">"
        "<div class=row>"
        "<input type=text name=name placeholder=\"name\" required>"
        "<input type=text name=cidr placeholder=\"192.168.1.0/24\" required>"
        "</div>"
        "<div class=row>"
        "<label class=small><input type=checkbox name=bypass> bypass blocklist</label>"
        "<label class=small><input type=checkbox name=enabled checked> enabled</label>"
        "<button type=submit>Add group</button>"
        "</div></form>",
        pihole2_policy_count());
    int gc = pihole2_policy_count();
    if (gc > 0) {
        p += ksnprintf(out + p, cap - p,
            "<table><tr><th>name</th><th>cidr</th><th>bypass</th>"
            "<th>enabled</th><th></th></tr>");
        for (int i = 0; i < gc && p < cap - 400; i++) {
            pihole2_policy_group_t g;
            if (!pihole2_policy_at(i, &g)) break;
            char esc[32]; html_esc(esc, sizeof(esc), g.name);
            int bits = 0;
            uint32_t m = g.client_mask;
            for (int b = 0; b < 32; b++) if (m & (1u << b)) bits++;
            p += ksnprintf(out + p, cap - p,
                "<tr><td>%s</td><td>%u.%u.%u.%u/%d</td>"
                "<td>%s</td><td>%s</td>"
                "<td><form method=POST action=\"/policy/remove\" "
                "style=\"display:inline\">"
                "<input type=hidden name=name value=\"%s\">"
                "<button class=ghost type=submit>Remove</button>"
                "</form></td></tr>",
                esc,
                (unsigned)((g.client_ip >> 24) & 0xFF),
                (unsigned)((g.client_ip >> 16) & 0xFF),
                (unsigned)((g.client_ip >>  8) & 0xFF),
                (unsigned)( g.client_ip        & 0xFF),
                bits,
                g.bypass_blocklist ? "yes" : "no",
                g.enabled ? "yes" : "no",
                esc);
        }
        p += ksnprintf(out + p, cap - p, "</table>");
    }
    p += ksnprintf(out + p, cap - p, "</section>");

    // DHCP server section
    p += ksnprintf(out + p, cap - p,
        "<section><h2>DHCP server "
        "<span class=\"pill%s\">%s</span></h2>"
        "<form method=POST action=\"/dhcpd/save\">"
        "<div class=row><input type=text name=pool_lo placeholder=\"pool low (192.168.1.100)\" required>"
        "<input type=text name=pool_hi placeholder=\"pool high (192.168.1.200)\" required></div>"
        "<div class=row><input type=text name=subnet placeholder=\"subnet (255.255.255.0)\" required>"
        "<input type=text name=gateway placeholder=\"gateway (192.168.1.1)\" required></div>"
        "<div class=row><input type=number name=lease placeholder=\"lease seconds (86400)\" min=60 max=2592000>"
        "<button type=submit>Save config</button></div></form>"
        "<form method=POST action=\"/dhcpd/toggle\">"
        "<div class=row><button type=submit>%s DHCP server</button>"
        "<span class=small>active leases: %d</span></div></form>",
        pihole2_dhcpd_enabled() ? "" : " off",
        pihole2_dhcpd_enabled() ? "ON" : "OFF",
        pihole2_dhcpd_enabled() ? "Disable" : "Enable",
        pihole2_dhcpd_lease_count());
    if (pihole2_dhcpd_lease_count() > 0) {
        p += ksnprintf(out + p, cap - p,
            "<table><tr><th>ip</th><th>mac</th><th>hostname</th>"
            "<th>age</th></tr>");
        int lc = pihole2_dhcpd_lease_count();
        for (int i = 0; i < lc && p < cap - 200; i++) {
            pihole2_dhcpd_lease_t l;
            if (!pihole2_dhcpd_lease_at(i, &l)) break;
            char macs[24];
            net_mac_str(l.mac, macs, sizeof(macs));
            char hn[32]; html_esc(hn, sizeof(hn), l.hostname);
            uint64_t age = (pit_ticks() - l.bound_tick) / 100;
            p += ksnprintf(out + p, cap - p,
                "<tr><td>%u.%u.%u.%u</td><td>%s</td><td>%s</td>"
                "<td>%lus</td></tr>",
                (unsigned)((l.ip >> 24) & 0xFF),
                (unsigned)((l.ip >> 16) & 0xFF),
                (unsigned)((l.ip >>  8) & 0xFF),
                (unsigned)( l.ip        & 0xFF),
                macs, hn, (unsigned long)age);
        }
        p += ksnprintf(out + p, cap - p, "</table>");
    }
    p += ksnprintf(out + p, cap - p, "</section>");

    // Admin password
    p += ksnprintf(out + p, cap - p,
        "<section><h2>Admin password</h2>"
        "<div class=banner>HTTP Basic auth, user <code>admin</code>. "
        "TLS is not implemented &mdash; do <b>not</b> expose this UI on "
        "an untrusted network.</div>"
        "<form method=POST action=\"/admin/password\">"
        "<div class=row><input type=password name=new placeholder=\"new password\" required>"
        "<button type=submit>Change password</button></div></form>"
        "<div class=small>Persisted to SmolFS file <code>pihole2-admin.pw</code>.</div>"
        "</section>");

    // Recent queries
    p += ksnprintf(out + p, cap - p,
        "<section><h2>Recent queries</h2>"
        "<table><tr><th>t</th><th>client</th><th>type</th>"
        "<th>flag</th><th>name</th></tr>");
    int qn = pihole2_querydb_count();
    int show = qn > 16 ? 16 : qn;
    for (int i = 0; i < show && p < cap - 220; i++) {
        pihole2_querydb_entry_t e;
        if (!pihole2_querydb_at(qn - 1 - i, &e)) break;
        char esc[100]; html_esc(esc, sizeof(esc), e.name);
        p += ksnprintf(out + p, cap - p,
            "<tr><td>%lu</td><td>%u.%u.%u.%u</td><td>%u</td>"
            "<td>%s</td><td>%s</td></tr>",
            (unsigned long)e.when_unix,
            (unsigned)((e.client_ip >> 24) & 0xFF),
            (unsigned)((e.client_ip >> 16) & 0xFF),
            (unsigned)((e.client_ip >>  8) & 0xFF),
            (unsigned)( e.client_ip        & 0xFF),
            (unsigned)e.qtype,
            e.blocked ? "BLOCK" : (e.reason[0] ? e.reason : "fwd"),
            esc);
    }
    p += ksnprintf(out + p, cap - p, "</table></section>");

    // Audit log
    p += ksnprintf(out + p, cap - p,
        "<section><h2>Audit log (last 16)</h2>"
        "<table><tr><th>line</th></tr>");
    int an = pihole2_audit_recent_count();
    int astart = an > 16 ? an - 16 : 0;
    for (int i = an - 1; i >= astart && p < cap - 200; i--) {
        char line[200]; char esc[200];
        if (!pihole2_audit_recent_at(i, line, sizeof(line))) break;
        html_esc(esc, sizeof(esc), line);
        p += ksnprintf(out + p, cap - p, "<tr><td>%s</td></tr>", esc);
    }
    p += ksnprintf(out + p, cap - p, "</table></section>");

    p += ksnprintf(out + p, cap - p,
        "</main></html>");
    return p;
}

// ---- POST handlers ----

static int parse_cidr(const char *s, uint32_t *ip_out, uint32_t *mask_out) {
    char ipstr[24]; int ip = 0;
    while (s[ip] && s[ip] != '/' && ip < (int)sizeof(ipstr) - 1) {
        ipstr[ip] = s[ip]; ip++;
    }
    ipstr[ip] = 0;
    int bits = 32;
    if (s[ip] == '/') {
        bits = 0;
        const char *p = s + ip + 1;
        while (*p >= '0' && *p <= '9' && bits <= 32) { bits = bits * 10 + (*p - '0'); p++; }
        if (bits < 0 || bits > 32 || *p) return 0;
    }
    if (!net_parse_ip(ipstr, ip_out)) return 0;
    *mask_out = (bits == 0) ? 0 : (uint32_t)(0xFFFFFFFFu << (32 - bits));
    return 1;
}

static int dispatch_request(pihole2_tcp_conn_t *c, char *req, int rlen) {
    g_total_requests++;
    char method[8];
    int mp = 0;
    while (mp < (int)sizeof(method) - 1 && rlen > 0 && req[mp] != ' ') {
        method[mp] = req[mp]; mp++;
    }
    method[mp] = 0;
    int p = mp + 1;
    char path[160];
    int pp = 0;
    while (p < rlen && req[p] != ' ' && pp < (int)sizeof(path) - 1) {
        path[pp++] = req[p++];
    }
    path[pp] = 0;

    const char *auth = find_str(req, rlen, "\r\nAuthorization:");
    int authed = 0;
    if (auth) {
        auth += 16;
        authed = authenticate(auth);
    }

    char *body_sep = (char *)find_str(req, rlen, "\r\n\r\n");
    char *body = body_sep ? body_sep + 4 : 0;
    int body_len = body ? (int)(req + rlen - body) : 0;
    int head_len = body ? (int)(body - req) : rlen;
    if (!host_allowed(req, head_len)) return respond(c, 403, "text/plain", "host name not allowed", 21);
    if (ct_eq(method, "POST") && !same_origin(req, head_len)) return respond(c, 403, "text/plain", "cross-site request refused", 26);

    // Routes ----

    if (ct_eq(method, "GET") && (ct_eq(path, "/") || ct_eq(path, "/index.html"))) {
        int n = render_index(g_page, sizeof(g_page));
        return respond(c, 200, "text/html; charset=utf-8", g_page, n);
    }

    if (ct_eq(method, "GET") && ct_eq(path, "/api/stats")) {
        int n = ksnprintf(g_page, sizeof(g_page),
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
        return respond(c, 200, "application/json", g_page, n);
    }

    // ---- mutating endpoints (require auth) ----
    int is_post = ct_eq(method, "POST");

    if (is_post && ct_eq(path, "/blocklist/add")) {
        if (!authed) return respond_401(c);
        char dom[64];
        if (!form_get(body, body_len, "domain", dom, sizeof(dom)) || !dom[0])
            return respond(c, 400, "text/plain", "missing domain", 14);
        int rc = pihole2_blocklist_runtime_add(dom);
        pihole2_audit_log("admin", rc == 0 ? "blocklist_add" : "blocklist_add_fail", dom);
        return respond_redirect(c, "/");
    }

    if (is_post && ct_eq(path, "/blocklist/remove")) {
        if (!authed) return respond_401(c);
        char dom[64];
        if (!form_get(body, body_len, "domain", dom, sizeof(dom)) || !dom[0])
            return respond(c, 400, "text/plain", "missing domain", 14);
        int rc = pihole2_blocklist_runtime_remove(dom);
        pihole2_audit_log("admin", rc == 0 ? "blocklist_rm" : "blocklist_rm_fail", dom);
        return respond_redirect(c, "/");
    }

    if (is_post && ct_eq(path, "/policy/add")) {
        if (!authed) return respond_401(c);
        char name[24], cidr[32], bypass[8], enabled[8];
        form_get(body, body_len, "name",    name,    sizeof(name));
        form_get(body, body_len, "cidr",    cidr,    sizeof(cidr));
        form_get(body, body_len, "bypass",  bypass,  sizeof(bypass));
        form_get(body, body_len, "enabled", enabled, sizeof(enabled));
        if (!name[0] || !cidr[0])
            return respond(c, 400, "text/plain", "missing fields", 14);
        pihole2_policy_group_t g;
        for (size_t i = 0; i < sizeof(g.name); i++) g.name[i] = 0;
        for (int i = 0; name[i] && i < (int)sizeof(g.name) - 1; i++)
            g.name[i] = name[i];
        if (!parse_cidr(cidr, &g.client_ip, &g.client_mask))
            return respond(c, 400, "text/plain", "bad cidr", 8);
        g.bypass_blocklist = bypass[0] ? 1 : 0;
        g.enabled          = enabled[0] ? 1 : 0;
        g.reserved         = 0;
        pihole2_policy_add(&g);
        return respond_redirect(c, "/");
    }

    if (is_post && ct_eq(path, "/policy/remove")) {
        if (!authed) return respond_401(c);
        char name[24];
        if (!form_get(body, body_len, "name", name, sizeof(name)) || !name[0])
            return respond(c, 400, "text/plain", "missing name", 12);
        pihole2_policy_remove(name);
        return respond_redirect(c, "/");
    }

    if (is_post && ct_eq(path, "/dhcpd/save")) {
        if (!authed) return respond_401(c);
        char lo_s[24], hi_s[24], sn_s[24], gw_s[24], lease_s[16];
        form_get(body, body_len, "pool_lo", lo_s, sizeof(lo_s));
        form_get(body, body_len, "pool_hi", hi_s, sizeof(hi_s));
        form_get(body, body_len, "subnet",  sn_s, sizeof(sn_s));
        form_get(body, body_len, "gateway", gw_s, sizeof(gw_s));
        form_get(body, body_len, "lease",   lease_s, sizeof(lease_s));
        pihole2_dhcpd_cfg_t cfg = {0};
        if (!net_parse_ip(lo_s, &cfg.pool_lo) ||
            !net_parse_ip(hi_s, &cfg.pool_hi) ||
            !net_parse_ip(sn_s, &cfg.subnet) ||
            !net_parse_ip(gw_s, &cfg.gateway))
            return respond(c, 400, "text/plain", "bad ip", 6);
        cfg.lease_secs = 86400;
        if (lease_s[0]) {
            uint32_t v = 0;
            for (int i = 0; lease_s[i] >= '0' && lease_s[i] <= '9' && v < 100000000u; i++)
                v = v * 10 + (uint32_t)(lease_s[i] - '0');
            if (v >= 60 && v <= 2592000) cfg.lease_secs = v;
        }
        cfg.dns = net_local_ip();
        if (pihole2_dhcpd_configure(&cfg) < 0)
            return respond(c, 400, "text/plain", "bad pool", 8);
        return respond_redirect(c, "/");
    }

    if (is_post && ct_eq(path, "/dhcpd/toggle")) {
        if (!authed) return respond_401(c);
        pihole2_dhcpd_enable(pihole2_dhcpd_enabled() ? 0 : 1);
        return respond_redirect(c, "/");
    }

    if (is_post && ct_eq(path, "/admin/password")) {
        if (!authed) return respond_401(c);
        char pw[64];
        if (!form_get(body, body_len, "new", pw, sizeof(pw)) || !pw[0])
            return respond(c, 400, "text/plain", "missing password", 16);
        save_admin_password(pw);
        pihole2_audit_log("admin", "password_change", "");
        return respond_redirect(c, "/");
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
    // Wait until we have headers + (for POST) the full Content-Length.
    const char *sep = find_str(r->buf, (int)r->len, "\r\n\r\n");
    if (sep) {
        int hdr_end = (int)(sep - r->buf) + 4;
        const char *cl = find_str(r->buf, hdr_end, "\r\nContent-Length:");
        int need = 0;
        if (cl) {
            cl += 17;
            while (*cl == ' ') cl++;
            while (*cl >= '0' && *cl <= '9' && need < 100000) { need = need * 10 + (*cl - '0'); cl++; }
        }
        if ((int)r->len >= hdr_end + need) {
            dispatch_request(c, r->buf, (int)r->len);
            slot_free(c);
        }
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
            "(setup UI; TLS not implemented)\n",
            (unsigned)((net_local_ip() >> 24) & 0xFF),
            (unsigned)((net_local_ip() >> 16) & 0xFF),
            (unsigned)((net_local_ip() >>  8) & 0xFF),
            (unsigned)( net_local_ip()        & 0xFF));
}

void pihole2_webui_task(void *arg) {
    (void)arg;
    pihole2_webui_init();
    for (;;) {
        // The TCP layer is event-driven via the IP RX hook. This task
        // is only here to defer load_admin_password until after sfs
        // has come up and to expose a heartbeat into task_list.
        task_sleep_ms(2000);
    }
}
