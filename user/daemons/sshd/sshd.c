// SmolOS — SSH server (v5.1): Control Panel > Remote Shell.
//
// A user process started by Network Services when "ssh" is switched on
// (it is off by default). It gives a remote login to the same command
// shell as the Terminal window, over the SSH-2 protocol (RFC 4251-4254).
//
// The cryptography is not written here. It is OpenSSH's own code, copied
// unchanged from the signed openssh-9.9p2 release into lib/crypto/openssh:
//   key exchange   curve25519-sha256 (RFC 8731): smult_curve25519_ref.c,
//                  SHA-256 from openbsd-compat/sha2.c
//   host key       ssh-ed25519 (RFC 8709): ed25519.c
//   packets        chacha20-poly1305@openssh.com: cipher-chachapoly.c,
//                  chacha.c, poly1305.c (PROTOCOL.chacha20poly1305)
// This file only does the protocol around them. It follows OpenSSH's
// behaviour where RFCs leave room: the "strict KEX" extension against the
// Terrapin attack (PROTOCOL 1.10), padding rules, key derivation.
//
// What a client can do: log in to any account (v5.4) with its password,
// or with an ed25519 key listed in that account's own
// C:\Users\<name>\.ssh\authorized_keys; open one session with a shell
// ("ssh pc"), one command ("ssh pc dir"), or file transfer: the "sftp"
// subsystem (sftp, and scp since OpenSSH 9.0; sftp.c) or classic
// "scp -t" / "scp -f" (scp -O; scp.c). The session starts in the user's
// home folder and has that user's rights: while this program works for a
// connection it acts as that user (plat_become), so the kernel checks
// every file call against the account; it is SYSTEM only for its own
// files (settings, host key, log). File transfer never reaches
// C:\system, even for an Administrator. There is no port forwarding, agent
// forwarding or X11: every other request is refused. Wrong passwords are answered after 2 s, a connection gets
// 3 tries, and an address with 6 failures in 10 minutes is refused for
// 10 minutes. Unauthenticated connections are dropped after 60 s.
//
// One process serves all connections with poll(); nothing blocks except
// the shell commands themselves (SYS_SHELL, short) and the password check
// (one PBKDF2 run in the kernel).

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include "plat.h"
#include "includes.h"
#include "crypto_api.h"
#include "cipher-chachapoly.h"
#include "sshbuf.h"
#include "sftp.h"
#include "smolos/version.h"

int crypto_scalarmult_curve25519(unsigned char *, const unsigned char *, const unsigned char *);

#define SSHD_VERSION   "SSH-2.0-SmolOS_" SMOLOS_VERSION_STR
#define KEY_DIR        "/system/ssh"
#define CFG_PATH       KEY_DIR "/sshd.cfg"
#define HOSTKEY_PATH   KEY_DIR "/ssh_host_ed25519_key"
#define HOSTPUB_PATH   KEY_DIR "/ssh_host_ed25519_key.pub"
#define FPR_PATH       KEY_DIR "/fingerprint.txt"
#define LOG_PATH       KEY_DIR "/sshd.log"

#define MAX_CONN       8
#define MAX_PACKET     35000          // RFC 4253 6.1: at least 35000 must work
#define IN_CAP         (MAX_PACKET + 4 + 16 + 64)
#define OUT_MAX        (1024 * 1024)  // a client that stops reading is dropped
#define PEND_MAX       (256 * 1024)
#define OUR_WINDOW     (64 * 1024)
#define OUR_MAXPKT     32768
#define LOGIN_GRACE_MS 60000
#define PREAUTH_PER_IP 3               // v5.4: connections from one address still logging in
#define FAIL_DELAY_MS  2000
#define MAX_TRIES      3
#define PENALTY_FAILS  6
#define PENALTY_MS     (10 * 60 * 1000)
#define SHELL_OUT_CAP  32768

enum {
    MSG_DISCONNECT = 1, MSG_IGNORE = 2, MSG_UNIMPLEMENTED = 3, MSG_DEBUG = 4,
    MSG_SERVICE_REQUEST = 5, MSG_SERVICE_ACCEPT = 6,
    MSG_KEXINIT = 20, MSG_NEWKEYS = 21, MSG_KEX_ECDH_INIT = 30, MSG_KEX_ECDH_REPLY = 31,
    MSG_USERAUTH_REQUEST = 50, MSG_USERAUTH_FAILURE = 51, MSG_USERAUTH_SUCCESS = 52,
    MSG_USERAUTH_BANNER = 53, MSG_USERAUTH_PK_OK = 60,
    MSG_GLOBAL_REQUEST = 80, MSG_REQUEST_SUCCESS = 81, MSG_REQUEST_FAILURE = 82,
    MSG_CHANNEL_OPEN = 90, MSG_CHANNEL_OPEN_CONFIRMATION = 91, MSG_CHANNEL_OPEN_FAILURE = 92,
    MSG_CHANNEL_WINDOW_ADJUST = 93, MSG_CHANNEL_DATA = 94, MSG_CHANNEL_EXTENDED_DATA = 95,
    MSG_CHANNEL_EOF = 96, MSG_CHANNEL_CLOSE = 97, MSG_CHANNEL_REQUEST = 98,
    MSG_CHANNEL_SUCCESS = 99, MSG_CHANNEL_FAILURE = 100,
};
enum {
    DISC_PROTOCOL_ERROR = 2, DISC_KEX_FAILED = 3, DISC_MAC_ERROR = 5,
    DISC_SERVICE_NOT_AVAILABLE = 7, DISC_BY_APPLICATION = 11, DISC_TOO_MANY_CONNECTIONS = 12,
    DISC_NO_MORE_AUTH_METHODS = 14,
};

// ------------------------------------------------------------------ settings
static struct {
    unsigned port;
    int      password_login;
    int      max_sessions;
} g_cfg = { 22, 1, 4 };

static uint8_t g_host_sk[64], g_host_pk[32];
static plat_identity_t g_id;

// ------------------------------------------------------------------ buffers
// Reader over one received message. Every get checks the bounds; after
// the first failure `bad` stays set and everything reads as empty.
typedef struct { const uint8_t *p; uint32_t n, off; int bad; } rd_t;

static void rd_init(rd_t *r, const uint8_t *p, uint32_t n) { r->p = p; r->n = n; r->off = 0; r->bad = 0; }
static uint8_t rd_u8(rd_t *r) {
    if (r->bad || r->n - r->off < 1) { r->bad = 1; return 0; }
    return r->p[r->off++];
}
static uint32_t rd_u32(rd_t *r) {
    if (r->bad || r->n - r->off < 4) { r->bad = 1; return 0; }
    uint32_t v = PEEK_U32(r->p + r->off);
    r->off += 4;
    return v;
}
static const uint8_t *rd_str(rd_t *r, uint32_t *len) {
    uint32_t l = rd_u32(r);
    if (r->bad || l > r->n - r->off) { r->bad = 1; *len = 0; return (const uint8_t *)""; }
    const uint8_t *s = r->p + r->off;
    r->off += l;
    *len = l;
    return s;
}
// A string that must be text: no NUL bytes, shorter than cap.
static void rd_cstr(rd_t *r, char *out, size_t cap) {
    uint32_t l;
    const uint8_t *s = rd_str(r, &l);
    if (r->bad || l >= cap || memchr(s, 0, l)) { r->bad = 1; out[0] = 0; return; }
    memcpy(out, s, l);
    out[l] = 0;
}

// Growable writer. Memory that held secrets is wiped before it is freed.
typedef struct { uint8_t *d; size_t n, cap; int bad; } wr_t;

static void wr_free(wr_t *w) {
    if (w->d) { explicit_bzero(w->d, w->cap); free(w->d); }
    w->d = 0; w->n = w->cap = 0; w->bad = 0;
}
static int wr_room(wr_t *w, size_t k) {
    if (w->bad) return 0;
    if (w->n + k <= w->cap) return 1;
    size_t nc = w->cap ? w->cap : 256;
    while (nc < w->n + k) nc *= 2;
    if (nc > 4 * 1024 * 1024) { w->bad = 1; return 0; }
    uint8_t *nd = (uint8_t *)malloc(nc);
    if (!nd) { w->bad = 1; return 0; }
    if (w->d) { memcpy(nd, w->d, w->n); explicit_bzero(w->d, w->cap); free(w->d); }
    w->d = nd; w->cap = nc;
    return 1;
}
static void wr_raw(wr_t *w, const void *p, size_t k) { if (k && wr_room(w, k)) { memcpy(w->d + w->n, p, k); w->n += k; } }
static void wr_u8(wr_t *w, uint8_t v) { wr_raw(w, &v, 1); }
static void wr_u32(wr_t *w, uint32_t v) { uint8_t b[4]; POKE_U32(b, v); wr_raw(w, b, 4); }
static void wr_str(wr_t *w, const void *p, size_t k) { wr_u32(w, (uint32_t)k); wr_raw(w, p, k); }
static void wr_cstr(wr_t *w, const char *s) { wr_str(w, s, strlen(s)); }
// RFC 4251 mpint of an unsigned big-endian number (sshbuf_put_bignum2_bytes)
static void wr_mpint(wr_t *w, const uint8_t *v, size_t len) {
    while (len > 0 && *v == 0) { v++; len--; }
    int pre = len > 0 && (v[0] & 0x80);
    wr_u32(w, (uint32_t)(len + pre));
    if (pre) wr_u8(w, 0);
    wr_raw(w, v, len);
}
static void wr_consume(wr_t *w, size_t k) {
    if (k >= w->n) { w->n = 0; return; }
    memmove(w->d, w->d + k, w->n - k);
    w->n -= k;
}

