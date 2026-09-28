// SmolOS Server — the web admin's API (/webapi/...).
//
// Sign-in: Administrators only. A session is a random 256-bit token in an
// HttpOnly, SameSite=Strict cookie (Secure on HTTPS), tied to the
// browser's address, ending after g_cfg.timeout_min idle minutes or 24
// hours; every change also needs the session's CSRF token in the
// X-CSRF-Token header, and a browser's Origin must be this server. After
// g_cfg.attempts failed sign-ins from one address that address waits
// g_cfg.pause_min minutes.
//
// Everything a signed-in Administrator does runs as that account
// (plat_become): the kernel checks it exactly as it checks the desktop.
// Settings go through the Terminal's commands (the same code the desktop
// and SSH use) or the programs' settings files.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wa.h"
#include "smolos/version.h"

#define MAX_SESS     16
#define SESS_MAX_MS  (24ull * 3600 * 1000)
#define LOG_DIR      "/system/logs"
#define LOG_FILE     LOG_DIR "/system.log"

char g_my_name[32];
static session_t g_sess[MAX_SESS];
int cert_init(void);
void wa_close_tls_all(void);
int wa_https_listening(void);
extern int g_https_ok;
void api_files(conn_t *c, session_t *s, const char *what);
int  api_files_plan(conn_t *c, session_t *s);
void api_files_done(conn_t *c);
void api_settings_get(conn_t *c, session_t *s);
void api_settings_set(conn_t *c, session_t *s);
void api_users(conn_t *c, session_t *s);
void api_export(conn_t *c, session_t *s);
void api_import(conn_t *c, session_t *s);

// ---------------------------------------------------------------- helpers
static uint64_t now_ms(void) { return plat_ms(); }

int api_setup_done(void) { return plat_account(8 /* SMOL_ACCT_STATE */, 0, 0, 0, 0) == 0; }
static int accounts_damaged(void) { return plat_account(8, 0, 0, 0, 0) == 2; }

// "https://host:port" of a browser must be the host and port it asked for
// (a page on another port of this host is another site)
static int origin_ok(conn_t *c) {
    const char *o = c->rq.origin;
    if (!o[0]) return 1;                             // not a browser, or a same-origin GET
    const char *want = c->tls ? "https://" : "http://";
    size_t wl = strlen(want);
    if (strncmp(o, want, wl)) return 0;
    char host[128];
    size_t k = 0;
    const char *p = o + wl;
    while (*p && *p != ':' && *p != '/' && k + 1 < sizeof(host)) host[k++] = *p++;
    host[k] = 0;
    int dflt = c->tls ? 443 : 80, port = dflt;
    if (*p == ':') {
        uint64_t v;
        char digits[8];
        size_t n = 0;
        for (p++; *p && *p != '/' && n + 1 < sizeof(digits); ) digits[n++] = *p++;
        digits[n] = 0;
        if (*p && *p != '/') return 0;
        if (n) { if (parse_u64(digits, &v) < 0 || v > 65535) return 0; port = (int)v; }
    }
    return ieq(host, c->rq.host) && port == (c->rq.host_port ? c->rq.host_port : dflt);
}

char g_sid_name[24];

// one of the cookie's values
static session_t *session_of(conn_t *c, const char *tok, uint64_t now) {
    for (int i = 0; i < MAX_SESS; i++) {
        session_t *s = &g_sess[i];
        if (!s->used || !ct_eq(s->token, tok)) continue;
        // the cookie from another address: refused, and the real session goes on
        if (s->ip != c->ip) return 0;
        plat_user_t u;
        if (now - s->last > (uint64_t)g_cfg.timeout_min * 60000 || now - s->created > SESS_MAX_MS ||
            plat_user(s->user, &u) < 0 || u.uid != s->uid || !u.admin) {
            wa_log("the sign-in of '%s' ended (%s)", s->user, now - s->last > (uint64_t)g_cfg.timeout_min * 60000 ? "idle" :
                   now - s->created > SESS_MAX_MS ? "24 hours" : "the account changed");
            memset(s, 0, sizeof(*s));
            return 0;
        }
        s->last = now;
        return s;
    }
    return 0;
}
session_t *session_find(conn_t *c) {
    uint64_t now = now_ms();
    for (int k = 0; k < c->rq.nsid; k++) {
        session_t *s = session_of(c, c->rq.sid[k], now);
        if (s) return s;
    }
    return 0;
}
static int sessions_count(void) { int n = 0; for (int i = 0; i < MAX_SESS; i++) n += g_sess[i].used; return n; }

