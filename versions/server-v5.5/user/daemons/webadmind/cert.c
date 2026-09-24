// SmolOS Server — the web admin's HTTPS certificate and TLS engines.
//
// C:\system\webadmin\cert.pem + key.pem. When there is none, a new P-256
// key and a self-signed certificate for this server's name, name.local
// and address are made (the browser warns once; Control Panel > Security
// shows the SHA-256 fingerprint to compare). A certificate made here is
// made again when the name or the address changes; put your own chain
// (server certificate first) and key (EC or RSA >= 2048) there instead.
// TLS 1.2 with ECDHE + AES-GCM / ChaCha20-Poly1305 (BearSSL), as httpsd.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <bearssl.h>
#include "wa.h"

#define DIR_     "/system/webadmin"
#define CERT_PATH DIR_ "/cert.pem"
#define KEY_PATH  DIR_ "/key.pem"
#define AUTO_PATH DIR_ "/auto.txt"

struct tlsst {
    br_ssl_server_context sc;
    uint8_t iobuf[BR_SSL_BUFSIZE_BIDI];
};

char g_cert_fp[100];

// ---------------------------------------------------------------- DER writer
typedef struct { uint8_t *p; size_t n, cap; int bad; } db_t;
static void db_put(db_t *b, const void *d, size_t n) {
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
static void db_free(db_t *b) { free(b->p); memset(b, 0, sizeof(*b)); }
static void der_len(db_t *b, size_t n) {
    uint8_t t[5]; int k = 0;
    if (n < 128) t[k++] = (uint8_t)n;
    else if (n < 256) { t[k++] = 0x81; t[k++] = (uint8_t)n; }
    else if (n < 65536) { t[k++] = 0x82; t[k++] = (uint8_t)(n >> 8); t[k++] = (uint8_t)n; }
    else { t[k++] = 0x83; t[k++] = (uint8_t)(n >> 16); t[k++] = (uint8_t)(n >> 8); t[k++] = (uint8_t)n; }
    db_put(b, t, (size_t)k);
}
static void der(db_t *b, uint8_t tag, const void *content, size_t n) { db_put(b, &tag, 1); der_len(b, n); db_put(b, content, n); }
static void der_wrap(db_t *b, uint8_t tag, db_t *c) { der(b, tag, c->p, c->n); if (c->bad) b->bad = 1; db_free(c); }

static const uint8_t OID_ECPUB[] = { 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01 };
static const uint8_t OID_P256[] = { 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07 };
static const uint8_t OID_ECDSA_SHA256[] = { 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x02 };
static const uint8_t OID_CN[] = { 0x55, 0x04, 0x03 };
static const uint8_t OID_O[] = { 0x55, 0x04, 0x0A };
static const uint8_t OID_BC[] = { 0x55, 0x1D, 0x13 };
static const uint8_t OID_KU[] = { 0x55, 0x1D, 0x0F };
static const uint8_t OID_EKU[] = { 0x55, 0x1D, 0x25 };
static const uint8_t OID_SAN[] = { 0x55, 0x1D, 0x11 };
static const uint8_t OID_SERVERAUTH[] = { 0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03, 0x01 };

static void der_name(db_t *out, const char *cn) {
    db_t rdns = { 0 }, set = { 0 }, atv = { 0 };
    der(&atv, 0x06, OID_CN, sizeof(OID_CN));
    der(&atv, 0x0C, cn, strlen(cn));
    der_wrap(&set, 0x30, &atv);
    der_wrap(&rdns, 0x31, &set);
    der(&atv, 0x06, OID_O, sizeof(OID_O));
    der(&atv, 0x0C, "SmolOS Server (made by this server)", 35);
    der_wrap(&set, 0x30, &atv);
    der_wrap(&rdns, 0x31, &set);
    der_wrap(out, 0x30, &rdns);
}
static void der_time(db_t *out, uint64_t t) {
    int64_t days = (int64_t)(t / 86400);
    uint32_t sod = (uint32_t)(t % 86400);
    int64_t z = days + 719468, era = z / 146097, doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    int d = (int)(doy - (153 * mp + 2) / 5 + 1), m = (int)(mp < 10 ? mp + 3 : mp - 9);
    if (m <= 2) y++;
    char s[20];
    if (y < 2050) { snprintf(s, sizeof(s), "%02d%02d%02d%02u%02u%02uZ", (int)(y % 100), m, d, sod / 3600, sod / 60 % 60, sod % 60); der(out, 0x17, s, 13); }
    else { snprintf(s, sizeof(s), "%04d%02d%02d%02u%02u%02uZ", (int)y, m, d, sod / 3600, sod / 60 % 60, sod % 60); der(out, 0x18, s, 15); }
}

static br_hmac_drbg_context g_rng;
static int write_pem(const char *path, const char *banner, const uint8_t *d, size_t n) {
    size_t len = br_pem_encode(0, d, n, banner, BR_PEM_LINE64);
    char *pem = (char *)malloc(len + 1);
    if (!pem) return -1;
    br_pem_encode(pem, d, n, banner, BR_PEM_LINE64);
    int r = plat_write_file(path, pem, len);
    free(pem);
    return r;
}

static void label_of(const char *name, char *out, size_t cap) {
    size_t k = 0;
    for (const char *p = name; *p && k + 1 < cap; p++) {
        char c = *p;
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        out[k++] = ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') ? c : '-';
    }
    out[k] = 0;
    if (!k) snprintf(out, cap, "smolos");
}

static int make_certificate(const char *name, uint32_t ip) {
    const br_ec_impl *ec = br_ec_get_default();
    uint8_t skbuf[BR_EC_KBUF_PRIV_MAX_SIZE], pkbuf[BR_EC_KBUF_PUB_MAX_SIZE];
    br_ec_private_key sk;
    br_ec_public_key pk;
    uint8_t seed[48];
    plat_random(seed, sizeof(seed));
    br_hmac_drbg_init(&g_rng, &br_sha256_vtable, seed, sizeof(seed));
    memset(seed, 0, sizeof(seed));
    if (!br_ec_keygen(&g_rng.vtable, ec, &sk, skbuf, BR_EC_secp256r1)) return -1;
    if (!br_ec_compute_pub(ec, &pk, pkbuf, &sk)) return -1;
    char lname[40], local[48], ips[20];
    label_of(name, lname, sizeof(lname));
    snprintf(local, sizeof(local), "%s.local", lname);
    ip_str(ip, ips, sizeof(ips));

    db_t tbs = { 0 }, t = { 0 }, u = { 0 }, v = { 0 };
    der(&t, 0x02, "\x02", 1);
    der_wrap(&tbs, 0xA0, &t);
    uint8_t serial[16];
    br_hmac_drbg_generate(&g_rng, serial, sizeof(serial));
    serial[0] = (uint8_t)((serial[0] & 0x7F) | 0x40);
    der(&tbs, 0x02, serial, sizeof(serial));
    der(&t, 0x06, OID_ECDSA_SHA256, sizeof(OID_ECDSA_SHA256));
    der_wrap(&tbs, 0x30, &t);
    char cn[64];
    snprintf(cn, sizeof(cn), "%s", lname);
    der_name(&tbs, cn);
    uint64_t now = plat_unix_time();
    der_time(&t, now - 86400);
    der_time(&t, now + 825ull * 86400);
    der_wrap(&tbs, 0x30, &t);
    der_name(&tbs, cn);
    der(&u, 0x06, OID_ECPUB, sizeof(OID_ECPUB));
    der(&u, 0x06, OID_P256, sizeof(OID_P256));
    der_wrap(&t, 0x30, &u);
    uint8_t bits[1 + 65];
    bits[0] = 0;
    memcpy(bits + 1, pk.q, pk.qlen);
    der(&t, 0x03, bits, 1 + pk.qlen);
    der_wrap(&tbs, 0x30, &t);
    db_t exts = { 0 }, e = { 0 };
    der(&u, 0x06, OID_BC, sizeof(OID_BC)); der(&u, 0x01, "\xFF", 1); der(&v, 0x30, 0, 0); der_wrap(&u, 0x04, &v); der_wrap(&exts, 0x30, &u);
    der(&u, 0x06, OID_KU, sizeof(OID_KU)); der(&u, 0x01, "\xFF", 1); der(&v, 0x03, "\x07\x80", 2); der_wrap(&u, 0x04, &v); der_wrap(&exts, 0x30, &u);
    der(&u, 0x06, OID_EKU, sizeof(OID_EKU)); der(&e, 0x06, OID_SERVERAUTH, sizeof(OID_SERVERAUTH)); der_wrap(&v, 0x30, &e); der_wrap(&u, 0x04, &v); der_wrap(&exts, 0x30, &u);
    der(&u, 0x06, OID_SAN, sizeof(OID_SAN));
    der(&e, 0x82, lname, strlen(lname));
    der(&e, 0x82, local, strlen(local));
    der(&e, 0x82, "localhost", 9);
    der(&e, 0x87, "\x7F\x00\x00\x01", 4);
    if (ip) {
        uint8_t ipb[4] = { (uint8_t)(ip >> 24), (uint8_t)(ip >> 16), (uint8_t)(ip >> 8), (uint8_t)ip };
        der(&e, 0x87, ipb, 4);
        der(&e, 0x82, ips, strlen(ips));
    }
    der_wrap(&v, 0x30, &e); der_wrap(&u, 0x04, &v); der_wrap(&exts, 0x30, &u);
    der_wrap(&t, 0x30, &exts);
    der_wrap(&tbs, 0xA3, &t);
    db_t tbs_seq = { 0 };
    der_wrap(&tbs_seq, 0x30, &tbs);
    if (tbs_seq.bad) { db_free(&tbs_seq); return -1; }
    uint8_t h[32];
    br_sha256_context hc;
    br_sha256_init(&hc);
    br_sha256_update(&hc, tbs_seq.p, tbs_seq.n);
    br_sha256_out(&hc, h);
    uint8_t sig[BR_EC_KBUF_PUB_MAX_SIZE + 16];
    size_t sl = br_ecdsa_i31_sign_asn1(ec, &br_sha256_vtable, h, &sk, sig);
    if (!sl) { db_free(&tbs_seq); return -1; }
    db_t cert = { 0 };
    db_put(&t, tbs_seq.p, tbs_seq.n);
    db_free(&tbs_seq);
    der(&u, 0x06, OID_ECDSA_SHA256, sizeof(OID_ECDSA_SHA256));
    der_wrap(&t, 0x30, &u);
    uint8_t sbits[1 + sizeof(sig)];
    sbits[0] = 0;
    memcpy(sbits + 1, sig, sl);
    der(&t, 0x03, sbits, 1 + sl);
    der_wrap(&cert, 0x30, &t);
    db_t key = { 0 };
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
        snprintf(auto_txt, sizeof(auto_txt), "# made by webadmind; delete cert.pem and key.pem to make new ones\nname=%s\nip=%s\n", name, ip ? ips : "");
        plat_write_file(AUTO_PATH, auto_txt, strlen(auto_txt));
        wa_log("made a new certificate for %s (%s.local, %s)", lname, lname, ip ? ips : "no address");
        r = 0;
    }
    if (key.p) memset(key.p, 0, key.n);
    db_free(&key);
    db_free(&cert);
    return r;
}