// ------------------------------------------------------------------ base64
static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static void b64_encode(const uint8_t *in, size_t n, char *out, int pad) {
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < n) v |= (uint32_t)in[i + 1] << 8;
        if (i + 2 < n) v |= in[i + 2];
        out[o++] = B64[(v >> 18) & 63];
        out[o++] = B64[(v >> 12) & 63];
        if (i + 1 < n) out[o++] = B64[(v >> 6) & 63]; else if (pad) out[o++] = '=';
        if (i + 2 < n) out[o++] = B64[v & 63]; else if (pad) out[o++] = '=';
    }
    out[o] = 0;
}
static int b64_val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}
// Decodes until the first character that is not base64; returns bytes or -1.
static int b64_decode(const char *in, uint8_t *out, size_t cap) {
    uint32_t acc = 0; int bits = 0; size_t o = 0;
    for (; *in && *in != '='; in++) {
        int v = b64_val(*in);
        if (v < 0) break;
        acc = (acc << 6) | (uint32_t)v; bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o >= cap) return -1;
            out[o++] = (uint8_t)(acc >> bits);
        }
    }
    return (int)o;
}

static void hex_encode(const uint8_t *in, size_t n, char *out) {
    static const char d[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) { out[2 * i] = d[in[i] >> 4]; out[2 * i + 1] = d[in[i] & 15]; }
    out[2 * n] = 0;
}
static int hex_decode(const char *in, uint8_t *out, size_t n) {
    for (size_t i = 0; i < 2 * n; i++) {
        char c = in[i];
        int v = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (v < 0) return -1;
        if (i & 1) out[i / 2] = (uint8_t)(out[i / 2] | v); else out[i / 2] = (uint8_t)(v << 4);
    }
    return 0;
}


