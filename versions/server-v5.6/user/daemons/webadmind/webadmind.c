// SmolOS Server — the web admin (webadmind), v5.5.
//
// The Server edition is set up and managed from a web browser, the way a
// network appliance is: the first visitor of http://<address>:5000 (or
// http://<name>.local:5000) sees the setup wizard and creates the first
// Administrator; after that plain HTTP only sends browsers to HTTPS on
// port 5001, where Administrators sign in to a desktop in the browser
// (Control Panel, File Station, Terminal, Resource Monitor, Log Center...).
//
// This file: the settings (C:\system\webadmin\webadmin.cfg), the two
// listeners, connections (plain and TLS, BearSSL), the HTTP/1.1 parser,
// the embedded UI (ui/, gzipped into ui_assets.c) and the answers'
// headers. api.c has the sign-in, the sessions and everything under
// /webapi/. The program runs as SYSTEM; for a signed-in Administrator it
// acts as that account (plat_become) around every file or setting it
// touches, so the kernel holds the web admin to the same rules as the
// desktop.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <bearssl.h>
#include "wa.h"

#define MAX_CONN        24
#define MAX_PER_IP      16
#define HEAD_TIMEOUT_MS 20000
#define IDLE_TIMEOUT_MS 60000
#define BODY_TIMEOUT_MS 60000
#define SEND_TIMEOUT_MS 60000
#define MAX_REQUESTS    1000
#define CFG_PATH        "/system/webadmin/webadmin.cfg"

enum { S_HEAD, S_BODY, S_RESP };

wa_cfg_t g_cfg;
static conn_t *g_c[MAX_CONN];
static int g_lfd_http = -1, g_lfd_https = -1;
// HTTPS really answers (the setup wizard's last page waits for it)
int wa_https_listening(void) { return g_lfd_https >= 0; }
static int g_port_http, g_port_https;
int g_https_ok;
br_ssl_engine_context *tls_engine(conn_t *c);
int cert_is_stale(void);

