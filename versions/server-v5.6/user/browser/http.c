// SmolOS Web Browser — loading: http://, https://, file:// and data:.
//
// HTTP/1.1 client: GET and POST, Content-Length / chunked / until-close
// bodies, redirects (at most 10), cookies, one kept-alive connection per
// the last server (pictures of a page reuse it), gzip / deflate bodies,
// downloads streamed to the Downloads folder. Every read and write has a
// timeout and lets the window repaint and the Stop button work.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include "browser.h"

#define IO_TIMEOUT_MS   30000
#define MAX_HDR_LINE    8192
#define MAX_HDR_TOTAL   (64 * 1024)

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int hexv(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    c = lower(c);
    return (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
}
static int ieq(const char *a, const char *b) {
    while (*a && *b) { if (lower((unsigned char)*a) != lower((unsigned char)*b)) return 0; a++; b++; }
    return *a == *b;
}
static int istarts(const char *s, const char *pre) {
    while (*pre) { if (lower((unsigned char)*s) != lower((unsigned char)*pre)) return 0; s++; pre++; }
    return 1;
}
static const char *istr(const char *hay, const char *needle) {
    size_t n = strlen(needle);
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < n && hay[i] && lower((unsigned char)hay[i]) == lower((unsigned char)needle[i])) i++;
        if (i == n) return hay;
    }
    return 0;
}

// ---------------------------------------------------------------
// Connections
// ---------------------------------------------------------------
typedef struct {
    int fd;
    tls_conn_t *tls;
    char host[HOST_MAX];
    int port, https;
    uint8_t rb[16384];
    size_t rpos, rlen;
    uint64_t idle_since;
    int reused;
    int aborted;                    // the last read failed because of Stop
    int untrusted;                  // TLS with a certificate the user chose to accept
    char tls_desc[320];
} conn_t;

static conn_t *g_idle;                  // kept alive for the next request

static void conn_close(conn_t *c) {
    if (!c) return;
    if (c->tls) tls_close(c->tls, 1);
    else if (c->fd >= 0) bp_close(c->fd);
    free(c);
}
void http_drop_idle(void) { conn_close(g_idle); g_idle = 0; }

// Fill the read buffer: >0 bytes, 0 end of stream, <0 error/abort/timeout.
static int conn_fill(conn_t *c) {
    c->rpos = c->rlen = 0;
    if (c->tls) {
        int r = tls_read(c->tls, c->rb, sizeof(c->rb), IO_TIMEOUT_MS);
        if (r > 0) c->rlen = (size_t)r;
        return r;
    }
    uint64_t deadline = bp_ms() + IO_TIMEOUT_MS;
    for (;;) {
        int r = bp_recv(c->fd, c->rb, sizeof(c->rb));
        if (r > 0) { c->rlen = (size_t)r; return r; }
        if (r == 0) return 0;
        if (r != BP_AGAIN) return -1;
        uint64_t now = bp_ms();
        if (now >= deadline) return BP_TIMEOUT;
        int w = bp_wait(c->fd, 0, (int)(deadline - now));
        if (w == BP_ABORT) return BP_ABORT;
        if (w == 0) return BP_TIMEOUT;
    }
}
static int conn_read(conn_t *c, void *out, size_t n) {
    if (c->rpos >= c->rlen) { int r = conn_fill(c); if (r <= 0) { if (r == BP_ABORT) c->aborted = 1; return r; } }
    size_t k = c->rlen - c->rpos;
    if (k > n) k = n;
    memcpy(out, c->rb + c->rpos, k);
    c->rpos += k;
    return (int)k;
}
static int conn_getc(conn_t *c) {
    if (c->rpos >= c->rlen) {
        int r = conn_fill(c);
        if (r <= 0) { if (r == BP_ABORT) c->aborted = 1; return -1; }
    }
    return c->rb[c->rpos++];
}
// One header line without CR LF. 0 ok, -1 error / too long / closed
// (c->aborted tells a Stop apart).
static int conn_line(conn_t *c, char *out, size_t cap, int *aborted) {
    size_t o = 0;
    for (;;) {
        int ch = conn_getc(c);
        if (ch < 0) { *aborted = c->aborted; return -1; }
        if (ch == '\n') break;
        if (ch == '\r') continue;
        if (o + 1 >= cap) return -1;
        out[o++] = (char)ch;
    }
    out[o] = 0;
    return 0;
}
static int conn_write(conn_t *c, const void *buf, size_t n) {
    if (c->tls) { int r = tls_write(c->tls, buf, n); return r == (int)n ? 0 : r == BP_ABORT ? BP_ABORT : -1; }
    const uint8_t *p = (const uint8_t *)buf;
    size_t done = 0;
    uint64_t deadline = bp_ms() + IO_TIMEOUT_MS;
    while (done < n) {
        int r = bp_send(c->fd, p + done, n - done);
        if (r > 0) { done += (size_t)r; continue; }
        if (r != BP_AGAIN) return -1;
        uint64_t now = bp_ms();
        if (now >= deadline) return -1;
        int w = bp_wait(c->fd, 1, (int)(deadline - now));
        if (w <= 0) return w == BP_ABORT ? BP_ABORT : -1;
    }
    return 0;
}

