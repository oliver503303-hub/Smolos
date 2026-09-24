// SmolOS secure web server (httpsd): the files of C:\www over HTTPS.
//
// Switched on in Control Panel > Web Hosting ("Also serve it securely")
// or with "services https on"; off by default like every service. It
// serves exactly what the plain web server (src/kernel/httpd.c) serves,
// with the same rules and the same C:\www\site.cfg (https_port=, default
// 443): GET and HEAD, a home page for folders, the not-found page,
// optional folder lists, the request log (C:\system\web.log, marked
// "https"). site.cfg is never sent and nothing outside C:\www can be
// reached.
//
// TLS is BearSSL (lib/bearssl): TLS 1.2 only, ECDHE key exchange with
// AES-GCM or ChaCha20-Poly1305 (forward secrecy, no CBC, no RSA key
// exchange), session resumption from a small cache.
//
// The certificate is C:\system\https\cert.pem with its key key.pem. If
// there is none, httpsd makes one: a new P-256 key and a self-signed
// certificate for this computer's name and address (visitors' browsers
// warn once; they compare the SHA-256 fingerprint, which Control Panel
// shows, with the one in the warning). A certificate made here is made
// again when the computer's name or address changes. Put your own
// certificate chain (PEM, server certificate first) and key (PEM: EC or
// RSA, SEC1 / PKCS#1 / PKCS#8) there to use it instead.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <bearssl.h>
#include "plat.h"
#include "smolos/mime.h"

#define MAX_CONN        16
#define MAX_PER_IP      12              // a browser opens up to 6; two browsers on one computer 12
#define REQ_CAP         8192
#define HEAD_TIMEOUT_MS 20000           // handshake + request head
#define IDLE_TIMEOUT_MS 15000           // kept-alive connection without a request
#define MAX_REQUESTS    100             // per connection
#define HTTPS_DIR       "/system/https"
#define CERT_PATH       HTTPS_DIR "/cert.pem"
#define KEY_PATH        HTTPS_DIR "/key.pem"
#define AUTO_PATH       HTTPS_DIR "/auto.txt"
#define INFO_PATH       HTTPS_DIR "/info.txt"
#define WEB_ROOT        "/www"
#define CFG_PATH        "/www/site.cfg"
#define LOG_PATH        "/system/web.log"

// ---------------------------------------------------------------
// settings (C:\www\site.cfg, shared with the plain web server)
// ---------------------------------------------------------------
static struct {
    char name[64];
    int  port;
    char home[64];
    char not_found[64];
    int  listing, log;
} g_cfg;

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) if (lower((unsigned char)*a) != lower((unsigned char)*b)) return 0;
    return *a == *b;
}
static void trim(char *s) {
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) s[--n] = 0;
    size_t i = 0;
    while (s[i] == ' ' || s[i] == '\t') i++;
    if (i) memmove(s, s + i, n - i + 1);
}
static int file_name_ok(const char *s) {
    for (const char *p = s; *p; p++) if (*p == '/' || *p == '\\' || *p == ':' || (unsigned char)*p < 0x20) return 0;
    return strcmp(s, ".") && strcmp(s, "..");
}

static void load_config(void) {
    memset(&g_cfg, 0, sizeof(g_cfg));
    snprintf(g_cfg.name, sizeof(g_cfg.name), "My SmolOS site");
    g_cfg.port = 443;
    snprintf(g_cfg.home, sizeof(g_cfg.home), "index.html");
    snprintf(g_cfg.not_found, sizeof(g_cfg.not_found), "404.html");
    g_cfg.log = 1;
    static char buf[4096];
    long n = plat_read_file(CFG_PATH, buf, sizeof(buf) - 1);
    if (n <= 0) return;
    buf[n] = 0;
    char *line = buf;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        trim(line);
        char *eq = strchr(line, '=');
        if (line[0] != '#' && eq) {
            *eq = 0;
            char *k = line, *v = eq + 1;
            trim(k); trim(v);
            int yes = v[0] == '1' || ieq(v, "yes") || ieq(v, "on");
            if (ieq(k, "name")) snprintf(g_cfg.name, sizeof(g_cfg.name), "%s", v);
            else if (ieq(k, "https_port")) { long p = strtol(v, 0, 10); if (p > 0 && p < 65536) g_cfg.port = (int)p; }
            else if (ieq(k, "home") && *v && file_name_ok(v)) snprintf(g_cfg.home, sizeof(g_cfg.home), "%s", v);
            else if (ieq(k, "not_found") && file_name_ok(v)) snprintf(g_cfg.not_found, sizeof(g_cfg.not_found), "%s", v);
            else if (ieq(k, "listing")) g_cfg.listing = yes;
            else if (ieq(k, "log")) g_cfg.log = yes;
        }
        line = nl ? nl + 1 : 0;
    }
}