void wa_log(const char *fmt, ...) {
    char b[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    plat_log("%s", b);
}

// ---------------------------------------------------------------- settings
static void cfg_defaults(void) {
    memset(&g_cfg, 0, sizeof(g_cfg));
    g_cfg.http_port = 5000; g_cfg.https_port = 5001;
    g_cfg.redirect = 1; g_cfg.timeout_min = 15;
    g_cfg.attempts = 5; g_cfg.pause_min = 5;
}
void cfg_load(void) {
    cfg_defaults();
    char buf[2048];
    long n = plat_read_file(CFG_PATH, buf, sizeof(buf) - 1);
    if (n <= 0) return;
    buf[n] = 0;
    char *save = 0;
    for (char *ln = strtok_r(buf, "\r\n", &save); ln; ln = strtok_r(0, "\r\n", &save)) {
        if (*ln == '#') continue;
        char *eq = strchr(ln, '=');
        if (!eq) continue;
        *eq = 0;
        const char *v = eq + 1;
        long x = strtol(v, 0, 10);
        if (!strcmp(ln, "http_port") && x > 0 && x < 65536) g_cfg.http_port = (int)x;
        else if (!strcmp(ln, "https_port") && x > 0 && x < 65536) g_cfg.https_port = (int)x;
        else if (!strcmp(ln, "redirect")) g_cfg.redirect = x != 0;
        else if (!strcmp(ln, "timeout") && x >= 1 && x <= 1440) g_cfg.timeout_min = (int)x;
        else if (!strcmp(ln, "attempts") && x >= 1 && x <= 100) g_cfg.attempts = (int)x;
        else if (!strcmp(ln, "pause") && x >= 1 && x <= 1440) g_cfg.pause_min = (int)x;
        else if (!strcmp(ln, "hosts")) snprintf(g_cfg.hosts, sizeof(g_cfg.hosts), "%s", v);
    }
    if (g_cfg.http_port == g_cfg.https_port) { g_cfg.http_port = 5000; g_cfg.https_port = 5001; }
}
int cfg_save(void) {
    char buf[1024];
    snprintf(buf, sizeof(buf),
             "# SmolOS Server web admin (Control Panel > Login Portal changes this file)\n"
             "http_port=%d\nhttps_port=%d\n"
             "# 1 = plain HTTP only sends browsers to HTTPS (once the server is set up)\nredirect=%d\n"
             "# minutes without activity before a sign-in ends\ntimeout=%d\n"
             "# failed sign-ins from one address before a pause of `pause` minutes\nattempts=%d\npause=%d\n"
             "# more host names the web admin answers to (comma separated)\nhosts=%s\n",
             g_cfg.http_port, g_cfg.https_port, g_cfg.redirect, g_cfg.timeout_min, g_cfg.attempts, g_cfg.pause_min, g_cfg.hosts);
    plat_mkdir("/system/webadmin");
    return plat_write_file(CFG_PATH, buf, strlen(buf));
}

// ---------------------------------------------------------------- answers
static const char *reason(int s) {
    switch (s) {
    case 200: return "OK"; case 201: return "Created"; case 204: return "No Content";
    case 301: return "Moved Permanently"; case 302: return "Found"; case 304: return "Not Modified";
    case 400: return "Bad Request"; case 401: return "Unauthorized"; case 403: return "Forbidden";
    case 404: return "Not Found"; case 405: return "Method Not Allowed"; case 409: return "Conflict";
    case 411: return "Length Required"; case 413: return "Content Too Large"; case 421: return "Misdirected Request";
    case 429: return "Too Many Requests"; case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error"; case 501: return "Not Implemented"; case 503: return "Service Unavailable";
    case 507: return "Insufficient Storage";
    }
    return "Status";
}

void resp_begin(conn_t *c, int status, const char *ctype, uint64_t len, const char *extra) {
    c->out.n = 0; c->out_off = 0;
    bb_fmt(&c->out, "HTTP/1.1 %d %s\r\nServer: SmolOS\r\n", status, reason(status));
    if (ctype) bb_fmt(&c->out, "Content-Type: %s\r\n", ctype);
    if (len != (uint64_t)-1) bb_fmt(&c->out, "Content-Length: %lu\r\n", (unsigned long)len);   // -1: none (304)
    bb_str(&c->out, "X-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\nReferrer-Policy: no-referrer\r\n"
                    "Cross-Origin-Opener-Policy: same-origin\r\nCross-Origin-Resource-Policy: same-origin\r\n"
                    "Content-Security-Policy: default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; "
                    "img-src 'self' data: blob:; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; "
                    "form-action 'self'; object-src 'none'\r\n");
    if (extra) bb_str(&c->out, extra);
    bb_fmt(&c->out, "Connection: %s\r\n\r\n", c->keep ? "keep-alive" : "close");
    c->state = S_RESP;
}
void resp_json(conn_t *c, int status, bb_t *body) {
    if (body->bad) { bb_free(body); resp_err(c, 500, "out of memory"); return; }
    resp_begin(c, status, "application/json; charset=utf-8", body->n, "Cache-Control: no-store\r\n");
    bb_put(&c->out, body->p, body->n);
    bb_free(body);
}
void resp_ok(conn_t *c) { bb_t b = { 0 }; bb_str(&b, "{\"ok\":true}"); resp_json(c, 200, &b); }
void resp_err(conn_t *c, int status, const char *msg) {
    bb_t b = { 0 };
    bb_str(&b, "{\"error\":");
    bb_json_str(&b, msg);
    bb_str(&b, "}");
    if (b.bad) { bb_free(&b); c->keep = 0; resp_begin(c, 500, "text/plain", 0, 0); return; }
    resp_begin(c, status, "application/json; charset=utf-8", b.n, "Cache-Control: no-store\r\n");
    bb_put(&c->out, b.p, b.n);
    bb_free(&b);
}
static void resp_html(conn_t *c, int status, const char *title, const char *msg) {
    bb_t b = { 0 };
    bb_str(&b, "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width\"><title>");
    bb_str(&b, title);
    bb_str(&b, "</title></head><body style=\"font-family:system-ui,sans-serif;margin:3em;color:#1f2d3d\"><h1 style=\"font-weight:600\">");
    bb_str(&b, title);
    bb_str(&b, "</h1><p>");
    bb_str(&b, msg);                         // callers pass HTML-safe text
    bb_str(&b, "</p><p style=\"color:#8a97a6\">SmolOS Server</p></body></html>\n");
    resp_begin(c, status, "text/html; charset=utf-8", b.n, "Cache-Control: no-store\r\n");
    bb_put(&c->out, b.p, b.n);
    bb_free(&b);
}
void resp_redirect(conn_t *c, const char *location) {
    bb_t h = { 0 };
    bb_str(&h, "Location: ");
    bb_str(&h, location);
    bb_str(&h, "\r\nCache-Control: no-store\r\n");
    resp_begin(c, 302, "text/plain", 0, h.p);
    bb_free(&h);
}

// ---------------------------------------------------------------- host names
// A page from another site that makes its name point at this server (DNS
// rebinding) must not reach the API, least of all the setup wizard:
// only our addresses and names are answered.
static int host_allowed(const char *h) {
    if (!h[0]) return 0;
    // an IPv4 address: four numbers 0-255
    {
        int parts = 0, val = -1, ok = 1;
        for (const char *p = h; ; p++) {
            if (*p >= '0' && *p <= '9') { if (val < 0) val = 0; if (val <= 255) val = val * 10 + (*p - '0'); if (val > 255) ok = 0; }
            else if (*p == '.' || !*p) { if (val < 0) ok = 0; parts++; val = -1; if (!*p) break; }
            else { ok = 0; break; }
        }
        if (ok && parts == 4) return 1;
    }
    if (ieq(h, "localhost")) return 1;
    plat_identity_t id;
    plat_identity(&id);
    if (ieq(h, id.computer)) return 1;
    char local[64];
    size_t k = 0;
    for (const char *p = id.computer; *p && k + 7 < sizeof(local); p++) {
        char ch = *p;
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
        local[k++] = ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) ? ch : '-';
    }
    local[k] = 0;
    char with[80];
    snprintf(with, sizeof(with), "%s.local", local);
    if (ieq(h, with)) return 1;
    size_t hl = strlen(h);
    // "<name>-2.local" etc. after an mDNS name conflict
    if (hl > 6 && ieq(h + hl - 6, ".local") && !strncmp(h, local, k) && h[k] == '-') return 1;
    if (g_cfg.hosts[0]) {
        char list[256];
        snprintf(list, sizeof(list), "%s", g_cfg.hosts);
        char *save = 0;
        for (char *it = strtok_r(list, ", ", &save); it; it = strtok_r(0, ", ", &save)) if (ieq(it, h)) return 1;
    }
    return 0;
}

