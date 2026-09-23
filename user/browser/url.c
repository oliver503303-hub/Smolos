// SmolOS Web Browser — URL parsing and resolution (RFC 3986, section 5).
#include <stdio.h>
#include <string.h>
#include "browser.h"

static int is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    c = lower(c);
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

// Length of "scheme:" at the start of s (0 if none).
static size_t scheme_len(const char *s) {
    if (!is_alpha((unsigned char)s[0])) return 0;
    size_t i = 1;
    while (is_alpha((unsigned char)s[i]) || is_digit((unsigned char)s[i]) || s[i] == '+' || s[i] == '-' || s[i] == '.') i++;
    return s[i] == ':' ? i : 0;
}

// Copy while dropping ASCII tab / CR / LF (the HTML URL parser does) and
// trimming spaces at both ends.
static void clean(const char *in, char *out, size_t cap) {
    while (*in == ' ' || *in == '\t' || *in == '\n' || *in == '\r' || *in == '\f') in++;
    size_t o = 0;
    for (; *in && o + 1 < cap; in++) {
        if (*in == '\t' || *in == '\n' || *in == '\r') continue;
        out[o++] = *in;
    }
    while (o > 0 && (out[o - 1] == ' ' || out[o - 1] == '\f')) o--;
    out[o] = 0;
}

// Remove "." and ".." segments from an absolute path (query untouched).
static void remove_dots(char *path) {
    char *q = strchr(path, '?');
    char query[URL_MAX]; query[0] = 0;
    if (q) { snprintf(query, sizeof(query), "%s", q); *q = 0; }
    char out[URL_MAX];
    size_t o = 0;
    const char *p = path;
    while (*p) {
        if (!strncmp(p, "../", 3)) { p += 3; continue; }
        if (!strncmp(p, "./", 2)) { p += 2; continue; }
        if (!strncmp(p, "/./", 3)) { p += 2; continue; }
        if (!strcmp(p, "/.")) { p += 1; out[o++] = '/'; break; }
        if (!strncmp(p, "/../", 4) || !strcmp(p, "/..")) {
            p += 3;
            while (o > 0 && out[o - 1] != '/') o--;
            if (o > 0) o--;
            if (!*p) { out[o++] = '/'; break; }
            continue;
        }
        if (!strcmp(p, ".") || !strcmp(p, "..")) break;
        // copy one segment: leading '/' plus everything to the next '/'
        if (*p == '/') { if (o + 1 < sizeof(out)) out[o++] = '/'; p++; }
        while (*p && *p != '/') { if (o + 1 < sizeof(out)) out[o++] = *p; p++; }
    }
    out[o] = 0;
    if (o == 0) { out[0] = '/'; out[1] = 0; }
    snprintf(path, URL_MAX, "%s%s", out, query);
}

// Percent-encode what may not appear raw in a request line.
static void encode_path(char *path) {
    char out[URL_MAX];
    size_t o = 0;
    static const char hx[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
        if (*p <= 0x20 || *p >= 0x7F || *p == '"' || *p == '<' || *p == '>' || *p == '\\' || *p == '^' || *p == '`' || *p == '{' || *p == '|' || *p == '}') {
            if (*p == '\\') { if (o + 1 >= sizeof(out)) break; out[o++] = '/'; continue; }
            if (o + 3 >= sizeof(out)) break;
            out[o++] = '%'; out[o++] = hx[*p >> 4]; out[o++] = hx[*p & 15];
        } else {
            if (o + 1 >= sizeof(out)) break;
            out[o++] = (char)*p;
        }
    }
    out[o] = 0;
    memcpy(path, out, o + 1);
}