static void ip_str(uint32_t ip, char *out, size_t cap) {
    snprintf(out, cap, "%u.%u.%u.%u", (ip >> 24) & 255, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
}

// ------------------------------------------------------------------ log
static void logf_(uint32_t ip, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void logf_(uint32_t ip, const char *fmt, ...) {
    char msg[200], line[260], ts[24], ips[20];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    // v5.5: names from the network may hold line breaks: one message, one line
    for (char *q = msg; *q; q++) if ((unsigned char)*q < 0x20 || *q == 0x7F) *q = '?';
    ip_str(ip, ips, sizeof(ips));
    plat_log("%s %s", ip ? ips : "-", msg);
    plat_time_str(ts, sizeof(ts));
    snprintf(line, sizeof(line), "%s  %-15s  %s\r\n", ts, ip ? ips : "-", msg);
    uint32_t old = plat_become(PLAT_UID_SYSTEM);          // v5.4: the log is ours, not the user's
    plat_append_file(LOG_PATH, line, 128 * 1024);
    plat_become(old);
}

// Time since t. Timestamps taken after `now` was read (a connection
// accepted in this round) count as 0, not as a wrapped-around 584 million years.
static uint64_t since(uint64_t now, uint64_t t) { return now > t ? now - t : 0; }

// ------------------------------------------------------------------ penalties
// Per-address failure counts (like OpenSSH's PerSourcePenalties).
static struct { uint32_t ip; int fails; uint64_t first, until; } g_pen[32];

static int penalized(uint32_t ip, uint64_t now) {
    for (int i = 0; i < 32; i++) if (g_pen[i].ip == ip && g_pen[i].until > now) return 1;
    return 0;
}
static void penalty_fail(uint32_t ip, uint64_t now) {
    int slot = -1, oldest = 0;
    for (int i = 0; i < 32; i++) {
        if (g_pen[i].ip == ip) { slot = i; break; }
        if (g_pen[i].first < g_pen[oldest].first) oldest = i;
    }
    if (slot < 0) { slot = oldest; memset(&g_pen[slot], 0, sizeof(g_pen[slot])); g_pen[slot].ip = ip; }
    if (since(now, g_pen[slot].first) > PENALTY_MS) { g_pen[slot].first = now; g_pen[slot].fails = 0; }
    if (++g_pen[slot].fails >= PENALTY_FAILS) {
        g_pen[slot].until = now + PENALTY_MS;
        g_pen[slot].fails = 0;
        logf_(ip, "too many failed logins: address refused for 10 minutes");
    }
}

// ------------------------------------------------------------------ connection
enum { KS_NONE, KS_WAIT_ECDH, KS_WAIT_NEWKEYS };

typedef struct {
    int       used, fd;
    uint32_t  ip; uint16_t port;
    uint64_t  start, closing_since;
    int       closing;                 // no more input; close once the output is sent
    int       got_version;
    char      v_c[256];                // client version line (no CR LF)

    uint8_t  *in; uint32_t in_n;       // raw bytes from the network
    uint8_t  *dec;                     // one decrypted packet
    wr_t      out;                     // encrypted bytes waiting for the network
    uint32_t  rx_seq, tx_seq, cur_seq;
    struct chachapoly_ctx *rx_cc, *tx_cc, *next_rx, *next_tx;

    int       kex, kexinit_sent, kex_done_once, strict, skip_next;
    wr_t      i_c, i_s;                // KEXINIT payloads for the exchange hash
    uint8_t   sid[32]; int have_sid;

    int       service_ok, auth_ok, tries, banner_sent;
    char      user[64];                // as typed; after login the account's own spelling
    uint32_t  uid;                     // v5.4: the account (after login)
    char      home[64];                // "/Users/<name>"
    int       is_admin;
    uint64_t  hold_until;              // a delayed USERAUTH_FAILURE is pending
    int       hold_partial;

    int       ch_open; uint32_t ch_peer, ch_peer_win, ch_peer_max, ch_our_win;
    int       ch_pty, ch_started, ch_exit_pending, ch_exit_code, ch_close_sent, ch_close_rcvd, ch_eof_sent;
    wr_t      pend;                    // channel output waiting for window
    int       ch_eof_rcvd;
    sftp_t   *sftp;                    // the session is the "sftp" subsystem
    scp_t    *scp;                     // the session runs "scp -t" / "scp -f"
    char      line[256]; int line_n, esc;
    char      cwd[260];
} conn_t;

static conn_t g_c[MAX_CONN];

static void send_packet(conn_t *c, const uint8_t *payload, uint32_t len);
static void ch_flush(conn_t *c);

static void conn_free(conn_t *c) {
    if (c->fd >= 0) plat_close(c->fd);
    if (c->sftp) { sftp_free(c->sftp); c->sftp = 0; }
    if (c->scp) { scp_free(c->scp); c->scp = 0; }
    if (c->rx_cc) chachapoly_free(c->rx_cc);
    if (c->tx_cc) chachapoly_free(c->tx_cc);
    if (c->next_rx) chachapoly_free(c->next_rx);
    if (c->next_tx) chachapoly_free(c->next_tx);
    if (c->in) { explicit_bzero(c->in, IN_CAP); free(c->in); }
    if (c->dec) { explicit_bzero(c->dec, IN_CAP); free(c->dec); }
    wr_free(&c->out); wr_free(&c->i_c); wr_free(&c->i_s); wr_free(&c->pend);
    explicit_bzero(c, sizeof(*c));
    c->fd = -1;
}

static void conn_close(conn_t *c, const char *why) {
    if (!c->closing) {
        if (why) logf_(c->ip, "connection closed: %s", why);
        c->closing = 1;
        c->closing_since = plat_ms();
    }
}

static void disconnect(conn_t *c, uint32_t reason, const char *text) {
    if (c->closing) return;
    wr_t p = { 0 };
    wr_u8(&p, MSG_DISCONNECT); wr_u32(&p, reason); wr_cstr(&p, text); wr_cstr(&p, "");
    if (!p.bad) send_packet(c, p.d, (uint32_t)p.n);
    wr_free(&p);
    conn_close(c, text);
}

// ------------------------------------------------------------------ packets
// RFC 4253 section 6, with OpenSSH's rules for chacha20-poly1305: the
// length field is encrypted separately and not counted in the padding
// alignment; the Poly1305 tag covers the encrypted length and payload.
static void send_packet(conn_t *c, const uint8_t *payload, uint32_t len) {
    uint32_t base = c->tx_cc ? 1 + len : 4 + 1 + len;
    uint32_t pad = 8 - (base % 8);
    if (pad < 4) pad += 8;
    uint32_t plen = 1 + len + pad;
    uint32_t total = 4 + plen + (c->tx_cc ? 16 : 0);
    if (c->out.n + total > OUT_MAX || !wr_room(&c->out, total)) { conn_close(c, "client is not reading"); return; }
    uint8_t *p = c->out.d + c->out.n;
    POKE_U32(p, plen);
    p[4] = (uint8_t)pad;
    memcpy(p + 5, payload, len);
    plat_random(p + 5 + len, pad);
    if (c->tx_cc) chachapoly_crypt(c->tx_cc, c->tx_seq, p, p, plen, 4, 16, 1);
    c->out.n += total;
    c->tx_seq++;
    if (len > 0 && payload[0] == MSG_NEWKEYS) {
        if (c->tx_cc) chachapoly_free(c->tx_cc);
        c->tx_cc = c->next_tx; c->next_tx = 0;
        if (c->strict) c->tx_seq = 0;          // PROTOCOL 1.10 b)
    }
}

// Returns 1 with a payload, 0 when more bytes are needed, -1 on error.
static int next_packet(conn_t *c, const uint8_t **payload, uint32_t *plen_out) {
    if (c->in_n < 4) return 0;
    uint32_t plen;
    if (c->rx_cc) {
        if (chachapoly_get_length(c->rx_cc, &plen, c->rx_seq, c->in, 4) != 0) return 0;
    } else {
        plen = PEEK_U32(c->in);
    }
    if (plen < 5 || plen > MAX_PACKET || (c->rx_cc ? plen % 8 : (plen + 4) % 8) != 0) {
        disconnect(c, DISC_PROTOCOL_ERROR, "bad packet length");
        return -1;
    }
    uint32_t need = 4 + plen + (c->rx_cc ? 16 : 0);
    if (c->in_n < need) return 0;
    if (c->rx_cc) {
        if (chachapoly_crypt(c->rx_cc, c->rx_seq, c->dec, c->in, plen, 4, 16, 0) != 0) {
            disconnect(c, DISC_MAC_ERROR, "corrupted packet (MAC error)");
            return -1;
        }
    } else {
        memcpy(c->dec, c->in, 4 + plen);
    }
    memmove(c->in, c->in + need, c->in_n - need);
    c->in_n -= need;
    uint32_t pad = c->dec[4];
    if (pad < 4 || pad >= plen - 1) { disconnect(c, DISC_PROTOCOL_ERROR, "bad padding"); return -1; }
    c->cur_seq = c->rx_seq++;
    *payload = c->dec + 5;
    *plen_out = plen - 1 - pad;
    return 1;
}

// ------------------------------------------------------------------ key exchange
static const char *KEX_ALGS = "curve25519-sha256,curve25519-sha256@libssh.org";
static const char *HOSTKEY_ALG = "ssh-ed25519";
static const char *CIPHER = "chacha20-poly1305@openssh.com";

// Is `name` (length n) an element of the comma-separated list?
static int list_has(const char *list, const char *name, size_t n) {
    const char *p = list;
    while (*p) {
        const char *e = strchr(p, ',');
        size_t l = e ? (size_t)(e - p) : strlen(p);
        if (l == n && memcmp(p, name, n) == 0) return 1;
        if (!e) break;
        p = e + 1;
    }
    return 0;
}
// First element of the client's list that we support (RFC 4253 7.1).
static int choose(const uint8_t *cl, uint32_t cn, const char *ours, char *out, size_t cap) {
    uint32_t i = 0;
    while (i < cn) {
        uint32_t j = i;
        while (j < cn && cl[j] != ',') j++;
        if (j > i && list_has(ours, (const char *)cl + i, j - i)) {
            if (j - i >= cap) return 0;
            memcpy(out, cl + i, j - i); out[j - i] = 0;
            return 1;
        }
        i = j + 1;
    }
    return 0;
}
static int nl_has(const uint8_t *cl, uint32_t cn, const char *name) {
    size_t n = strlen(name);
    uint32_t i = 0;
    while (i < cn) {
        uint32_t j = i;
        while (j < cn && cl[j] != ',') j++;
        if (j - i == n && memcmp(cl + i, name, n) == 0) return 1;
        i = j + 1;
    }
    return 0;
}
static int nl_first_is(const uint8_t *cl, uint32_t cn, const char *name) {
    size_t n = strlen(name);
    uint32_t j = 0;
    while (j < cn && cl[j] != ',') j++;
    return j == n && memcmp(cl, name, n) == 0;
}

static void send_kexinit(conn_t *c) {
    wr_t *w = &c->i_s;
    wr_free(w);
    uint8_t cookie[16];
    plat_random(cookie, sizeof(cookie));
    char kex[160];
    snprintf(kex, sizeof(kex), "%s%s", KEX_ALGS, c->kex_done_once ? "" : ",kex-strict-s-v00@openssh.com");
    wr_u8(w, MSG_KEXINIT);
    wr_raw(w, cookie, 16);
    wr_cstr(w, kex);
    wr_cstr(w, HOSTKEY_ALG);
    wr_cstr(w, CIPHER); wr_cstr(w, CIPHER);
    // The MAC lists are not used with an AEAD cipher; clients still list MACs.
    wr_cstr(w, "hmac-sha2-256-etm@openssh.com,hmac-sha2-256");
    wr_cstr(w, "hmac-sha2-256-etm@openssh.com,hmac-sha2-256");
    wr_cstr(w, "none"); wr_cstr(w, "none");
    wr_cstr(w, ""); wr_cstr(w, "");
    wr_u8(w, 0);
    wr_u32(w, 0);
    if (w->bad) { conn_close(c, "out of memory"); return; }
    send_packet(c, w->d, (uint32_t)w->n);
    c->kexinit_sent = 1;
}

static void on_kexinit(conn_t *c, const uint8_t *pl, uint32_t n) {
    if (c->kex != KS_NONE) { disconnect(c, DISC_PROTOCOL_ERROR, "unexpected KEXINIT"); return; }
    wr_free(&c->i_c);
    wr_raw(&c->i_c, pl, n);
    if (c->i_c.bad) { conn_close(c, "out of memory"); return; }
    rd_t r; rd_init(&r, pl, n);
    rd_u8(&r);
    for (int i = 0; i < 16; i++) rd_u8(&r);
    uint32_t len[10]; const uint8_t *nl[10];
    for (int i = 0; i < 10; i++) nl[i] = rd_str(&r, &len[i]);
    int follows = rd_u8(&r);
    rd_u32(&r);
    if (r.bad) { disconnect(c, DISC_PROTOCOL_ERROR, "bad KEXINIT"); return; }
    if (!c->kex_done_once && nl_has(nl[0], len[0], "kex-strict-c-v00@openssh.com")) c->strict = 1;
    char a[64];
    if (!choose(nl[0], len[0], KEX_ALGS, a, sizeof(a)) ||
        !choose(nl[1], len[1], HOSTKEY_ALG, a, sizeof(a)) ||
        !choose(nl[2], len[2], CIPHER, a, sizeof(a)) ||
        !choose(nl[3], len[3], CIPHER, a, sizeof(a)) ||
        !choose(nl[6], len[6], "none", a, sizeof(a)) ||
        !choose(nl[7], len[7], "none", a, sizeof(a))) {
        disconnect(c, DISC_KEX_FAILED, "no common algorithm: this server needs curve25519-sha256, ssh-ed25519 and chacha20-poly1305@openssh.com (OpenSSH 6.5 or newer, PuTTY 0.68 or newer)");
        return;
    }
    // A guessed first KEX packet is discarded when the guess was wrong.
    c->skip_next = follows && !(nl_first_is(nl[0], len[0], "curve25519-sha256") || nl_first_is(nl[0], len[0], "curve25519-sha256@libssh.org")) ;
    if (follows && !nl_first_is(nl[1], len[1], HOSTKEY_ALG)) c->skip_next = 1;
    if (!c->kexinit_sent) send_kexinit(c);
    c->kex = KS_WAIT_ECDH;
}

static void hash_string(SHA2_CTX *h, const void *p, size_t n) {
    uint8_t b[4]; POKE_U32(b, (uint32_t)n);
    SHA256Update(h, b, 4);
    SHA256Update(h, (const uint8_t *)p, n);
}

// RFC 4253 7.2: K1 = HASH(K || H || X || session_id), Kn = HASH(K || H || K1..Kn-1)
static void derive_key(const wr_t *K, const uint8_t H[32], const uint8_t sid[32], char x, uint8_t out[64]) {
    SHA2_CTX h;
    SHA256Init(&h); SHA256Update(&h, K->d, K->n); SHA256Update(&h, H, 32);
    SHA256Update(&h, (const uint8_t *)&x, 1); SHA256Update(&h, sid, 32); SHA256Final(out, &h);
    SHA256Init(&h); SHA256Update(&h, K->d, K->n); SHA256Update(&h, H, 32);
    SHA256Update(&h, out, 32); SHA256Final(out + 32, &h);
    explicit_bzero(&h, sizeof(h));
}

static void on_kex_ecdh_init(conn_t *c, rd_t *r) {
    uint32_t qlen;
    const uint8_t *qc = rd_str(r, &qlen);
    if (r->bad || qlen != 32) { disconnect(c, DISC_KEX_FAILED, "bad curve25519 key"); return; }
    uint8_t eph[32], qs[32], k[32], zero[32], H[32], sm[32 + 64], kc[64], ks[64];
    static const uint8_t basepoint[32] = { 9 };
    plat_random(eph, sizeof(eph));
    crypto_scalarmult_curve25519(qs, eph, basepoint);
    crypto_scalarmult_curve25519(k, eph, qc);
    explicit_bzero(eph, sizeof(eph));
    memset(zero, 0, sizeof(zero));
    if (timingsafe_bcmp(zero, k, 32) == 0) { disconnect(c, DISC_KEX_FAILED, "bad curve25519 key"); return; }

    wr_t K = { 0 }, hk = { 0 }, sig = { 0 }, p = { 0 };
    wr_mpint(&K, k, 32);
    explicit_bzero(k, sizeof(k));
    wr_cstr(&hk, HOSTKEY_ALG); wr_str(&hk, g_host_pk, 32);

    SHA2_CTX h;
    SHA256Init(&h);
    hash_string(&h, c->v_c, strlen(c->v_c));
    hash_string(&h, SSHD_VERSION, strlen(SSHD_VERSION));
    hash_string(&h, c->i_c.d, c->i_c.n);
    hash_string(&h, c->i_s.d, c->i_s.n);
    hash_string(&h, hk.d, hk.n);
    hash_string(&h, qc, 32);
    hash_string(&h, qs, 32);
    SHA256Update(&h, K.d, K.n);
    SHA256Final(H, &h);
    if (!c->have_sid) { memcpy(c->sid, H, 32); c->have_sid = 1; }

    unsigned long long smlen = 0;
    crypto_sign_ed25519(sm, &smlen, H, 32, g_host_sk);
    wr_cstr(&sig, HOSTKEY_ALG); wr_str(&sig, sm, 64);

    wr_u8(&p, MSG_KEX_ECDH_REPLY);
    wr_str(&p, hk.d, hk.n);
    wr_str(&p, qs, 32);
    wr_str(&p, sig.d, sig.n);
    int bad = K.bad || hk.bad || sig.bad || p.bad;
    if (!bad) {
        derive_key(&K, H, c->sid, 'C', kc);
        derive_key(&K, H, c->sid, 'D', ks);
        if (c->next_rx) chachapoly_free(c->next_rx);
        if (c->next_tx) chachapoly_free(c->next_tx);
        c->next_rx = chachapoly_new(kc, 64);
        c->next_tx = chachapoly_new(ks, 64);
        bad = !c->next_rx || !c->next_tx;
    }
    explicit_bzero(kc, sizeof(kc)); explicit_bzero(ks, sizeof(ks)); explicit_bzero(H, sizeof(H));
    if (bad) { wr_free(&K); wr_free(&hk); wr_free(&sig); wr_free(&p); conn_close(c, "out of memory"); return; }
    send_packet(c, p.d, (uint32_t)p.n);
    uint8_t nk = MSG_NEWKEYS;
    send_packet(c, &nk, 1);                  // switches to the new outgoing keys
    wr_free(&K); wr_free(&hk); wr_free(&sig); wr_free(&p);
    c->kex = KS_WAIT_NEWKEYS;
}

static void on_newkeys(conn_t *c) {
    if (c->kex != KS_WAIT_NEWKEYS || !c->next_rx) { disconnect(c, DISC_PROTOCOL_ERROR, "unexpected NEWKEYS"); return; }
    if (c->rx_cc) chachapoly_free(c->rx_cc);
    c->rx_cc = c->next_rx; c->next_rx = 0;
    if (c->strict) c->rx_seq = 0;            // PROTOCOL 1.10 b)
    c->kex = KS_NONE;
    c->kexinit_sent = 0;
    wr_free(&c->i_c); wr_free(&c->i_s);
    if (!c->kex_done_once) logf_(c->ip, "key exchange done (curve25519-sha256, chacha20-poly1305%s)", c->strict ? ", strict" : "");
    c->kex_done_once = 1;
    ch_flush(c);                             // output held back during a re-key
}

// ------------------------------------------------------------------ channel output

static void ch_write(conn_t *c, const char *s, size_t n) {
    if (!c->ch_open || c->ch_close_sent) return;
    if (c->pend.n + n > PEND_MAX) n = PEND_MAX > c->pend.n ? PEND_MAX - c->pend.n : 0;
    // with a terminal, lines end in CR LF
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\n' && c->ch_pty) wr_u8(&c->pend, '\r');
        wr_u8(&c->pend, (uint8_t)s[i]);
    }
    ch_flush(c);
}
static void ch_print(conn_t *c, const char *s) { ch_write(c, s, strlen(s)); }

static void ch_send_close(conn_t *c) {
    wr_t p = { 0 };
    wr_u8(&p, MSG_CHANNEL_REQUEST); wr_u32(&p, c->ch_peer); wr_cstr(&p, "exit-status"); wr_u8(&p, 0); wr_u32(&p, (uint32_t)c->ch_exit_code);
    send_packet(c, p.d, (uint32_t)p.n);
    p.n = 0;
    if (!c->ch_eof_sent) { wr_u8(&p, MSG_CHANNEL_EOF); wr_u32(&p, c->ch_peer); send_packet(c, p.d, (uint32_t)p.n); p.n = 0; c->ch_eof_sent = 1; }
    wr_u8(&p, MSG_CHANNEL_CLOSE); wr_u32(&p, c->ch_peer);
    send_packet(c, p.d, (uint32_t)p.n);
    wr_free(&p);
    c->ch_close_sent = 1;
    if (c->ch_close_rcvd) c->ch_open = 0;
}

static void ch_flush(conn_t *c) {
    if (!c->ch_open || c->kex != KS_NONE) return;       // nothing but KEX during a key exchange
    while (c->pend.n > 0 && c->ch_peer_win > 0 && !c->closing) {
        uint32_t k = (uint32_t)c->pend.n;
        if (k > c->ch_peer_win) k = c->ch_peer_win;
        if (k > c->ch_peer_max) k = c->ch_peer_max;
        if (k > 16384) k = 16384;
        wr_t p = { 0 };
        wr_u8(&p, MSG_CHANNEL_DATA); wr_u32(&p, c->ch_peer); wr_str(&p, c->pend.d, k);
        if (p.bad) { wr_free(&p); conn_close(c, "out of memory"); return; }
        send_packet(c, p.d, (uint32_t)p.n);
        wr_free(&p);
        wr_consume(&c->pend, k);
        c->ch_peer_win -= k;
    }
    if (c->pend.n == 0 && c->ch_exit_pending && !c->ch_close_sent) ch_send_close(c);
}

static void ch_finish(conn_t *c, int code) {
    c->ch_exit_pending = 1;
    c->ch_exit_code = code;
    ch_flush(c);
}

// ------------------------------------------------------------------ file transfer (sftp.c, scp.c)
// Their output goes to the channel byte for byte. They only run while
// the channel buffer has room for their largest reply, and it is kept
// under PEND_MAX / 2 so that process_input() keeps reading (the client's
// WINDOW_ADJUST is what drains it). Their input is limited by the
// window we give out, which only grows again as they consume it.
// They also wait while the encrypted output for the network is large:
// the client's window (2 MiB for OpenSSH) can be far more than a slow
// network drains, and OUT_MAX would end the connection.
#define XFER_PEND_LIMIT (PEND_MAX / 2)
#define XFER_OUT_LIMIT  (OUT_MAX / 4)

static void xfer_out(void *ctx, const void *p, size_t n) {
    conn_t *c = (conn_t *)ctx;
    if (!c->ch_open || c->ch_close_sent) return;
    wr_raw(&c->pend, p, n);
    if (c->pend.bad) { conn_close(c, "out of memory"); return; }
    ch_flush(c);
}
static void xfer_log(void *ctx, const char *msg) { conn_t *c = (conn_t *)ctx; logf_(c->ip, "%s", msg); }

static void xfer_io(conn_t *c, xfer_io_t *io) {
    io->out = xfer_out; io->log = xfer_log; io->ctx = c; io->user = c->user; io->home = c->home;
}

static void xfer_start(conn_t *c) {
    // grow the window from OUR_WINDOW to XFER_IN_MAX: one SFTP request
    // (up to 64 KiB) must always be able to arrive whole
    wr_t p = { 0 };
    wr_u8(&p, MSG_CHANNEL_WINDOW_ADJUST); wr_u32(&p, c->ch_peer); wr_u32(&p, XFER_IN_MAX - OUR_WINDOW);
    send_packet(c, p.d, (uint32_t)p.n);
    wr_free(&p);
    c->ch_our_win += XFER_IN_MAX - OUR_WINDOW;
}

static void xfer_pump(conn_t *c) {
    if ((!c->sftp && !c->scp) || !c->ch_open || c->ch_exit_pending || c->closing) return;
    size_t room = c->pend.n < XFER_PEND_LIMIT ? XFER_PEND_LIMIT - c->pend.n : 0;
    if (c->out.n > XFER_OUT_LIMIT) room = 0;
    size_t buffered;
    if (c->sftp) {
        if (sftp_run(c->sftp, room) < 0) { logf_(c->ip, "sftp: bad request from the client"); ch_finish(c, 1); return; }
        buffered = sftp_buffered(c->sftp);
        if (c->ch_eof_rcvd && buffered == 0) { ch_finish(c, 0); return; }
    } else {
        if (scp_run(c->scp, room)) { ch_finish(c, scp_exit_code(c->scp)); return; }
        buffered = scp_buffered(c->scp);
    }
    if (c->closing || !c->ch_open) return;
    // give back the window for what was consumed
    size_t avail = XFER_IN_MAX - buffered;
    if (avail > c->ch_our_win && avail - c->ch_our_win >= XFER_IN_MAX / 4) {
        wr_t p = { 0 };
        wr_u8(&p, MSG_CHANNEL_WINDOW_ADJUST); wr_u32(&p, c->ch_peer); wr_u32(&p, (uint32_t)(avail - c->ch_our_win));
        send_packet(c, p.d, (uint32_t)p.n);
        wr_free(&p);
        c->ch_our_win = (uint32_t)avail;
    }
}

// ------------------------------------------------------------------ shell
static void prompt(conn_t *c) {
    char p[300];
    // canonical "/a/b" -> "C:\a\b>", "/" -> "C:\>"
    size_t o = 0;
    p[o++] = 'C'; p[o++] = ':';
    for (const char *s = c->cwd; *s && o < sizeof(p) - 4; s++) p[o++] = *s == '/' ? '\\' : *s;
    if (o == 2) p[o++] = '\\';
    p[o++] = '>'; p[o++] = ' '; p[o] = 0;
    ch_print(c, p);
}

static void run_command(conn_t *c, const char *cmd) {
    char *out = (char *)malloc(SHELL_OUT_CAP);
    if (!out) { ch_print(c, "out of memory\n"); return; }
    long n = plat_shell(cmd, out, SHELL_OUT_CAP, c->cwd);
    if (n > 0) ch_write(c, out, (size_t)n);
    else if (n < 0) ch_print(c, "the command could not run\n");
    free(out);
}

static int is_exit(const char *s) { return !strcmp(s, "exit") || !strcmp(s, "logout") || !strcmp(s, "quit") || !strcmp(s, "bye"); }

// Line editing for the interactive shell: echo, backspace, Ctrl-C/D/U,
// escape sequences (arrow keys) ignored.
static void shell_input(conn_t *c, const uint8_t *d, uint32_t n) {
    for (uint32_t i = 0; i < n && c->ch_open && !c->ch_exit_pending; i++) {
        uint8_t ch = d[i];
        if (c->esc == 1) { c->esc = (ch == '[' || ch == 'O') ? 2 : 0; continue; }
        if (c->esc == 2) { if (ch >= 0x40 && ch <= 0x7E) c->esc = 0; continue; }
        if (ch == 0x1B) { c->esc = 1; continue; }
        if (ch == '\r' || ch == '\n') {
            if (ch == '\n' && i > 0 && d[i - 1] == '\r') continue;
            ch_print(c, "\n");
            c->line[c->line_n] = 0;
            char *s = c->line;
            while (*s == ' ') s++;
            size_t l = strlen(s);
            while (l > 0 && s[l - 1] == ' ') s[--l] = 0;
            if (is_exit(s)) { ch_finish(c, 0); return; }
            if (*s) run_command(c, s);
            c->line_n = 0;
            prompt(c);
        } else if (ch == 0x7F || ch == 0x08) {
            if (c->line_n > 0) { c->line_n--; if (c->ch_pty) ch_print(c, "\b \b"); }
        } else if (ch == 0x03) {
            c->line_n = 0;
            ch_print(c, "^C\n");
            prompt(c);
        } else if (ch == 0x04) {
            if (c->line_n == 0) { ch_print(c, "logout\n"); ch_finish(c, 0); return; }
        } else if (ch == 0x15) {
            while (c->line_n > 0) { c->line_n--; if (c->ch_pty) ch_print(c, "\b \b"); }
        } else if (ch >= 0x20 && ch <= 0x7E) {
            if (c->line_n < (int)sizeof(c->line) - 1) {
                c->line[c->line_n++] = (char)ch;
                if (c->ch_pty) ch_write(c, (const char *)&ch, 1);
            }
        }
    }
}

static void start_shell(conn_t *c) {
    char b[200];
    snprintf(b, sizeof(b), "SmolOS " SMOLOS_VERSION_STR " remote shell on %s. Type 'help' for commands, 'exit' to leave.\n", g_id.computer);
    ch_print(c, b);
    prompt(c);
}

// ------------------------------------------------------------------ user authentication
static void send_auth_failure(conn_t *c, int partial) {
    wr_t p = { 0 };
    wr_u8(&p, MSG_USERAUTH_FAILURE);
    wr_cstr(&p, g_cfg.password_login ? "publickey,password" : "publickey");
    wr_u8(&p, (uint8_t)partial);
    send_packet(c, p.d, (uint32_t)p.n);
    wr_free(&p);
}

static void auth_failed(conn_t *c, const char *how) {
    uint64_t now = plat_ms();
    c->tries++;
    logf_(c->ip, "login failed for '%s' (%s), try %d of %d", c->user, how, c->tries, MAX_TRIES);
    penalty_fail(c->ip, now);
    if (c->tries >= MAX_TRIES) { disconnect(c, DISC_NO_MORE_AUTH_METHODS, "Too many authentication failures"); return; }
    c->hold_until = now + FAIL_DELAY_MS;       // answer (and read on) after the delay
    c->hold_partial = 0;
}

static void auth_success(conn_t *c, const plat_user_t *u, const char *how) {
    uint8_t m = MSG_USERAUTH_SUCCESS;
    send_packet(c, &m, 1);
    c->auth_ok = 1;
    c->uid = u->uid;
    c->is_admin = u->admin;
    snprintf(c->user, sizeof(c->user), "%s", u->name);
    snprintf(c->home, sizeof(c->home), "%s", u->home);
    snprintf(c->cwd, sizeof(c->cwd), "%s", u->home);      // the shell starts at home
    logf_(c->ip, "login ok for '%s' (%s, %s)", c->user, how, u->admin ? "Administrator" : "Standard user");
}

// v5.4: is this ed25519 key in the account's own authorized_keys
// (C:\Users\<name>\.ssh\authorized_keys)? Read as SYSTEM: the
// connection is not logged in yet.
static int key_authorized(const plat_user_t *u, const uint8_t *blob, uint32_t bn) {
    static char text[16384];
    char path[128];
    snprintf(path, sizeof(path), "%s/.ssh/authorized_keys", u->home);
    uint32_t old = plat_become(PLAT_UID_SYSTEM);
    long n = plat_read_file(path, text, sizeof(text) - 1);
    plat_become(old);
    if (n <= 0) return 0;
    text[n] = 0;
    char *save = 0;
    for (char *ln = strtok_r(text, "\r\n", &save); ln; ln = strtok_r(0, "\r\n", &save)) {
        while (*ln == ' ' || *ln == '\t') ln++;
        if (strncmp(ln, "ssh-ed25519 ", 12) != 0) continue;
        char *b = ln + 12;
        while (*b == ' ') b++;
        uint8_t kb[128];
        int kn = b64_decode(b, kb, sizeof(kb));
        if (kn == (int)bn && timingsafe_bcmp(kb, blob, bn) == 0) return 1;
    }
    return 0;
}

static void on_userauth(conn_t *c, rd_t *r) {
    if (c->auth_ok) return;                             // RFC 4252 5.1: ignore
    char user[64], service[32], method[32];
    rd_cstr(r, user, sizeof(user)); rd_cstr(r, service, sizeof(service)); rd_cstr(r, method, sizeof(method));
    if (r->bad) { disconnect(c, DISC_PROTOCOL_ERROR, "bad USERAUTH_REQUEST"); return; }
    if (strcmp(service, "ssh-connection")) { disconnect(c, DISC_SERVICE_NOT_AVAILABLE, "unknown service"); return; }
    strcpy(c->user, user);
    if (!strcmp(method, "password")) {
        uint8_t change = rd_u8(r);
        char pw[128];
        rd_cstr(r, pw, sizeof(pw));
        if (r->bad || change || !g_cfg.password_login) { explicit_bzero(pw, sizeof(pw)); auth_failed(c, "password"); return; }
        int rc = plat_auth(user, pw);
        explicit_bzero(pw, sizeof(pw));
        plat_user_t pu;
        if (rc > (int)PLAT_UID_NOBODY && plat_user(user, &pu) == 0 && pu.uid == (uint32_t)rc) { auth_success(c, &pu, "password"); return; }
        if (rc == -2 && !c->banner_sent) {
            wr_t p = { 0 };
            wr_u8(&p, MSG_USERAUTH_BANNER);
            wr_cstr(&p, "This SmolOS account has no password, so network logins are refused.\r\n"
                        "Set one in Control Panel > User Accounts (or Remote Shell) first.\r\n");
            wr_cstr(&p, "");
            send_packet(c, p.d, (uint32_t)p.n);
            wr_free(&p);
            c->banner_sent = 1;
        }
        auth_failed(c, rc == -2 ? "no account password set" : "password");
        return;
    }
    if (!strcmp(method, "publickey")) {
        uint8_t has_sig = rd_u8(r);
        char alg[64];
        rd_cstr(r, alg, sizeof(alg));
        uint32_t bn;
        const uint8_t *blob = rd_str(r, &bn);
        if (r->bad) { disconnect(c, DISC_PROTOCOL_ERROR, "bad publickey request"); return; }
        // the key blob: string "ssh-ed25519", string pk[32]
        rd_t kb; rd_init(&kb, blob, bn);
        char kt[32]; rd_cstr(&kb, kt, sizeof(kt));
        uint32_t pkn; const uint8_t *pk = rd_str(&kb, &pkn);
        plat_user_t pu;
        int usable = !kb.bad && kb.off == bn && pkn == 32 && !strcmp(kt, "ssh-ed25519") && !strcmp(alg, "ssh-ed25519") &&
                     plat_user(user, &pu) == 0 && key_authorized(&pu, blob, bn);
        if (!has_sig) {
            // RFC 4252 7: "would this key be accepted?" (not an attempt)
            if (!usable) { send_auth_failure(c, 0); return; }
            wr_t p = { 0 };
            wr_u8(&p, MSG_USERAUTH_PK_OK); wr_cstr(&p, alg); wr_str(&p, blob, bn);
            send_packet(c, p.d, (uint32_t)p.n);
            wr_free(&p);
            return;
        }
        uint32_t sn;
        const uint8_t *sigblob = rd_str(r, &sn);
        if (r->bad || !usable) { auth_failed(c, "public key"); return; }
        rd_t sr; rd_init(&sr, sigblob, sn);
        char st[32]; rd_cstr(&sr, st, sizeof(st));
        uint32_t sgn; const uint8_t *sg = rd_str(&sr, &sgn);
        if (sr.bad || sgn != 64 || strcmp(st, "ssh-ed25519")) { auth_failed(c, "public key"); return; }
        // signed data (RFC 4252 7): session id, then the request up to the key
        wr_t m = { 0 };
        wr_raw(&m, sg, 64);
        wr_str(&m, c->sid, 32);
        wr_u8(&m, MSG_USERAUTH_REQUEST); wr_cstr(&m, user); wr_cstr(&m, service); wr_cstr(&m, "publickey");
        wr_u8(&m, 1); wr_cstr(&m, alg); wr_str(&m, blob, bn);
        int ok = 0;
        if (!m.bad) {
            uint8_t *tmp = (uint8_t *)malloc(m.n);
            unsigned long long mlen = 0;
            if (tmp) { ok = crypto_sign_ed25519_open(tmp, &mlen, m.d, m.n, pk) == 0; free(tmp); }
        }
        wr_free(&m);
        if (ok) auth_success(c, &pu, "public key"); else auth_failed(c, "public key");
        return;
    }
    // "none", "keyboard-interactive", ...: list what works (not an attempt)
    send_auth_failure(c, 0);
}

// ------------------------------------------------------------------ connection protocol
static void on_channel_open(conn_t *c, rd_t *r) {
    char type[32];
    rd_cstr(r, type, sizeof(type));
    uint32_t peer = rd_u32(r), win = rd_u32(r), maxp = rd_u32(r);
    if (r->bad) { disconnect(c, DISC_PROTOCOL_ERROR, "bad CHANNEL_OPEN"); return; }
    wr_t p = { 0 };
    if (strcmp(type, "session") || c->ch_open || c->ch_close_sent) {
        // one session per connection; no forwarding of any kind
        wr_u8(&p, MSG_CHANNEL_OPEN_FAILURE); wr_u32(&p, peer); wr_u32(&p, 1);
        wr_cstr(&p, strcmp(type, "session") ? "not allowed on this server" : "one session per connection");
        wr_cstr(&p, "");
        send_packet(c, p.d, (uint32_t)p.n);
        wr_free(&p);
        if (strcmp(type, "session")) logf_(c->ip, "refused a '%s' channel", type);
        return;
    }
    c->ch_open = 1; c->ch_peer = peer; c->ch_peer_win = win; c->ch_peer_max = maxp ? maxp : 1;
    c->ch_our_win = OUR_WINDOW;
    wr_u8(&p, MSG_CHANNEL_OPEN_CONFIRMATION); wr_u32(&p, peer); wr_u32(&p, 0); wr_u32(&p, OUR_WINDOW); wr_u32(&p, OUR_MAXPKT);
    send_packet(c, p.d, (uint32_t)p.n);
    wr_free(&p);
}

static void channel_reply(conn_t *c, int want, int ok) {
    if (!want) return;
    wr_t p = { 0 };
    wr_u8(&p, ok ? MSG_CHANNEL_SUCCESS : MSG_CHANNEL_FAILURE); wr_u32(&p, c->ch_peer);
    send_packet(c, p.d, (uint32_t)p.n);
    wr_free(&p);
}

static void on_channel_request(conn_t *c, rd_t *r) {
    uint32_t ch = rd_u32(r);
    char type[64];
    rd_cstr(r, type, sizeof(type));
    int want = rd_u8(r);
    if (r->bad || ch != 0 || !c->ch_open) { disconnect(c, DISC_PROTOCOL_ERROR, "bad CHANNEL_REQUEST"); return; }
    if (!strcmp(type, "pty-req")) {
        c->ch_pty = 1;
        channel_reply(c, want, 1);
    } else if (!strcmp(type, "shell")) {
        if (c->ch_started) { channel_reply(c, want, 0); return; }
        c->ch_started = 1;
        channel_reply(c, want, 1);
        logf_(c->ip, "'%s' started a shell", c->user);
        start_shell(c);
    } else if (!strcmp(type, "exec")) {
        char cmd[256];
        rd_cstr(r, cmd, sizeof(cmd));
        if (r->bad || c->ch_started) { channel_reply(c, want, 0); return; }
        c->ch_started = 1;
        channel_reply(c, want, 1);
        logf_(c->ip, "'%s' ran: %s", c->user, cmd);
        if (!strncmp(cmd, "scp ", 4)) {
            xfer_io_t io; xfer_io(c, &io);
            c->scp = scp_new(&io, cmd);
            if (!c->scp) { ch_print(c, "scp: this server does not understand that command\n"); ch_finish(c, 1); return; }
            xfer_start(c);
            xfer_pump(c);
            return;
        }
        if (!is_exit(cmd) && cmd[0]) run_command(c, cmd);
        ch_finish(c, 0);
    } else if (!strcmp(type, "subsystem")) {
        char name[32];
        rd_cstr(r, name, sizeof(name));
        if (r->bad || c->ch_started || strcmp(name, "sftp")) {
            channel_reply(c, want, 0);
            if (!r->bad && strcmp(name, "sftp")) logf_(c->ip, "refused subsystem '%s'", name);
            return;
        }
        xfer_io_t io; xfer_io(c, &io);
        c->sftp = sftp_new(&io);
        if (!c->sftp) { channel_reply(c, want, 0); return; }
        c->ch_started = 1;
        channel_reply(c, want, 1);
        logf_(c->ip, "'%s' started sftp", c->user);
        xfer_start(c);
    } else if (!strcmp(type, "window-change") || !strcmp(type, "env")) {
        channel_reply(c, want, !strcmp(type, "window-change"));
    } else {
        // x11-req, auth-agent-req, signal, break, ...
        channel_reply(c, want, 0);
    }
}

static void handle(conn_t *c, const uint8_t *pl, uint32_t n) {
    uint8_t type = pl[0];
    rd_t r; rd_init(&r, pl + 1, n - 1);
    if (c->skip_next && type >= 30 && type <= 49) { c->skip_next = 0; return; }
    // Strict KEX (PROTOCOL 1.10 a): during the first key exchange only
    // KEX messages are acceptable, and the first must be KEXINIT.
    if (c->strict && !c->kex_done_once && !(type == MSG_KEXINIT || type == MSG_KEX_ECDH_INIT || type == MSG_NEWKEYS)) {
        disconnect(c, DISC_PROTOCOL_ERROR, "unexpected message during strict key exchange");
        return;
    }
    if (!c->kex_done_once && c->kex == KS_NONE && type != MSG_KEXINIT && type > MSG_DEBUG) {
        disconnect(c, DISC_PROTOCOL_ERROR, "expected KEXINIT");
        return;
    }
    // RFC 4253 7.1: during a key exchange only transport messages
    if (c->kex != KS_NONE && type > 49) { disconnect(c, DISC_PROTOCOL_ERROR, "unexpected message during key exchange"); return; }
    switch (type) {
        case MSG_DISCONNECT: conn_close(c, "client disconnected"); return;
        case MSG_IGNORE: case MSG_DEBUG: case MSG_UNIMPLEMENTED: return;
        case MSG_KEXINIT: on_kexinit(c, pl, n); return;
        case MSG_KEX_ECDH_INIT:
            if (c->kex != KS_WAIT_ECDH) { disconnect(c, DISC_PROTOCOL_ERROR, "unexpected KEX_ECDH_INIT"); return; }
            on_kex_ecdh_init(c, &r);
            return;
        case MSG_NEWKEYS: on_newkeys(c); return;
        case MSG_SERVICE_REQUEST: {
            char svc[32];
            rd_cstr(&r, svc, sizeof(svc));
            if (r.bad || strcmp(svc, "ssh-userauth") || c->service_ok) { disconnect(c, DISC_SERVICE_NOT_AVAILABLE, "service not available"); return; }
            c->service_ok = 1;
            wr_t p = { 0 };
            wr_u8(&p, MSG_SERVICE_ACCEPT); wr_cstr(&p, "ssh-userauth");
            send_packet(c, p.d, (uint32_t)p.n);
            wr_free(&p);
            return;
        }
        case MSG_USERAUTH_REQUEST:
            if (!c->service_ok) { disconnect(c, DISC_PROTOCOL_ERROR, "authentication before service request"); return; }
            on_userauth(c, &r);
            return;
        default:
            break;
    }
    if (type >= 80 && type <= 127) {
        if (!c->auth_ok) { disconnect(c, DISC_PROTOCOL_ERROR, "not logged in"); return; }
        switch (type) {
            case MSG_GLOBAL_REQUEST: {
                char name[64]; rd_cstr(&r, name, sizeof(name));
                int want = rd_u8(&r);
                if (want) { uint8_t m = MSG_REQUEST_FAILURE; send_packet(c, &m, 1); }
                return;
            }
            case MSG_CHANNEL_OPEN: on_channel_open(c, &r); return;
            case MSG_CHANNEL_REQUEST: on_channel_request(c, &r); return;
            case MSG_CHANNEL_WINDOW_ADJUST: {
                uint32_t ch = rd_u32(&r), add = rd_u32(&r);
                if (r.bad || ch != 0 || !c->ch_open) return;
                uint64_t w = (uint64_t)c->ch_peer_win + add;
                c->ch_peer_win = w > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)w;
                ch_flush(c);
                xfer_pump(c);
                return;
            }
            case MSG_CHANNEL_DATA: {
                uint32_t ch = rd_u32(&r), dn;
                const uint8_t *d = rd_str(&r, &dn);
                if (r.bad || ch != 0 || !c->ch_open) return;
                if (c->sftp || c->scp) {
                    // file transfer: the window reopens as the data is used (xfer_pump)
                    if (dn > c->ch_our_win) { disconnect(c, DISC_PROTOCOL_ERROR, "channel window exceeded"); return; }
                    c->ch_our_win -= dn;
                    if (c->ch_exit_pending) return;
                    int e = c->sftp ? sftp_input(c->sftp, d, dn) : scp_input(c->scp, d, dn);
                    if (e < 0) { disconnect(c, DISC_PROTOCOL_ERROR, "channel window exceeded"); return; }
                    xfer_pump(c);
                    return;
                }
                c->ch_our_win = dn > c->ch_our_win ? 0 : c->ch_our_win - dn;
                if (c->ch_our_win < OUR_WINDOW / 2) {
                    wr_t p = { 0 };
                    wr_u8(&p, MSG_CHANNEL_WINDOW_ADJUST); wr_u32(&p, c->ch_peer); wr_u32(&p, OUR_WINDOW - c->ch_our_win);
                    send_packet(c, p.d, (uint32_t)p.n);
                    wr_free(&p);
                    c->ch_our_win = OUR_WINDOW;
                }
                if (c->ch_started && !c->ch_exit_pending) shell_input(c, d, dn);
                return;
            }
            case MSG_CHANNEL_EXTENDED_DATA: return;
            case MSG_CHANNEL_EOF:
                c->ch_eof_rcvd = 1;
                if (c->scp) { scp_eof(c->scp); xfer_pump(c); return; }
                if (c->sftp) { xfer_pump(c); return; }
                if (c->ch_open && c->ch_started && !c->ch_exit_pending) ch_finish(c, 0);
                return;
            case MSG_CHANNEL_CLOSE:
                c->ch_close_rcvd = 1;
                if (c->ch_open && !c->ch_close_sent) {
                    wr_t p = { 0 };
                    wr_u8(&p, MSG_CHANNEL_CLOSE); wr_u32(&p, c->ch_peer);
                    send_packet(c, p.d, (uint32_t)p.n);
                    wr_free(&p);
                    c->ch_close_sent = 1;
                }
                c->ch_open = 0;
                wr_free(&c->pend);
                if (c->sftp) { sftp_free(c->sftp); c->sftp = 0; }
                if (c->scp) { scp_free(c->scp); c->scp = 0; }
                return;
            case MSG_CHANNEL_SUCCESS: case MSG_CHANNEL_FAILURE: case MSG_REQUEST_SUCCESS: case MSG_REQUEST_FAILURE:
                return;
            default:
                break;
        }
    }
    // RFC 4253 11.4
    wr_t p = { 0 };
    wr_u8(&p, MSG_UNIMPLEMENTED); wr_u32(&p, c->cur_seq);
    send_packet(c, p.d, (uint32_t)p.n);
    wr_free(&p);
}

