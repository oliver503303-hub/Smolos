// SmolOS Web Browser — HTTPS through BearSSL (lib/bearssl).
//
// TLS 1.2 only (BearSSL has no 1.3), ECDHE or RSA key exchange with
// AES-GCM, ChaCha20-Poly1305 or AES-CBC-SHA2/SHA1; no 3DES, no RC4, no
// TLS 1.0/1.1. The server certificate is checked by BearSSL's
// br_x509_minimal engine against Mozilla's root list (roots.c, from
// lib/certs/cacert.pem) plus any certificates the user put into
// C:\system\certs; the date comes from the RTC, the host name from the
// URL (SNI + name check). A thin wrapper around the X.509 engine keeps a
// copy of the server's certificate so the error page can show its
// fingerprint and, if the user says so, trust it ("Always trust" pins it
// for that host name in the user's own C:\Users\<name>\.browser;
// "Continue" trusts it for this window only).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <bearssl.h>
#include "browser.h"

extern const br_x509_trust_anchor smol_roots[];
extern const size_t smol_roots_num;

tls_info_t tls_last;

// ---------------------------------------------------------------
// Trust anchors: built-in + C:\system\certs
// ---------------------------------------------------------------
static br_x509_trust_anchor *g_ta;       // built-in copied first, then extra
static size_t g_nta, g_capta;
static int g_extra;

static void free_extra(void) {
    for (size_t i = smol_roots_num; i < g_nta; i++) {
        free(g_ta[i].dn.data);
        if (g_ta[i].pkey.key_type == BR_KEYTYPE_RSA) { free(g_ta[i].pkey.key.rsa.n); free(g_ta[i].pkey.key.rsa.e); }
        else free(g_ta[i].pkey.key.ec.q);
    }
    g_nta = smol_roots_num;
    g_extra = 0;
}

static void dn_append(void *ctx, const void *buf, size_t len) { buf_put((buf_t *)ctx, buf, len); }

static int add_der_anchor(const uint8_t *der, size_t len) {
    br_x509_decoder_context dc;
    buf_t dn = {0};
    br_x509_decoder_init(&dc, dn_append, &dn);
    br_x509_decoder_push(&dc, der, len);
    br_x509_pkey *pk = br_x509_decoder_get_pkey(&dc);
    if (!pk || br_x509_decoder_last_error(&dc) != 0 || !dn.len) { buf_free(&dn); return -1; }
    if (g_nta >= g_capta) {
        size_t nc = g_capta * 2;
        br_x509_trust_anchor *n = (br_x509_trust_anchor *)realloc(g_ta, nc * sizeof(*n));
        if (!n) { buf_free(&dn); return -1; }
        g_ta = n; g_capta = nc;
    }
    br_x509_trust_anchor *ta = &g_ta[g_nta];
    memset(ta, 0, sizeof(*ta));
    ta->dn.data = dn.p; ta->dn.len = dn.len;
    // A CA certificate anchors chains; any other certificate is trusted
    // directly (its own key must match the server's).
    ta->flags = br_x509_decoder_isCA(&dc) ? BR_X509_TA_CA : 0;
    ta->pkey.key_type = pk->key_type;
    if (pk->key_type == BR_KEYTYPE_RSA) {
        ta->pkey.key.rsa.n = malloc(pk->key.rsa.nlen); ta->pkey.key.rsa.e = malloc(pk->key.rsa.elen);
        if (!ta->pkey.key.rsa.n || !ta->pkey.key.rsa.e) { free(ta->pkey.key.rsa.n); free(ta->pkey.key.rsa.e); buf_free(&dn); return -1; }
        memcpy(ta->pkey.key.rsa.n, pk->key.rsa.n, pk->key.rsa.nlen); ta->pkey.key.rsa.nlen = pk->key.rsa.nlen;
        memcpy(ta->pkey.key.rsa.e, pk->key.rsa.e, pk->key.rsa.elen); ta->pkey.key.rsa.elen = pk->key.rsa.elen;
    } else if (pk->key_type == BR_KEYTYPE_EC) {
        ta->pkey.key.ec.curve = pk->key.ec.curve;
        ta->pkey.key.ec.q = malloc(pk->key.ec.qlen);
        if (!ta->pkey.key.ec.q) { buf_free(&dn); return -1; }
        memcpy(ta->pkey.key.ec.q, pk->key.ec.q, pk->key.ec.qlen); ta->pkey.key.ec.qlen = pk->key.ec.qlen;
    } else { buf_free(&dn); return -1; }
    g_nta++;
    g_extra++;
    return 0;
}