int url_parse(const char *in, url_t *u) {
    char s[URL_MAX + 256];
    clean(in, s, sizeof(s));
    memset(u, 0, sizeof(*u));
    size_t sl = scheme_len(s);
    if (!sl || sl >= sizeof(u->scheme)) return -1;
    for (size_t i = 0; i < sl; i++) u->scheme[i] = (char)lower((unsigned char)s[i]);
    const char *p = s + sl + 1;
    char *hash;
    if (!strcmp(u->scheme, "about")) {
        // about:name — the name is the "path"
        hash = strchr((char *)p, '#');
        if (hash) { snprintf(u->frag, sizeof(u->frag), "%s", hash + 1); *hash = 0; }
        size_t k = 0;
        for (; p[k] && k + 1 < sizeof(u->path); k++) u->path[k] = (char)lower((unsigned char)p[k]);
        u->path[k] = 0;
        if (!u->path[0]) strcpy(u->path, "blank");
        return 0;
    }
    int http = !strcmp(u->scheme, "http"), https = !strcmp(u->scheme, "https"), file = !strcmp(u->scheme, "file");
    if (!http && !https && !file) return -1;
    u->port = https ? 443 : http ? 80 : 0;
    hash = strchr((char *)p, '#');
    if (hash) { snprintf(u->frag, sizeof(u->frag), "%s", hash + 1); *hash = 0; }
    if (file) {
        // file:///C:/dir/x, file://C:/dir/x, file:/C:/dir/x, file:C:/x
        while (*p == '/' || *p == '\\') p++;
        if (!strncmp(p, "localhost/", 10)) p += 10;
        char tmp[URL_MAX];
        snprintf(tmp, sizeof(tmp), "/%s", p);
        for (char *c = tmp; *c; c++) if (*c == '\\') *c = '/';
        // a bare path without a drive means C:
        if (!(is_alpha((unsigned char)tmp[1]) && tmp[2] == ':')) {
            char t2[URL_MAX];
            snprintf(t2, sizeof(t2), "/C:%s", tmp);
            snprintf(tmp, sizeof(tmp), "%s", t2);
        }
        tmp[1] = (char)(tmp[1] >= 'a' && tmp[1] <= 'z' ? tmp[1] - 32 : tmp[1]);
        snprintf(u->path, sizeof(u->path), "%s", tmp);
        remove_dots(u->path);
        if (strlen(u->path) < 4) snprintf(u->path, sizeof(u->path), "/%c:/", tmp[1]);
        encode_path(u->path);
        return 0;
    }
    if (p[0] != '/' || p[1] != '/') {
        // "http:example.com" — tolerate a missing "//"
        while (*p == '/' || *p == '\\') p++;
    } else p += 2;
    while (*p == '/' || *p == '\\') p++;
    // authority
    const char *a = p;
    while (*p && *p != '/' && *p != '?' && *p != '\\') p++;
    char auth[HOST_MAX + 16];
    size_t al = (size_t)(p - a);
    if (al == 0 || al >= sizeof(auth)) return -1;
    memcpy(auth, a, al); auth[al] = 0;
    char *at = strrchr(auth, '@');                  // user:password@ is dropped, never sent
    char *host = at ? at + 1 : auth;
    if (host[0] == '[') return -1;                  // IPv6 literals: no IPv6 in SmolOS
    char *colon = strchr(host, ':');
    if (colon) {
        *colon = 0;
        if (colon[1]) {
            long port = 0;
            for (char *c = colon + 1; *c; c++) { if (!is_digit((unsigned char)*c)) return -1; port = port * 10 + (*c - '0'); if (port > 65535) return -1; }
            if (port <= 0) return -1;
            u->port = (int)port;
        }
    }
    size_t hl = strlen(host);
    if (hl == 0 || hl >= sizeof(u->host)) return -1;
    while (hl > 0 && host[hl - 1] == '.') host[--hl] = 0;   // "example.com." == "example.com"
    if (hl == 0) return -1;
    for (size_t i = 0; i < hl; i++) {
        unsigned char c = (unsigned char)host[i];
        if (!(is_alpha(c) || is_digit(c) || c == '-' || c == '.' || c == '_')) return -1;
        u->host[i] = (char)lower(c);
    }
    u->host[hl] = 0;
    if (*p == '?') snprintf(u->path, sizeof(u->path), "/%s", p);
    else if (*p) snprintf(u->path, sizeof(u->path), "%s", p);
    else strcpy(u->path, "/");
    for (char *c = u->path; *c && *c != '?'; c++) if (*c == '\\') *c = '/';
    remove_dots(u->path);
    encode_path(u->path);
    return 0;
}