// ------------------------------------------------------------------ input
static void process_input(conn_t *c) {
    if (!c->got_version) {
        uint8_t *nl = (uint8_t *)memchr(c->in, '\n', c->in_n);
        if (!nl) {
            if (c->in_n > 255) { conn_close(c, "no version line"); }
            return;
        }
        uint32_t l = (uint32_t)(nl - c->in);
        uint32_t e = l;
        if (e > 0 && c->in[e - 1] == '\r') e--;
        if (e >= sizeof(c->v_c) || e < 8 || memcmp(c->in, "SSH-2.0-", 8) != 0 || memchr(c->in, 0, e)) {
            const char *m = "Protocol mismatch.\r\n";
            wr_raw(&c->out, m, strlen(m));
            conn_close(c, "not an SSH-2 client");
            return;
        }
        memcpy(c->v_c, c->in, e);
        c->v_c[e] = 0;
        memmove(c->in, nl + 1, c->in_n - l - 1);
        c->in_n -= l + 1;
        c->got_version = 1;
        send_kexinit(c);
    }
    while (!c->closing && c->hold_until == 0 && c->pend.n < PEND_MAX / 2) {
        const uint8_t *pl; uint32_t n;
        int r = next_packet(c, &pl, &n);
        if (r <= 0) return;
        if (n == 0) { disconnect(c, DISC_PROTOCOL_ERROR, "empty packet"); return; }
        handle(c, pl, n);
    }
}