static conn_t *conn_open(const url_t *u, resp_t *r) {
    int https = !strcmp(u->scheme, "https");
    if (g_idle) {
        conn_t *c = g_idle;
        g_idle = 0;
        if (!strcmp(c->host, u->host) && c->port == u->port && c->https == https && bp_ms() - c->idle_since < 20000) {
            c->reused = 1;
            return c;
        }
        conn_close(c);
    }
    bp_status("Looking up %s...", u->host);
    uint32_t ip;
    if (bp_resolve(u->host, &ip) != 0) {
        snprintf(r->err, sizeof(r->err), "Cannot find the server \"%s\" (the name does not resolve).", u->host);
        r->err_kind = FETCH_ERR_NET;
        return 0;
    }
    bp_status("Connecting to %s...", u->host);
    int fd = bp_connect(ip, u->port, IO_TIMEOUT_MS);
    if (fd < 0) {
        if (fd == BP_ABORT) { snprintf(r->err, sizeof(r->err), "Stopped."); r->err_kind = FETCH_ERR_ABORT; }
        else {
            snprintf(r->err, sizeof(r->err), fd == BP_TIMEOUT ? "The server %s did not answer on port %d." :
                     "The server %s refused the connection on port %d.", u->host, u->port);
            r->err_kind = FETCH_ERR_NET;
        }
        return 0;
    }
    conn_t *c = (conn_t *)calloc(1, sizeof(*c));
    if (!c) { bp_close(fd); snprintf(r->err, sizeof(r->err), "Out of memory."); r->err_kind = FETCH_ERR_NET; return 0; }
    c->fd = fd;
    snprintf(c->host, sizeof(c->host), "%s", u->host);
    c->port = u->port; c->https = https;
    if (https) {
        c->tls = tls_open(fd, u->host);
        if (!c->tls) {
            bp_close(fd);
            free(c);
            if (!strcmp(tls_last.text, "Stopped")) { snprintf(r->err, sizeof(r->err), "Stopped."); r->err_kind = FETCH_ERR_ABORT; }
            else {
                snprintf(r->err, sizeof(r->err), "%s", tls_last.text);
                r->err_kind = tls_last.cert_error == 62 /* BR_ERR_X509_NOT_TRUSTED */ ? FETCH_ERR_CERT : FETCH_ERR_TLS;
            }
            return 0;
        }
        c->untrusted = tls_last.cert_error != 0;
        char fp[100];
        size_t o = 0;
        static const char hx[] = "0123456789ABCDEF";
        for (int i = 0; i < 32 && tls_last.have_ee; i++) { fp[o++] = hx[tls_last.ee_sha256[i] >> 4]; fp[o++] = hx[tls_last.ee_sha256[i] & 15]; if (i < 31) fp[o++] = ':'; }
        fp[o] = 0;
        snprintf(c->tls_desc, sizeof(c->tls_desc), "%s, %s\nCertificate: %s%s\nSHA-256: %s", tls_last.version, tls_last.suite,
                 tls_last.subject[0] ? tls_last.subject : "(no name)", c->untrusted ? " (NOT trusted: accepted by you)" : " (trusted)", fp);
    }
    return c;
}

// ---------------------------------------------------------------
// Response header handling
// ---------------------------------------------------------------
typedef struct {
    int status, minor;
    long long clen;                 // -1 unknown
    int chunked, close, gzip, deflate;
    char location[URL_MAX];
    char ctype[64], charset[24];
    char filename[128];
    int attachment;
    char refresh[URL_MAX];
} hdr_t;

static void parse_ctype(const char *v, char *type, size_t tcap, char *cs, size_t ccap) {
    size_t o = 0;
    while (*v == ' ') v++;
    while (*v && *v != ';' && *v != ' ' && o + 1 < tcap) type[o++] = (char)lower((unsigned char)*v++);
    type[o] = 0;
    const char *c = istr(v, "charset=");
    if (c) {
        c += 8;
        if (*c == '"') c++;
        o = 0;
        while (*c && *c != ';' && *c != '"' && *c != ' ' && o + 1 < ccap) cs[o++] = (char)lower((unsigned char)*c++);
        cs[o] = 0;
    }
}