void url_string(const url_t *u, int with_frag, char *out, size_t cap) {
    if (!strcmp(u->scheme, "about")) {
        snprintf(out, cap, "about:%s%s%s", u->path, (with_frag && u->frag[0]) ? "#" : "", with_frag ? u->frag : "");
        return;
    }
    if (!strcmp(u->scheme, "file")) {
        snprintf(out, cap, "file://%s%s%s", u->path, (with_frag && u->frag[0]) ? "#" : "", with_frag ? u->frag : "");
        return;
    }
    int def = (!strcmp(u->scheme, "http") && u->port == 80) || (!strcmp(u->scheme, "https") && u->port == 443);
    char port[12] = "";
    if (!def) snprintf(port, sizeof(port), ":%d", u->port);
    snprintf(out, cap, "%s://%s%s%s%s%s", u->scheme, u->host, port, u->path,
             (with_frag && u->frag[0]) ? "#" : "", with_frag ? u->frag : "");
}

int url_resolve(const char *base, const char *ref_in, char *out, size_t cap) {
    char ref[URL_MAX + 256];
    clean(ref_in, ref, sizeof(ref));
    url_t b, r;
    if (scheme_len(ref)) {
        if (url_parse(ref, &r) == 0) { url_string(&r, 1, out, cap); return 0; }
        // a scheme we do not load (mailto:, javascript:, data:, ...): keep it as is
        snprintf(out, cap, "%s", ref);
        return 0;
    }
    if (url_parse(base, &b) < 0) return -1;
    if (!strcmp(b.scheme, "about")) {
        if (ref[0] == '#') { snprintf(b.frag, sizeof(b.frag), "%s", ref + 1); url_string(&b, 1, out, cap); return 0; }
        return -1;
    }
    char abs[URL_MAX * 2];
    char auth[HOST_MAX + 16];
    int def = (!strcmp(b.scheme, "http") && b.port == 80) || (!strcmp(b.scheme, "https") && b.port == 443) || !strcmp(b.scheme, "file");
    if (def) snprintf(auth, sizeof(auth), "%s", b.host);
    else snprintf(auth, sizeof(auth), "%s:%d", b.host, b.port);
    if (ref[0] == '/' && ref[1] == '/') {
        snprintf(abs, sizeof(abs), "%s:%s", b.scheme, ref);
    } else if (ref[0] == 0) {
        url_string(&b, 0, out, cap);
        return 0;
    } else if (ref[0] == '#') {
        snprintf(b.frag, sizeof(b.frag), "%s", ref + 1);
        url_string(&b, 1, out, cap);
        return 0;
    } else if (ref[0] == '?') {
        char *q = strchr(b.path, '?'); if (q) *q = 0;
        snprintf(abs, sizeof(abs), "%s://%s%s%s", b.scheme, auth, b.path, ref);
    } else if (ref[0] == '/' || ref[0] == '\\') {
        snprintf(abs, sizeof(abs), "%s://%s%s", b.scheme, auth, ref);
    } else {
        char dir[URL_MAX];
        snprintf(dir, sizeof(dir), "%s", b.path);
        char *q = strchr(dir, '?'); if (q) *q = 0;
        char *slash = strrchr(dir, '/');
        if (slash) slash[1] = 0; else strcpy(dir, "/");
        snprintf(abs, sizeof(abs), "%s://%s%s%s", b.scheme, auth, dir, ref);
    }
    if (url_parse(abs, &r) < 0) return -1;
    url_string(&r, 1, out, cap);
    return 0;
}