// ---------------------------------------------------------------- the request head
static void header_value(const char *v, char *out, size_t cap) {
    while (*v == ' ' || *v == '\t') v++;
    size_t n = 0;
    while (v[n] && v[n] != '\r' && v[n] != '\n') n++;
    while (n && (v[n - 1] == ' ' || v[n - 1] == '\t')) n--;
    if (n >= cap) n = cap - 1;
    memcpy(out, v, n);
    out[n] = 0;
}
static int hname(const char *line, const char *name) {
    size_t l = strlen(name);
    for (size_t i = 0; i < l; i++) {
        char a = line[i], b = name[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (a != b) return 0;
    }
    return line[l] == ':';
}
// Cookie: a=1; smolos_sid_<tag>=<64 hex>; ... Every value of our cookie
// is kept (session_find tries each): a page on another port of this host
// can set one with a longer Path, which the browser sends first. The line
// is read where it is (a long Cookie line is not cut to a buffer).
static void take_sids(req_t *r, const char *v) {
    size_t nl = strlen(g_sid_name);
    if (!nl) return;
    while (*v && *v != '\r' && *v != '\n') {
        while (*v == ' ' || *v == '\t' || *v == ';') v++;
        const char *e = v;
        while (*e && *e != ';' && *e != '\r' && *e != '\n') e++;
        if ((size_t)(e - v) > nl && !strncmp(v, g_sid_name, nl) && v[nl] == '=' && r->nsid < (int)(sizeof(r->sid) / sizeof(r->sid[0]))) {
            const char *s = v + nl + 1;
            size_t n = (size_t)(e - s);
            while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
            if (n && n < sizeof(r->sid[0])) { memcpy(r->sid[r->nsid], s, n); r->sid[r->nsid][n] = 0; r->nsid++; }
        }
        v = e;
    }
}

// 0 = parsed; else the HTTP status to answer with
static int parse_head(conn_t *c) {
    req_t *r = &c->rq;
    memset(r, 0, sizeof(*r));
    char *p = c->head;
    size_t k = 0;
    while (*p && *p != ' ' && k + 1 < sizeof(r->method)) r->method[k++] = *p++;
    r->method[k] = 0;
    if (*p != ' ') return 400;
    p++;
    char target[1600];
    k = 0;
    while (*p && *p != ' ' && *p != '\r' && *p != '\n') { if (k + 1 >= sizeof(target)) return 400; target[k++] = *p++; }
    target[k] = 0;
    if (*p != ' ') return 400;
    p++;
    int v11 = !strncmp(p, "HTTP/1.1", 8), v10 = !strncmp(p, "HTTP/1.0", 8);
    if (!v11 && !v10) return 400;
    r->keep = v11;
    const char *t = target;
    if (!strncmp(t, "http://", 7) || !strncmp(t, "https://", 8)) { t = strchr(t + (t[4] == 's' ? 8 : 7), '/'); if (!t) t = "/"; }
    if (t[0] != '/') return 400;
    const char *q = strchr(t, '?');
    size_t pl = q ? (size_t)(q - t) : strlen(t);
    const char *hash = memchr(t, '#', pl);
    if (hash) pl = (size_t)(hash - t);
    if (url_decode(t, pl, r->path, sizeof(r->path), 0) < 0) return 400;
    for (const char *s = r->path; *s; s++) if ((unsigned char)*s < 0x20) return 400;
    if (q) {
        const char *qe = strchr(q + 1, '#');
        size_t ql = qe ? (size_t)(qe - q - 1) : strlen(q + 1);
        if (ql >= sizeof(r->query)) return 400;
        memcpy(r->query, q + 1, ql);
        r->query[ql] = 0;
    }
    // headers
    int hosts = 0;
    for (char *line = strchr(c->head, '\n'); line && line[1]; line = strchr(line + 1, '\n')) {
        char *l = line + 1;
        if (*l == '\r' || *l == '\n') break;
        char v[512];
        if (hname(l, "host")) {
            hosts++;
            header_value(l + 5, v, sizeof(v));
            char *colon = strrchr(v, ':');
            if (colon) { r->host_port = atoi(colon + 1); *colon = 0; }
            if (strlen(v) >= sizeof(r->host)) return 400;
            snprintf(r->host, sizeof(r->host), "%s", v);
        } else if (hname(l, "cookie")) {
            take_sids(r, l + 7);
        } else if (hname(l, "x-csrf-token")) header_value(l + 13, r->csrf, sizeof(r->csrf));
        else if (hname(l, "origin")) header_value(l + 7, r->origin, sizeof(r->origin));
        else if (hname(l, "content-type")) header_value(l + 13, r->ctype, sizeof(r->ctype));
        else if (hname(l, "if-none-match")) header_value(l + 14, r->inm, sizeof(r->inm));
        else if (hname(l, "content-length")) {
            header_value(l + 15, v, sizeof(v));
            if (r->has_clen) return 400;                           // two lengths: request smuggling
            uint64_t x;
            if (parse_u64(v, &x) < 0) return 400;
            r->clen = x; r->has_clen = 1;
        } else if (hname(l, "transfer-encoding")) {
            header_value(l + 18, v, sizeof(v));
            if (!ieq(v, "identity")) r->chunked = 1;
        } else if (hname(l, "accept-encoding")) {
            header_value(l + 16, v, sizeof(v));
            if (strstr(v, "gzip")) r->gzip_ok = 1;
        } else if (hname(l, "connection")) {
            header_value(l + 11, v, sizeof(v));
            if (strstr(v, "close") || strstr(v, "Close")) r->keep = 0;
            else if (v10 && (strstr(v, "keep-alive") || strstr(v, "Keep-Alive"))) r->keep = 1;
        }
    }
    if (hosts != 1 && v11) return 400;
    if (r->chunked) return 411;
    return 0;
}

// ---------------------------------------------------------------- the embedded UI
static void serve_asset(conn_t *c, const wa_asset_t *a, int head) {
    char extra[256];
    if (c->rq.inm[0] && !strcmp(c->rq.inm, a->etag)) {
        snprintf(extra, sizeof(extra), "ETag: %s\r\nCache-Control: no-cache\r\n", a->etag);
        resp_begin(c, 304, 0, (uint64_t)-1, extra);
        return;
    }
    snprintf(extra, sizeof(extra), "ETag: %s\r\nCache-Control: no-cache\r\nContent-Encoding: gzip\r\nVary: Accept-Encoding\r\n", a->etag);
    resp_begin(c, 200, a->type, a->gz_len, extra);
    if (!head) { c->asset = a->gz; c->asset_left = a->gz_len; }
}

static int route_static(conn_t *c) {
    const char *p = c->rq.path;
    if (!strcmp(p, "/") || !strcmp(p, "/index.html") || !strncmp(p, "/app/", 5)) p = "/index.html";
    for (int i = 0; i < wa_asset_count; i++) {
        if (!strcmp(wa_assets[i].path, p)) { serve_asset(c, &wa_assets[i], !strcmp(c->rq.method, "HEAD")); return 1; }
    }
    return 0;
}

// A complete request (and its body, if it was kept in memory).
static void dispatch(conn_t *c) {
    req_t *r = &c->rq;
    if (!host_allowed(r->host)) {
        c->keep = 0;
        resp_html(c, 421, "Wrong address", "This server answers only to its own address and names. Open it by its IP address (see its screen) or as &lt;name&gt;.local.");
        return;
    }
    int is_api = !strncmp(r->path, "/webapi/", 8);
    // once set up, plain HTTP only points to HTTPS
    if (!c->tls && api_setup_done() && g_cfg.redirect && g_https_ok) {
        // (the public state stays reachable: the wizard's last page waits on it for HTTPS)
        if (is_api && !strcmp(r->path, "/webapi/state")) { api_route(c); return; }
        if (is_api) { resp_err(c, 403, "Use the secure address (HTTPS)."); return; }
        char loc[400];
        snprintf(loc, sizeof(loc), "https://%s:%d/", r->host, g_cfg.https_port);
        resp_redirect(c, loc);
        return;
    }
    if (is_api) { api_route(c); return; }
    if (strcmp(r->method, "GET") && strcmp(r->method, "HEAD")) { c->keep = 0; resp_err(c, 405, "method not allowed"); return; }
    if (route_static(c)) return;
    resp_html(c, 404, "Not found", "There is nothing at this address.");
}

// ---------------------------------------------------------------- connections
static int g_nconn;
static void req_reset(conn_t *c) {
    c->state = S_HEAD;
    c->linger = 0;
    c->head_n = 0;
    c->head[0] = 0;
    c->body_left = 0;
    c->body_mode = BM_NONE;
    bb_free(&c->body);
    c->body_max = 0;
    c->body_fd = -1;
    c->body_err = 0;
    c->body_update = 0;
    c->sess = 0;
    bb_free(&c->out);
    c->out_off = 0;
    c->asset = 0; c->asset_left = 0;
    if (c->file >= 0) { plat_fclose(c->file); c->file = -1; }
    c->file_off = c->file_left = 0;
}

static void conn_free(conn_t *c) {
    if (c->body_mode == BM_FILE && c->body_fd >= 0) {
        // an upload that did not finish: throw the partial file away
        plat_fclose(c->body_fd);
        uint32_t old = plat_become(c->body_uid);
        plat_unlink(c->body_path);
        plat_become(old);
        c->body_fd = -1;
    }
    if (c->fd >= 0) plat_close(c->fd);
    if (c->file >= 0) plat_fclose(c->file);
    bb_free(&c->out);
    bb_free(&c->body);
    tls_conn_free(c);
    for (int i = 0; i < MAX_CONN; i++) if (g_c[i] == c) g_c[i] = 0;
    memset(c, 0, sizeof(*c));
    free(c);
    g_nconn--;
}

// The body of the request, as it arrives.
static void body_take(conn_t *c, const uint8_t *d, size_t n) {
    if (c->body_mode == BM_MEM) {
        if (c->body.n + n > c->body_max) c->body_err = 413;
        else bb_put(&c->body, d, n);
    } else if (c->body_mode == BM_FILE && !c->body_err) {
        uint32_t old = plat_become(c->body_uid);
        long w = plat_pwrite(c->body_fd, d, n, c->body_off);
        plat_become(old);
        if (w != (long)n) c->body_err = w == -PLAT_ENOSPC || w >= 0 ? 507 : 500;
        else c->body_off += n;
    }
}

// HTTP input: how much of d we took (0 = nothing now)
static size_t http_feed(conn_t *c, const uint8_t *d, size_t n) {
    if (c->state == S_HEAD) {
        size_t room = HEAD_CAP - c->head_n, take = n < room ? n : room;
        size_t before = c->head_n;
        memcpy(c->head + c->head_n, d, take);
        c->head_n += take;
        c->head[c->head_n] = 0;
        // the end of the head: CRLF CRLF (or LF LF)
        size_t from = before > 3 ? before - 3 : 0, end = 0;
        for (size_t i = from; i < c->head_n; i++) {
            if (c->head[i] == '\n' && i + 1 < c->head_n && c->head[i + 1] == '\n') { end = i + 2; break; }
            if (c->head[i] == '\n' && i + 2 < c->head_n && c->head[i + 1] == '\r' && c->head[i + 2] == '\n') { end = i + 3; break; }
        }
        if (!end) {
            if (c->head_n >= HEAD_CAP) { c->keep = 0; c->linger = 1; resp_err(c, 431, "request head too large"); }
            return take;
        }
        size_t used = end - before;
        c->head[end] = 0;
        c->head_n = end;
        c->last = plat_ms();
        c->requests++;
        int st = parse_head(c);
        c->keep = c->rq.keep && c->requests < MAX_REQUESTS;
        if (st) { c->keep = 0; c->linger = 1; resp_err(c, st, st == 411 ? "send a Content-Length" : "bad request"); return used; }
        if (c->rq.has_clen && c->rq.clen > 0) {
            c->body_left = c->rq.clen;
            c->body_fd = -1;
            if (!host_allowed(c->rq.host)) { c->body_mode = BM_DISCARD; c->state = S_BODY; return used; }
            if (api_body_plan(c) < 0) {                  // answered already (e.g. 401): throw the body away
                if (c->body_left > 64 * 1024 * 1024) c->keep = 0;   // not worth reading
                if (!c->keep) { c->linger = 1; return used; }
                c->body_mode = BM_DISCARD;
                // the answer waits in c->out until the body is read
                c->state = S_BODY;
                return used;
            }
            c->state = S_BODY;
            return used;
        }
        dispatch(c);
        return used;
    }
    if (c->state == S_BODY) {
        size_t take = n < c->body_left ? n : (size_t)c->body_left;
        body_take(c, d, take);
        c->body_left -= take;
        c->last = plat_ms();
        if (!c->body_left) {
            if (c->out.n) { c->state = S_RESP; return take; }          // the early answer
            if (c->body_mode == BM_DISCARD) dispatch(c);
            else if (c->body_mode == BM_MEM) {
                if (c->body_err) { c->keep = 0; resp_err(c, c->body_err, "request body too large"); }
                else dispatch(c);
            } else if (c->body_mode == BM_FILE) api_body_done(c);
            if (c->state != S_RESP) resp_err(c, 500, "no answer");
        }
        return take;
    }
    return 0;
}

// HTTP output into d: bytes produced (0 = the answer is complete)
static size_t http_fill(conn_t *c, uint8_t *d, size_t cap) {
    if (c->state != S_RESP) return 0;
    if (c->out_off < c->out.n) {
        size_t k = c->out.n - c->out_off;
        if (k > cap) k = cap;
        memcpy(d, c->out.p + c->out_off, k);
        c->out_off += k;
        return k;
    }
    if (c->asset_left) {
        size_t k = c->asset_left < cap ? c->asset_left : cap;
        memcpy(d, c->asset, k);
        c->asset += k; c->asset_left -= k;
        return k;
    }
    if (c->file >= 0 && c->file_left) {
        size_t want = cap < c->file_left ? cap : (size_t)c->file_left;
        long r = plat_pread(c->file, d, want, c->file_off);
        if (r <= 0) { c->file_left = 0; c->keep = 0; return 0; }     // the file shrank: the length is wrong, close
        c->file_off += (uint64_t)r; c->file_left -= (uint64_t)r;
        return (size_t)r;
    }
    return 0;
}

static void after_response(conn_t *c) {
    int after = c->after;
    c->after = AFTER_NONE;
    if (after == AFTER_SHUTDOWN || after == AFTER_RESTART) {
        char out[256], cwd[260] = "/";
        uint32_t old = plat_become(c->body_uid);
        plat_shell(after == AFTER_RESTART ? "restart" : "shutdown", out, sizeof(out), cwd);
        plat_become(old);
    }
}

// the answer went out: next request, or close
static int response_done(conn_t *c) {
    after_response(c);
    if (!c->keep) return -1;
    req_reset(c);
    return 0;
}

// ---- plain connections
static int plain_io(conn_t *c, int readable) {
    if (c->closing) {
        // lingering close: the answer is out; drop what the client still
        // sends so that closing does not reset the connection before it read it
        for (int i = 0; i < 64; i++) {
            long r = plat_recv(c->fd, c->pend, sizeof(c->pend));
            if (r > 0) continue;
            return r == -PLAT_EAGAIN ? 0 : -1;
        }
        return 0;
    }
    for (int guard = 0; guard < 256; guard++) {
        int progress = 0;
        // 1. send what is waiting
        while (c->tx_off < c->tx_n) {
            long w = plat_send(c->fd, c->tx + c->tx_off, c->tx_n - c->tx_off);
            if (w > 0) { c->tx_off += (size_t)w; c->last = plat_ms(); progress = 1; continue; }
            if (w == -PLAT_EAGAIN) return 0;
            return -1;
        }
        c->tx_off = c->tx_n = 0;
        // 2. more of the answer
        if (c->state == S_RESP) {
            size_t k = http_fill(c, c->tx, sizeof(c->tx));
            if (k) { c->tx_n = k; continue; }
            if (c->out_off >= c->out.n && !c->asset_left && !c->file_left) {
                int linger = c->linger;
                if (response_done(c) < 0) {
                    if (!linger) return -1;
                    c->closing = 1;
                    c->last = plat_ms();
                    return 0;
                }
                progress = 1;
            }
        }
        // 3. requests
        while (c->pend_off < c->pend_n) {
            size_t k = http_feed(c, c->pend + c->pend_off, c->pend_n - c->pend_off);
            if (!k) break;
            c->pend_off += k;
            progress = 1;
        }
        if (c->pend_off >= c->pend_n) c->pend_off = c->pend_n = 0;
        if (readable && !c->pend_n && (c->state == S_HEAD || c->state == S_BODY)) {
            long r = plat_recv(c->fd, c->pend, sizeof(c->pend));
            if (r > 0) { c->pend_n = (size_t)r; c->pend_off = 0; c->last = plat_ms(); progress = 1; }
            else if (r == -PLAT_EAGAIN) readable = 0;
            else return -1;                                  // closed or error
        }
        if (!progress && c->state != S_RESP) break;
        if (!progress && c->state == S_RESP && !c->tx_n) break;
    }
    return 0;
}

// ---- TLS connections
static int tls_io(conn_t *c, int readable) {
    br_ssl_engine_context *eng = tls_engine(c);
    for (int guard = 0; guard < 128; guard++) {
        unsigned st = br_ssl_engine_current_state(eng);
        if (st & BR_SSL_CLOSED) return -1;
        if (!c->handshook && (st & (BR_SSL_SENDAPP | BR_SSL_RECVAPP))) c->handshook = 1;
        if (st & BR_SSL_SENDREC) {
            size_t len;
            unsigned char *buf = br_ssl_engine_sendrec_buf(eng, &len);
            long w = plat_send(c->fd, buf, len);
            if (w > 0) { br_ssl_engine_sendrec_ack(eng, (size_t)w); c->last = plat_ms(); continue; }
            if (w == -PLAT_EAGAIN) return 0;
            return -1;
        }
        if ((st & BR_SSL_RECVAPP) && !c->closing) {
            size_t len;
            unsigned char *buf = br_ssl_engine_recvapp_buf(eng, &len);
            size_t k = http_feed(c, buf, len);
            if (k) { br_ssl_engine_recvapp_ack(eng, k); continue; }
        }
        if ((st & BR_SSL_SENDAPP) && c->state == S_RESP && !c->closing) {
            size_t len;
            unsigned char *buf = br_ssl_engine_sendapp_buf(eng, &len);
            size_t k = http_fill(c, buf, len);
            if (k) { br_ssl_engine_sendapp_ack(eng, k); c->last = plat_ms(); continue; }
            if (c->out_off >= c->out.n && !c->asset_left && !c->file_left) {
                br_ssl_engine_flush(eng, 0);
                if (response_done(c) < 0) { br_ssl_engine_close(eng); c->closing = 1; }
                continue;
            }
        }
        if ((st & BR_SSL_RECVREC) && readable) {
            size_t len;
            unsigned char *buf = br_ssl_engine_recvrec_buf(eng, &len);
            long r = plat_recv(c->fd, buf, len);
            if (r > 0) { br_ssl_engine_recvrec_ack(eng, (size_t)r); c->last = plat_ms(); continue; }
            if (r == -PLAT_EAGAIN) { readable = 0; continue; }
            return -1;
        }
        return 0;
    }
    return 0;
}

static int idle_conn(const conn_t *c) { return c && c->state == S_HEAD && c->head_n == 0 && c->requests > 0 && !c->closing; }
static conn_t *oldest_idle(uint32_t ip, int any) {
    conn_t *best = 0;
    for (int i = 0; i < MAX_CONN; i++) {
        conn_t *c = g_c[i];
        if (idle_conn(c) && (any || c->ip == ip) && (!best || c->last < best->last)) best = c;
    }
    return best;
}
static int have_room(void) {
    for (int i = 0; i < MAX_CONN; i++) if (!g_c[i]) return 1;
    return oldest_idle(0, 1) != 0;
}

static void accept_on(int lfd, int tls) {
    for (int spins = 0; spins < 16; spins++) {
        if (!have_room()) return;
        uint32_t ip; uint16_t port;
        int fd = plat_accept(lfd, &ip, &port);
        if (fd < 0) return;
        int slot = -1, same = 0;
        for (int i = 0; i < MAX_CONN; i++) { if (!g_c[i]) { if (slot < 0) slot = i; } else if (g_c[i]->ip == ip) same++; }
        if (same >= MAX_PER_IP) {
            conn_t *o = oldest_idle(ip, 0);
            if (!o) { plat_close(fd); continue; }
            conn_free(o);
            if (slot < 0) for (int i = 0; i < MAX_CONN; i++) if (!g_c[i]) { slot = i; break; }
        }
        if (slot < 0) {
            conn_t *o = oldest_idle(0, 1);
            if (o) { conn_free(o); for (int i = 0; i < MAX_CONN; i++) if (!g_c[i]) { slot = i; break; } }
        }
        if (slot < 0) { plat_close(fd); continue; }
        conn_t *c = (conn_t *)calloc(1, sizeof(conn_t));
        if (!c) { plat_close(fd); return; }
        c->fd = fd; c->tls = tls; c->ip = ip; c->file = -1; c->body_fd = -1;
        c->start = c->last = plat_ms();
        if (tls && tls_conn_new(c) < 0) { plat_close(fd); free(c); continue; }
        g_c[slot] = c;
        g_nconn++;
    }
}

void wa_close_tls_all(void) {
    for (int i = 0; i < MAX_CONN; i++) if (g_c[i] && g_c[i]->tls) conn_free(g_c[i]);
}

static void listeners(uint64_t now) {
    static uint64_t next_try;
    if (g_port_http != g_cfg.http_port && g_lfd_http >= 0) { plat_close(g_lfd_http); g_lfd_http = -1; }
    if (g_port_https != g_cfg.https_port && g_lfd_https >= 0) { plat_close(g_lfd_https); g_lfd_https = -1; }
    if (now < next_try) return;
    int missing = 0;
    if (g_lfd_http < 0) {
        g_lfd_http = plat_listen((uint16_t)g_cfg.http_port);
        if (g_lfd_http >= 0) { g_port_http = g_cfg.http_port; wa_log("listening on port %d (HTTP)", g_port_http); }
        else missing = 1;
    }
    if (g_lfd_https < 0 && g_https_ok) {
        g_lfd_https = plat_listen((uint16_t)g_cfg.https_port);
        if (g_lfd_https >= 0) { g_port_https = g_cfg.https_port; wa_log("listening on port %d (HTTPS)", g_port_https); }
        else missing = 1;
    }
    next_try = missing ? now + 5000 : 0;
}

static void update_status(void) {
    static char last[120];
    char s[120], ips[20];
    plat_identity_t id;
    plat_identity(&id);
    ip_str(id.ip, ips, sizeof(ips));
    if (!id.ip) snprintf(s, sizeof(s), "waiting for a network address");
    else if (!api_setup_done()) snprintf(s, sizeof(s), "http://%s:%d  (waiting for setup)", ips, g_cfg.http_port);
    else if (g_https_ok) snprintf(s, sizeof(s), "https://%s:%d  %d connection%s", ips, g_cfg.https_port, g_nconn, g_nconn == 1 ? "" : "s");
    else snprintf(s, sizeof(s), "http://%s:%d  (no HTTPS certificate)", ips, g_cfg.http_port);
    if (strcmp(s, last)) { plat_status(s); snprintf(last, sizeof(last), "%s", s); }
}

int main(void) {
    plat_daemon("webadmin");
    plat_mkdir("/system");
    plat_mkdir("/system/webadmin");
    cfg_load();
    api_init();
    plat_identity_t id;
    plat_identity(&id);
    // HTTPS needs a key: wait for the random pool (and the address, which goes into the certificate)
    for (int i = 0; i < 50 && (!id.entropy_ready || !id.ip); i++) {
        plat_status("starting: waiting for the network and the random pool");
        plat_sleep_ms(200);
        plat_identity(&id);
    }
    // the sign-in cookie's name is new at each start (sign-ins end at a
    // restart anyway): two servers reached through one address (port
    // forwards on 127.0.0.1) then keep their own, as cookies do not keep
    // ports apart
    snprintf(g_sid_name, sizeof(g_sid_name), "smolos_sid_");
    rand_hex(g_sid_name + 11, 4);
    g_https_ok = cert_init() == 0;
    if (g_https_ok) wa_log("HTTPS certificate SHA-256 %s", g_cert_fp);
    uint64_t next_tick = 0, next_cert = plat_ms() + (g_https_ok ? 30000 : 3000);
    for (;;) {
        uint64_t now = plat_ms();
        listeners(now);
        if (now >= next_tick) { api_tick(now); update_status(); next_tick = now + 1000; }
        if (now >= next_cert) {
            next_cert = now + (g_https_ok ? 30000 : 3000);        // no certificate yet (the random pool): try often
            if (!g_https_ok || cert_is_stale()) {
                // a new address or name: a new certificate (TLS engines point into the old one: close them first)
                wa_close_tls_all();
                if (g_lfd_https >= 0 && !g_https_ok) { plat_close(g_lfd_https); g_lfd_https = -1; }
                g_https_ok = cert_init() == 0;
                if (g_https_ok) wa_log("HTTPS certificate SHA-256 %s", g_cert_fp);
            }
        }
        plat_poll_t pf[MAX_CONN + 2];
        conn_t *who[MAX_CONN + 2];
        int np = 0, room = have_room();
        if (g_lfd_http >= 0 && room) { pf[np].fd = g_lfd_http; pf[np].events = PLAT_IN; pf[np].revents = 0; who[np++] = 0; }
        if (g_lfd_https >= 0 && room) { pf[np].fd = g_lfd_https; pf[np].events = PLAT_IN; pf[np].revents = 0; who[np++] = (conn_t *)1; }
        for (int i = 0; i < MAX_CONN; i++) {
            conn_t *c = g_c[i];
            if (!c) continue;
            int ev = 0;
            if (c->tls) {
                unsigned st = br_ssl_engine_current_state(tls_engine(c));
                if (st & BR_SSL_RECVREC) ev |= PLAT_IN;
                if (st & BR_SSL_SENDREC) ev |= PLAT_OUT;
            } else if (c->closing) ev |= PLAT_IN;
            else {
                if ((c->state == S_HEAD || c->state == S_BODY) && !c->pend_n) ev |= PLAT_IN;
                if (c->state == S_RESP || c->tx_n) ev |= PLAT_OUT;
            }
            pf[np].fd = c->fd; pf[np].events = ev; pf[np].revents = 0; who[np++] = c;
        }
        plat_poll(pf, np, 200);
        now = plat_ms();
        int acc_http = 0, acc_https = 0;
        for (int k = 0; k < np; k++) {
            if (who[k] == 0) { if (pf[k].revents & PLAT_IN) acc_http = 1; continue; }
            if (who[k] == (conn_t *)1) { if (pf[k].revents & PLAT_IN) acc_https = 1; continue; }
            conn_t *c = who[k];
            int rd = (pf[k].revents & (PLAT_IN | PLAT_HUP)) != 0;
            int r = c->tls ? tls_io(c, rd) : plain_io(c, rd);
            if (r < 0) conn_free(c);
        }
        // accept after the loop: making room may close a connection who[] still lists
        if (acc_http) accept_on(g_lfd_http, 0);
        if (acc_https) accept_on(g_lfd_https, 1);
        for (int i = 0; i < MAX_CONN; i++) {
            conn_t *c = g_c[i];
            if (!c) continue;
            uint64_t idle = now > c->last ? now - c->last : 0;
            int limit = c->closing ? 3000
                      : c->state == S_RESP ? SEND_TIMEOUT_MS
                      : c->state == S_BODY ? BODY_TIMEOUT_MS
                      : (c->head_n || !c->requests) ? HEAD_TIMEOUT_MS : IDLE_TIMEOUT_MS;
            if (idle > (uint64_t)limit) conn_free(c);
        }
    }
}