// ---------------------------------------------------------------
// small helpers
// ---------------------------------------------------------------
typedef struct { uint8_t *p; size_t n, cap; int bad; } bb_t;
static void bb_put(bb_t *b, const void *d, size_t n) {
    if (b->bad || !n) return;
    if (b->n + n > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 256;
        while (nc < b->n + n) nc *= 2;
        uint8_t *np = (uint8_t *)realloc(b->p, nc);
        if (!np) { b->bad = 1; return; }
        b->p = np; b->cap = nc;
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}
static void bb_str(bb_t *b, const char *s) { bb_put(b, s, strlen(s)); }
static void bb_fmt(bb_t *b, const char *fmt, ...) {
    char t[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t, sizeof(t), fmt, ap);
    va_end(ap);
    if (n > 0) bb_put(b, t, (size_t)n < sizeof(t) ? (size_t)n : sizeof(t) - 1);
}
static void bb_esc(bb_t *b, const char *s) {
    for (; *s; s++) {
        if (*s == '<') bb_str(b, "&lt;");
        else if (*s == '>') bb_str(b, "&gt;");
        else if (*s == '&') bb_str(b, "&amp;");
        else if (*s == '"') bb_str(b, "&quot;");
        else bb_put(b, s, 1);
    }
}
static void bb_urlesc(bb_t *b, const char *s) {
    static const char hx[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' || *p == '.' || *p == '~' || *p == '/') bb_put(b, p, 1);
        else { char e[3] = { '%', hx[*p >> 4], hx[*p & 15] }; bb_put(b, e, 3); }
    }
}
static void bb_free(bb_t *b) { free(b->p); memset(b, 0, sizeof(*b)); }

static void ip_str(uint32_t ip, char *out, size_t cap) {
    snprintf(out, cap, "%u.%u.%u.%u", (ip >> 24) & 255, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
}
static uint64_t since(uint64_t now, uint64_t t) { return now > t ? now - t : 0; }

// ---------------------------------------------------------------
// DER writer (for the certificate this server makes itself)
// ---------------------------------------------------------------
static void der_len(bb_t *b, size_t n) {
    uint8_t t[5]; int k = 0;
    if (n < 128) { t[k++] = (uint8_t)n; }
    else if (n < 256) { t[k++] = 0x81; t[k++] = (uint8_t)n; }
    else if (n < 65536) { t[k++] = 0x82; t[k++] = (uint8_t)(n >> 8); t[k++] = (uint8_t)n; }
    else { t[k++] = 0x83; t[k++] = (uint8_t)(n >> 16); t[k++] = (uint8_t)(n >> 8); t[k++] = (uint8_t)n; }
    bb_put(b, t, (size_t)k);
}
static void der(bb_t *b, uint8_t tag, const void *content, size_t n) {
    bb_put(b, &tag, 1);
    der_len(b, n);
    bb_put(b, content, n);
}
// wrap everything in c (then free it) as one element of b
static void der_wrap(bb_t *b, uint8_t tag, bb_t *c) {
    der(b, tag, c->p, c->n);
    if (c->bad) b->bad = 1;
    bb_free(c);
}
static const uint8_t OID_ECPUB[] = { 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01 };           // 1.2.840.10045.2.1
static const uint8_t OID_P256[] = { 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07 };      // 1.2.840.10045.3.1.7
static const uint8_t OID_ECDSA_SHA256[] = { 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x02 };  // 1.2.840.10045.4.3.2
static const uint8_t OID_CN[] = { 0x55, 0x04, 0x03 };
static const uint8_t OID_O[] = { 0x55, 0x04, 0x0A };
static const uint8_t OID_BC[] = { 0x55, 0x1D, 0x13 };
static const uint8_t OID_KU[] = { 0x55, 0x1D, 0x0F };
static const uint8_t OID_EKU[] = { 0x55, 0x1D, 0x25 };
static const uint8_t OID_SAN[] = { 0x55, 0x1D, 0x11 };
static const uint8_t OID_SERVERAUTH[] = { 0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03, 0x01 };

static void der_name(bb_t *out, const char *cn) {
    bb_t rdns = {0}, set = {0}, atv = {0};
    der(&atv, 0x06, OID_CN, sizeof(OID_CN));
    der(&atv, 0x0C, cn, strlen(cn));                          // UTF8String
    der_wrap(&set, 0x30, &atv);
    der_wrap(&rdns, 0x31, &set);
    der(&atv, 0x06, OID_O, sizeof(OID_O));
    der(&atv, 0x0C, "SmolOS (made by this computer)", 30);
    der_wrap(&set, 0x30, &atv);
    der_wrap(&rdns, 0x31, &set);
    der_wrap(out, 0x30, &rdns);
}
static void der_time(bb_t *out, uint64_t t) {
    // civil date from unix time
    int64_t days = (int64_t)(t / 86400);
    uint32_t sod = (uint32_t)(t % 86400);
    int64_t z = days + 719468;
    int64_t era = z / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int d = (int)(doy - (153 * mp + 2) / 5 + 1);
    int m = (int)(mp < 10 ? mp + 3 : mp - 9);
    if (m <= 2) y++;
    char s[20];
    if (y < 2050) { snprintf(s, sizeof(s), "%02d%02d%02d%02u%02u%02uZ", (int)(y % 100), m, d, sod / 3600, sod / 60 % 60, sod % 60); der(out, 0x17, s, 13); }
    else { snprintf(s, sizeof(s), "%04d%02d%02d%02u%02u%02uZ", (int)y, m, d, sod / 3600, sod / 60 % 60, sod % 60); der(out, 0x18, s, 15); }
}

static br_hmac_drbg_context g_rng;
static void rng_init(void) {
    uint8_t seed[48];
    plat_random(seed, sizeof(seed));
    br_hmac_drbg_init(&g_rng, &br_sha256_vtable, seed, sizeof(seed));
    memset(seed, 0, sizeof(seed));
}

static int write_pem(const char *path, const char *banner, const uint8_t *der_data, size_t n) {
    size_t len = br_pem_encode(0, der_data, n, banner, BR_PEM_LINE64);
    char *pem = (char *)malloc(len + 1);
    if (!pem) return -1;
    br_pem_encode(pem, der_data, n, banner, BR_PEM_LINE64);
    int r = plat_write_file(path, pem, len);
    free(pem);
    return r;
}

// A new P-256 key and a self-signed certificate for name + ip.
static int make_certificate(const char *name, uint32_t ip) {
    const br_ec_impl *ec = br_ec_get_default();
    uint8_t skbuf[BR_EC_KBUF_PRIV_MAX_SIZE], pkbuf[BR_EC_KBUF_PUB_MAX_SIZE];
    br_ec_private_key sk;
    br_ec_public_key pk;
    rng_init();
    if (!br_ec_keygen(&g_rng.vtable, ec, &sk, skbuf, BR_EC_secp256r1)) return -1;
    if (!br_ec_compute_pub(ec, &pk, pkbuf, &sk)) return -1;
    char lname[40], local[48], ips[20];
    size_t k = 0;
    for (const char *p = name; *p && k + 1 < sizeof(lname); p++) {
        char c = (char)lower((unsigned char)*p);
        lname[k++] = ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') ? c : '-';
    }
    lname[k] = 0;
    if (!k) snprintf(lname, sizeof(lname), "smolos");
    snprintf(local, sizeof(local), "%s.local", lname);
    ip_str(ip, ips, sizeof(ips));

    bb_t tbs = {0}, t = {0}, u = {0}, v = {0};
    // version [0] EXPLICIT INTEGER 2
    der(&t, 0x02, "\x02", 1);
    der_wrap(&tbs, 0xA0, &t);
    // serial: 16 random bytes, positive
    uint8_t serial[16];
    br_hmac_drbg_generate(&g_rng, serial, sizeof(serial));
    serial[0] = (uint8_t)((serial[0] & 0x7F) | 0x40);
    der(&tbs, 0x02, serial, sizeof(serial));
    der(&t, 0x06, OID_ECDSA_SHA256, sizeof(OID_ECDSA_SHA256));
    der_wrap(&tbs, 0x30, &t);                                  // signature algorithm
    char cn[64];
    snprintf(cn, sizeof(cn), "%s", ip ? ips : lname);
    der_name(&tbs, cn);                                        // issuer
    uint64_t now = plat_unix_time();
    der_time(&t, now - 86400);
    der_time(&t, now + 825ull * 86400);
    der_wrap(&tbs, 0x30, &t);                                  // validity
    der_name(&tbs, cn);                                        // subject
    // subjectPublicKeyInfo
    der(&u, 0x06, OID_ECPUB, sizeof(OID_ECPUB));
    der(&u, 0x06, OID_P256, sizeof(OID_P256));
    der_wrap(&t, 0x30, &u);
    uint8_t bits[1 + 65];
    bits[0] = 0;
    memcpy(bits + 1, pk.q, pk.qlen);
    der(&t, 0x03, bits, 1 + pk.qlen);
    der_wrap(&tbs, 0x30, &t);
    // extensions
    bb_t exts = {0};
    //  basicConstraints: CA:FALSE (critical)
    der(&u, 0x06, OID_BC, sizeof(OID_BC));
    der(&u, 0x01, "\xFF", 1);
    der(&v, 0x30, 0, 0);
    der_wrap(&u, 0x04, &v);
    der_wrap(&exts, 0x30, &u);
    //  keyUsage: digitalSignature (critical)
    der(&u, 0x06, OID_KU, sizeof(OID_KU));
    der(&u, 0x01, "\xFF", 1);
    der(&v, 0x03, "\x07\x80", 2);
    der_wrap(&u, 0x04, &v);
    der_wrap(&exts, 0x30, &u);
    //  extendedKeyUsage: serverAuth
    der(&u, 0x06, OID_EKU, sizeof(OID_EKU));
    bb_t e = {0};
    der(&e, 0x06, OID_SERVERAUTH, sizeof(OID_SERVERAUTH));
    der_wrap(&v, 0x30, &e);
    der_wrap(&u, 0x04, &v);
    der_wrap(&exts, 0x30, &u);
    //  subjectAltName: name, name.local, the address (as IP and as text,
    //  for clients that only compare DNS names)
    der(&u, 0x06, OID_SAN, sizeof(OID_SAN));
    der(&e, 0x82, lname, strlen(lname));
    der(&e, 0x82, local, strlen(local));
    der(&e, 0x82, "localhost", 9);                             // this computer's own browser
    der(&e, 0x87, "\x7F\x00\x00\x01", 4);
    der(&e, 0x82, "127.0.0.1", 9);
    if (ip) {
        uint8_t ipb[4] = { (uint8_t)(ip >> 24), (uint8_t)(ip >> 16), (uint8_t)(ip >> 8), (uint8_t)ip };
        der(&e, 0x87, ipb, 4);
        der(&e, 0x82, ips, strlen(ips));
    }
    der_wrap(&v, 0x30, &e);
    der_wrap(&u, 0x04, &v);
    der_wrap(&exts, 0x30, &u);
    der_wrap(&t, 0x30, &exts);
    der_wrap(&tbs, 0xA3, &t);
    bb_t tbs_seq = {0};
    der_wrap(&tbs_seq, 0x30, &tbs);
    if (tbs_seq.bad) { bb_free(&tbs_seq); return -1; }
    // sign
    uint8_t h[32];
    br_sha256_context hc;
    br_sha256_init(&hc);
    br_sha256_update(&hc, tbs_seq.p, tbs_seq.n);
    br_sha256_out(&hc, h);
    uint8_t sig[BR_EC_KBUF_PUB_MAX_SIZE + 16];
    size_t sl = br_ecdsa_i31_sign_asn1(ec, &br_sha256_vtable, h, &sk, sig);
    if (!sl) { bb_free(&tbs_seq); return -1; }
    bb_t cert = {0};
    bb_put(&t, tbs_seq.p, tbs_seq.n);
    bb_free(&tbs_seq);
    der(&u, 0x06, OID_ECDSA_SHA256, sizeof(OID_ECDSA_SHA256));
    der_wrap(&t, 0x30, &u);
    uint8_t sbits[1 + sizeof(sig)];
    sbits[0] = 0;
    memcpy(sbits + 1, sig, sl);
    der(&t, 0x03, sbits, 1 + sl);
    der_wrap(&cert, 0x30, &t);
    // key: SEC1 ECPrivateKey
    bb_t key = {0};
    der(&t, 0x02, "\x01", 1);
    der(&t, 0x04, sk.x, sk.xlen);
    der(&u, 0x06, OID_P256, sizeof(OID_P256));
    der_wrap(&t, 0xA0, &u);
    der(&u, 0x03, bits, 1 + pk.qlen);
    der_wrap(&t, 0xA1, &u);
    der_wrap(&key, 0x30, &t);
    memset(skbuf, 0, sizeof(skbuf));
    int r = -1;
    if (!cert.bad && !key.bad && write_pem(KEY_PATH, "EC PRIVATE KEY", key.p, key.n) == 0 && write_pem(CERT_PATH, "CERTIFICATE", cert.p, cert.n) == 0) {
        char auto_txt[160];
        snprintf(auto_txt, sizeof(auto_txt), "# made by httpsd; delete cert.pem and key.pem to make new ones\nname=%s\nip=%s\n", name, ip ? ips : "");
        plat_write_file(AUTO_PATH, auto_txt, strlen(auto_txt));
        plat_log("made a new certificate for %s (%s, %s)", cn, lname, ip ? ips : "no address");
        r = 0;
    }
    if (key.p) memset(key.p, 0, key.n);
    bb_free(&key);
    bb_free(&cert);
    return r;
}

// ---------------------------------------------------------------
// loading the certificate and key
// ---------------------------------------------------------------
static br_x509_certificate g_chain[8];
static size_t g_nchain;
static br_skey_decoder_context g_skey;
static int g_key_type;              // BR_KEYTYPE_EC / BR_KEYTYPE_RSA
static char g_fp[100];              // SHA-256 of the server certificate
static char g_cert_desc[128];

static void pem_to_bb(void *ctx, const void *d, size_t n) { bb_put((bb_t *)ctx, d, n); }

// Every PEM object of a file: calls fn(name, der, len).
static int pem_each(const char *path, void (*fn)(const char *, const uint8_t *, size_t, void *), void *arg) {
    static uint8_t buf[64 * 1024];
    long n = plat_read_file(path, buf, sizeof(buf));
    if (n <= 0) return -1;
    br_pem_decoder_context pc;
    br_pem_decoder_init(&pc);
    bb_t obj = {0};
    char name[64] = "";
    size_t off = 0;
    int count = 0;
    while (off < (size_t)n) {
        size_t k = br_pem_decoder_push(&pc, buf + off, (size_t)n - off);
        off += k;
        switch (br_pem_decoder_event(&pc)) {
        case BR_PEM_BEGIN_OBJ:
            snprintf(name, sizeof(name), "%s", br_pem_decoder_name(&pc));
            obj.n = 0;
            br_pem_decoder_setdest(&pc, pem_to_bb, &obj);
            break;
        case BR_PEM_END_OBJ:
            if (obj.n && !obj.bad) { fn(name, obj.p, obj.n, arg); count++; }
            break;
        case BR_PEM_ERROR:
            bb_free(&obj);
            return -1;
        default:
            if (k == 0) off = (size_t)n;
        }
    }
    bb_free(&obj);
    return count;
}

static void add_cert(const char *name, const uint8_t *d, size_t n, void *arg) {
    (void)arg;
    if (strcmp(name, "CERTIFICATE") || g_nchain >= 8) return;
    uint8_t *c = (uint8_t *)malloc(n);
    if (!c) return;
    memcpy(c, d, n);
    g_chain[g_nchain].data = c;
    g_chain[g_nchain].data_len = n;
    g_nchain++;
}
static void add_key(const char *name, const uint8_t *d, size_t n, void *arg) {
    int *ok = (int *)arg;
    if (*ok || (strcmp(name, "EC PRIVATE KEY") && strcmp(name, "RSA PRIVATE KEY") && strcmp(name, "PRIVATE KEY"))) return;
    br_skey_decoder_init(&g_skey);
    br_skey_decoder_push(&g_skey, d, n);
    if (br_skey_decoder_last_error(&g_skey) == 0 && br_skey_decoder_key_type(&g_skey)) {
        g_key_type = br_skey_decoder_key_type(&g_skey);
        *ok = 1;
    }
}
static void free_chain(void) {
    for (size_t i = 0; i < g_nchain; i++) free(g_chain[i].data);
    g_nchain = 0;
}

static void dn_cn(void *ctx, const void *d, size_t n) { (void)ctx; (void)d; (void)n; }

static int load_certificate(void) {
    free_chain();
    if (pem_each(CERT_PATH, add_cert, 0) <= 0 || !g_nchain) return -1;
    int ok = 0;
    if (pem_each(KEY_PATH, add_key, &ok) < 0 || !ok) { free_chain(); return -2; }
    if (g_key_type == BR_KEYTYPE_EC && br_skey_decoder_get_ec(&g_skey)->curve != BR_EC_secp256r1 &&
        br_skey_decoder_get_ec(&g_skey)->curve != BR_EC_secp384r1 && br_skey_decoder_get_ec(&g_skey)->curve != BR_EC_secp521r1) { free_chain(); return -3; }
    // the key must belong to the certificate
    br_x509_decoder_context xd;
    br_x509_decoder_init(&xd, dn_cn, 0);
    br_x509_decoder_push(&xd, g_chain[0].data, g_chain[0].data_len);
    const br_x509_pkey *pk = br_x509_decoder_get_pkey(&xd);
    if (!pk || pk->key_type != g_key_type) { free_chain(); return -4; }
    if (g_key_type == BR_KEYTYPE_EC) {
        const br_ec_private_key *sk = br_skey_decoder_get_ec(&g_skey);
        uint8_t pub[BR_EC_KBUF_PUB_MAX_SIZE];
        br_ec_public_key mine;
        if (!br_ec_compute_pub(br_ec_get_default(), &mine, pub, sk) || mine.qlen != pk->key.ec.qlen || memcmp(mine.q, pk->key.ec.q, mine.qlen)) { free_chain(); return -4; }
    } else {
        const br_rsa_private_key *sk = br_skey_decoder_get_rsa(&g_skey);
        if (sk->n_bitlen < 2048) { free_chain(); return -5; }
        // modulus check: n = p*q is not recomputed here; BearSSL fails the handshake on a mismatch
    }
    uint8_t h[32];
    br_sha256_context hc;
    br_sha256_init(&hc);
    br_sha256_update(&hc, g_chain[0].data, g_chain[0].data_len);
    br_sha256_out(&hc, h);
    static const char hx[] = "0123456789ABCDEF";
    size_t o = 0;
    for (int i = 0; i < 32; i++) { g_fp[o++] = hx[h[i] >> 4]; g_fp[o++] = hx[h[i] & 15]; if (i < 31) g_fp[o++] = ':'; }
    g_fp[o] = 0;
    return 0;
}

// ---------------------------------------------------------------
// TLS server set-up
// ---------------------------------------------------------------
static const uint16_t g_suites_ec[] = {
    BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256, BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
    BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
};
static const uint16_t g_suites_rsa[] = {
    BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256, BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
    BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
};
static uint8_t g_cache_buf[16 * 1024];
static br_ssl_session_cache_lru g_cache;

// ---------------------------------------------------------------
// connections
// ---------------------------------------------------------------
typedef struct {
    int      used, fd;
    uint32_t ip;
    uint64_t start, last;
    int      requests;
    int      closing;               // close_notify sent (or failed): finish sending, then free
    int      handshook;
    br_ssl_server_context sc;
    uint8_t  iobuf[BR_SSL_BUFSIZE_BIDI];
    char     req[REQ_CAP];
    size_t   req_n;
    int      responding;
    int      keep;                  // keep the connection after this response
    bb_t     out;                   // response head (+ small bodies)
    size_t   out_off;
    int      file;                  // body from a file: fd or -1
    uint64_t file_off, file_left;
} conn_t;
static conn_t *g_c[MAX_CONN];
static uint32_t g_requests, g_errors, g_handshake_fail;
static uint32_t g_my_ip;

static void conn_free(conn_t *c) {
    if (c->fd >= 0) plat_close(c->fd);
    if (c->file >= 0) plat_fclose(c->file);
    bb_free(&c->out);
    for (int i = 0; i < MAX_CONN; i++) if (g_c[i] == c) g_c[i] = 0;
    memset(c, 0, sizeof(*c));
    free(c);
}

static void log_request(conn_t *c, const char *method, const char *path, int status, uint64_t bytes) {
    if (!g_cfg.log) return;
    char ts[32], ips[20], line[400];
    plat_time_str(ts, sizeof(ts));
    ip_str(c->ip, ips, sizeof(ips));
    snprintf(line, sizeof(line), "%s  %s  %s %s  %d  %lu  https\n", ts, ips, method, path, status, (unsigned long)bytes);
    plat_append_file(LOG_PATH, line, 256 * 1024);
}

static const char *ctype(const char *path) { return smol_mime_type(path); }

static void head_start(conn_t *c, int status, const char *reason, const char *type, uint64_t len) {
    c->out.n = 0; c->out_off = 0;
    bb_fmt(&c->out, "HTTP/1.1 %d %s\r\nServer: SmolOS\r\nContent-Type: %s\r\nContent-Length: %lu\r\n"
                    "X-Content-Type-Options: nosniff\r\nConnection: %s\r\n",
           status, reason, type, (unsigned long)len, c->keep ? "keep-alive" : "close");
}
static void send_page(conn_t *c, int head, int status, const char *reason, bb_t *body) {
    head_start(c, status, reason, "text/html; charset=utf-8", body->n);
    bb_str(&c->out, "\r\n");
    if (!head) bb_put(&c->out, body->p, body->n);
    c->responding = 1;
}

// Decode %xx and check every path segment: returns 0 and "/www/..." in
// out, or -1 for anything that is not a plain path inside C:\www.
static int map_path(const char *raw, char *out, size_t cap, int *is_dir_req) {
    char dec[1024];
    size_t o = 0;
    for (const char *p = raw; *p && *p != '?' && *p != '#'; p++) {
        int ch = (unsigned char)*p;
        if (ch == '%') {
            int hi = p[1], lo = hi ? p[2] : 0;
            int h = (hi >= '0' && hi <= '9') ? hi - '0' : (lower(hi) >= 'a' && lower(hi) <= 'f') ? lower(hi) - 'a' + 10 : -1;
            int l = (lo >= '0' && lo <= '9') ? lo - '0' : (lower(lo) >= 'a' && lower(lo) <= 'f') ? lower(lo) - 'a' + 10 : -1;
            if (h < 0 || l < 0) return -1;
            ch = h * 16 + l;
            p += 2;
        }
        if (ch == 0 || ch < 0x20 || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|') return -1;
        if (o + 1 >= sizeof(dec)) return -1;
        dec[o++] = (char)ch;
    }
    dec[o] = 0;
    if (dec[0] != '/') return -1;
    *is_dir_req = dec[o - 1] == '/';
    size_t w = (size_t)snprintf(out, cap, WEB_ROOT);
    const char *s = dec;
    while (*s) {
        while (*s == '/') s++;
        if (!*s) break;
        const char *e = s;
        while (*e && *e != '/') e++;
        size_t sl = (size_t)(e - s);
        // no ".", "..", nor names FAT would read differently ("a." / "a ")
        if (sl > 255 || (sl == 1 && s[0] == '.') || (sl == 2 && s[0] == '.' && s[1] == '.')) return -1;
        if (s[sl - 1] == '.' || s[sl - 1] == ' ' || s[0] == ' ') return -1;
        if (w + 1 + sl + 1 >= cap) return -1;
        out[w++] = '/';
        memcpy(out + w, s, sl);
        w += sl;
        out[w] = 0;
        s = e;
    }
    if (ieq(out, CFG_PATH)) return -1;                 // the settings stay private
    return 0;
}

static void not_found(conn_t *c, int head, const char *method, const char *path) {
    g_errors++;
    if (g_cfg.not_found[0]) {
        char p[300];
        snprintf(p, sizeof(p), WEB_ROOT "/%s", g_cfg.not_found);
        plat_stat_t st;
        if (plat_stat(p, &st) == 0 && !st.is_dir) {
            int fd = plat_open(p, PLAT_O_RDONLY);
            if (fd >= 0) {
                head_start(c, 404, "Not Found", ctype(p), st.size);
                bb_str(&c->out, "\r\n");
                c->file = head ? (plat_fclose(fd), -1) : fd;
                c->file_off = 0; c->file_left = head ? 0 : st.size;
                c->responding = 1;
                log_request(c, method, path, 404, st.size);
                return;
            }
        }
    }
    bb_t b = {0};
    bb_str(&b, "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>404 Not Found</title></head>"
               "<body style=\"font-family:sans-serif;margin:2em\"><h1>404 Not Found</h1><p>");
    bb_esc(&b, path);
    bb_str(&b, " is not on this site.</p><p style=\"color:#888\">");
    bb_esc(&b, g_cfg.name);
    bb_str(&b, " &middot; SmolOS</p></body></html>\n");
    send_page(c, head, 404, "Not Found", &b);
    log_request(c, method, path, 404, b.n);
    bb_free(&b);
}

static void listing(conn_t *c, int head, const char *method, const char *dir, const char *path) {
    bb_t b = {0};
    bb_str(&b, "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>");
    bb_esc(&b, path);
    bb_str(&b, "</title></head><body style=\"font-family:sans-serif;margin:2em\"><h2>");
    bb_esc(&b, g_cfg.name);
    bb_str(&b, ": ");
    bb_esc(&b, path);
    bb_str(&b, "</h2><ul>");
    if (strcmp(dir, WEB_ROOT)) bb_str(&b, "<li><a href=\"../\">..</a></li>");
    plat_dirent_t d;
    for (uint32_t i = 0; i < 5000; i++) {
        if (plat_readdir(dir, i, &d) != 0) break;
        if (!strcmp(dir, WEB_ROOT) && ieq(d.name, "site.cfg")) continue;
        bb_str(&b, "<li><a href=\"");
        bb_urlesc(&b, d.name);
        if (d.is_dir) bb_str(&b, "/");
        bb_str(&b, "\">");
        bb_esc(&b, d.name);
        if (d.is_dir) bb_str(&b, "/</a></li>");
        else bb_fmt(&b, "</a> <span style=\"color:#888\">%lu bytes</span></li>", (unsigned long)d.size);
    }
    bb_str(&b, "</ul></body></html>\n");
    send_page(c, head, 200, "OK", &b);
    log_request(c, method, path, 200, b.n);
    bb_free(&b);
}

// One complete request head in c->req.
static void handle_request(conn_t *c) {
    char method[12] = "", target[1024] = "", version[16] = "";
    const char *p = c->req;
    size_t k = 0;
    while (*p && *p != ' ' && k + 1 < sizeof(method)) method[k++] = *p++;
    method[k] = 0;
    while (*p == ' ') p++;
    k = 0;
    while (*p && *p != ' ' && *p != '\r' && *p != '\n' && k + 1 < sizeof(target)) target[k++] = *p++;
    target[k] = 0;
    while (*p == ' ') p++;
    k = 0;
    while (*p && *p != '\r' && *p != '\n' && k + 1 < sizeof(version)) version[k++] = *p++;
    version[k] = 0;
    g_requests++;
    c->requests++;
    // keep-alive: HTTP/1.1 unless "Connection: close"; HTTP/1.0 closes
    c->keep = !strcmp(version, "HTTP/1.1") && c->requests < MAX_REQUESTS;
    for (const char *h = strchr(c->req, '\n'); h && *h; h = strchr(h + 1, '\n')) {
        const char *l = h + 1;
        if ((l[0] | 32) == 'c' && !strncmp(l + 1, "onnection:", 10)) {
            const char *v = l + 11;
            while (*v == ' ') v++;
            if ((v[0] | 32) == 'c') c->keep = 0;
        }
    }
    c->file = -1;
    // strip "https://host" from an absolute-form target
    char *path = target;
    if (!strncmp(path, "https://", 8)) { path = strchr(path + 8, '/'); if (!path) path = "/"; }
    char shown[1024];
    snprintf(shown, sizeof(shown), "%s", path);
    for (char *q = shown; *q; q++) if (*q == '?') { *q = 0; break; }
    if (strncmp(version, "HTTP/1.", 7)) {
        c->keep = 0;
        bb_t b = {0};
        bb_str(&b, "<html><body><h1>400 Bad Request</h1></body></html>\n");
        send_page(c, 0, 400, "Bad Request", &b);
        bb_free(&b);
        g_errors++;
        log_request(c, method, shown, 400, 0);
        return;
    }
    int head = !strcmp(method, "HEAD");
    if (!head && strcmp(method, "GET")) {
        c->keep = 0;
        bb_t b = {0};
        bb_str(&b, "<html><body><h1>405 Method Not Allowed</h1></body></html>\n");
        send_page(c, 0, 405, "Method Not Allowed", &b);
        bb_free(&b);
        g_errors++;
        log_request(c, method, shown, 405, 0);
        return;
    }
    char fs[1100];
    int want_dir = 0;
    if (map_path(path, fs, sizeof(fs), &want_dir) < 0) { not_found(c, head, method, shown); return; }
    plat_stat_t st;
    if (plat_stat(fs, &st) == 0 && st.is_dir) {
        if (!want_dir) {
            // "/docs" -> "/docs/" so relative links in the folder work
            head_start(c, 301, "Moved Permanently", "text/plain", 0);
            bb_str(&c->out, "Location: ");
            bb_urlesc(&c->out, shown);
            bb_str(&c->out, "/\r\n\r\n");
            c->responding = 1;
            log_request(c, method, shown, 301, 0);
            return;
        }
        char dir[1100];
        snprintf(dir, sizeof(dir), "%s", fs);
        size_t l = strlen(fs);
        snprintf(fs + l, sizeof(fs) - l, "/%s", g_cfg.home);
        if (plat_stat(fs, &st) != 0) {
            if (g_cfg.listing) { listing(c, head, method, dir, shown); return; }
            not_found(c, head, method, shown);
            return;
        }
    }
    if (plat_stat(fs, &st) != 0 || st.is_dir) { not_found(c, head, method, shown); return; }
    int fd = plat_open(fs, PLAT_O_RDONLY);
    if (fd < 0) { not_found(c, head, method, shown); return; }
    head_start(c, 200, "OK", ctype(fs), st.size);
    bb_str(&c->out, "\r\n");
    if (head) plat_fclose(fd);
    else { c->file = fd; c->file_off = 0; c->file_left = st.size; }
    c->responding = 1;
    log_request(c, method, shown, 200, head ? 0 : st.size);
}

// Feed the application data the engine has for us / wants from us.
static void app_io(conn_t *c) {
    br_ssl_engine_context *eng = &c->sc.eng;
    for (int guard = 0; guard < 64; guard++) {
        unsigned st = br_ssl_engine_current_state(eng);
        if (st & BR_SSL_CLOSED) return;
        if (!c->handshook && (st & (BR_SSL_SENDAPP | BR_SSL_RECVAPP))) c->handshook = 1;
        if ((st & BR_SSL_RECVAPP) && !c->responding && !c->closing) {
            size_t len;
            unsigned char *buf = br_ssl_engine_recvapp_buf(eng, &len);
            size_t room = REQ_CAP - 1 - c->req_n;
            size_t k = len < room ? len : room;
            memcpy(c->req + c->req_n, buf, k);
            c->req_n += k;
            c->req[c->req_n] = 0;
            br_ssl_engine_recvapp_ack(eng, k);
            c->last = plat_ms();
            char *end = strstr(c->req, "\r\n\r\n");
            if (!end) end = strstr(c->req, "\n\n");
            if (end) {
                handle_request(c);
                // anything after the head (a pipelined request) is dropped: one at a time
                c->req_n = 0;
                c->req[0] = 0;
            } else if (c->req_n >= REQ_CAP - 1) {
                c->keep = 0;
                bb_t b = {0};
                bb_str(&b, "<html><body><h1>431 Request Header Fields Too Large</h1></body></html>\n");
                send_page(c, 0, 431, "Request Header Fields Too Large", &b);
                bb_free(&b);
                g_errors++;
            }
            continue;
        }
        if ((st & BR_SSL_SENDAPP) && c->responding) {
            size_t len;
            unsigned char *buf = br_ssl_engine_sendapp_buf(eng, &len);
            size_t put = 0;
            if (c->out_off < c->out.n) {
                put = c->out.n - c->out_off;
                if (put > len) put = len;
                memcpy(buf, c->out.p + c->out_off, put);
                c->out_off += put;
            } else if (c->file >= 0 && c->file_left) {
                size_t want = len < c->file_left ? len : (size_t)c->file_left;
                long r = plat_pread(c->file, buf, want, c->file_off);
                if (r <= 0) { c->file_left = 0; c->keep = 0; }    // file shrank: the length is wrong now, close
                else { put = (size_t)r; c->file_off += (uint64_t)r; c->file_left -= (uint64_t)r; }
            }
            if (put) { br_ssl_engine_sendapp_ack(eng, put); c->last = plat_ms(); continue; }
            // all sent
            br_ssl_engine_flush(eng, 0);
            if (c->file >= 0) { plat_fclose(c->file); c->file = -1; }
            c->responding = 0;
            c->out.n = c->out_off = 0;
            if (!c->keep) { br_ssl_engine_close(eng); c->closing = 1; }
            continue;
        }
        return;
    }
}

// Move records between the engine and the socket; 0 = keep, -1 = done.
static int net_io(conn_t *c, int readable) {
    br_ssl_engine_context *eng = &c->sc.eng;
    for (int guard = 0; guard < 64; guard++) {
        unsigned st = br_ssl_engine_current_state(eng);
        if (st & BR_SSL_CLOSED) return -1;
        if (st & BR_SSL_SENDREC) {
            size_t len;
            unsigned char *buf = br_ssl_engine_sendrec_buf(eng, &len);
            long w = plat_send(c->fd, buf, len);
            if (w > 0) { br_ssl_engine_sendrec_ack(eng, (size_t)w); continue; }
            if (w == -PLAT_EAGAIN) break;
            return -1;
        }
        app_io(c);
        st = br_ssl_engine_current_state(eng);
        if (st & BR_SSL_SENDREC) continue;
        if ((st & BR_SSL_RECVREC) && readable) {
            size_t len;
            unsigned char *buf = br_ssl_engine_recvrec_buf(eng, &len);
            long r = plat_recv(c->fd, buf, len);
            if (r > 0) { br_ssl_engine_recvrec_ack(eng, (size_t)r); continue; }
            if (r == -PLAT_EAGAIN) { readable = 0; break; }
            return -1;                                // peer closed or error
        }
        break;
    }
    return 0;
}

// A kept-alive connection waiting for its next request: the one to close
// when room is needed (the browser simply opens a new one).
static int idle_keepalive(const conn_t *c) {
    return c && c->handshook && c->requests > 0 && !c->responding && c->req_n == 0 && !c->closing;
}
static conn_t *oldest_idle(uint32_t ip, int any_ip) {
    conn_t *best = 0;
    for (int i = 0; i < MAX_CONN; i++) {
        conn_t *c = g_c[i];
        if (idle_keepalive(c) && (any_ip || c->ip == ip) && (!best || c->last < best->last)) best = c;
    }
    return best;
}
// Room for one more connection (a free slot, or an idle one to close)?
static int have_room(void) {
    for (int i = 0; i < MAX_CONN; i++) if (!g_c[i]) return 1;
    return oldest_idle(0, 1) != 0;
}

static void accept_new(int lfd) {
    for (int spins = 0; spins < 16; spins++) {
        // v5.4: when every slot is busy, leave new visitors waiting in the
        // listen queue instead of accepting and dropping them
        if (!have_room()) return;
        uint32_t ip; uint16_t port;
        int fd = plat_accept(lfd, &ip, &port);
        if (fd < 0) return;
        int slot = -1, same = 0;
        for (int i = 0; i < MAX_CONN; i++) { if (!g_c[i] && slot < 0) slot = i; else if (g_c[i] && g_c[i]->ip == ip) same++; }
        if (same >= MAX_PER_IP) {                                          // that computer's own idle one makes room
            conn_t *o = oldest_idle(ip, 0);
            if (!o) { plat_close(fd); continue; }
            conn_free(o); same--;
            if (slot < 0) for (int i = 0; i < MAX_CONN; i++) if (!g_c[i]) { slot = i; break; }
        }
        if (slot < 0) {
            conn_t *o = oldest_idle(0, 1);
            if (o) { conn_free(o); for (int i = 0; i < MAX_CONN; i++) if (!g_c[i]) { slot = i; break; } }
        }
        if (slot < 0) { plat_close(fd); continue; }
        conn_t *c = (conn_t *)calloc(1, sizeof(conn_t));
        if (!c) { plat_close(fd); return; }
        c->used = 1; c->fd = fd; c->ip = ip; c->file = -1;
        c->start = c->last = plat_ms();
        if (g_key_type == BR_KEYTYPE_EC)
            br_ssl_server_init_full_ec(&c->sc, g_chain, g_nchain, BR_KEYTYPE_EC, br_skey_decoder_get_ec(&g_skey));
        else
            br_ssl_server_init_full_rsa(&c->sc, g_chain, g_nchain, br_skey_decoder_get_rsa(&g_skey));
        br_ssl_engine_set_versions(&c->sc.eng, BR_TLS12, BR_TLS12);
        if (g_key_type == BR_KEYTYPE_EC) br_ssl_engine_set_suites(&c->sc.eng, g_suites_ec, sizeof(g_suites_ec) / sizeof(g_suites_ec[0]));
        else br_ssl_engine_set_suites(&c->sc.eng, g_suites_rsa, sizeof(g_suites_rsa) / sizeof(g_suites_rsa[0]));
        br_ssl_server_set_cache(&c->sc, &g_cache.vtable);
        br_ssl_engine_set_buffer(&c->sc.eng, c->iobuf, sizeof(c->iobuf), 1);
        uint8_t seed[32];
        plat_random(seed, sizeof(seed));
        br_ssl_engine_inject_entropy(&c->sc.eng, seed, sizeof(seed));
        memset(seed, 0, sizeof(seed));
        if (!br_ssl_server_reset(&c->sc)) { conn_free(c); continue; }
        g_c[slot] = c;
    }
}

static void write_info(const char *desc) {
    char info[300];
    snprintf(g_cert_desc, sizeof(g_cert_desc), "%s", desc);
    snprintf(info, sizeof(info), "%s\n%s\n", desc, g_fp);
    plat_write_file(INFO_PATH, info, strlen(info));
}

static void update_status(int listening) {
    static char last[160];
    char s[160], ips[20];
    if (!listening) snprintf(s, sizeof(s), "waiting for port %d (in use?)", g_cfg.port);
    else {
        ip_str(g_my_ip, ips, sizeof(ips));
        if (g_cfg.port == 443) snprintf(s, sizeof(s), "https://%s/  %u requests, %u errors", g_my_ip ? ips : "(no address)", g_requests, g_errors);
        else snprintf(s, sizeof(s), "https://%s:%d/  %u requests, %u errors", g_my_ip ? ips : "(no address)", g_cfg.port, g_requests, g_errors);
    }
    if (strcmp(s, last)) { plat_status(s); snprintf(last, sizeof(last), "%s", s); }
}

// A certificate made here is made again for a new name or address.
static int auto_cert_stale(const plat_identity_t *id) {
    char buf[256];
    long n = plat_read_file(AUTO_PATH, buf, sizeof(buf) - 1);
    if (n <= 0) return 0;                            // the user's own certificate
    buf[n] = 0;
    char want[80], ips[20];
    ip_str(id->ip, ips, sizeof(ips));
    snprintf(want, sizeof(want), "name=%s\nip=%s\n", id->computer, id->ip ? ips : "");
    return strstr(buf, want) == 0;
}

int main(void) {
    plat_daemon("httpsd");
    plat_mkdir("/system");
    plat_mkdir(HTTPS_DIR);
    load_config();
    plat_identity_t id;
    plat_identity(&id);
    // a key made before the random pool is ready would be guessable, and
    // a certificate before DHCP would miss the address: wait for the
    // address a little, for the random pool as long as it takes (v5.6:
    // it gave up after 30 s, and a server nobody talked to in its first
    // half minute had no HTTPS until the service was switched on again;
    // the web admin also waits). Network traffic fills the pool.
    for (int i = 0; !id.entropy_ready || (!id.ip && i < 100); i++) {
        plat_status(id.entropy_ready ? "starting: waiting for the network"
                                     : "starting: waiting for the random pool (network traffic fills it)");
        plat_sleep_ms(300);
        plat_identity(&id);
    }
    g_my_ip = id.ip;
    int r = load_certificate();
    int made = 0;
    if (r == -1 || (r == 0 && auto_cert_stale(&id))) {
        if (!id.entropy_ready) { plat_status("not running: the random pool is not ready"); return 1; }
        if (make_certificate(id.computer, id.ip) < 0) { plat_status("not running: cannot make a certificate"); return 1; }
        made = 1;
        r = load_certificate();
    }
    if (r < 0) {
        static const char *why[] = { "", "cannot read cert.pem", "key.pem is missing or not a key", "key.pem uses an unsupported curve",
                                     "key.pem does not belong to cert.pem", "the RSA key is shorter than 2048 bits" };
        char s[120];
        snprintf(s, sizeof(s), "not running: C:\\system\\https: %s", why[-r < 6 ? -r : 0]);
        plat_status(s);
        plat_log("%s", s);
        return 1;
    }
    {
        char desc[128], ips[20];
        ip_str(id.ip, ips, sizeof(ips));
        plat_stat_t ast;
        if (plat_stat(AUTO_PATH, &ast) == 0) snprintf(desc, sizeof(desc), "Made here (self-signed) for %s%s%s", id.computer, id.ip ? ", " : "", id.ip ? ips : "");
        else snprintf(desc, sizeof(desc), "Your certificate from C:\\system\\https (%u in the chain)", (unsigned)g_nchain);
        write_info(desc);
        plat_log("%s certificate, SHA-256 %s", made ? "new" : "using the", g_fp);
    }
    br_ssl_session_cache_lru_init(&g_cache, g_cache_buf, sizeof(g_cache_buf));
    int lfd = -1;
    uint64_t next_try = 0;
    for (;;) {
        uint64_t now = plat_ms();
        if (lfd < 0 && now >= next_try) {
            lfd = plat_listen((uint16_t)g_cfg.port);
            if (lfd < 0) next_try = now + 5000;
            else plat_log("listening on port %d (TLS 1.2, %s key)", g_cfg.port, g_key_type == BR_KEYTYPE_EC ? "EC" : "RSA");
        }
        if ((now / 1000) % 10 == 0) { plat_identity(&id); g_my_ip = id.ip; }
        update_status(lfd >= 0);
        plat_poll_t pf[MAX_CONN + 1];
        conn_t *who[MAX_CONN + 1];
        int np = 0;
        if (lfd >= 0 && have_room()) { pf[np].fd = lfd; pf[np].events = PLAT_IN; pf[np].revents = 0; who[np++] = 0; }
        for (int i = 0; i < MAX_CONN; i++) {
            conn_t *c = g_c[i];
            if (!c) continue;
            unsigned st = br_ssl_engine_current_state(&c->sc.eng);
            pf[np].fd = c->fd;
            pf[np].events = ((st & BR_SSL_RECVREC) ? PLAT_IN : 0) | ((st & BR_SSL_SENDREC) ? PLAT_OUT : 0);
            pf[np].revents = 0;
            who[np++] = c;
        }
        plat_poll(pf, np, 250);
        now = plat_ms();
        int want_accept = 0;
        for (int k = 0; k < np; k++) {
            if (!who[k]) { if (pf[k].revents & PLAT_IN) want_accept = 1; continue; }
            conn_t *c = who[k];
            int rd = (pf[k].revents & (PLAT_IN | PLAT_HUP)) != 0;
            if (net_io(c, rd) < 0) {
                br_ssl_engine_context *eng = &c->sc.eng;
                int e = br_ssl_engine_last_error(eng);
                if (!c->handshook && e) g_handshake_fail++;
                conn_free(c);
            }
        }
        // after the loop above: accept_new() may close an idle connection that who[] still lists
        if (want_accept) accept_new(lfd);
        // time limits
        for (int i = 0; i < MAX_CONN; i++) {
            conn_t *c = g_c[i];
            if (!c) continue;
            int idle = !c->responding && c->req_n == 0 && c->handshook && c->requests > 0;
            if ((!c->requests && since(now, c->start) > HEAD_TIMEOUT_MS) ||
                (idle && since(now, c->last) > IDLE_TIMEOUT_MS) ||
                (c->req_n && since(now, c->last) > HEAD_TIMEOUT_MS) ||
                (c->closing && since(now, c->last) > 3000) ||
                since(now, c->last) > 60000) {
                conn_free(c);
            }
        }
    }
}