static void pem_append(void *ctx, const void *buf, size_t len) { buf_put((buf_t *)ctx, buf, len); }

// Every CERTIFICATE in a PEM file, or the file itself if it is DER.
static void load_cert_file(const uint8_t *data, size_t n) {
    if (n > 4 && data[0] == 0x30) { add_der_anchor(data, n); return; }
    br_pem_decoder_context pc;
    br_pem_decoder_init(&pc);
    buf_t obj = {0};
    int in_cert = 0;
    size_t off = 0;
    while (off < n) {
        size_t k = br_pem_decoder_push(&pc, data + off, n - off);
        off += k;
        switch (br_pem_decoder_event(&pc)) {
        case BR_PEM_BEGIN_OBJ:
            in_cert = !strcmp(br_pem_decoder_name(&pc), "CERTIFICATE") || !strcmp(br_pem_decoder_name(&pc), "X509 CERTIFICATE");
            obj.len = 0;
            br_pem_decoder_setdest(&pc, in_cert ? pem_append : 0, &obj);
            break;
        case BR_PEM_END_OBJ:
            if (in_cert && obj.len) add_der_anchor(obj.p, obj.len);
            in_cert = 0;
            break;
        case BR_PEM_ERROR:
            buf_free(&obj);
            return;
        default:
            if (k == 0) off = n;           // no progress: stop
            break;
        }
    }
    buf_free(&obj);
}

static void init_anchors(void) {
    if (g_ta) return;
    g_capta = smol_roots_num + 16;
    g_ta = (br_x509_trust_anchor *)malloc(g_capta * sizeof(*g_ta));
    if (!g_ta) { g_capta = 0; return; }
    memcpy(g_ta, smol_roots, smol_roots_num * sizeof(*g_ta));
    g_nta = smol_roots_num;
    tls_reload_roots();
}

static void forget_sessions(void);
void tls_reload_roots(void) {
    if (!g_ta) { init_anchors(); return; }
    free_extra();
    forget_sessions();                     // resumed sessions skip the certificate check
    DIR *d = opendir(bp_certs_dir());
    if (!d) return;
    struct dirent *e;
    int files = 0;
    while ((e = readdir(d)) && files < 64) {
        if (e->d_type == DT_DIR || e->d_name[0] == '.') continue;
        size_t l = strlen(e->d_name);
        const char *ext = l > 4 ? e->d_name + l - 4 : "";
        if (strcmp(ext, ".pem") && strcmp(ext, ".crt") && strcmp(ext, ".cer") && strcmp(ext, ".der") &&
            strcmp(ext, ".PEM") && strcmp(ext, ".CRT") && strcmp(ext, ".CER") && strcmp(ext, ".DER")) continue;
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", bp_certs_dir(), e->d_name);
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        buf_t b = {0};
        uint8_t tmp[4096];
        size_t r;
        while ((r = fread(tmp, 1, sizeof(tmp), f)) > 0 && b.len < (1u << 20)) buf_put(&b, tmp, r);
        fclose(f);
        if (b.len) load_cert_file(b.p, b.len);
        buf_free(&b);
        files++;
    }
    closedir(d);
}
int tls_roots_builtin(void) { return (int)smol_roots_num; }
int tls_roots_extra(void) { init_anchors(); return g_extra; }