static void flush_out(conn_t *c) {
    while (c->out.n > 0) {
        long k = plat_send(c->fd, c->out.d, c->out.n);
        if (k == -PLAT_EAGAIN) return;
        if (k <= 0) { c->out.n = 0; if (!c->closing) conn_close(c, "network error"); return; }
        wr_consume(&c->out, (size_t)k);
    }
}

// ------------------------------------------------------------------ host key and settings
static void load_config(void) {
    char text[1024];
    long n = plat_read_file(CFG_PATH, text, sizeof(text) - 1);
    if (n <= 0) {
        const char *def =
            "# SmolOS SSH server settings (Control Panel > Remote Shell edits this file).\r\n"
            "# port: TCP port to listen on (22 is the normal SSH port)\r\n"
            "port=22\r\n"
            "# password_login: 1 = the account password works, 0 = only keys in authorized_keys\r\n"
            "password_login=1\r\n"
            "# max_sessions: connections at the same time (1-8)\r\n"
            "max_sessions=4\r\n";
        plat_write_file(CFG_PATH, def, strlen(def));
        return;
    }
    text[n] = 0;
    char *save = 0;
    for (char *ln = strtok_r(text, "\r\n", &save); ln; ln = strtok_r(0, "\r\n", &save)) {
        while (*ln == ' ') ln++;
        if (*ln == '#') continue;
        char *eq = strchr(ln, '=');
        if (!eq) continue;
        *eq = 0;
        long v = strtol(eq + 1, 0, 10);
        if (!strcmp(ln, "port") && v > 0 && v < 65536) g_cfg.port = (unsigned)v;
        else if (!strcmp(ln, "password_login")) g_cfg.password_login = v != 0;
        else if (!strcmp(ln, "max_sessions") && v >= 1 && v <= MAX_CONN) g_cfg.max_sessions = (int)v;
    }
}