// ---------------------------------------------------------------- loading
static br_x509_certificate g_chain[8];
static size_t g_nchain;
static br_skey_decoder_context g_skey;
static int g_key_type;

typedef struct { db_t obj; } pemctx_t;
static void pem_to_db(void *ctx, const void *d, size_t n) { db_put((db_t *)ctx, d, n); }
static int pem_each(const char *path, void (*fn)(const char *, const uint8_t *, size_t, void *), void *arg) {
    static uint8_t buf[64 * 1024];
    long n = plat_read_file(path, buf, sizeof(buf));
    if (n <= 0) return -1;
    br_pem_decoder_context pc;
    br_pem_decoder_init(&pc);
    db_t obj = { 0 };
    char name[64] = "";
    size_t off = 0;
    int count = 0;
    while (off < (size_t)n) {
        size_t k = br_pem_decoder_push(&pc, buf + off, (size_t)n - off);
        off += k;
        switch (br_pem_decoder_event(&pc)) {
        case BR_PEM_BEGIN_OBJ:
            snprintf(name, sizeof(name), "%.63s", br_pem_decoder_name(&pc));
            obj.n = 0;
            br_pem_decoder_setdest(&pc, pem_to_db, &obj);
            break;
        case BR_PEM_END_OBJ:
            if (obj.n && !obj.bad) { fn(name, obj.p, obj.n, arg); count++; }
            break;
        case BR_PEM_ERROR:
            db_free(&obj);
            return -1;
        default:
            if (k == 0) off = (size_t)n;
        }
    }
    db_free(&obj);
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
    if (br_skey_decoder_last_error(&g_skey) == 0 && br_skey_decoder_key_type(&g_skey)) { g_key_type = br_skey_decoder_key_type(&g_skey); *ok = 1; }
}
static void free_chain(void) { for (size_t i = 0; i < g_nchain; i++) free(g_chain[i].data); g_nchain = 0; }
static void dn_ignore(void *ctx, const void *d, size_t n) { (void)ctx; (void)d; (void)n; }