// ---------------------------------------------------------------
// "Always trust" (v5.4): a pin of the exact certificate (its SHA-256) for
// the exact host name, kept per user as C:\Users\<name>\.browser\<host>.pin
// with two lines "host=..." and "sha256=...". Before v5.4 the
// certificate was added to C:\system\certs as a trust anchor: a
// self-signed certificate marked as a CA then vouched for every site,
// so one click on a hostile server's warning page let that server
// impersonate any HTTPS site later, for every user.
// ---------------------------------------------------------------
static void pin_path(const char *host, char *out, size_t cap) {
    char safe[80];
    size_t o = 0;
    for (const char *c = host; *c && o + 1 < sizeof(safe); c++)
        safe[o++] = ((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '.') ? *c : '_';
    safe[o] = 0;
    snprintf(out, cap, "%s/%s.pin", bp_pins_dir(), o ? safe : "server");
}
static void hex32(const uint8_t fp[32], char out[65]) {
    for (int i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", fp[i]);
}
static int pinned(const char *host, const uint8_t fp[32]) {
    if (!bp_pins_dir()) return 0;
    char path[512], line[320], h[HOST_MAX] = "", want[65] = "", got[65];
    pin_path(host, path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    while (fgets(line, sizeof(line), f)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (!strncmp(line, "host=", 5)) snprintf(h, sizeof(h), "%s", line + 5);
        else if (!strncmp(line, "sha256=", 7)) snprintf(want, sizeof(want), "%s", line + 7);
    }
    fclose(f);
    hex32(fp, got);
    return h[0] && !strcmp(h, host) && strlen(want) == 64 && !strcmp(want, got);
}
int tls_trust_cert(const uint8_t *der, size_t len, const char *host) {
    const char *dir = bp_pins_dir();
    if (!dir || !host || !host[0]) return -1;
    mkdir(dir, 0700);
    uint8_t fp[32];
    br_sha256_context hc;
    br_sha256_init(&hc);
    br_sha256_update(&hc, der, len);
    br_sha256_out(&hc, fp);
    char path[512], hex[65];
    pin_path(host, path, sizeof(path));
    hex32(fp, hex);
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    int ok = fprintf(f, "host=%s\nsha256=%s\n", host, hex) > 0;
    if (fclose(f) != 0) ok = 0;
    return ok ? 0 : -1;
}

// "Continue this time" exceptions: host + the certificate's SHA-256,
// this window only. Another untrusted certificate for the same host
// (someone else in the middle) still gets the warning.
static struct { char host[HOST_MAX]; uint8_t fp[32]; } g_allow[8];
void tls_untrusted_allow(const char *host, const uint8_t sha256[32]) {
    for (int i = 7; i > 0; i--) g_allow[i] = g_allow[i - 1];
    snprintf(g_allow[0].host, HOST_MAX, "%s", host);
    memcpy(g_allow[0].fp, sha256, 32);
}
static int untrusted_allowed(const char *host, const uint8_t fp[32]) {
    for (int i = 0; i < 8; i++)
        if (g_allow[i].host[0] && !strcmp(g_allow[i].host, host) && !memcmp(g_allow[i].fp, fp, 32)) return 1;
    return 0;
}

// ---------------------------------------------------------------
// X.509 wrapper: keeps the server certificate, optionally accepts an
// untrusted (but otherwise valid, matching-name, in-date) chain.
// ---------------------------------------------------------------
typedef struct {
    const br_x509_class *vtable;
    br_x509_minimal_context *inner;
    int depth;
    buf_t ee;
    unsigned err;
    const char *host;               // for the "continue this time" exceptions
} xwrap_t;

static void xw_start_chain(const br_x509_class **ctx, const char *server_name) {
    xwrap_t *x = (xwrap_t *)(void *)ctx;
    x->depth = 0; x->ee.len = 0; x->err = 0;
    x->inner->vtable->start_chain(&x->inner->vtable, server_name);
}
static void xw_start_cert(const br_x509_class **ctx, uint32_t length) {
    xwrap_t *x = (xwrap_t *)(void *)ctx;
    x->inner->vtable->start_cert(&x->inner->vtable, length);
}
static void xw_append(const br_x509_class **ctx, const unsigned char *buf, size_t len) {
    xwrap_t *x = (xwrap_t *)(void *)ctx;
    if (x->depth == 0 && x->ee.len + len <= 65536) buf_put(&x->ee, buf, len);
    x->inner->vtable->append(&x->inner->vtable, buf, len);
}
static void xw_end_cert(const br_x509_class **ctx) {
    xwrap_t *x = (xwrap_t *)(void *)ctx;
    x->inner->vtable->end_cert(&x->inner->vtable);
    x->depth++;
}
static unsigned xw_end_chain(const br_x509_class **ctx) {
    xwrap_t *x = (xwrap_t *)(void *)ctx;
    unsigned r = x->inner->vtable->end_chain(&x->inner->vtable);
    x->err = r;
    // Only "no trust anchor": the name, dates, signatures and key usage
    // were all checked and fine. Every other error stays fatal. And only
    // for the exact certificate the user accepted.
    if (r == BR_ERR_X509_NOT_TRUSTED && x->ee.len && x->host) {
        uint8_t fp[32];
        br_sha256_context h;
        br_sha256_init(&h);
        br_sha256_update(&h, x->ee.p, x->ee.len);
        br_sha256_out(&h, fp);
        if (pinned(x->host, fp)) { x->err = 0; return 0; }   // "always trust" for this host: a green padlock
        if (untrusted_allowed(x->host, fp)) return 0;          // "this time": stays red
    }
    return r;
}
static const br_x509_pkey *xw_get_pkey(const br_x509_class *const *ctx, unsigned *usages) {
    const xwrap_t *x = (const xwrap_t *)(const void *)ctx;
    return x->inner->vtable->get_pkey((const br_x509_class *const *)&x->inner->vtable, usages);
}
static const br_x509_class xwrap_vtable = {
    sizeof(xwrap_t), xw_start_chain, xw_start_cert, xw_append, xw_end_cert, xw_end_chain, xw_get_pkey
};

// ---------------------------------------------------------------
// Connection
// ---------------------------------------------------------------
struct tls_conn {
    br_ssl_client_context sc;
    br_x509_minimal_context xc;
    xwrap_t xw;
    br_name_element cn;
    char cn_buf[128];
    int fd;
    uint8_t iobuf[BR_SSL_BUFSIZE_BIDI];
};

static const uint16_t g_suites[] = {
    BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256, BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
    BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384, BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
    BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256, BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
    BR_TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256, BR_TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA256,
    BR_TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA384, BR_TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA384,
    BR_TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA, BR_TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA,
    BR_TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA, BR_TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA,
    BR_TLS_RSA_WITH_AES_128_GCM_SHA256, BR_TLS_RSA_WITH_AES_256_GCM_SHA384,
    BR_TLS_RSA_WITH_AES_128_CBC_SHA256, BR_TLS_RSA_WITH_AES_256_CBC_SHA256,
    BR_TLS_RSA_WITH_AES_128_CBC_SHA, BR_TLS_RSA_WITH_AES_256_CBC_SHA,
};

static const struct { uint16_t id; const char *name; } g_suite_names[] = {
    { BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256, "ECDHE-ECDSA AES-128-GCM" }, { BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256, "ECDHE-RSA AES-128-GCM" },
    { BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384, "ECDHE-ECDSA AES-256-GCM" }, { BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384, "ECDHE-RSA AES-256-GCM" },
    { BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256, "ECDHE-ECDSA ChaCha20-Poly1305" }, { BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256, "ECDHE-RSA ChaCha20-Poly1305" },
    { BR_TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256, "ECDHE-ECDSA AES-128-CBC-SHA256" }, { BR_TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA256, "ECDHE-RSA AES-128-CBC-SHA256" },
    { BR_TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA384, "ECDHE-ECDSA AES-256-CBC-SHA384" }, { BR_TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA384, "ECDHE-RSA AES-256-CBC-SHA384" },
    { BR_TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA, "ECDHE-ECDSA AES-128-CBC-SHA" }, { BR_TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA, "ECDHE-RSA AES-128-CBC-SHA" },
    { BR_TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA, "ECDHE-ECDSA AES-256-CBC-SHA" }, { BR_TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA, "ECDHE-RSA AES-256-CBC-SHA" },
    { BR_TLS_RSA_WITH_AES_128_GCM_SHA256, "RSA AES-128-GCM" }, { BR_TLS_RSA_WITH_AES_256_GCM_SHA384, "RSA AES-256-GCM" },
    { BR_TLS_RSA_WITH_AES_128_CBC_SHA256, "RSA AES-128-CBC-SHA256" }, { BR_TLS_RSA_WITH_AES_256_CBC_SHA256, "RSA AES-256-CBC-SHA256" },
    { BR_TLS_RSA_WITH_AES_128_CBC_SHA, "RSA AES-128-CBC-SHA" }, { BR_TLS_RSA_WITH_AES_256_CBC_SHA, "RSA AES-256-CBC-SHA" },
};

// Session resumption cache: a new connection to a recent server skips
// the full handshake.
static struct { char host[HOST_MAX]; br_ssl_session_parameters p; int used; } g_sess[8];
static int g_sess_next;
static void forget_sessions(void) { memset(g_sess, 0, sizeof(g_sess)); }

static const char *err_text(int e) {
    switch (e) {
    case BR_ERR_X509_NOT_TRUSTED:       return "The certificate is not signed by an authority this computer trusts";
    case BR_ERR_X509_EXPIRED:           return "The certificate has expired or is not valid yet (check the clock)";
    case BR_ERR_X509_BAD_SERVER_NAME:   return "The certificate is for a different site name";
    case BR_ERR_X509_BAD_SIGNATURE:     return "The certificate signature is wrong";
    case BR_ERR_X509_NOT_CA:            return "A certificate in the chain is not allowed to sign others";
    case BR_ERR_X509_FORBIDDEN_KEY_USAGE: return "The certificate may not be used for this";
    case BR_ERR_X509_WEAK_PUBLIC_KEY:   return "The certificate key is too weak";
    case BR_ERR_X509_CRITICAL_EXTENSION: return "The certificate has an unsupported critical extension";
    case BR_ERR_X509_UNSUPPORTED:       return "The certificate uses an unsupported algorithm";
    case BR_ERR_X509_EMPTY_CHAIN:       return "The server sent no certificate";
    case BR_ERR_X509_TIME_UNKNOWN:      return "The date is unknown";
    case BR_ERR_BAD_VERSION:            return "The server does not speak TLS 1.2";
    case BR_ERR_BAD_CIPHER_SUITE: case BR_ERR_BAD_HANDSHAKE:
                                        return "The server offered no supported cipher (it may need TLS 1.3 only)";
    case BR_ERR_UNSUPPORTED_VERSION:    return "The server does not support TLS 1.2 (TLS 1.3 only?)";
    case BR_ERR_NO_RANDOM:              return "No random data for the key exchange";
    case BR_ERR_IO:                     return "The connection was lost";
    case BR_ERR_BAD_MAC:                return "A record failed its integrity check";
    case BR_ERR_TOO_LARGE:              return "A record was too large";
    case BR_ERR_BAD_SIGNATURE:          return "The server's key-exchange signature is wrong";
    case BR_ERR_WRONG_KEY_USAGE:        return "The certificate key does not allow this key exchange";
    }
    if (e == BR_ERR_RECV_FATAL_ALERT + 70) return "The server only accepts a newer TLS version (1.3); this browser speaks TLS 1.2";
    if (e == BR_ERR_RECV_FATAL_ALERT + 40) return "The server and the browser have no cipher or TLS version in common (the server may need TLS 1.3)";
    if (e == BR_ERR_RECV_FATAL_ALERT + 112) return "The server does not know this site name (SNI)";
    if (e >= BR_ERR_RECV_FATAL_ALERT && e < BR_ERR_RECV_FATAL_ALERT + 256) return "The server refused the secure connection (TLS alert)";
    if (e >= BR_ERR_SEND_FATAL_ALERT && e < BR_ERR_SEND_FATAL_ALERT + 256) return "Handshake failed (alert sent)";
    return "TLS error";
}

// Drive the engine until one of the target states (or failure).
// Returns 0, -1 (TLS failure: br_ssl_engine_last_error), TLS_EOF (the
// peer closed the TCP connection), BP_ABORT or BP_TIMEOUT.
#define TLS_EOF (-10)
static int run_until(tls_conn_t *t, unsigned target, int timeout_ms) {
    br_ssl_engine_context *eng = &t->sc.eng;
    uint64_t deadline = bp_ms() + (uint64_t)timeout_ms;
    for (;;) {
        unsigned st = br_ssl_engine_current_state(eng);
        if (st & BR_SSL_CLOSED) return -1;
        if (st & BR_SSL_SENDREC) {
            size_t len;
            unsigned char *buf = br_ssl_engine_sendrec_buf(eng, &len);
            int w = bp_send(t->fd, buf, len);
            if (w > 0) { br_ssl_engine_sendrec_ack(eng, (size_t)w); continue; }
            if (w == BP_AGAIN) {
                int left = (int)(deadline > bp_ms() ? deadline - bp_ms() : 0);
                int r = left > 0 ? bp_wait(t->fd, 1, left) : 0;
                if (r == BP_ABORT) return BP_ABORT;
                if (r == 0) return BP_TIMEOUT;
                continue;
            }
            return TLS_EOF;
        }
        if (st & target) return 0;
        if (st & BR_SSL_RECVAPP) return -1;          // unread data blocks a write: not in our use
        if (st & BR_SSL_RECVREC) {
            size_t len;
            unsigned char *buf = br_ssl_engine_recvrec_buf(eng, &len);
            int r = bp_recv(t->fd, buf, len);
            if (r > 0) { br_ssl_engine_recvrec_ack(eng, (size_t)r); continue; }
            if (r == BP_AGAIN) {
                int left = (int)(deadline > bp_ms() ? deadline - bp_ms() : 0);
                int w = left > 0 ? bp_wait(t->fd, 0, left) : 0;
                if (w == BP_ABORT) return BP_ABORT;
                if (w == 0) return BP_TIMEOUT;
                continue;
            }
            return TLS_EOF;                          // closed without close_notify
        }
        br_ssl_engine_flush(eng, 0);
    }
}

tls_conn_t *tls_open(int fd, const char *host) {
    init_anchors();
    free(tls_last.ee_der);
    memset(&tls_last, 0, sizeof(tls_last));
    tls_conn_t *t = (tls_conn_t *)calloc(1, sizeof(*t));
    if (!t) { snprintf(tls_last.text, sizeof(tls_last.text), "Out of memory"); return 0; }
    t->fd = fd;
    br_ssl_client_init_full(&t->sc, &t->xc, g_ta, g_nta);
    br_ssl_engine_set_versions(&t->sc.eng, BR_TLS12, BR_TLS12);
    br_ssl_engine_set_suites(&t->sc.eng, g_suites, sizeof(g_suites) / sizeof(g_suites[0]));
    uint64_t now = bp_unix_time();
    br_x509_minimal_set_time(&t->xc, (uint32_t)(now / 86400 + 719528), (uint32_t)(now % 86400));
    t->cn.oid = (const unsigned char *)"\x03\x55\x04\x03";
    t->cn.buf = t->cn_buf; t->cn.len = sizeof(t->cn_buf);
    br_x509_minimal_set_name_elements(&t->xc, &t->cn, 1);
    t->xw.vtable = &xwrap_vtable;
    t->xw.inner = &t->xc;
    t->xw.host = host;
    br_ssl_engine_set_x509(&t->sc.eng, &t->xw.vtable);
    br_ssl_engine_set_buffer(&t->sc.eng, t->iobuf, sizeof(t->iobuf), 1);
    uint8_t seed[48];
    bp_random(seed, sizeof(seed));
    br_ssl_engine_inject_entropy(&t->sc.eng, seed, sizeof(seed));
    memset(seed, 0, sizeof(seed));
    int resume = 0;
    for (int i = 0; i < 8; i++)
        if (g_sess[i].used && !strcmp(g_sess[i].host, host)) { br_ssl_engine_set_session_parameters(&t->sc.eng, &g_sess[i].p); resume = 1; break; }
    if (!br_ssl_client_reset(&t->sc, host, resume)) {
        tls_last.bearssl_err = br_ssl_engine_last_error(&t->sc.eng);
        snprintf(tls_last.text, sizeof(tls_last.text), "%s", err_text(tls_last.bearssl_err));
        buf_free(&t->xw.ee);
        free(t);
        return 0;
    }
    bp_status("Securing the connection to %s...", host);
    int r = run_until(t, BR_SSL_SENDAPP | BR_SSL_RECVAPP, 30000);
    // keep what we learned about the certificate either way
    if (t->xw.ee.len) {
        tls_last.have_ee = 1;
        br_sha256_context h;
        br_sha256_init(&h);
        br_sha256_update(&h, t->xw.ee.p, t->xw.ee.len);
        br_sha256_out(&h, tls_last.ee_sha256);
        tls_last.ee_der = t->xw.ee.p; tls_last.ee_len = t->xw.ee.len;
        t->xw.ee.p = 0; t->xw.ee.len = t->xw.ee.cap = 0;
    }
    if (t->cn.status == 1) snprintf(tls_last.subject, sizeof(tls_last.subject), "%s", t->cn_buf);
    tls_last.cert_error = (t->xw.err && t->xw.err != BR_ERR_X509_OK) ? (int)t->xw.err : 0;
    if (r != 0) {
        int e = br_ssl_engine_last_error(&t->sc.eng);
        tls_last.bearssl_err = e;
        if (r == BP_ABORT) snprintf(tls_last.text, sizeof(tls_last.text), "Stopped");
        else if (r == BP_TIMEOUT) snprintf(tls_last.text, sizeof(tls_last.text), "The server did not finish the secure handshake in 30 seconds");
        else if (r == TLS_EOF && e == 0) snprintf(tls_last.text, sizeof(tls_last.text), "The server closed the connection during the secure handshake");
        else snprintf(tls_last.text, sizeof(tls_last.text), "%s (BearSSL error %d)", err_text(e), e);
        if (e >= BR_ERR_X509_OK && e <= BR_ERR_X509_NOT_TRUSTED) tls_last.cert_error = e;
        // a failed resumption is not the reason; forget the session anyway
        for (int i = 0; i < 8; i++) if (g_sess[i].used && !strcmp(g_sess[i].host, host)) g_sess[i].used = 0;
        buf_free(&t->xw.ee);
        free(t);
        return 0;
    }
    br_ssl_session_parameters sp;
    br_ssl_engine_get_session_parameters(&t->sc.eng, &sp);
    snprintf(tls_last.version, sizeof(tls_last.version), "TLS 1.%d", (sp.version & 0xFF) - 1);
    snprintf(tls_last.suite, sizeof(tls_last.suite), "suite 0x%04X", sp.cipher_suite);
    for (size_t i = 0; i < sizeof(g_suite_names) / sizeof(g_suite_names[0]); i++)
        if (g_suite_names[i].id == sp.cipher_suite) snprintf(tls_last.suite, sizeof(tls_last.suite), "%s", g_suite_names[i].name);
    if (!tls_last.cert_error) {
        int slot = -1;
        for (int i = 0; i < 8; i++) if (g_sess[i].used && !strcmp(g_sess[i].host, host)) slot = i;
        if (slot < 0) { slot = g_sess_next; g_sess_next = (g_sess_next + 1) % 8; }
        snprintf(g_sess[slot].host, HOST_MAX, "%s", host);
        g_sess[slot].p = sp; g_sess[slot].used = 1;
    }
    return t;
}

int tls_write(tls_conn_t *t, const void *data, size_t n) {
    br_ssl_engine_context *eng = &t->sc.eng;
    const uint8_t *p = (const uint8_t *)data;
    size_t done = 0;
    while (done < n) {
        int rr = run_until(t, BR_SSL_SENDAPP, 30000);
        if (rr != 0) return rr == BP_ABORT ? BP_ABORT : -1;
        size_t len;
        unsigned char *buf = br_ssl_engine_sendapp_buf(eng, &len);
        if (len > n - done) len = n - done;
        memcpy(buf, p + done, len);
        br_ssl_engine_sendapp_ack(eng, len);
        done += len;
    }
    br_ssl_engine_flush(eng, 0);
    int rr = run_until(t, BR_SSL_SENDAPP | BR_SSL_RECVAPP, 30000);
    if (rr != 0) return rr == BP_ABORT ? BP_ABORT : -1;
    return (int)n;
}

int tls_read(tls_conn_t *t, void *out, size_t n, int timeout_ms) {
    br_ssl_engine_context *eng = &t->sc.eng;
    int r = run_until(t, BR_SSL_RECVAPP, timeout_ms);
    if (r != 0) {
        if (r == BP_ABORT || r == BP_TIMEOUT) return r;
        // a clean close_notify is the end of the data
        if ((br_ssl_engine_current_state(eng) & BR_SSL_CLOSED) && br_ssl_engine_last_error(eng) == BR_ERR_OK) return 0;
        // many servers just close the TCP connection after the body (HTTP
        // knows from Content-Length / chunked whether anything is missing)
        if (r == TLS_EOF) return 0;
        return -1;
    }
    size_t len;
    unsigned char *buf = br_ssl_engine_recvapp_buf(eng, &len);
    if (len > n) len = n;
    memcpy(out, buf, len);
    br_ssl_engine_recvapp_ack(eng, len);
    return (int)len;
}

void tls_close(tls_conn_t *t, int fd_too) {
    if (!t) return;
    if (!(br_ssl_engine_current_state(&t->sc.eng) & BR_SSL_CLOSED)) {
        br_ssl_engine_close(&t->sc.eng);
        // best effort: send our close_notify without waiting for the reply
        unsigned st = br_ssl_engine_current_state(&t->sc.eng);
        if (st & BR_SSL_SENDREC) {
            size_t len;
            unsigned char *buf = br_ssl_engine_sendrec_buf(&t->sc.eng, &len);
            (void)bp_send(t->fd, buf, len);
        }
    }
    if (fd_too) bp_close(t->fd);
    buf_free(&t->xw.ee);
    memset(t, 0, sizeof(*t));
    free(t);
}
int tls_fd(tls_conn_t *t) { return t->fd; }
