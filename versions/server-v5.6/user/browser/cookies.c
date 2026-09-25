// SmolOS Web Browser — cookies (RFC 6265, the parts sites rely on).
//
// Kept in memory only: they end with the browser window, nothing is
// written to disk. Domain / Path / Secure / Max-Age=0 / expired Expires
// are honoured; a Domain attribute must cover the host that set it and
// may not be a bare top-level name ("com").
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "browser.h"

#define MAX_COOKIES 300
#define MAX_COOKIE_LEN 4096

typedef struct {
    char *name, *value;
    char domain[HOST_MAX];
    char path[256];
    int  host_only, secure;
} cookie_t;

static cookie_t g_ck[MAX_COOKIES];
static int g_nck;

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int ieq_n(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) { if (lower((unsigned char)a[i]) != lower((unsigned char)b[i])) return 0; if (!a[i]) return 1; }
    return 1;
}
static char *dupn(const char *s, size_t n) { char *p = (char *)malloc(n + 1); if (p) { memcpy(p, s, n); p[n] = 0; } return p; }
static void trim(const char **s, size_t *n) {
    while (*n && (**s == ' ' || **s == '\t')) { (*s)++; (*n)--; }
    while (*n && ((*s)[*n - 1] == ' ' || (*s)[*n - 1] == '\t')) (*n)--;
}
static void drop(int i) {
    free(g_ck[i].name); free(g_ck[i].value);
    g_ck[i] = g_ck[--g_nck];
    memset(&g_ck[g_nck], 0, sizeof(g_ck[0]));
}
static int is_ip(const char *h) {
    for (; *h; h++) if (!((*h >= '0' && *h <= '9') || *h == '.')) return 0;
    return 1;
}
// host == domain, or host ends with "." + domain (and is not an IP)
static int domain_match(const char *host, const char *dom) {
    size_t hl = strlen(host), dl = strlen(dom);
    if (hl == dl) return !strcmp(host, dom);
    if (hl < dl + 1 || is_ip(host)) return 0;
    return host[hl - dl - 1] == '.' && !strcmp(host + hl - dl, dom);
}
static int path_match(const char *req, const char *cp) {
    size_t cl = strlen(cp);
    if (strncmp(req, cp, cl)) return 0;
    return cp[cl - 1] == '/' || req[cl] == 0 || req[cl] == '/' || req[cl] == '?';
}
// "Thu, 01 Jan 1970 00:00:00 GMT" style date in the past?
static int date_is_past(const char *s, size_t n) {
    static const char *mon[] = { "jan","feb","mar","apr","may","jun","jul","aug","sep","oct","nov","dec" };
    int day = -1, month = -1, year = -1, hh = 0, mm = 0, ss = 0;
    size_t i = 0;
    while (i < n) {
        while (i < n && !((s[i] >= '0' && s[i] <= '9') || (lower(s[i]) >= 'a' && lower(s[i]) <= 'z'))) i++;
        size_t st = i;
        while (i < n && s[i] != ' ' && s[i] != ',' && s[i] != '-') i++;
        size_t l = i - st;
        if (!l) continue;
        if (l == 8 && s[st + 2] == ':' && s[st + 5] == ':') {
            hh = atoi(s + st); mm = atoi(s + st + 3); ss = atoi(s + st + 6);
        } else if (s[st] >= '0' && s[st] <= '9') {
            int v = atoi(s + st);
            if (l <= 2 && day < 0) day = v;
            else if (year < 0) year = v < 70 ? 2000 + v : v < 100 ? 1900 + v : v;
        } else if (l >= 3) {
            for (int m = 0; m < 12; m++) if (ieq_n(s + st, mon[m], 3)) month = m;
        }
    }
    if (day < 1 || month < 0 || year < 1970) return 0;
    // days from civil
    int y = year - (month < 2);
    int era = y / 400, yoe = y - era * 400;
    int mp = (month + 9) % 12;
    int doy = (153 * mp + 2) / 5 + day - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = (int64_t)era * 146097 + doe - 719468;
    int64_t t = days * 86400 + hh * 3600 + mm * 60 + ss;
    return t < (int64_t)bp_unix_time();
}

