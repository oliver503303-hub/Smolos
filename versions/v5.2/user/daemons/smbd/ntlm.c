// SmolOS smbd — logon: NTLMv2 (MS-NLMP) inside SPNEGO (RFC 4178) (v5.1).
//
// The server holds only the NT hash of the sharing password (MD4 of its
// UTF-16 form, like Samba's smbpasswd file); it is not the account
// password. Only NTLMv2 responses are accepted: no LM, no NTLMv1, no
// anonymous or guest logons. The MIC over the three NTLM messages is
// checked when the client sends one, and so is the SPNEGO mechListMIC.
// The result is the ExportedSessionKey, which signs every SMB2 message.
//
// Digests are the vendored OpenBSD MD5 and SmolOS's MD4 (RFC 1320),
// both checked against their RFC vectors in tools/test_crypto.c.

#include <stdlib.h>
#include <string.h>
#include "smb.h"
#include "hmac.h"
#include "md4.h"
#include "plat.h"

int timingsafe_bcmp(const void *a, const void *b, size_t n);
void explicit_bzero(void *p, size_t n);

#define F_UNICODE     0x00000001u
#define F_REQ_TARGET  0x00000004u
#define F_SIGN        0x00000010u
#define F_SEAL        0x00000020u
#define F_NTLM        0x00000200u
#define F_ANONYMOUS   0x00000800u
#define F_ALWAYS_SIGN 0x00008000u
#define F_TYPE_SERVER 0x00020000u
#define F_ESS         0x00080000u
#define F_TARGET_INFO 0x00800000u
#define F_VERSION     0x02000000u
#define F_128         0x20000000u
#define F_KEY_EXCH    0x40000000u
#define F_56          0x80000000u

static const uint8_t OID_SPNEGO[] = { 0x2b, 0x06, 0x01, 0x05, 0x05, 0x02 };
static const uint8_t OID_NTLMSSP[] = { 0x2b, 0x06, 0x01, 0x04, 0x01, 0x82, 0x37, 0x02, 0x02, 0x0a };
static const uint8_t NTLMSSP_SIG[8] = { 'N', 'T', 'L', 'M', 'S', 'S', 'P', 0 };

// ------------------------------------------------------------------ DER
// One TLV at *p: fills tag and value, advances past it. -1 when malformed.
static int der_next(const uint8_t **p, size_t *n, uint8_t *tag, const uint8_t **val, size_t *vlen) {
    if (*n < 2) return -1;
    const uint8_t *q = *p;
    size_t left = *n;
    *tag = q[0];
    size_t len = q[1], hl = 2;
    if (len & 0x80) {
        size_t k = len & 0x7f;
        if (k == 0 || k > 3 || left < 2 + k) return -1;
        len = 0;
        for (size_t i = 0; i < k; i++) len = (len << 8) | q[2 + i];
        hl = 2 + k;
    }
    if (len > left - hl) return -1;
    *val = q + hl;
    *vlen = len;
    *p = q + hl + len;
    *n = left - hl - len;
    return 0;
}
static void der_len(buf_t *b, size_t n) {
    if (n < 0x80) buf_u8(b, (uint8_t)n);
    else if (n < 0x100) { buf_u8(b, 0x81); buf_u8(b, (uint8_t)n); }
    else { buf_u8(b, 0x82); buf_u8(b, (uint8_t)(n >> 8)); buf_u8(b, (uint8_t)n); }
}
static void der_wrap(buf_t *b, uint8_t tag, const uint8_t *v, size_t n) { buf_u8(b, tag); der_len(b, n); buf_raw(b, v, n); }

void ntlm_negotiate_blob(buf_t *out) {
    buf_t oid = { 0 }, seq = { 0 }, a0 = { 0 }, s2 = { 0 }, init = { 0 }, all = { 0 };
    der_wrap(&oid, 0x06, OID_NTLMSSP, sizeof(OID_NTLMSSP));
    der_wrap(&seq, 0x30, oid.d, oid.n);                  // MechTypeList
    der_wrap(&a0, 0xa0, seq.d, seq.n);                   // mechTypes [0]
    der_wrap(&s2, 0x30, a0.d, a0.n);                     // NegTokenInit SEQUENCE
    der_wrap(&init, 0xa0, s2.d, s2.n);                   // [0] NegTokenInit
    der_wrap(&all, 0x06, OID_SPNEGO, sizeof(OID_SPNEGO));
    buf_raw(&all, init.d, init.n);
    der_wrap(out, 0x60, all.d, all.n);                   // [APPLICATION 0]
    buf_free(&oid); buf_free(&seq); buf_free(&a0); buf_free(&s2); buf_free(&init); buf_free(&all);
}