static void write_public_files(void) {
    wr_t blob = { 0 };
    wr_cstr(&blob, HOSTKEY_ALG); wr_str(&blob, g_host_pk, 32);
    char b64[128], line[256];
    b64_encode(blob.d, blob.n, b64, 1);
    snprintf(line, sizeof(line), "ssh-ed25519 %s smolos@%s\r\n", b64, g_id.computer);
    plat_write_file(HOSTPUB_PATH, line, strlen(line));
    uint8_t fp[32];
    SHA2_CTX h; SHA256Init(&h); SHA256Update(&h, blob.d, blob.n); SHA256Final(fp, &h);
    char f64[64];
    b64_encode(fp, 32, f64, 0);
    snprintf(line, sizeof(line), "SHA256:%s\r\n", f64);
    plat_write_file(FPR_PATH, line, strlen(line));
    plat_log("host key fingerprint SHA256:%s", f64);
    wr_free(&blob);
}

static int load_or_make_host_key(void) {
    char text[512];
    long n = plat_read_file(HOSTKEY_PATH, text, sizeof(text) - 1);
    if (n > 0) {
        text[n] = 0;
        char *k = strstr(text, "ed25519-secret ");
        if (k && hex_decode(k + 15, g_host_sk, 64) == 0) {
            memcpy(g_host_pk, g_host_sk + 32, 32);
            explicit_bzero(text, sizeof(text));
            write_public_files();
            return 0;
        }
        plat_log("host key file is damaged: making a new key");
    }
    // A long-term key wants a well-fed random pool (RDRAND, or enough
    // interrupt timings): wait up to a minute for the kernel to say so.
    for (int i = 0; i < 120; i++) {
        plat_identity(&g_id);
        if (g_id.entropy_ready) break;
        if (i == 0) plat_status("making the host key (waiting for randomness)");
        plat_sleep_ms(500);
    }
    if (!g_id.entropy_ready) plat_log("warning: randomness pool not confirmed ready; making the key anyway");
    crypto_sign_ed25519_keypair(g_host_pk, g_host_sk);
    char hex[129];
    hex_encode(g_host_sk, 64, hex);
    snprintf(text, sizeof(text),
             "# SmolOS SSH host key (ed25519). Keep this file private: whoever has it\r\n"
             "# can pretend to be this computer. Delete it to make a new one.\r\n"
             "ed25519-secret %s\r\n", hex);
    explicit_bzero(hex, sizeof(hex));
    int r = plat_write_file(HOSTKEY_PATH, text, strlen(text));
    explicit_bzero(text, sizeof(text));
    if (r < 0) { plat_log("cannot save the host key (%d)", r); return -1; }
    logf_(0, "new host key made");
    write_public_files();
    return 0;
}