static void parse_disposition(const char *v, hdr_t *h) {
    if (istarts(v, "attachment")) h->attachment = 1;
    const char *f = istr(v, "filename=");
    if (!f) return;
    f += 9;
    int q = *f == '"';
    if (q) f++;
    size_t o = 0;
    while (*f && (q ? *f != '"' : (*f != ';' && *f != ' ')) && o + 1 < sizeof(h->filename)) {
        char ch = *f++;
        if (ch == '/' || ch == '\\') o = 0;          // keep only the last path element
        else h->filename[o++] = ch;
    }
    h->filename[o] = 0;
}

// "5; url=/next" -> target
static void parse_refresh(const char *v, char *out, size_t cap) {
    const char *u = istr(v, "url=");
    if (!u) return;
    u += 4;
    while (*u == ' ' || *u == '\'' || *u == '"') u++;
    size_t o = 0;
    while (*u && *u != '\'' && *u != '"' && o + 1 < cap) out[o++] = *u++;
    out[o] = 0;
}

static int read_headers(conn_t *c, const url_t *u, hdr_t *h, resp_t *r) {
    char line[MAX_HDR_LINE];
    int aborted = 0;
    for (;;) {
        memset(h, 0, sizeof(*h));
        h->clen = -1;
        if (conn_line(c, line, sizeof(line), &aborted) < 0) {
            snprintf(r->err, sizeof(r->err), aborted ? "Stopped." : "The server closed the connection without an answer.");
            r->err_kind = aborted ? FETCH_ERR_ABORT : FETCH_ERR_HTTP;
            return -1;
        }
        if (strncmp(line, "HTTP/1.", 7) || line[8] != ' ') {
            snprintf(r->err, sizeof(r->err), "The server did not answer with HTTP (\"%.40s\").", line);
            r->err_kind = FETCH_ERR_HTTP;
            return -1;
        }
        h->minor = line[7] - '0';
        h->status = atoi(line + 9);
        if (h->status < 100 || h->status > 999) { snprintf(r->err, sizeof(r->err), "Bad HTTP status line."); r->err_kind = FETCH_ERR_HTTP; return -1; }
        size_t total = 0;
        for (int n = 0;; n++) {
            if (conn_line(c, line, sizeof(line), &aborted) < 0 || n > 200 || (total += strlen(line)) > MAX_HDR_TOTAL) {
                snprintf(r->err, sizeof(r->err), aborted ? "Stopped." : "The reply headers are broken or too long.");
                r->err_kind = aborted ? FETCH_ERR_ABORT : FETCH_ERR_HTTP;
                return -1;
            }
            if (!line[0]) break;
            char *colon = strchr(line, ':');
            if (!colon) continue;
            *colon = 0;
            char *v = colon + 1;
            while (*v == ' ' || *v == '\t') v++;
            size_t vl = strlen(v);
            while (vl && (v[vl - 1] == ' ' || v[vl - 1] == '\t')) v[--vl] = 0;
            if (ieq(line, "content-length")) {
                char *end;
                long long cl = (long long)strtoll(v, &end, 10);
                if (end == v || cl < 0) { snprintf(r->err, sizeof(r->err), "Bad Content-Length."); r->err_kind = FETCH_ERR_HTTP; return -1; }
                if (h->clen >= 0 && h->clen != cl) { snprintf(r->err, sizeof(r->err), "Conflicting Content-Length headers."); r->err_kind = FETCH_ERR_HTTP; return -1; }
                h->clen = cl;
            } else if (ieq(line, "transfer-encoding")) {
                if (istr(v, "chunked")) h->chunked = 1;
            } else if (ieq(line, "connection")) {
                if (istr(v, "close")) h->close = 1;
            } else if (ieq(line, "content-type")) {
                parse_ctype(v, h->ctype, sizeof(h->ctype), h->charset, sizeof(h->charset));
            } else if (ieq(line, "content-encoding")) {
                if (istr(v, "gzip")) h->gzip = 1;
                else if (istr(v, "deflate")) h->deflate = 1;
            } else if (ieq(line, "location")) {
                snprintf(h->location, sizeof(h->location), "%s", v);
            } else if (ieq(line, "set-cookie")) {
                cookies_set(u, v);
            } else if (ieq(line, "content-disposition")) {
                parse_disposition(v, h);
            } else if (ieq(line, "refresh")) {
                parse_refresh(v, h->refresh, sizeof(h->refresh));
            }
        }
        if (h->status >= 100 && h->status < 200) continue;     // 100 Continue etc.
        if (h->minor == 0) h->close = 1;
        if (h->chunked) h->clen = -1;
        return 0;
    }
}

// ---------------------------------------------------------------
// Bodies
// ---------------------------------------------------------------
typedef struct {
    buf_t *mem;                     // memory sink, or
    FILE  *file;                    // file sink
    size_t max;
    uint64_t total;
    uint64_t expect;                // for the progress text (0 unknown)
    uint64_t last_status;
    int too_big;
} sink_t;