// NegTokenResp: negState, supportedMech, responseToken, mechListMIC (each optional)
static void spnego_resp(buf_t *out, int state, int with_mech, const uint8_t *tok, size_t tn, const uint8_t *mic, size_t mn) {
    buf_t seq = { 0 }, t = { 0 }, u = { 0 };
    uint8_t st[3] = { 0x0a, 0x01, (uint8_t)state };
    der_wrap(&seq, 0xa0, st, 3);
    if (with_mech) { der_wrap(&t, 0x06, OID_NTLMSSP, sizeof(OID_NTLMSSP)); der_wrap(&seq, 0xa1, t.d, t.n); t.n = 0; }
    if (tok) { der_wrap(&t, 0x04, tok, tn); der_wrap(&seq, 0xa2, t.d, t.n); t.n = 0; }
    if (mic) { der_wrap(&t, 0x04, mic, mn); der_wrap(&seq, 0xa3, t.d, t.n); t.n = 0; }
    der_wrap(&u, 0x30, seq.d, seq.n);
    der_wrap(out, 0xa1, u.d, u.n);
    buf_free(&seq); buf_free(&t); buf_free(&u);
}

// Pulls the NTLM token, the MechTypeList and the mechListMIC out of a
// NegTokenInit or NegTokenResp. -1 when it is neither.
typedef struct { const uint8_t *tok; size_t tok_n; const uint8_t *types; size_t types_n; const uint8_t *mic; size_t mic_n; int init; } spnego_in_t;

static int spnego_parse(const uint8_t *b, size_t n, spnego_in_t *o) {
    memset(o, 0, sizeof(*o));
    uint8_t tag; const uint8_t *v; size_t vn;
    const uint8_t *p = b; size_t left = n;
    if (der_next(&p, &left, &tag, &v, &vn) < 0) return -1;
    const uint8_t *seq; size_t seqn;
    if (tag == 0x60) {
        // [APPLICATION 0] { OID spnego, [0] NegTokenInit }
        const uint8_t *q = v; size_t ql = vn; const uint8_t *oid; size_t oidn;
        if (der_next(&q, &ql, &tag, &oid, &oidn) < 0 || tag != 0x06 || oidn != sizeof(OID_SPNEGO) || memcmp(oid, OID_SPNEGO, oidn)) return -1;
        if (der_next(&q, &ql, &tag, &v, &vn) < 0 || tag != 0xa0) return -1;
        o->init = 1;
    } else if (tag == 0xa0) {
        o->init = 1;                                   // bare NegTokenInit
    } else if (tag != 0xa1) {
        return -1;
    }
    {   // SEQUENCE
        const uint8_t *q = v; size_t ql = vn;
        if (der_next(&q, &ql, &tag, &seq, &seqn) < 0 || tag != 0x30) return -1;
    }
    const uint8_t *q = seq; size_t ql = seqn;
    while (ql > 0) {
        if (der_next(&q, &ql, &tag, &v, &vn) < 0) return -1;
        const uint8_t *iv; size_t ivn; uint8_t itag;
        const uint8_t *r = v; size_t rl = vn;
        if (o->init && tag == 0xa0) {                  // mechTypes: keep the DER of the SEQUENCE OF
            if (der_next(&r, &rl, &itag, &iv, &ivn) < 0 || itag != 0x30) return -1;
            o->types = v; o->types_n = vn;
        } else if (tag == 0xa2) {                      // mechToken / responseToken
            if (der_next(&r, &rl, &itag, &iv, &ivn) < 0 || itag != 0x04) return -1;
            o->tok = iv; o->tok_n = ivn;
        } else if (tag == 0xa3 && !o->init) {          // mechListMIC
            if (der_next(&r, &rl, &itag, &iv, &ivn) < 0 || itag != 0x04) return -1;
            o->mic = iv; o->mic_n = ivn;
        }
    }
    return 0;
}