// a signed-in Administrator; for changes also the CSRF token. 0 = answered.
static session_t *need_session(conn_t *c, int change) {
    session_t *s = session_find(c);
    if (!s) { resp_err(c, 401, "Your sign-in has ended. Please sign in again."); return 0; }
    if (change && (!ct_eq(c->rq.csrf, s->csrf) || !origin_ok(c))) { resp_err(c, 403, "The request was refused (bad or missing CSRF token)."); return 0; }
    return s;
}

// ---------------------------------------------------------------- failed sign-ins
typedef struct { uint32_t ip; int fails; uint64_t first, until; } fail_t;
static fail_t g_fail[32];
static fail_t *fail_of(uint32_t ip, int make) {
    fail_t *free_slot = 0, *oldest = &g_fail[0];
    for (int i = 0; i < 32; i++) {
        if (g_fail[i].ip == ip && (g_fail[i].fails || g_fail[i].until)) return &g_fail[i];
        if (!g_fail[i].fails && !g_fail[i].until && !free_slot) free_slot = &g_fail[i];
        if (g_fail[i].first < oldest->first) oldest = &g_fail[i];
    }
    if (!make) return 0;
    fail_t *f = free_slot ? free_slot : oldest;
    memset(f, 0, sizeof(*f));
    f->ip = ip;
    return f;
}
static int blocked_for(uint32_t ip) {             // seconds left, 0 = may try
    fail_t *f = fail_of(ip, 0);
    uint64_t now = now_ms();
    if (!f) return 0;
    if (f->until > now) return (int)((f->until - now) / 1000) + 1;
    if (f->until && f->until <= now) memset(f, 0, sizeof(*f));
    return 0;
}
static void note_failure(uint32_t ip, const char *user) {
    uint64_t now = now_ms(), window = (uint64_t)g_cfg.pause_min * 60000;
    fail_t *f = fail_of(ip, 1);
    if (!f->fails || now - f->first > window) { f->fails = 0; f->first = now; }
    f->fails++;
    char ips[20];
    ip_str(ip, ips, sizeof(ips));
    wa_log("sign-in failed for '%s' from %s (%d of %d)", user, ips, f->fails, g_cfg.attempts);
    if (f->fails >= g_cfg.attempts) {
        f->until = now + window;
        wa_log("%s is paused for %d minute%s after %d failed sign-ins", ips, g_cfg.pause_min, g_cfg.pause_min == 1 ? "" : "s", f->fails);
    }
}

// ---------------------------------------------------------------- samples (Resource Monitor)
#define NSAMP 300                          // 10 minutes at 2 s
typedef struct { uint32_t seq; uint64_t t; int cpu; uint64_t mem_used, mem_total, rx, tx, dr, dw; uint32_t conns;
                 uint8_t ncores, core[8]; } sample_t;          // v5.6 Phase 5: each core's use (percent)
static sample_t g_samp[NSAMP];
static uint32_t g_samp_seq;
static plat_stats_t g_last_st;
static int g_have_last;
static uint64_t g_last_sample_ms;
static int g_cpu_now;

static uint64_t delta(uint64_t now, uint64_t before) { return now >= before ? now - before : 0; }
static void sample(uint64_t now) {
    plat_stats_t st;
    plat_stats(&st);
    if (g_have_last) {
        uint64_t dt = delta(st.ticks, g_last_st.ticks);
        if (dt) {
            uint64_t di = delta(st.idle_ticks, g_last_st.idle_ticks);
            sample_t *s = &g_samp[g_samp_seq % NSAMP];
            s->seq = ++g_samp_seq;
            s->t = st.boot_unix + st.ticks / 100;
            s->cpu = (int)(100 - (di >= dt ? 100 : di * 100 / dt));
            s->mem_total = st.mem_total;
            s->mem_used = st.mem_total > st.mem_free ? st.mem_total - st.mem_free : 0;
            s->rx = delta(st.net_rx_bytes, g_last_st.net_rx_bytes) * 100 / dt;     // bytes per second
            s->tx = delta(st.net_tx_bytes, g_last_st.net_tx_bytes) * 100 / dt;
            s->dr = delta(st.disk_read_sectors, g_last_st.disk_read_sectors) * 512 * 100 / dt;
            s->dw = delta(st.disk_write_sectors, g_last_st.disk_write_sectors) * 512 * 100 / dt;
            s->conns = st.tcp_conns;
            s->ncores = (uint8_t)(st.cores > 8 ? 8 : st.cores);
            for (int k = 0; k < s->ncores; k++) {
                uint64_t da = delta(st.core_all[k], g_last_st.core_all[k]), db = delta(st.core_busy[k], g_last_st.core_busy[k]);
                s->core[k] = (uint8_t)(da ? (db >= da ? 100 : db * 100 / da) : 0);
            }
            g_cpu_now = s->cpu;
        }
    }
    g_last_st = st;
    g_have_last = 1;
    g_last_sample_ms = now;
}