static int load_certificate(void) {
    free_chain();
    if (pem_each(CERT_PATH, add_cert, 0) <= 0 || !g_nchain) return -1;
    int ok = 0;
    if (pem_each(KEY_PATH, add_key, &ok) < 0 || !ok) { free_chain(); return -2; }
    if (g_key_type == BR_KEYTYPE_EC) {
        int cv = br_skey_decoder_get_ec(&g_skey)->curve;
        if (cv != BR_EC_secp256r1 && cv != BR_EC_secp384r1 && cv != BR_EC_secp521r1) { free_chain(); return -3; }
    }
    br_x509_decoder_context xd;
    br_x509_decoder_init(&xd, dn_ignore, 0);
    br_x509_decoder_push(&xd, g_chain[0].data, g_chain[0].data_len);
    const br_x509_pkey *pk = br_x509_decoder_get_pkey(&xd);
    if (!pk || pk->key_type != g_key_type) { free_chain(); return -4; }
    if (g_key_type == BR_KEYTYPE_EC) {
        const br_ec_private_key *sk = br_skey_decoder_get_ec(&g_skey);
        uint8_t pub[BR_EC_KBUF_PUB_MAX_SIZE];
        br_ec_public_key mine;
        if (!br_ec_compute_pub(br_ec_get_default(), &mine, pub, sk) || mine.qlen != pk->key.ec.qlen || memcmp(mine.q, pk->key.ec.q, mine.qlen)) { free_chain(); return -4; }
    } else if (br_skey_decoder_get_rsa(&g_skey)->n_bitlen < 2048) { free_chain(); return -5; }
    uint8_t h[32];
    br_sha256_context hc;
    br_sha256_init(&hc);
    br_sha256_update(&hc, g_chain[0].data, g_chain[0].data_len);
    br_sha256_out(&hc, h);
    static const char hx[] = "0123456789ABCDEF";
    size_t o = 0;
    for (int i = 0; i < 32; i++) { g_cert_fp[o++] = hx[h[i] >> 4]; g_cert_fp[o++] = hx[h[i] & 15]; if (i < 31) g_cert_fp[o++] = ':'; }
    g_cert_fp[o] = 0;
    return 0;
}