// ------------------------------------------------------------------ main loop
static void update_status(int listening) {
    static char last[96];
    char s[96];
    int n = 0, a = 0;
    for (int i = 0; i < MAX_CONN; i++) if (g_c[i].used) { n++; if (g_c[i].auth_ok) a++; }
    if (!listening) snprintf(s, sizeof(s), "waiting for port %u to be free", g_cfg.port);
    else snprintf(s, sizeof(s), "port %u, %d session%s (%d logged in)", g_cfg.port, n, n == 1 ? "" : "s", a);
    if (strcmp(s, last)) { strcpy(last, s); plat_status(s); }
}

static void accept_new(int lfd) {
    for (;;) {
        uint32_t ip; uint16_t port;
        int fd = plat_accept(lfd, &ip, &port);
        if (fd < 0) return;
        uint64_t now = plat_ms();
        // v5.4: one computer keeps at most PREAUTH_PER_IP connections that
        // have not logged in yet (so it cannot hold every slot for the login
        // time): a new one replaces its oldest
        int waiting = 0;
        conn_t *oldest = 0;
        for (int i = 0; i < MAX_CONN; i++) {
            conn_t *o = &g_c[i];
            if (!o->used || o->closing || o->ip != ip || o->auth_ok) continue;
            waiting++;
            if (!oldest || o->start < oldest->start) oldest = o;
        }
        if (waiting >= PREAUTH_PER_IP && oldest && !penalized(ip, now)) { logf_(ip, "a newer connection from this address replaces one still logging in"); conn_free(oldest); }
        int active = 0;
        conn_t *c = 0;
        for (int i = 0; i < MAX_CONN; i++) { if (g_c[i].used) active++; else if (!c) c = &g_c[i]; }
        if (penalized(ip, now) || active >= g_cfg.max_sessions || !c) {
            const char *m = active >= g_cfg.max_sessions ? SSHD_VERSION " too many connections\r\n" : "";
            if (*m) plat_send(fd, m, strlen(m));
            plat_close(fd);
            static uint64_t last_note;
            if (since(now, last_note) > 60000) { last_note = now; logf_(ip, "connection refused (%s)", *m ? "too many connections" : "address penalized"); }
            continue;
        }
        memset(c, 0, sizeof(*c));
        c->fd = fd; c->ip = ip; c->port = port; c->used = 1; c->start = now;
        c->in = (uint8_t *)malloc(IN_CAP);
        c->dec = (uint8_t *)malloc(IN_CAP);
        if (!c->in || !c->dec) { conn_free(c); continue; }
        const char *v = SSHD_VERSION "\r\n";
        wr_raw(&c->out, v, strlen(v));
        logf_(ip, "connection from port %u", port);
    }
}