// ---------------------------------------------------------------- the log (Log Center)
#define NLOG 2000
typedef struct { uint32_t seq; uint64_t t; char src[16]; char text[200]; } logent_t;
static logent_t *g_log;
static uint32_t g_log_seq;
static uint64_t g_klog_pos;

static void civil(uint64_t t, char *out, size_t cap) {
    int64_t days = (int64_t)(t / 86400);
    uint32_t sod = (uint32_t)(t % 86400);
    int64_t z = days + 719468, era = z / 146097, doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    int d = (int)(doy - (153 * mp + 2) / 5 + 1), m = (int)(mp < 10 ? mp + 3 : mp - 9);
    if (m <= 2) y++;
    snprintf(out, cap, "%04d-%02d-%02d %02u:%02u:%02u", (int)y, m, d, sod / 3600, sod / 60 % 60, sod % 60);
}

static void log_add(uint64_t t, const char *src, const char *text, int persist) {
    if (!g_log) return;
    logent_t *e = &g_log[g_log_seq % NLOG];
    e->seq = ++g_log_seq;
    e->t = t;
    snprintf(e->src, sizeof(e->src), "%s", src);
    snprintf(e->text, sizeof(e->text), "%s", text);
    if (persist) {
        char ts[24], line[260];
        civil(t, ts, sizeof(ts));
        snprintf(line, sizeof(line), "%s\t%s\t%s\n", ts, src, text);
        plat_append_file(LOG_FILE, line, 1024 * 1024);
    }
}

// "[tag] text" -> tag and text
static void split_src(const char *line, char *src, size_t cap, const char **text) {
    *text = line;
    src[0] = 0;
    if (line[0] != '[') { snprintf(src, cap, "kernel"); return; }
    const char *e = strchr(line, ']');
    if (!e || e - line > 20) { snprintf(src, cap, "kernel"); return; }
    size_t n = (size_t)(e - line - 1);
    if (n >= cap) n = cap - 1;
    memcpy(src, line + 1, n);
    src[n] = 0;
    *text = e + 1;
    while (**text == ' ') (*text)++;
}