// ------------------------------------------------------------------ NTLM
static uint64_t filetime_now(void) { return ((uint64_t)plat_unix_time() + 11644473600ULL) * 10000000ULL; }

static void av(buf_t *b, uint16_t id, const char *s) {
    buf_u16(b, id);
    buf_u16(b, (uint16_t)(2 * strlen(s)));
    buf_utf16(b, s);
}

static void build_challenge(ntlm_t *st, const ntlm_server_t *srv, uint32_t cflags, buf_t *m) {
    uint32_t f = F_UNICODE | F_REQ_TARGET | F_NTLM | F_TYPE_SERVER | F_TARGET_INFO | F_VERSION;
    f |= cflags & (F_SIGN | F_SEAL | F_ALWAYS_SIGN | F_ESS | F_128 | F_56 | F_KEY_EXCH);
    st->flags = f;
    plat_random(st->challenge, 8);
    buf_t ti = { 0 };
    av(&ti, 2, srv->computer);                   // MsvAvNbDomainName
    av(&ti, 1, srv->computer);                   // MsvAvNbComputerName
    av(&ti, 4, srv->computer);                   // MsvAvDnsDomainName
    av(&ti, 3, srv->computer);                   // MsvAvDnsComputerName
    buf_u16(&ti, 7); buf_u16(&ti, 8); buf_u64(&ti, filetime_now());   // MsvAvTimestamp
    buf_u16(&ti, 0); buf_u16(&ti, 0);            // MsvAvEOL
    size_t name_n = 2 * strlen(srv->computer);
    buf_raw(m, NTLMSSP_SIG, 8);
    buf_u32(m, 2);
    buf_u16(m, (uint16_t)name_n); buf_u16(m, (uint16_t)name_n); buf_u32(m, 56);
    buf_u32(m, f);
    buf_raw(m, st->challenge, 8);
    buf_u64(m, 0);
    buf_u16(m, (uint16_t)ti.n); buf_u16(m, (uint16_t)ti.n); buf_u32(m, (uint32_t)(56 + name_n));
    uint8_t ver[8] = { 6, 1, 0xB1, 0x1D, 0, 0, 0, 15 };   // 6.1.7601, NTLMSSP revision 15
    buf_raw(m, ver, 8);
    buf_utf16(m, srv->computer);
    buf_raw(m, ti.d, ti.n);
    buf_free(&ti);
}

// MS-NLMP 3.4.4.2 with extended session security: the MAC used for the
// SPNEGO mechListMIC (sequence number 0, a fresh RC4 handle).
static void ntlm_mac(const uint8_t key[16], uint32_t flags, int from_client, const uint8_t *msg, size_t n, uint8_t sig[16]) {
    static const char sign_c2s[] = "session key to client-to-server signing key magic constant";
    static const char sign_s2c[] = "session key to server-to-client signing key magic constant";
    static const char seal_c2s[] = "session key to client-to-server sealing key magic constant";
    static const char seal_s2c[] = "session key to server-to-client sealing key magic constant";
    uint8_t tmp[16 + 64], sign_key[16], seal_key[16], mac[16], seq[4] = { 0, 0, 0, 0 };
    const char *sc = from_client ? sign_c2s : sign_s2c, *ec = from_client ? seal_c2s : seal_s2c;
    memcpy(tmp, key, 16); memcpy(tmp + 16, sc, strlen(sc) + 1);
    md5(tmp, 16 + strlen(sc) + 1, sign_key);
    size_t kl = (flags & F_128) ? 16 : (flags & F_56) ? 7 : 5;
    memcpy(tmp, key, kl); memcpy(tmp + kl, ec, strlen(ec) + 1);
    md5(tmp, kl + strlen(ec) + 1, seal_key);
    hmac_md5_2(sign_key, 16, seq, 4, msg, n, mac);
    if (flags & F_KEY_EXCH) rc4(seal_key, 16, mac, 8);
    put32(sig, 1);
    memcpy(sig + 4, mac, 8);
    memcpy(sig + 12, seq, 4);
    explicit_bzero(tmp, sizeof(tmp)); explicit_bzero(sign_key, 16); explicit_bzero(seal_key, 16); explicit_bzero(mac, 16);
}

