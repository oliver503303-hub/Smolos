// SmolOS Server — the web admin: buffers, JSON, form fields.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wa.h"

void bb_put(bb_t *b, const void *d, size_t n) {
    if (b->bad || !n) return;
    if (b->n + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 512;
        while (nc < b->n + n + 1) nc *= 2;
        char *np = (char *)realloc(b->p, nc);
        if (!np) { b->bad = 1; return; }
        b->p = np; b->cap = nc;
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
    b->p[b->n] = 0;
}
void bb_str(bb_t *b, const char *s) { bb_put(b, s, strlen(s)); }
void bb_fmt(bb_t *b, const char *fmt, ...) {
    char t[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t, sizeof(t), fmt, ap);
    va_end(ap);
    if (n > 0) bb_put(b, t, (size_t)n < sizeof(t) ? (size_t)n : sizeof(t) - 1);
}
void bb_free(bb_t *b) { free(b->p); memset(b, 0, sizeof(*b)); }

// length of a valid UTF-8 sequence at s (1-4), 0 = invalid
static int utf8_len(const unsigned char *s) {
    unsigned c = s[0];
    if (c < 0x80) return 1;
    int n; unsigned min;
    if ((c & 0xE0) == 0xC0) { n = 2; min = 0x80; c &= 0x1F; }
    else if ((c & 0xF0) == 0xE0) { n = 3; min = 0x800; c &= 0x0F; }
    else if ((c & 0xF8) == 0xF0) { n = 4; min = 0x10000; c &= 0x07; }
    else return 0;
    for (int i = 1; i < n; i++) { if ((s[i] & 0xC0) != 0x80) return 0; c = (c << 6) | (s[i] & 0x3F); }
    if (c < min || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) return 0;
    return n;
}
void bb_json_str(bb_t *b, const char *s) {
    static const char hx[] = "0123456789abcdef";
    bb_put(b, "\"", 1);
    const unsigned char *p = (const unsigned char *)(s ? s : "");
    while (*p) {
        unsigned c = *p;
        if (c == '"' || c == '\\') { char e[2] = { '\\', (char)c }; bb_put(b, e, 2); p++; }
        else if (c == '\n') { bb_put(b, "\\n", 2); p++; }
        else if (c == '\r') { bb_put(b, "\\r", 2); p++; }
        else if (c == '\t') { bb_put(b, "\\t", 2); p++; }
        else if (c < 0x20 || c == 0x7F) { char e[6] = { '\\', 'u', '0', '0', hx[c >> 4], hx[c & 15] }; bb_put(b, e, 6); p++; }
        else if (c == '<' || c == '>' || c == '&') {             // harmless in JSON, safer if it ever lands in HTML
            char e[6] = { '\\', 'u', '0', '0', hx[c >> 4], hx[c & 15] }; bb_put(b, e, 6); p++;
        } else if (c < 0x80) { bb_put(b, p, 1); p++; }
        else {
            int n = utf8_len(p);
            if (n) { bb_put(b, p, (size_t)n); p += n; }
            else { bb_put(b, "\\ufffd", 6); p++; }
        }
    }
    bb_put(b, "\"", 1);
}
void bb_json_kv(bb_t *b, const char *k, const char *v) { bb_json_str(b, k); bb_put(b, ":", 1); bb_json_str(b, v); bb_put(b, ",", 1); }
void bb_json_ki(bb_t *b, const char *k, long long v) { bb_json_str(b, k); bb_fmt(b, ":%lld,", v); }
void bb_json_end(bb_t *b, char close) {
    if (b->n && b->p[b->n - 1] == ',') { b->n--; b->p[b->n] = 0; }
    bb_put(b, &close, 1);
}

static int hexv(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
// %xx (and '+' = space when plus): -1 on a bad escape, a NUL, or no room
int url_decode(const char *in, size_t n, char *out, size_t cap, int plus) {
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        int ch = (unsigned char)in[i];
        if (ch == '%') {
            if (i + 2 >= n) return -1;                     // needs two hex digits
            int h = hexv(in[i + 1]), l = hexv(in[i + 2]);
            if (h < 0 || l < 0) return -1;
            ch = h * 16 + l;
            i += 2;
        } else if (ch == '+' && plus) ch = ' ';
        if (ch == 0) return -1;
        if (o + 1 >= cap) return -1;
        out[o++] = (char)ch;
    }
    out[o] = 0;
    return (int)o;
}

// application/x-www-form-urlencoded (also a query string)
int form_get(const char *body, const char *key, char *out, size_t cap) {
    if (!body) return 0;
    size_t kl = strlen(key);
    const char *p = body;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t len = amp ? (size_t)(amp - p) : strlen(p);
        const char *eq = memchr(p, '=', len);
        size_t nl = eq ? (size_t)(eq - p) : len;
        char name[64];
        if (nl < sizeof(name) && url_decode(p, nl, name, sizeof(name), 1) >= 0 && strlen(name) == kl && !memcmp(name, key, kl)) {
            if (!eq) { if (cap) out[0] = 0; return 1; }
            return url_decode(eq + 1, len - nl - 1, out, cap, 1) < 0 ? -1 : 1;
        }
        if (!amp) break;
        p = amp + 1;
    }
    return 0;
}
long form_int(const char *body, const char *key, long def) {
    char v[24];
    if (form_get(body, key, v, sizeof(v)) != 1 || !v[0]) return def;
    char *e;
    long x = strtol(v, &e, 10);
    return *e ? def : x;
}

// digits only, no sign, no overflow: 0 ok, -1 not a number
int parse_u64(const char *v, uint64_t *out) {
    uint64_t x = 0;
    if (!*v) return -1;
    for (const char *p = v; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
        if (x > (UINT64_MAX - 9) / 10) return -1;
        x = x * 10 + (uint64_t)(*p - '0');
    }
    *out = x;
    return 0;
}

void ip_str(uint32_t ip, char *out, size_t cap) {
    snprintf(out, cap, "%u.%u.%u.%u", (ip >> 24) & 255, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
}
static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
int ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) if (lower((unsigned char)*a) != lower((unsigned char)*b)) return 0;
    return *a == *b;
}
int ct_eq(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    unsigned d = (unsigned)(la ^ lb);
    for (size_t i = 0; i < la && i < lb; i++) d |= (unsigned)(a[i] ^ b[i]);
    return d == 0 && la > 0;
}
void rand_hex(char *out, int bytes) {
    static const char hx[] = "0123456789abcdef";
    uint8_t r[64];
    if (bytes > 64) bytes = 64;
    plat_random(r, (size_t)bytes);
    for (int i = 0; i < bytes; i++) { out[2 * i] = hx[r[i] >> 4]; out[2 * i + 1] = hx[r[i] & 15]; }
    out[2 * bytes] = 0;
    memset(r, 0, sizeof(r));
}