void cookies_set(const url_t *u, const char *v) {
    if (!v || strlen(v) > MAX_COOKIE_LEN) return;
    const char *semi = strchr(v, ';');
    size_t nvl = semi ? (size_t)(semi - v) : strlen(v);
    const char *eq = memchr(v, '=', nvl);
    if (!eq) return;
    const char *name = v; size_t nl = (size_t)(eq - v);
    const char *val = eq + 1; size_t vl = nvl - nl - 1;
    trim(&name, &nl); trim(&val, &vl);
    if (!nl || nl > 256) return;
    cookie_t c; memset(&c, 0, sizeof(c));
    snprintf(c.domain, sizeof(c.domain), "%s", u->host);
    c.host_only = 1;
    // default path: the request path up to its last '/'
    snprintf(c.path, sizeof(c.path), "%s", u->path);
    char *q = strchr(c.path, '?'); if (q) *q = 0;
    char *sl = strrchr(c.path, '/');
    if (!sl || sl == c.path) strcpy(c.path, "/"); else *sl = 0;
    int remove = 0;
    const char *a = semi;
    while (a && *a) {
        a++;
        const char *end = strchr(a, ';');
        size_t al = end ? (size_t)(end - a) : strlen(a);
        const char *an = a; size_t anl = al;
        const char *aeq = memchr(a, '=', al);
        const char *av = ""; size_t avl = 0;
        if (aeq) { anl = (size_t)(aeq - a); av = aeq + 1; avl = al - anl - 1; }
        trim(&an, &anl); trim(&av, &avl);
        if (anl == 6 && ieq_n(an, "domain", 6) && avl) {
            if (*av == '.') { av++; avl--; }
            char d[HOST_MAX];
            if (avl >= sizeof(d) || !avl) return;
            for (size_t i = 0; i < avl; i++) d[i] = (char)lower((unsigned char)av[i]);
            d[avl] = 0;
            if (!strchr(d, '.') && strcmp(d, u->host)) return;   // "com", "localhost" from elsewhere
            if (!domain_match(u->host, d)) return;               // may not set cookies for other sites
            snprintf(c.domain, sizeof(c.domain), "%s", d);
            c.host_only = 0;                                     // a Domain cookie also covers sub-domains
        } else if (anl == 4 && ieq_n(an, "path", 4) && avl && *av == '/' && avl < sizeof(c.path)) {
            memcpy(c.path, av, avl); c.path[avl] = 0;
        } else if (anl == 6 && ieq_n(an, "secure", 6)) {
            c.secure = 1;
        } else if (anl == 7 && ieq_n(an, "max-age", 7)) {
            long ma = strtol(av, 0, 10);
            if (ma <= 0) remove = 1;
        } else if (anl == 7 && ieq_n(an, "expires", 7)) {
            if (date_is_past(av, avl)) remove = 1;
        }
        a = end;
    }
    if (c.secure && strcmp(u->scheme, "https")) return;      // only secure pages set secure cookies
    for (int i = 0; i < g_nck; i++) {
        if (strlen(g_ck[i].name) == nl && !memcmp(g_ck[i].name, name, nl) &&
            !strcmp(g_ck[i].domain, c.domain) && !strcmp(g_ck[i].path, c.path)) { drop(i); break; }
    }
    if (remove) return;
    if (g_nck >= MAX_COOKIES) drop(0);
    c.name = dupn(name, nl); c.value = dupn(val, vl);
    if (!c.name || !c.value) { free(c.name); free(c.value); return; }
    g_ck[g_nck++] = c;
}

int cookies_header(const url_t *u, char *out, size_t cap) {
    size_t o = 0;
    if (cap) out[0] = 0;
    int https = !strcmp(u->scheme, "https");
    for (int i = 0; i < g_nck; i++) {
        cookie_t *c = &g_ck[i];
        if (c->secure && !https) continue;
        if (c->host_only ? strcmp(u->host, c->domain) : !domain_match(u->host, c->domain)) continue;
        if (!path_match(u->path, c->path)) continue;
        size_t need = strlen(c->name) + 1 + strlen(c->value) + 2;
        if (o + need + 1 > cap) break;
        o += (size_t)snprintf(out + o, cap - o, "%s%s=%s", o ? "; " : "", c->name, c->value);
    }
    return (int)o;
}

void cookies_clear(void) { while (g_nck) drop(g_nck - 1); }
int cookies_count(void) { return g_nck; }