static int field(const uint8_t *m, size_t n, size_t at, const uint8_t **p, size_t *len) {
    if (at + 8 > n) return -1;
    size_t l = le16(m + at);
    size_t off = le32(m + at + 4);
    if (off > n || l > n - off) return -1;
    *p = m + off; *len = l;
    return 0;
}

// Checks an AUTHENTICATE_MESSAGE. 0 = good (session key set), -1 = no.
static int check_authenticate(ntlm_t *st, const ntlm_server_t *srv, const uint8_t *m, size_t n) {
    const uint8_t *nt, *dom, *usr, *ek; size_t ntn, domn, usrn, ekn;
    if (n < 64 || memcmp(m, NTLMSSP_SIG, 8) || le32(m + 8) != 3) return -1;
    if (field(m, n, 20, &nt, &ntn) < 0 || field(m, n, 28, &dom, &domn) < 0 ||
        field(m, n, 36, &usr, &usrn) < 0 || field(m, n, 52, &ek, &ekn) < 0) return -1;
    uint32_t flags = le32(m + 60);
    if (utf16_to_ascii(usr, usrn, st->user, sizeof(st->user)) < 0) return -1;
    if (utf16_to_ascii(dom, domn, st->domain, sizeof(st->domain)) < 0) st->domain[0] = 0;
    if (!srv->nt_hash || !srv->user || !st->user[0] || (flags & F_ANONYMOUS)) return -1;
    if (ntn < 16 + 28 || ntn > 4096) return -1;          // NTLMv2 only (NTLMv1 answers are 24 bytes)
    // the user must be the one sharing is set up for (names compare without case)
    {
        const char *a = st->user, *b = srv->user;
        for (; *a && *b; a++, b++) {
            char x = *a, y = *b;
            if (x >= 'a' && x <= 'z') x = (char)(x - 32);
            if (y >= 'a' && y <= 'z') y = (char)(y - 32);
            if (x != y) return -1;
        }
        if (*a || *b) return -1;
    }
    // NTOWFv2 = HMAC_MD5(NT hash, UNICODE(UPPER(user) || domain))
    buf_t id = { 0 };
    for (size_t i = 0; i < usrn; i += 2) {
        uint16_t c = le16(usr + i);
        if (c >= 'a' && c <= 'z') c = (uint16_t)(c - 32);
        buf_u16(&id, c);
    }
    buf_raw(&id, dom, domn);
    if (id.bad) { buf_free(&id); return -1; }
    uint8_t owf[16], proof[16], base[16];
    hmac_md5(srv->nt_hash, 16, id.d, id.n, owf);
    buf_free(&id);
    const uint8_t *temp = nt + 16; size_t tn = ntn - 16;
    hmac_md5_2(owf, 16, st->challenge, 8, temp, tn, proof);
    int ok = timingsafe_bcmp(proof, nt, 16) == 0;
    if (!ok) { explicit_bzero(owf, 16); return -1; }
    hmac_md5(owf, 16, nt, 16, base);                     // SessionBaseKey = KeyExchangeKey
    explicit_bzero(owf, 16);
    memcpy(st->session_key, base, 16);
    if ((st->flags & F_KEY_EXCH) && (flags & F_KEY_EXCH)) {
        if (ekn != 16) { explicit_bzero(base, 16); return -1; }
        memcpy(st->session_key, ek, 16);
        rc4(base, 16, st->session_key, 16);
    }
    explicit_bzero(base, 16);
    // MIC: present when the client's AV pairs carry MsvAvFlags bit 0x2
    int has_mic = 0;
    if (tn >= 28) {
        size_t i = 28;
        while (i + 4 <= tn) {
            uint16_t aid = le16(temp + i), alen = le16(temp + i + 2);
            if (aid == 0 || i + 4 + alen > tn) break;
            if (aid == 6 && alen == 4 && (le32(temp + i + 4) & 2)) has_mic = 1;
            i += 4 + alen;
        }
    }
    if (has_mic) {
        if (n < 88 || !st->neg_msg || !st->chal_msg) return -1;
        uint8_t *copy = (uint8_t *)malloc(n), mic[16];
        if (!copy) return -1;
        memcpy(copy, m, n);
        memset(copy + 72, 0, 16);
        buf_t all = { 0 };
        buf_raw(&all, st->neg_msg, st->neg_len);
        buf_raw(&all, st->chal_msg, st->chal_len);
        buf_raw(&all, copy, n);
        free(copy);
        if (all.bad) { buf_free(&all); return -1; }
        hmac_md5(st->session_key, 16, all.d, all.n, mic);
        buf_free(&all);
        if (timingsafe_bcmp(mic, m + 72, 16) != 0) return -1;
    }
    return 0;
}