static int sink_put(sink_t *s, const uint8_t *p, size_t n) {
    if (s->total + n > s->max) { s->too_big = 1; return -1; }
    s->total += n;
    if (s->mem) { if (buf_put(s->mem, p, n) < 0) { s->too_big = 1; return -1; } }
    else if (s->file && fwrite(p, 1, n, s->file) != n) return -1;
    uint64_t now = bp_ms();
    if (now - s->last_status > 250) {
        s->last_status = now;
        if (s->expect) bp_status("Loading... %llu of %llu KB", (unsigned long long)(s->total >> 10), (unsigned long long)(s->expect >> 10));
        else bp_status("Loading... %llu KB", (unsigned long long)(s->total >> 10));
    }
    return 0;
}

// Returns 0 when the whole body arrived; -1 broken; BP_ABORT; -5 too big.
static int read_body(conn_t *c, const hdr_t *h, sink_t *s, int *can_keep) {
    uint8_t tmp[16384];
    *can_keep = 0;
    if (h->chunked) {
        char line[256];
        int aborted = 0;
        for (;;) {
            if (conn_line(c, line, sizeof(line), &aborted) < 0) return aborted ? BP_ABORT : -1;
            unsigned long long sz = 0;
            int digits = 0;
            for (const char *p = line; hexv((unsigned char)*p) >= 0; p++) {
                if (++digits > 15) return -1;           // no chunk is that large
                sz = sz * 16 + (unsigned long long)hexv((unsigned char)*p);
            }
            if (!digits) return -1;
            if (sz == 0) {
                // trailers until the empty line
                for (int n = 0; n < 64; n++) {
                    if (conn_line(c, line, sizeof(line), &aborted) < 0) return aborted ? BP_ABORT : -1;
                    if (!line[0]) { *can_keep = !h->close; return 0; }
                }
                return -1;
            }
            while (sz > 0) {
                int r = conn_read(c, tmp, sz < sizeof(tmp) ? (size_t)sz : sizeof(tmp));
                if (r <= 0) return r == BP_ABORT ? BP_ABORT : -1;
                if (sink_put(s, tmp, (size_t)r) < 0) return s->too_big ? -5 : -1;
                sz -= (unsigned long long)r;
            }
            if (conn_line(c, line, sizeof(line), &aborted) < 0 || line[0]) return aborted ? BP_ABORT : -1;
        }
    }
    if (h->clen >= 0) {
        if ((unsigned long long)h->clen > s->max) { s->too_big = 1; return -5; }
        long long left = h->clen;
        while (left > 0) {
            int r = conn_read(c, tmp, left < (long long)sizeof(tmp) ? (size_t)left : sizeof(tmp));
            if (r <= 0) return r == BP_ABORT ? BP_ABORT : -1;
            if (sink_put(s, tmp, (size_t)r) < 0) return s->too_big ? -5 : -1;
            left -= r;
        }
        *can_keep = !h->close;
        return 0;
    }
    // until the server closes
    for (;;) {
        int r = conn_read(c, tmp, sizeof(tmp));
        if (r == 0) return 0;
        if (r < 0) return r == BP_ABORT ? BP_ABORT : -1;
        if (sink_put(s, tmp, (size_t)r) < 0) return s->too_big ? -5 : -1;
    }
}

// ---------------------------------------------------------------
// Types
// ---------------------------------------------------------------
static int displayable(const char *ct) {
    return !strcmp(ct, "text/html") || !strcmp(ct, "application/xhtml+xml") || !strncmp(ct, "text/", 5) ||
           !strcmp(ct, "application/json") || !strcmp(ct, "application/xml") || !strcmp(ct, "application/javascript") ||
           !strcmp(ct, "image/png") || !strcmp(ct, "image/jpeg") || !strcmp(ct, "image/jpg") || !strcmp(ct, "image/gif") ||
           !strcmp(ct, "image/bmp") || !strcmp(ct, "image/x-ms-bmp") || !strcmp(ct, "image/pjpeg");
}

static const char *type_by_ext(const char *path) {
    const char *dot = strrchr(path, '.');
    const char *sl = strrchr(path, '/');
    if (!dot || (sl && dot < sl)) return "application/octet-stream";
    static const struct { const char *e, *t; } m[] = {
        { ".html", "text/html" }, { ".htm", "text/html" }, { ".xhtml", "text/html" },
        { ".txt", "text/plain" }, { ".cfg", "text/plain" }, { ".log", "text/plain" }, { ".ini", "text/plain" },
        { ".md", "text/plain" }, { ".c", "text/plain" }, { ".h", "text/plain" }, { ".css", "text/plain" },
        { ".js", "text/plain" }, { ".json", "text/plain" }, { ".xml", "text/plain" }, { ".csv", "text/plain" },
        { ".py", "text/plain" }, { ".sh", "text/plain" }, { ".pem", "text/plain" }, { ".bat", "text/plain" },
        { ".png", "image/png" }, { ".jpg", "image/jpeg" }, { ".jpeg", "image/jpeg" }, { ".gif", "image/gif" },
        { ".bmp", "image/bmp" },
    };
    for (size_t i = 0; i < sizeof(m) / sizeof(m[0]); i++) if (ieq(dot, m[i].e)) return m[i].t;
    return "application/octet-stream";
}