int main(void) {
    plat_daemon("sshd");
    for (int i = 0; i < MAX_CONN; i++) g_c[i].fd = -1;
    plat_identity(&g_id);
    plat_mkdir("/system");
    int mk = plat_mkdir(KEY_DIR);
    if (mk < 0) plat_log("cannot make C:\\system\\ssh (%d)", mk);
    load_config();
    if (load_or_make_host_key() < 0) { plat_status("cannot save the host key"); return 1; }
    int lfd = -1;
    uint64_t next_try = 0;
    for (;;) {
        uint64_t now = plat_ms();
        if (lfd < 0 && now >= next_try) {
            lfd = plat_listen((uint16_t)g_cfg.port);
            if (lfd < 0) next_try = now + 5000;
            else logf_(0, "listening on port %u (password logins %s)", g_cfg.port, g_cfg.password_login ? "on" : "off");
        }
        update_status(lfd >= 0);
        plat_poll_t pf[MAX_CONN + 1];
        conn_t *who[MAX_CONN + 1];
        int np = 0;
        if (lfd >= 0) { pf[np].fd = lfd; pf[np].events = PLAT_IN; who[np++] = 0; }
        for (int i = 0; i < MAX_CONN; i++) {
            conn_t *c = &g_c[i];
            if (!c->used) continue;
            int want_in = !c->closing && c->in_n < IN_CAP;
            pf[np].fd = c->fd;
            pf[np].events = (want_in ? PLAT_IN : 0) | (c->out.n ? PLAT_OUT : 0);
            who[np++] = c;
        }
        plat_poll(pf, np, 250);
        now = plat_ms();
        int want_accept = 0;
        for (int k = 0; k < np; k++) {
            if (!who[k]) { if (pf[k].revents & PLAT_IN) want_accept = 1; continue; }   // after this loop: accept_new() may free a connection who[] still lists
            conn_t *c = who[k];
            // a peer that hung up while its buffer is full: nothing more will come
            if (!c->closing && (pf[k].revents & PLAT_HUP) && c->in_n >= IN_CAP) conn_close(c, "client closed the connection");
            if (!c->closing && (pf[k].revents & (PLAT_IN | PLAT_HUP))) {
                while (c->in_n < IN_CAP) {
                    long r = plat_recv(c->fd, c->in + c->in_n, IN_CAP - c->in_n);
                    if (r == -PLAT_EAGAIN) break;
                    if (r <= 0) { conn_close(c, r == 0 ? "client closed the connection" : "network error"); break; }
                    c->in_n += (uint32_t)r;
                }
            }
        }
        if (want_accept) accept_new(lfd);             // hang-ups seen above are closing already: they do not count
        for (int i = 0; i < MAX_CONN; i++) {
            conn_t *c = &g_c[i];
            if (!c->used) continue;
            // v5.4: everything done for this connection is done as its user
            // (nobody before the login): the shell, sftp and scp file calls
            // are the kernel's to check. logf_() and key_authorized() switch
            // to SYSTEM for our own files.
            plat_become(c->auth_ok ? c->uid : PLAT_UID_NOBODY);
            if (c->hold_until && now >= c->hold_until) {
                c->hold_until = 0;
                if (!c->closing) send_auth_failure(c, c->hold_partial);
            }
            if (!c->closing) process_input(c);
            if (!c->closing) xfer_pump(c);
            if (!c->closing && !c->auth_ok && since(now, c->start) > LOGIN_GRACE_MS) disconnect(c, DISC_BY_APPLICATION, "login time exceeded");
            if (c->ch_close_sent && !c->ch_open && !c->closing) conn_close(c, "session ended");
            flush_out(c);
            // file transfer: what just went out makes room for more
            if (!c->closing && (c->sftp || c->scp)) { xfer_pump(c); flush_out(c); }
            if (c->closing && (c->out.n == 0 || since(now, c->closing_since) > 3000)) conn_free(c);
            plat_become(PLAT_UID_SYSTEM);
        }
    }
}