static void keep(uint8_t **dst, size_t *dn, const uint8_t *src, size_t n) {
    if (*dst) { explicit_bzero(*dst, *dn); free(*dst); }
    *dst = (uint8_t *)malloc(n ? n : 1);
    *dn = *dst ? n : 0;
    if (*dst && n) memcpy(*dst, src, n);
}

int ntlm_step(ntlm_t *st, const ntlm_server_t *srv, const uint8_t *blob, size_t len, buf_t *out) {
    spnego_in_t sp;
    int raw = len >= 8 && memcmp(blob, NTLMSSP_SIG, 8) == 0;
    const uint8_t *tok = blob; size_t tn = len;
    if (!raw) {
        if (spnego_parse(blob, len, &sp) < 0) return -2;
        tok = sp.tok; tn = sp.tok_n;
        // the value of mechTypes [0] is the DER MechTypeList (SEQUENCE OF),
        // exactly the bytes the mechListMIC covers
        if (sp.init && sp.types) keep(&st->mech_types, &st->mech_types_len, sp.types, sp.types_n);
    }
    if (st->stage == 0) {
        if (!tok || tn < 12 || memcmp(tok, NTLMSSP_SIG, 8) != 0) {
            // the client started with another mechanism (Kerberos): ask for NTLMSSP
            if (raw || !sp.init) return -2;
            spnego_resp(out, 1, 1, 0, 0, 0, 0);
            return 1;
        }
        if (le32(tok + 8) != 1) return -2;
        keep(&st->neg_msg, &st->neg_len, tok, tn);
        buf_t ch = { 0 };
        build_challenge(st, srv, le32(tok + 12), &ch);
        if (ch.bad) { buf_free(&ch); return -2; }
        keep(&st->chal_msg, &st->chal_len, ch.d, ch.n);
        if (raw) buf_raw(out, ch.d, ch.n);
        else spnego_resp(out, 1, 1, ch.d, ch.n, 0, 0);
        buf_free(&ch);
        st->stage = 1;
        return 1;
    }
    if (st->stage != 1 || !tok) return -2;
    if (check_authenticate(st, srv, tok, tn) < 0) return -1;
    st->stage = 2;
    if (raw) return 0;
    // SPNEGO integrity: when the client signs the mechanism list, check it
    // and sign it back.
    if (sp.mic && (st->flags & F_ESS) && st->mech_types) {
        uint8_t want[16], ours[16];
        ntlm_mac(st->session_key, st->flags, 1, st->mech_types, st->mech_types_len, want);
        if (sp.mic_n != 16 || timingsafe_bcmp(want, sp.mic, 16) != 0) return -1;
        ntlm_mac(st->session_key, st->flags, 0, st->mech_types, st->mech_types_len, ours);
        spnego_resp(out, 0, 0, 0, 0, ours, 16);
    } else {
        spnego_resp(out, 0, 0, 0, 0, 0, 0);
    }
    return 0;
}

void ntlm_free(ntlm_t *st) {
    if (st->neg_msg) { explicit_bzero(st->neg_msg, st->neg_len); free(st->neg_msg); }
    if (st->chal_msg) { explicit_bzero(st->chal_msg, st->chal_len); free(st->chal_msg); }
    if (st->mech_types) { explicit_bzero(st->mech_types, st->mech_types_len); free(st->mech_types); }
    explicit_bzero(st, sizeof(*st));
}