// What the user typed into the address bar -> a URL to load.
void url_fixup(const char *typed, char *out, size_t cap) {
    char s[URL_MAX];
    clean(typed, s, sizeof(s));
    if (!s[0]) { snprintf(out, cap, "about:blank"); return; }
    // C:\path or \path -> file:
    if ((is_alpha((unsigned char)s[0]) && s[1] == ':' && (s[2] == '\\' || s[2] == '/' || s[2] == 0)) || s[0] == '\\') {
        char t[URL_MAX];
        size_t o = 0;
        for (const char *c = s; *c && o + 1 < sizeof(t); c++) t[o++] = *c == '\\' ? '/' : *c;
        t[o] = 0;
        snprintf(out, cap, "file:///%s", t[0] == '/' ? t + 1 : t);
        return;
    }
    size_t sl = scheme_len(s);
    if (sl && (strstr(s, "://") || !strncmp(s, "about:", 6) || !strncmp(s, "file:", 5) || !strncmp(s, "data:", 5) ||
               !strncmp(s, "mailto:", 7) || !strncmp(s, "javascript:", 11))) {
        // "localhost:8080" also looks like scheme "localhost": only treat it
        // as a scheme when it is followed by "//" or is a known one
        snprintf(out, cap, "%s", s);
        return;
    }
    int spaces = strchr(s, ' ') != 0;
    int dot = strchr(s, '.') != 0 || strchr(s, ':') != 0 || !strncmp(s, "localhost", 9);
    if (spaces || !dot) {
        // One word without a dot is a computer on the local network
        // ("router", "nas"); anything with spaces is a web search.
        if (!spaces) { snprintf(out, cap, "http://%s/", s); return; }
        buf_t q = {0};
        url_encode(&q, s);
        snprintf(out, cap, "https://html.duckduckgo.com/html/?q=%s", q.p ? (char *)q.p : "");
        buf_free(&q);
        return;
    }
    snprintf(out, cap, "http://%s", s);
}

int url_encode(buf_t *b, const char *s) {
    static const char hx[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        int r;
        if (is_alpha(*p) || is_digit(*p) || *p == '*' || *p == '-' || *p == '.' || *p == '_') r = buf_putc(b, *p);
        else if (*p == ' ') r = buf_putc(b, '+');
        else if (*p == '\n') r = buf_puts(b, "%0D%0A");     // form newlines are CR LF
        else if (*p == '\r') continue;
        else { char e[3] = { '%', hx[*p >> 4], hx[*p & 15] }; r = buf_put(b, e, 3); }
        if (r < 0) return -1;
    }
    return buf_put(b, "", 0);
}

const char *url_filename(const char *url, char *out, size_t cap) {
    url_t u;
    const char *seg = "";
    char path[URL_MAX];
    path[0] = 0;
    if (url_parse(url, &u) == 0) {
        snprintf(path, sizeof(path), "%s", u.path);
        char *q = strchr(path, '?'); if (q) *q = 0;
        char *sl = strrchr(path, '/');
        seg = sl ? sl + 1 : path;
    }
    size_t o = 0;
    for (const char *c = seg; *c && o + 1 < cap && o < 100; c++) {
        int ch = (unsigned char)*c;
        if (ch == '%' && hexval(c[1]) >= 0 && hexval(c[2]) >= 0) { ch = hexval(c[1]) * 16 + hexval(c[2]); c += 2; }
        if (!(is_alpha(ch) || is_digit(ch) || ch == '.' || ch == '-' || ch == '_' || ch == '(' || ch == ')')) ch = '_';
        if (ch == '.' && o == 0) ch = '_';          // no hidden / "." / ".." names
        out[o++] = (char)ch;
    }
    out[o] = 0;
    if (!o) snprintf(out, cap, "download");
    return out;
}