// A new file name in the Downloads folder: name, "name (1).ext", ...
static FILE *open_download(const char *name, char *path, size_t cap) {
    const char *dir = bp_downloads_dir();
    struct stat st;
    if (stat(dir, &st) != 0) mkdir(dir, 0755);
    char base[128], ext[32] = "";
    snprintf(base, sizeof(base), "%s", name);
    char *dot = strrchr(base, '.');
    if (dot && dot != base && strlen(dot) < sizeof(ext)) { snprintf(ext, sizeof(ext), "%s", dot); *dot = 0; }
    for (int i = 0; i < 100; i++) {
        if (i == 0) snprintf(path, cap, "%s/%s%s", dir, base, ext);
        else snprintf(path, cap, "%s/%s (%d)%s", dir, base, i, ext);
        if (stat(path, &st) != 0) return fopen(path, "wb");
    }
    return 0;
}

// ---------------------------------------------------------------
// data: URLs
// ---------------------------------------------------------------
static int b64v(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}
static int fetch_data(const char *url, const fetch_opts_t *o, resp_t *r) {
    const char *comma = strchr(url, ',');
    if (!comma) { snprintf(r->err, sizeof(r->err), "Broken data: URL."); r->err_kind = FETCH_ERR_HTTP; return -1; }
    char meta[128];
    size_t ml = (size_t)(comma - (url + 5));
    if (ml >= sizeof(meta)) ml = sizeof(meta) - 1;
    memcpy(meta, url + 5, ml); meta[ml] = 0;
    int b64 = istr(meta, ";base64") != 0;
    parse_ctype(meta[0] && meta[0] != ';' ? meta : "text/plain", r->ctype, sizeof(r->ctype), r->charset, sizeof(r->charset));
    const char *p = comma + 1;
    size_t max = o->max_body ? o->max_body : MAX_PAGE;
    if (b64) {
        uint32_t acc = 0; int bits = 0;
        for (; *p; p++) {
            if (*p == '%' && hexv(p[1]) >= 0 && hexv(p[2]) >= 0) continue;   // rare; ignore escapes
            int v = b64v((unsigned char)*p);
            if (v < 0) continue;
            acc = (acc << 6) | (uint32_t)v; bits += 6;
            if (bits >= 8) { bits -= 8; if (buf_putc(&r->body, (int)((acc >> bits) & 0xFF)) < 0 || r->body.len > max) goto big; }
        }
    } else {
        for (; *p; p++) {
            int ch = (unsigned char)*p;
            if (ch == '%' && hexv(p[1]) >= 0 && hexv(p[2]) >= 0) { ch = hexv(p[1]) * 16 + hexv(p[2]); p += 2; }
            if (buf_putc(&r->body, ch) < 0 || r->body.len > max) goto big;
        }
    }
    buf_put(&r->body, "", 0);
    r->status = 200;
    snprintf(r->url, sizeof(r->url), "%.*s", (int)(strlen(url) < 200 ? strlen(url) : 200), url);
    return 0;
big:
    snprintf(r->err, sizeof(r->err), "The data: URL is too large.");
    r->err_kind = FETCH_ERR_TOOBIG;
    return -1;
}

// ---------------------------------------------------------------
// file: URLs
// ---------------------------------------------------------------
static void file_path_of(const url_t *u, char *out, size_t cap) {
    // "/C:/dir/a%20b" -> "C:/dir/a b"
    const char *p = u->path + 1;
    size_t o = 0;
    for (; *p && *p != '?' && o + 1 < cap; p++) {
        int ch = (unsigned char)*p;
        if (ch == '%' && hexv(p[1]) >= 0 && hexv(p[2]) >= 0) { ch = hexv(p[1]) * 16 + hexv(p[2]); p += 2; }
        out[o++] = (char)ch;
    }
    out[o] = 0;
}

static void html_escape(buf_t *b, const char *s) {
    for (; *s; s++) {
        if (*s == '<') buf_puts(b, "&lt;");
        else if (*s == '>') buf_puts(b, "&gt;");
        else if (*s == '&') buf_puts(b, "&amp;");
        else if (*s == '"') buf_puts(b, "&quot;");
        else buf_putc(b, *s);
    }
}