// earlier starts: the end of system.log on the disk
static void log_load_disk(void) {
    static char buf[128 * 1024];
    long n = plat_read_file(LOG_FILE, buf, sizeof(buf) - 1);
    if (n <= 0) return;
    plat_stat_t st;
    if (plat_stat(LOG_FILE, &st) == 0 && st.size > (uint64_t)n) {
        // only the end is wanted: read the last part
        int fd = plat_open(LOG_FILE, PLAT_O_RDONLY);
        if (fd >= 0) { n = plat_pread(fd, buf, sizeof(buf) - 1, st.size - (sizeof(buf) - 1)); plat_fclose(fd); }
        if (n <= 0) return;
    }
    buf[n] = 0;
    char *p = buf;
    if (st.size > (uint64_t)n) { char *nl = strchr(p, '\n'); if (!nl) return; p = nl + 1; }   // a cut first line
    char *save = 0;
    for (char *ln = strtok_r(p, "\n", &save); ln; ln = strtok_r(0, "\n", &save)) {
        char *t1 = strchr(ln, '\t');
        if (!t1) continue;
        *t1 = 0;
        char *t2 = strchr(t1 + 1, '\t');
        if (!t2) continue;
        *t2 = 0;
        int y, mo, d, h, mi, s;
        if (sscanf(ln, "%d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &s) != 6) continue;
        // days from civil (Howard Hinnant)
        int yy = y - (mo <= 2);
        int era = (yy >= 0 ? yy : yy - 399) / 400;
        unsigned yoe = (unsigned)(yy - era * 400);
        unsigned doy = (unsigned)((153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1);
        unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
        int64_t days = (int64_t)era * 146097 + (int64_t)doe - 719468;
        uint64_t t = (uint64_t)(days * 86400 + h * 3600 + mi * 60 + s);
        log_add(t, t1 + 1, t2 + 1, 0);
    }
    log_add(g_last_st.boot_unix ? g_last_st.boot_unix : plat_unix_time(), "webadmin", "---- the server started ----", 1);
}

static void log_pull(void) {
    static char buf[32768];
    for (int rounds = 0; rounds < 8; rounds++) {
        long n = plat_klog(&g_klog_pos, buf, sizeof(buf) - 1);
        if (n <= 0) return;
        buf[n] = 0;
        char *save = 0;
        for (char *ln = strtok_r(buf, "\n", &save); ln; ln = strtok_r(0, "\n", &save)) {
            char *tab = strchr(ln, '\t');
            if (!tab) continue;
            *tab = 0;
            uint64_t ticks = 0;
            if (parse_u64(ln, &ticks) < 0) continue;
            const char *text;
            char src[16];
            split_src(tab + 1, src, sizeof(src), &text);
            if (!text[0]) continue;
            log_add(g_last_st.boot_unix + ticks / 100, src, text, 1);
        }
        if (n < (long)sizeof(buf) - 1) return;
    }
}

// ---------------------------------------------------------------- once a second
void api_tick(uint64_t now) {
    if (now - g_last_sample_ms >= 2000 || !g_have_last) sample(now);
    log_pull();
}

void api_init(void) {
    g_log = (logent_t *)calloc(NLOG, sizeof(logent_t));
    plat_mkdir(LOG_DIR);
    sample(now_ms());
    log_load_disk();
    // the kernel's log from this start (it is older than our first pull)
    g_klog_pos = 0;
    log_pull();
}

// ---------------------------------------------------------------- small JSON pieces
static void json_ip(bb_t *b, const char *k, uint32_t ip) { char s[20]; ip_str(ip, s, sizeof(s)); bb_json_kv(b, k, ip ? s : ""); }

// run one Terminal command as the signed-in Administrator
static long shell_as(session_t *s, const char *line, char *out, size_t cap) {
    char cwd[260] = "/";
    uint32_t old = plat_become(s ? s->uid : PLAT_UID_SYSTEM);
    long n = plat_shell(line, out, cap, cwd);
    plat_become(old);
    if (n < 0) n = 0;
    if ((size_t)n >= cap) n = (long)cap - 1;
    out[n] = 0;
    return n;
}
// "key=value" lines of a command's answer -> JSON members
static void kv_lines_json(bb_t *b, const char *text) {
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        const char *eq = memchr(p, '=', len);
        if (eq && eq > p && (size_t)(eq - p) < 48 && len < 400) {
            char k[48], v[400];
            memcpy(k, p, (size_t)(eq - p)); k[eq - p] = 0;
            size_t vl = len - (size_t)(eq - p) - 1;
            memcpy(v, eq + 1, vl); v[vl] = 0;
            bb_json_kv(b, k, v);
        }
        if (!nl) break;
        p = nl + 1;
    }
}

// ---------------------------------------------------------------- /webapi/state (no sign-in)
static void api_state(conn_t *c) {
    plat_identity_t id;
    plat_identity(&id);
    session_t *s = session_find(c);
    bb_t b = { 0 };
    bb_str(&b, "{");
    bb_json_ki(&b, "setup", api_setup_done());
    bb_json_ki(&b, "damaged", accounts_damaged());
    plat_stats_t st;                                  // v5.5: no IDE disk = C: in memory
    plat_stats(&st);
    bb_json_ki(&b, "ramdisk", !st.vol_on_disk);
    bb_json_kv(&b, "name", id.computer);
    bb_json_kv(&b, "version", SMOLOS_VERSION_STR);
    bb_json_ki(&b, "secure", c->tls);
    bb_json_ki(&b, "http_port", g_cfg.http_port);
    bb_json_ki(&b, "https_port", g_cfg.https_port);
    bb_json_ki(&b, "https_ready", g_https_ok && wa_https_listening());
    json_ip(&b, "ip", id.ip);
    if (s) { bb_json_kv(&b, "user", s->user); bb_json_kv(&b, "csrf", s->csrf); bb_json_ki(&b, "timeout", g_cfg.timeout_min); }
    bb_json_end(&b, '}');
    resp_json(c, 200, &b);
}

// ---------------------------------------------------------------- /webapi/setup
static int name_ok(const char *n) {
    size_t l = strlen(n);
    if (l < 1 || l > 15 || n[0] == '-' || n[l - 1] == '-') return 0;
    for (size_t i = 0; i < l; i++) { char ch = n[i]; if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-')) return 0; }
    return 1;
}
static const char *acct_err(long r) {
    switch (r) {
    case -1: return "The password is incorrect.";
    case -3: return "Only an Administrator can do that.";
    case -4: return "That name or password cannot be used (names: 1-20 letters, digits, '.', '_' or '-').";
    case -5: return "There is already an account with that name.";
    case -6: return "There must always be at least one Administrator.";
    case -7: return "The account list could not be saved.";
    case -8: return "There are already 16 accounts.";
    case -9: return "There is no such account.";
    case -10: return "You cannot remove the account you are signed in with.";
    case -11: return "The account list is damaged.";
    }
    return "Something went wrong.";
}
static void api_setup(conn_t *c) {
    if (!origin_ok(c)) { resp_err(c, 403, "The request came from another site."); return; }
    if (api_setup_done()) { resp_err(c, 409, "This server is already set up."); return; }
    const char *body = c->body.p ? c->body.p : "";
    char name[40], user[40], pw[132], pw2[132];
    if (form_get(body, "name", name, sizeof(name)) != 1 || form_get(body, "user", user, sizeof(user)) != 1 ||
        form_get(body, "password", pw, sizeof(pw)) != 1) { resp_err(c, 400, "Please fill in every field."); return; }
    if (form_get(body, "confirm", pw2, sizeof(pw2)) == 1 && strcmp(pw, pw2)) { resp_err(c, 400, "The passwords do not match."); return; }
    if (!name_ok(name)) { resp_err(c, 400, "The server name must be 1 to 15 letters, digits or '-' (not first or last)."); return; }
    if (strlen(pw) < 8) { resp_err(c, 400, "The password must have at least 8 characters."); return; }
    long uid = plat_account(0 /* SETUP */, user, pw, name, 0);
    memset(pw, 0, sizeof(pw)); memset(pw2, 0, sizeof(pw2));
    if (uid < 0) { resp_err(c, 400, acct_err(uid)); return; }
    char ips[20];
    ip_str(c->ip, ips, sizeof(ips));
    wa_log("the server was set up from %s: name '%s', Administrator '%s'", ips, name, user);
    // the packages ticked in the wizard, switched on as the new Administrator
    session_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.uid = (uint32_t)uid;
    static const struct { const char *field, *cmd; } pk[] = {
        { "ssh", "services ssh on" }, { "smb", "services smb on" }, { "web", "services http on" }, { "https", "services https on" }, { "ntp", "services ntp on" },
    };
    char out[512];
    for (size_t i = 0; i < sizeof(pk) / sizeof(pk[0]); i++) if (form_int(body, pk[i].field, 0) == 1) shell_as(&tmp, pk[i].cmd, out, sizeof(out));
    // a certificate for the new name, before the browser comes to HTTPS
    wa_close_tls_all();
    g_https_ok = cert_init() == 0;
    plat_identity_t id;
    plat_identity(&id);
    bb_t b = { 0 };
    bb_str(&b, "{\"ok\":true,");
    bb_json_kv(&b, "name", id.computer);
    bb_json_ki(&b, "https_port", g_cfg.https_port);
    bb_json_end(&b, '}');
    resp_json(c, 200, &b);
}

// ---------------------------------------------------------------- /webapi/login, /logout
static void api_login(conn_t *c) {
    if (!origin_ok(c)) { resp_err(c, 403, "The request came from another site."); return; }
    if (!api_setup_done()) { resp_err(c, 409, "This server is not set up yet."); return; }
    int wait = blocked_for(c->ip);
    if (wait) {
        char m[120];
        snprintf(m, sizeof(m), "Too many failed sign-ins. Try again in %d minute%s.", (wait + 59) / 60, (wait + 59) / 60 == 1 ? "" : "s");
        resp_err(c, 429, m);
        return;
    }
    const char *body = c->body.p ? c->body.p : "";
    char user[40], pw[132];
    if (form_get(body, "user", user, sizeof(user)) != 1 || form_get(body, "password", pw, sizeof(pw)) != 1 || !user[0]) {
        resp_err(c, 400, "Type your user name and password.");
        return;
    }
    int uid = plat_auth(user, pw);
    memset(pw, 0, sizeof(pw));
    if (uid == -2) { note_failure(c->ip, user); resp_err(c, 401, "This account has no password and cannot sign in over the network."); return; }
    if (uid < 0) { note_failure(c->ip, user); resp_err(c, 401, "The account or password is incorrect."); return; }
    plat_user_t u;
    if (plat_user(user, &u) < 0 || !u.admin) {
        char ips[20]; ip_str(c->ip, ips, sizeof(ips));
        wa_log("'%s' (a Standard user) tried to sign in from %s: Administrators only", user, ips);
        resp_err(c, 403, "Only Administrators can sign in to SmolOS Server.");
        return;
    }
    fail_t *f = fail_of(c->ip, 0);
    if (f) memset(f, 0, sizeof(*f));
    // a free slot, else the least recently used session
    session_t *s = 0;
    for (int i = 0; i < MAX_SESS && !s; i++) if (!g_sess[i].used) s = &g_sess[i];
    if (!s) { s = &g_sess[0]; for (int i = 1; i < MAX_SESS; i++) if (g_sess[i].last < s->last) s = &g_sess[i]; }
    memset(s, 0, sizeof(*s));
    s->used = 1;
    rand_hex(s->token, 32);
    rand_hex(s->csrf, 32);
    s->uid = u.uid;
    snprintf(s->user, sizeof(s->user), "%s", u.name);
    s->ip = c->ip;
    s->created = s->last = now_ms();
    char ips[20];
    ip_str(c->ip, ips, sizeof(ips));
    wa_log("'%s' signed in from %s%s", u.name, ips, c->tls ? "" : " (not encrypted)");
    bb_t b = { 0 };
    bb_str(&b, "{\"ok\":true,");
    bb_json_kv(&b, "user", s->user);
    bb_json_kv(&b, "csrf", s->csrf);
    bb_json_ki(&b, "timeout", g_cfg.timeout_min);
    bb_json_end(&b, '}');
    char hdr[256];
    snprintf(hdr, sizeof(hdr), "Set-Cookie: %s=%s; Path=/; HttpOnly; SameSite=Strict%s\r\nCache-Control: no-store\r\n",
             g_sid_name, s->token, c->tls ? "; Secure" : "");
    resp_begin(c, 200, "application/json; charset=utf-8", b.n, hdr);
    bb_put(&c->out, b.p, b.n);
    bb_free(&b);
}
static void api_logout(conn_t *c) {
    session_t *s = session_find(c);
    if (s && !ct_eq(c->rq.csrf, s->csrf)) { resp_err(c, 403, "bad CSRF token"); return; }
    if (s) { wa_log("'%s' signed out", s->user); memset(s, 0, sizeof(*s)); }
    const char *b = "{\"ok\":true}";
    char hdr[160];
    snprintf(hdr, sizeof(hdr), "Set-Cookie: %s=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict\r\nCache-Control: no-store\r\n", g_sid_name);
    resp_begin(c, 200, "application/json; charset=utf-8", strlen(b), hdr);
    bb_str(&c->out, b);
}

// ---------------------------------------------------------------- dashboard / Info Center
static void api_info(conn_t *c, session_t *s) {
    plat_identity_t id;
    plat_identity(&id);
    plat_stats_t st;
    plat_stats(&st);
    char tbuf[32], out[4096];
    plat_time_str(tbuf, sizeof(tbuf));
    bb_t b = { 0 };
    bb_str(&b, "{");
    bb_json_kv(&b, "name", id.computer);
    bb_json_kv(&b, "version", SMOLOS_VERSION_STR);
    bb_json_kv(&b, "edition", st.edition ? "Server" : "Desktop Edition");
    bb_json_kv(&b, "cpu", st.cpu);
    bb_json_ki(&b, "cores", st.cores);                  // v5.6
    bb_json_kv(&b, "time", tbuf);
    bb_json_ki(&b, "uptime", (long long)(st.ticks / 100));
    bb_json_ki(&b, "cpu_use", g_cpu_now);
    bb_json_ki(&b, "mem_total", (long long)st.mem_total);
    bb_json_ki(&b, "mem_used", (long long)(st.mem_total > st.mem_free ? st.mem_total - st.mem_free : 0));
    bb_json_ki(&b, "heap_used", (long long)st.heap_used);
    bb_json_ki(&b, "mem_cache", (long long)st.mem_cache);             // v5.6 Phase 6
    bb_json_ki(&b, "mem_programs", (long long)st.mem_programs);
    bb_json_ki(&b, "mem_free", (long long)(st.mem_free > st.mem_cache ? st.mem_free - st.mem_cache : 0));
    bb_json_ki(&b, "swap_total", (long long)st.swap_total);
    bb_json_ki(&b, "swap_used", (long long)st.swap_used);
    shell_as(s, "swap", out, sizeof(out));
    { char *nl = strchr(out, '\n'); if (nl) *nl = 0; }
    bb_json_kv(&b, "swap_text", strncmp(out, "swap: ", 6) ? "" : out + 6);
    bb_json_ki(&b, "vol_total", (long long)st.vol_total);
    bb_json_ki(&b, "vol_free", (long long)st.vol_free);
    bb_json_ki(&b, "ramdisk", !st.vol_on_disk);
    bb_json_ki(&b, "procs", st.procs);
    bb_json_ki(&b, "tasks", st.tasks);
    bb_json_ki(&b, "tcp_conns", st.tcp_conns);
    bb_json_ki(&b, "desktop", st.desktop);
    bb_json_ki(&b, "sessions", sessions_count());
    bb_json_kv(&b, "cert_fp", g_cert_fp);
    bb_json_ki(&b, "https_port", g_cfg.https_port);
    bb_json_ki(&b, "http_port", g_cfg.http_port);
    int nacc = 0;
    plat_user_t u;
    while (plat_user_at(nacc, &u) == 0 && nacc < 64) nacc++;
    bb_json_ki(&b, "accounts", nacc);
    bb_str(&b, "\"net\":{");
    shell_as(s, "net config", out, sizeof(out));
    kv_lines_json(&b, out);
    bb_json_end(&b, '}');
    bb_str(&b, ",\"cores_cfg\":{");                  // v5.6 Phase 5: each core's mode and roles
    shell_as(s, "cpu config", out, sizeof(out));
    kv_lines_json(&b, out);
    bb_json_end(&b, '}');
    bb_str(&b, ",\"services\":{");
    shell_as(s, "services config", out, sizeof(out));
    kv_lines_json(&b, out);
    bb_json_end(&b, '}');
    bb_str(&b, ",\"volc\":{");                       // v5.7: C:'s file system (exFAT, FAT32) and disk (IDE, SATA)
    shell_as(s, "volume c", out, sizeof(out));
    kv_lines_json(&b, out);
    bb_json_end(&b, '}');
    bb_json_end(&b, '}');
    resp_json(c, 200, &b);
}

// ---------------------------------------------------------------- Resource Monitor
static void api_stats(conn_t *c) {
    char v[24];
    uint32_t since = 0;
    if (form_get(c->rq.query, "since", v, sizeof(v)) == 1) since = (uint32_t)strtoul(v, 0, 10);
    bb_t b = { 0 };
    bb_fmt(&b, "{\"seq\":%u,\"cpu\":%d,\"samples\":[", g_samp_seq, g_cpu_now);
    uint32_t first = g_samp_seq > NSAMP ? g_samp_seq - NSAMP + 1 : 1;
    if (since + 1 > first) first = since + 1;
    for (uint32_t q = first; q <= g_samp_seq; q++) {
        sample_t *s = &g_samp[(q - 1) % NSAMP];
        if (s->seq != q) continue;
        bb_fmt(&b, "[%u,%lu,%d,%lu,%lu,%lu,%lu,%lu,%lu,%u,[", s->seq, (unsigned long)s->t, s->cpu, (unsigned long)s->mem_used,
               (unsigned long)s->mem_total, (unsigned long)s->rx, (unsigned long)s->tx, (unsigned long)s->dr, (unsigned long)s->dw, s->conns);
        for (int k = 0; k < s->ncores; k++) bb_fmt(&b, k ? ",%u" : "%u", s->core[k]);    // v5.6 Phase 5: the 11th: each core
        bb_str(&b, "]],");
    }
    bb_json_end(&b, ']');
    bb_str(&b, "}");
    resp_json(c, 200, &b);
}

// ---------------------------------------------------------------- Log Center
static void api_log(conn_t *c) {
    char v[40], src[16] = "", q[80] = "";
    uint32_t since = 0;
    if (form_get(c->rq.query, "since", v, sizeof(v)) == 1) since = (uint32_t)strtoul(v, 0, 10);
    form_get(c->rq.query, "src", src, sizeof(src));
    form_get(c->rq.query, "q", q, sizeof(q));
    long limit = form_int(c->rq.query, "limit", 500);
    if (limit < 1 || limit > NLOG) limit = 500;
    bb_t b = { 0 };
    bb_fmt(&b, "{\"seq\":%u,\"entries\":[", g_log_seq);
    uint32_t first = g_log_seq > NLOG ? g_log_seq - NLOG + 1 : 1;
    if (since + 1 > first) first = since + 1;
    // newest `limit` matching entries, oldest first
    uint32_t start = first, found = 0;
    for (uint32_t k = g_log_seq; k >= first && k > 0; k--) {
        logent_t *e = &g_log[(k - 1) % NLOG];
        if (e->seq != k) break;
        if (src[0] && !ieq(e->src, src)) continue;
        if (q[0] && !strstr(e->text, q) && !strstr(e->src, q)) continue;
        start = k;
        if (++found >= (uint32_t)limit) break;
    }
    for (uint32_t k = found ? start : g_log_seq + 1; k <= g_log_seq; k++) {
        logent_t *e = &g_log[(k - 1) % NLOG];
        if (e->seq != k) continue;
        if (src[0] && !ieq(e->src, src)) continue;
        if (q[0] && !strstr(e->text, q) && !strstr(e->src, q)) continue;
        char ts[24];
        civil(e->t, ts, sizeof(ts));
        bb_fmt(&b, "[%u,", e->seq);
        bb_json_str(&b, ts);
        bb_str(&b, ",");
        bb_json_str(&b, e->src);
        bb_str(&b, ",");
        bb_json_str(&b, e->text);
        bb_str(&b, "],");
    }
    bb_json_end(&b, ']');
    bb_str(&b, "}");
    resp_json(c, 200, &b);
}

// ---------------------------------------------------------------- Terminal
static void api_shell(conn_t *c, session_t *s) {
    char line[520], cwd[260];
    const char *body = c->body.p ? c->body.p : "";
    if (form_get(body, "line", line, sizeof(line)) != 1) { resp_err(c, 400, "no command"); return; }
    if (form_get(body, "cwd", cwd, sizeof(cwd)) != 1 || cwd[0] != '/') snprintf(cwd, sizeof(cwd), "/Users/%s", s->user);
    if (strlen(line) > 500) { resp_err(c, 400, "the command is too long"); return; }
    static char out[65536];
    uint32_t old = plat_become(s->uid);
    long n = plat_shell(line, out, sizeof(out) - 1, cwd);
    plat_become(old);
    if (n < 0) n = 0;
    out[n] = 0;
    bb_t b = { 0 };
    bb_str(&b, "{\"out\":");
    bb_json_str(&b, out);
    bb_str(&b, ",\"cwd\":");
    bb_json_str(&b, cwd);
    bb_str(&b, "}");
    resp_json(c, 200, &b);
}

// ---------------------------------------------------------------- power
static void api_power(conn_t *c, session_t *s) {
    char op[16];
    const char *body = c->body.p ? c->body.p : "";
    if (form_get(body, "op", op, sizeof(op)) != 1 || (strcmp(op, "shutdown") && strcmp(op, "restart"))) { resp_err(c, 400, "op: shutdown or restart"); return; }
    wa_log("'%s' chose %s", s->user, !strcmp(op, "restart") ? "Restart" : "Shut down");
    c->after = !strcmp(op, "restart") ? AFTER_RESTART : AFTER_SHUTDOWN;
    c->body_uid = s->uid;
    c->keep = 0;
    resp_ok(c);
}

// ---------------------------------------------------------------- routing
// After the head of a request with a body: where the body goes.
int api_body_plan(conn_t *c) {
    const char *p = c->rq.path;
    if (!strcmp(p, "/webapi/upload")) {
        session_t *s = need_session(c, 1);
        if (!s) return -1;
        c->sess = s;
        return api_files_plan(c, s);
    }
    if (!strcmp(p, "/webapi/update")) {                 // v5.5: an update file
        session_t *s = need_session(c, 1);
        if (!s) return -1;
        c->sess = s;
        return api_update_plan(c, s);
    }
    if (c->rq.clen > 256 * 1024) { c->keep = 0; resp_err(c, 413, "The request is too large."); return -1; }
    c->body_mode = BM_MEM;
    c->body_max = (size_t)c->rq.clen;
    return 0;
}
void api_body_done(conn_t *c) { if (c->body_update) api_update_done(c); else api_files_done(c); }

void api_route(conn_t *c) {
    const char *p = c->rq.path + 8;                 // after "/webapi/"
    int get = !strcmp(c->rq.method, "GET"), post = !strcmp(c->rq.method, "POST");
    if (!get && !post) { c->keep = 0; resp_err(c, 405, "method not allowed"); return; }
    if (get && !strcmp(p, "state")) { api_state(c); return; }
    if (post && !strcmp(p, "setup")) { api_setup(c); return; }
    if (post && !strcmp(p, "login")) { api_login(c); return; }
    if (post && !strcmp(p, "logout")) { api_logout(c); return; }
    session_t *s = need_session(c, post);
    if (!s) return;
    if (get && !strcmp(p, "info")) api_info(c, s);
    else if (get && !strcmp(p, "stats")) api_stats(c);
    else if (get && !strcmp(p, "log")) api_log(c);
    else if (post && !strcmp(p, "shell")) api_shell(c, s);
    else if (post && !strcmp(p, "power")) api_power(c, s);
    else if (post && !strcmp(p, "update/apply")) api_update_apply(c, s);
    else if (post && !strcmp(p, "update/discard")) api_update_discard(c, s);
    else if (get && !strcmp(p, "settings")) api_settings_get(c, s);
    else if (post && !strcmp(p, "settings")) api_settings_set(c, s);
    else if (!strcmp(p, "users")) api_users(c, s);
    else if (get && !strcmp(p, "export")) api_export(c, s);
    else if (!strncmp(p, "files", 5) || !strncmp(p, "download", 8) || !strncmp(p, "upload", 6) || !strncmp(p, "import", 6)) api_files(c, s, p);
    else resp_err(c, 404, "no such function");
}
