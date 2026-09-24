// SmolOS file sharing server (smbd) — shared definitions (v5.1).
#ifndef SMOL_SMB_H
#define SMOL_SMB_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// ---- little-endian access, always bounds-checked by the caller ----
static inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static inline uint64_t le64(const uint8_t *p) { return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32); }
static inline void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static inline void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }

// ---- growable byte buffer (little-endian writers) ----
typedef struct { uint8_t *d; size_t n, cap; int bad; } buf_t;
void     buf_free(buf_t *b);
uint8_t *buf_room(buf_t *b, size_t k);          // k more bytes at the end (zeroed), or 0
void     buf_raw(buf_t *b, const void *p, size_t k);
void     buf_u8(buf_t *b, uint8_t v);
void     buf_u16(buf_t *b, uint16_t v);
void     buf_u32(buf_t *b, uint32_t v);
void     buf_u64(buf_t *b, uint64_t v);
void     buf_align(buf_t *b, size_t a, size_t base);   // pad with zeros to a multiple of a (from base)
void     buf_utf16(buf_t *b, const char *s);    // ASCII -> UTF-16LE, no terminator
void     buf_consume(buf_t *b, size_t k);

// ASCII text <-> UTF-16LE. utf16_to_ascii fails (-1) on characters above 0x7E or below 0x20.
int      utf16_to_ascii(const uint8_t *p, size_t bytes, char *out, size_t cap);

// ---- NTLMSSP inside SPNEGO (ntlm.c) ----
typedef struct {
    int      stage;                  // 0 new, 1 challenge sent, 2 done
    uint8_t  challenge[8];
    uint8_t *neg_msg; size_t neg_len;          // NEGOTIATE_MESSAGE as received (for the MIC)
    uint8_t *chal_msg; size_t chal_len;        // CHALLENGE_MESSAGE as sent
    uint8_t *mech_types; size_t mech_types_len; // the client's DER MechTypeList (for mechListMIC)
    uint32_t flags;
    uint8_t  session_key[16];        // ExportedSessionKey
    char     user[64], domain[64];
    uint32_t uid;                    // v5.4: the account that logged on
} ntlm_t;

typedef struct {
    const char *computer;            // NetBIOS name of this server
    // v5.4: every account may log on with its own sharing password. The
    // NT hash (MD4 of the UTF-16LE password) of `user`'s: 0 and *uid set,
    // or -1 when there is no such account or it has no sharing password.
    int (*hash_for)(const char *user, uint8_t hash[16], uint32_t *uid);
} ntlm_server_t;

// Builds the SPNEGO NegTokenInit for the NEGOTIATE response.
void ntlm_negotiate_blob(buf_t *out);
// One SESSION_SETUP round. Returns 1 = more processing required (out holds
// the challenge), 0 = logged in, -1 = logon failure, -2 = malformed.
int  ntlm_step(ntlm_t *st, const ntlm_server_t *srv, const uint8_t *blob, size_t len, buf_t *out);
void ntlm_free(ntlm_t *st);

// ---- srvsvc over IPC$ (rpc.c) ----
typedef struct {
    const char *computer;
    const char *share, *share_remark;
} rpc_server_t;
// Handles one DCE/RPC PDU written to \PIPE\srvsvc; appends the answer PDU to out.
int  rpc_srvsvc(const rpc_server_t *srv, const uint8_t *pdu, size_t len, buf_t *out);

// ---- misc ----
void rc4(const uint8_t *key, size_t klen, uint8_t *data, size_t n);
#endif