static int auto_cert_stale(const plat_identity_t *id) {
    char buf[256];
    long n = plat_read_file(AUTO_PATH, buf, sizeof(buf) - 1);
    if (n <= 0) return 0;                                  // your own certificate
    buf[n] = 0;
    char want[80], ips[20];
    ip_str(id->ip, ips, sizeof(ips));
    snprintf(want, sizeof(want), "name=%s\nip=%s\n", id->computer, id->ip ? ips : "");
    return strstr(buf, want) == 0;
}

static br_ssl_session_cache_lru g_cache;
static uint8_t g_cache_buf[16 * 1024];
static int g_ready;

// Load (or make) the certificate. Called at start and when the name or
// the address changes. 0 = HTTPS can run.
int cert_init(void) {
    plat_mkdir("/system");
    plat_mkdir(DIR_);
    plat_identity_t id;
    plat_identity(&id);
    int r = load_certificate();
    if (r == -1 || (r == 0 && auto_cert_stale(&id))) {
        if (!id.entropy_ready) return -1;
        if (make_certificate(id.computer, id.ip) < 0) return -1;
        r = load_certificate();
    }
    if (r < 0) { wa_log("C:\\system\\webadmin: the certificate cannot be used (error %d): HTTPS is off", r); return -1; }
    if (!g_ready) br_ssl_session_cache_lru_init(&g_cache, g_cache_buf, sizeof(g_cache_buf));
    g_ready = 1;
    return 0;
}
int cert_is_stale(void) {
    plat_identity_t id;
    plat_identity(&id);
    return auto_cert_stale(&id);
}

static const uint16_t g_suites_ec[] = {
    BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256, BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
    BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
};
static const uint16_t g_suites_rsa[] = {
    BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256, BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
    BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
};

int tls_conn_new(conn_t *c) {
    if (!g_ready) return -1;
    struct tlsst *t = (struct tlsst *)calloc(1, sizeof(*t));
    if (!t) return -1;
    if (g_key_type == BR_KEYTYPE_EC) {
        br_ssl_server_init_full_ec(&t->sc, g_chain, g_nchain, BR_KEYTYPE_EC, br_skey_decoder_get_ec(&g_skey));
        br_ssl_engine_set_suites(&t->sc.eng, g_suites_ec, sizeof(g_suites_ec) / sizeof(g_suites_ec[0]));
    } else {
        br_ssl_server_init_full_rsa(&t->sc, g_chain, g_nchain, br_skey_decoder_get_rsa(&g_skey));
        br_ssl_engine_set_suites(&t->sc.eng, g_suites_rsa, sizeof(g_suites_rsa) / sizeof(g_suites_rsa[0]));
    }
    br_ssl_engine_set_versions(&t->sc.eng, BR_TLS12, BR_TLS12);
    br_ssl_server_set_cache(&t->sc, &g_cache.vtable);
    br_ssl_engine_set_buffer(&t->sc.eng, t->iobuf, sizeof(t->iobuf), 1);
    uint8_t seed[32];
    plat_random(seed, sizeof(seed));
    br_ssl_engine_inject_entropy(&t->sc.eng, seed, sizeof(seed));
    memset(seed, 0, sizeof(seed));
    if (!br_ssl_server_reset(&t->sc)) { free(t); return -1; }
    c->t = t;
    return 0;
}
void tls_conn_free(conn_t *c) { if (c->t) { memset(c->t, 0, sizeof(*c->t)); free(c->t); c->t = 0; } }
br_ssl_engine_context *tls_engine(conn_t *c) { return c->t ? &c->t->sc.eng : 0; }