static int fetch_file(const url_t *u, const fetch_opts_t *o, resp_t *r) {
    char path[512];
    file_path_of(u, path, sizeof(path));
    url_string(u, 0, r->url, sizeof(r->url));
    struct stat st;
    if (stat(path, &st) != 0) {
        snprintf(r->err, sizeof(r->err), "The file %s does not exist.", path);
        r->err_kind = FETCH_ERR_FILE;
        return -1;
    }
    if (S_ISDIR(st.st_mode)) {
        size_t pl = strlen(path);
        if (pl && path[pl - 1] != '/') {
            // folders get a trailing slash so relative links work
            char fixed[URL_MAX];
            snprintf(fixed, sizeof(fixed), "file://%s/", u->path);
            snprintf(r->url, sizeof(r->url), "%s", fixed);
        }
        DIR *d = opendir(path);
        if (!d) { snprintf(r->err, sizeof(r->err), "Cannot open the folder %s.", path); r->err_kind = FETCH_ERR_FILE; return -1; }
        buf_t *b = &r->body;
        buf_puts(b, "<html><head><title>Index of ");
        html_escape(b, path);
        buf_puts(b, "</title></head><body><h2>Index of ");
        html_escape(b, path);
        buf_puts(b, "</h2><table cellpadding=2><tr><th align=left>Name</th><th align=right>Size</th></tr>"
                    "<tr><td><a href=\"../\">[Parent folder]</a></td><td></td></tr>");
        struct dirent *e;
        int n = 0;
        while ((e = readdir(d)) && n < 2000) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            buf_t enc = {0};
            for (const char *c = e->d_name; *c; c++) {
                if (*c == ' ') buf_puts(&enc, "%20");
                else if (*c == '#') buf_puts(&enc, "%23");
                else if (*c == '?') buf_puts(&enc, "%3F");
                else if (*c == '%') buf_puts(&enc, "%25");
                else if (*c == '"') buf_puts(&enc, "%22");
                else buf_putc(&enc, *c);
            }
            buf_puts(b, "<tr><td><a href=\"");
            buf_puts(b, (char *)enc.p);
            if (e->d_type == DT_DIR) buf_putc(b, '/');
            buf_puts(b, "\">");
            html_escape(b, e->d_name);
            if (e->d_type == DT_DIR) buf_putc(b, '\\');
            buf_puts(b, "</a></td><td align=right>");
            if (e->d_type != DT_DIR) {
#ifdef SMOL_HOST_TEST
                char fp[1024]; struct stat es;
                snprintf(fp, sizeof(fp), "%s/%s", path, e->d_name);
                buf_printf(b, "%lu", stat(fp, &es) == 0 ? (unsigned long)es.st_size : 0UL);
#else
                buf_printf(b, "%lu", (unsigned long)e->d_size);
#endif
            }
            buf_puts(b, "</td></tr>");
            buf_free(&enc);
            n++;
        }
        closedir(d);
        buf_puts(b, "</table></body></html>");
        snprintf(r->ctype, sizeof(r->ctype), "text/html");
        return 0;
    }
    size_t max = o->max_body ? o->max_body : MAX_PAGE;
    if (st.st_size > max) {
        snprintf(r->err, sizeof(r->err), "The file is too large to show (%lu KB).", (unsigned long)(st.st_size >> 10));
        r->err_kind = FETCH_ERR_TOOBIG;
        return -1;
    }
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(r->err, sizeof(r->err), "Cannot open %s.", path); r->err_kind = FETCH_ERR_FILE; return -1; }
    uint8_t tmp[8192];
    size_t k;
    while ((k = fread(tmp, 1, sizeof(tmp), f)) > 0) {
        if (buf_put(&r->body, tmp, k) < 0 || r->body.len > max) { fclose(f); snprintf(r->err, sizeof(r->err), "Out of memory."); r->err_kind = FETCH_ERR_TOOBIG; return -1; }
    }
    fclose(f);
    buf_put(&r->body, "", 0);
    snprintf(r->ctype, sizeof(r->ctype), "%s", type_by_ext(path));
    if (!strcmp(r->ctype, "application/octet-stream")) {
        // no known extension: show it as text if it looks like text
        size_t bin = 0;
        for (size_t i = 0; i < r->body.len && i < 4096; i++) if (r->body.p[i] == 0) bin++;
        snprintf(r->ctype, sizeof(r->ctype), "%s", bin ? "application/octet-stream" : "text/plain");
    }
    return 0;
}

// ---------------------------------------------------------------
// fetch
// ---------------------------------------------------------------
void resp_free(resp_t *r) { buf_free(&r->body); }

int fetch(const char *url_in, const fetch_opts_t *o, resp_t *r) {
    memset(r, 0, sizeof(*r));
    char url[URL_MAX];
    if (!strncmp(url_in, "data:", 5) || !strncmp(url_in, "DATA:", 5)) return fetch_data(url_in, o, r);
    snprintf(url, sizeof(url), "%s", url_in);
    const char *method = o->method ? o->method : "GET";
    const uint8_t *post = o->post;
    size_t post_len = o->post_len;
    char referer[URL_MAX];
    snprintf(referer, sizeof(referer), "%s", o->referer ? o->referer : "");
    size_t max = o->max_body ? o->max_body : MAX_PAGE;

    for (int hop = 0; hop <= MAX_REDIRECTS; hop++) {
        url_t u;
        if (url_parse(url, &u) < 0) {
            snprintf(r->err, sizeof(r->err), "This address is not something the browser can open.");
            r->err_kind = FETCH_ERR_HTTP;
            return -1;
        }
        snprintf(r->url, sizeof(r->url), "%s", url);
        if (!strcmp(u.scheme, "file")) return fetch_file(&u, o, r);
        if (!strcmp(u.scheme, "about")) { snprintf(r->err, sizeof(r->err), "about: pages are built in."); r->err_kind = FETCH_ERR_HTTP; return -1; }

        int attempt;
        conn_t *c = 0;
        hdr_t h;
        for (attempt = 0; attempt < 2; attempt++) {
            c = conn_open(&u, r);
            if (!c) return -1;
            r->secure = c->tls ? (c->untrusted ? 2 : 1) : 0;
            snprintf(r->tls_desc, sizeof(r->tls_desc), "%s", c->tls_desc);
            buf_t req = {0};
            char host[HOST_MAX + 8];
            if ((u.port == 80 && !strcmp(u.scheme, "http")) || (u.port == 443 && !strcmp(u.scheme, "https")))
                snprintf(host, sizeof(host), "%s", u.host);
            else snprintf(host, sizeof(host), "%s:%d", u.host, u.port);
            buf_printf(&req, "%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: " BR_UA "\r\n", method, u.path, host);
            buf_puts(&req, o->image ? "Accept: image/png,image/jpeg,image/gif,image/bmp;q=0.9,*/*;q=0.5\r\n"
                                    : "Accept: text/html,application/xhtml+xml,text/plain;q=0.9,image/png,image/jpeg,image/gif;q=0.8,*/*;q=0.5\r\n");
            // No Accept-Encoding: bodies come uncompressed (a gzip body a
            // server sends anyway is still unpacked below).
            buf_puts(&req, "Accept-Language: en\r\nConnection: keep-alive\r\n");
            char ck[4096];
            if (cookies_header(&u, ck, sizeof(ck)) > 0) buf_printf(&req, "Cookie: %s\r\n", ck);
            // no Referer from https to http pages, none for file:/about:
            if (referer[0] && (!strncmp(referer, "http://", 7) || (!strncmp(referer, "https://", 8) && r->secure))) {
                char rf[URL_MAX];
                snprintf(rf, sizeof(rf), "%s", referer);
                char *hash = strchr(rf, '#'); if (hash) *hash = 0;
                buf_puts(&req, "Referer: "); buf_puts(&req, rf); buf_puts(&req, "\r\n");
            }
            if (post) {
                buf_printf(&req, "Content-Type: %s\r\nContent-Length: %lu\r\n", o->post_type ? o->post_type : "application/x-www-form-urlencoded", (unsigned long)post_len);
            }
            buf_puts(&req, "\r\n");
            bp_status("Waiting for %s...", u.host);
            int w = conn_write(c, req.p, req.len);
            if (w == 0 && post && post_len) w = conn_write(c, post, post_len);
            buf_free(&req);
            if (w == BP_ABORT) { conn_close(c); snprintf(r->err, sizeof(r->err), "Stopped."); r->err_kind = FETCH_ERR_ABORT; return -1; }
            if (w == 0 && read_headers(c, &u, &h, r) == 0) break;
            int reused = c->reused;
            conn_close(c);
            c = 0;
            if (r->err_kind == FETCH_ERR_ABORT) return -1;
            if (!reused) {
                if (!r->err[0]) { snprintf(r->err, sizeof(r->err), "Sending the request to %s failed.", u.host); r->err_kind = FETCH_ERR_NET; }
                return -1;
            }
            r->err[0] = 0; r->err_kind = 0;       // a stale kept-alive connection: try once more on a new one
        }
        if (!c) return -1;
        r->status = h.status;
        int no_body = !strcmp(method, "HEAD") || h.status == 204 || h.status == 304;
        if ((h.status == 301 || h.status == 302 || h.status == 303 || h.status == 307 || h.status == 308) && h.location[0]) {
            // drain a small body so the connection can be reused
            sink_t s = { .mem = 0, .file = 0, .max = 64 * 1024 };
            int keep = 0;
            if (!no_body && read_body(c, &h, &s, &keep) != 0) keep = 0;
            if (keep) { c->idle_since = bp_ms(); c->reused = 0; http_drop_idle(); g_idle = c; } else conn_close(c);
            char next[URL_MAX];
            if (url_resolve(url, h.location, next, sizeof(next)) < 0) {
                snprintf(r->err, sizeof(r->err), "The server redirected to a bad address.");
                r->err_kind = FETCH_ERR_HTTP;
                return -1;
            }
            // keep the fragment of the original address if the new one has none
            if (!strchr(next, '#') && strchr(url, '#')) {
                size_t nl = strlen(next);
                snprintf(next + nl, sizeof(next) - nl, "%s", strchr(url, '#'));
            }
            if (h.status == 303 || ((h.status == 301 || h.status == 302) && strcmp(method, "GET"))) { method = "GET"; post = 0; post_len = 0; }
            snprintf(referer, sizeof(referer), "%s", url);
            snprintf(url, sizeof(url), "%s", next);
            if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) {
                snprintf(r->err, sizeof(r->err), "The server redirected to an address the browser does not load.");
                r->err_kind = FETCH_ERR_HTTP;
                return -1;
            }
            continue;
        }
        snprintf(r->ctype, sizeof(r->ctype), "%s", h.ctype[0] ? h.ctype : "");
        snprintf(r->charset, sizeof(r->charset), "%s", h.charset);
        snprintf(r->refresh, sizeof(r->refresh), "%s", h.refresh);
        if (h.filename[0]) snprintf(r->filename, sizeof(r->filename), "%s", h.filename);
        else url_filename(url, r->filename, sizeof(r->filename));
        if (!r->ctype[0]) {
            const char *t = type_by_ext(u.path);
            snprintf(r->ctype, sizeof(r->ctype), "%s", strcmp(t, "application/octet-stream") ? t : "text/html");
        }
        int download = o->allow_download && h.status < 300 && (o->force_download || h.attachment || !displayable(r->ctype));
        sink_t s;
        memset(&s, 0, sizeof(s));
        s.expect = h.clen > 0 ? (uint64_t)h.clen : 0;
        if (download) {
            // a sanitised file name only
            char safe[128];
            size_t k = 0;
            for (const char *p = r->filename; *p && k + 1 < sizeof(safe); p++) {
                char ch = *p;
                if (ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|' || (unsigned char)ch < 32) ch = '_';
                if (k == 0 && ch == '.') ch = '_';
                safe[k++] = ch;
            }
            safe[k] = 0;
            if (!k) snprintf(safe, sizeof(safe), "download");
            FILE *f = open_download(safe, r->download_path, sizeof(r->download_path));
            if (!f) { conn_close(c); snprintf(r->err, sizeof(r->err), "Cannot create a file in %s.", bp_downloads_dir()); r->err_kind = FETCH_ERR_FILE; return -1; }
            s.file = f;
            s.max = MAX_DOWNLOAD;
            r->is_download = 1;
        } else {
            s.mem = &r->body;
            s.max = max;
        }
        int keep = 0;
        int rb = no_body ? 0 : read_body(c, &h, &s, &keep);
        if (no_body) keep = !h.close;
        if (s.file) {
            int bad = fclose(s.file) != 0;
            r->download_size = s.total;
            if (rb != 0 || bad) remove(r->download_path);
        }
        if (rb == 0 && keep) { c->idle_since = bp_ms(); c->reused = 0; http_drop_idle(); g_idle = c; }
        else conn_close(c);
        if (rb == BP_ABORT) { snprintf(r->err, sizeof(r->err), "Stopped."); r->err_kind = FETCH_ERR_ABORT; return -1; }
        if (rb == -5) { snprintf(r->err, sizeof(r->err), "The %s is too large (over %lu MB).", r->is_download ? "download" : "page", (unsigned long)(s.max >> 20)); r->err_kind = FETCH_ERR_TOOBIG; return -1; }
        if (rb != 0) { snprintf(r->err, sizeof(r->err), "The connection broke while loading (%llu KB arrived).", (unsigned long long)(s.total >> 10)); r->err_kind = FETCH_ERR_NET; return -1; }
        if (!r->is_download && (h.gzip || h.deflate) && r->body.len) {
            buf_t out = {0};
            if (gunzip(r->body.p, r->body.len, h.deflate, max, &out) != 0) {
                buf_free(&out);
                snprintf(r->err, sizeof(r->err), "The compressed page is broken or too large.");
                r->err_kind = FETCH_ERR_HTTP;
                return -1;
            }
            buf_free(&r->body);
            r->body = out;
        }
        buf_put(&r->body, "", 0);
        return 0;
    }
    snprintf(r->err, sizeof(r->err), "Too many redirects (more than %d).", MAX_REDIRECTS);
    r->err_kind = FETCH_ERR_HTTP;
    return -1;
}
