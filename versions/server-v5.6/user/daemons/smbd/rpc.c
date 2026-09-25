// SmolOS smbd — the srvsvc named pipe over IPC$ (MS-SRVS, DCE/RPC NDR) (v5.1).
//
// Clients list a server's shares with this: "smbclient -L", "net view",
// Windows Explorer opening \\SMOLOS-PC. Only what those need is here:
// bind, NetrShareEnum (opnum 15), NetrShareGetInfo (16) and
// NetrServerGetInfo (21). Every other call gets a DCE/RPC fault.

#include <string.h>
#include "smb.h"

static const uint8_t UUID_SRVSVC[16] = { 0xc8, 0x4f, 0x32, 0x4b, 0x70, 0x16, 0xd3, 0x01, 0x12, 0x78, 0x5a, 0x47, 0xbf, 0x6e, 0xe1, 0x88 };
static const uint8_t UUID_NDR[16]    = { 0x04, 0x5d, 0x88, 0x8a, 0xeb, 0x1c, 0xc9, 0x11, 0x9f, 0xe8, 0x08, 0x00, 0x2b, 0x10, 0x48, 0x60 };
static const uint8_t UUID_BTFN[8]    = { 0x2c, 0x1c, 0xb7, 0x6c, 0x12, 0x98, 0x40, 0x45 };   // bind time feature negotiation

enum { PT_REQUEST = 0, PT_RESPONSE = 2, PT_FAULT = 3, PT_BIND = 11, PT_BIND_ACK = 12, PT_ALTER = 14, PT_ALTER_RESP = 15 };

static void hdr(buf_t *o, uint8_t type, uint32_t call_id) {
    buf_u8(o, 5); buf_u8(o, 0); buf_u8(o, type); buf_u8(o, 0x03);
    buf_u8(o, 0x10); buf_u8(o, 0); buf_u8(o, 0); buf_u8(o, 0);
    buf_u16(o, 0);                       // frag_length, set at the end
    buf_u16(o, 0);
    buf_u32(o, call_id);
}
static void finish(buf_t *o, size_t start) { if (!o->bad) put16(o->d + start + 8, (uint16_t)(o->n - start)); }

// NDR conformant varying string (with its NUL), then pad to 4
static void ndr_str(buf_t *o, const char *s, size_t base) {
    uint32_t n = (uint32_t)strlen(s) + 1;
    buf_u32(o, n); buf_u32(o, 0); buf_u32(o, n);
    buf_utf16(o, s); buf_u16(o, 0);
    buf_align(o, 4, base);
}

typedef struct { const uint8_t *p; size_t n, off; int bad; } nr_t;
static uint32_t nr_u32(nr_t *r) {
    r->off = (r->off + 3) & ~(size_t)3;
    if (r->bad || r->off + 4 > r->n) { r->bad = 1; return 0; }
    uint32_t v = le32(r->p + r->off); r->off += 4; return v;
}
// [string] wchar_t*: when `ptr`, a referent id comes first (0 = NULL)
static void nr_str(nr_t *r, int ptr, char *out, size_t cap) {
    out[0] = 0;
    if (ptr && nr_u32(r) == 0) return;
    uint32_t max = nr_u32(r); (void)max;
    nr_u32(r);
    uint32_t act = nr_u32(r);
    if (r->bad || act > 512 || r->off + 2 * (size_t)act > r->n) { r->bad = 1; return; }
    size_t k = 0;
    for (uint32_t i = 0; i < act; i++) {
        uint16_t c = le16(r->p + r->off + 2 * i);
        if (c == 0) break;
        if (k + 1 < cap) out[k++] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
    }
    out[k] = 0;
    r->off += 2 * (size_t)act;
}

static int streq_nocase(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'a' && x <= 'z') x = (char)(x - 32);
        if (y >= 'a' && y <= 'z') y = (char)(y - 32);
        if (x != y) return 0;
    }
    return !*a && !*b;
}

typedef struct { const char *name; uint32_t type; const char *remark; } share_t;

static void share_info(buf_t *o, size_t base, const share_t *sh, int n, uint32_t level) {
    // element array: pointers and numbers first, strings deferred after
    uint32_t ref = 0x00020008;
    buf_u32(o, (uint32_t)n);                           // conformance
    for (int i = 0; i < n; i++) {
        buf_u32(o, ref++);                             // netname
        if (level == 1) { buf_u32(o, sh[i].type); buf_u32(o, ref++); }
    }
    for (int i = 0; i < n; i++) {
        ndr_str(o, sh[i].name, base);
        if (level == 1) ndr_str(o, sh[i].remark, base);
    }
}

static void fault(buf_t *o, uint32_t call_id, uint32_t status) {
    size_t s = o->n;
    hdr(o, PT_FAULT, call_id);
    buf_u32(o, 32); buf_u16(o, 0); buf_u8(o, 0); buf_u8(o, 0);
    buf_u32(o, status); buf_u32(o, 0);
    finish(o, s);
}

int rpc_srvsvc(const rpc_server_t *srv, const uint8_t *p, size_t len, buf_t *o) {
    if (len < 16 || p[0] != 5 || p[4] != 0x10) return -1;      // little-endian NDR only
    uint8_t type = p[2];
    uint16_t flen = le16(p + 8);
    uint32_t call_id = le32(p + 12);
    if (flen < 16 || flen > len) return -1;
    len = flen;
    if (type == PT_BIND || type == PT_ALTER) {
        if (len < 28) return -1;
        uint32_t assoc = le32(p + 20);
        int nctx = p[24];
        size_t s = o->n;
        hdr(o, type == PT_BIND ? PT_BIND_ACK : PT_ALTER_RESP, call_id);
        buf_u16(o, 4280); buf_u16(o, 4280);
        buf_u32(o, assoc ? assoc : 0x53f0);
        if (type == PT_BIND) { buf_u16(o, 13); buf_raw(o, "\\PIPE\\srvsvc", 13); }
        else buf_u16(o, 0);
        buf_align(o, 4, s);
        buf_u8(o, (uint8_t)nctx); buf_u8(o, 0); buf_u16(o, 0);
        size_t at = 28;
        for (int i = 0; i < nctx; i++) {
            if (at + 24 > len) return -1;
            int ntr = p[at + 2];
            const uint8_t *abs = p + at + 4;
            size_t tr = at + 24;
            if (tr + (size_t)ntr * 20 > len) return -1;
            int accepted = 0, btfn = 0;
            for (int k = 0; k < ntr; k++) {
                const uint8_t *ts = p + tr + (size_t)k * 20;
                if (!memcmp(ts, UUID_BTFN, 8)) btfn = 1;
                if (!memcmp(abs, UUID_SRVSVC, 16) && le16(abs + 16) == 3 && !memcmp(ts, UUID_NDR, 16) && le32(ts + 16) == 2) accepted = 1;
            }
            if (accepted) { buf_u16(o, 0); buf_u16(o, 0); buf_raw(o, UUID_NDR, 16); buf_u32(o, 2); }
            else if (btfn) { buf_u16(o, 3); buf_u16(o, 0); buf_room(o, 20); }
            else { buf_u16(o, 2); buf_u16(o, 2); buf_room(o, 20); }
            at = tr + (size_t)ntr * 20;
        }
        finish(o, s);
        return o->bad ? -1 : 0;
    }
    if (type != PT_REQUEST || len < 24) return -1;
    if ((p[3] & 0x03) != 0x03) { fault(o, call_id, 0x1c010003); return 0; }   // fragmented: not supported
    uint16_t opnum = le16(p + 22);
    size_t stub_at = 24 + ((p[3] & 0x80) ? 16 : 0);
    if (stub_at > len) return -1;
    nr_t r = { p + stub_at, len - stub_at, 0, 0 };
    share_t sh[2] = { { srv->share, 0, srv->share_remark }, { "IPC$", 0x80000003u, "IPC Service" } };
    size_t s = o->n;
    hdr(o, PT_RESPONSE, call_id);
    buf_u32(o, 0); buf_u16(o, 0); buf_u8(o, 0); buf_u8(o, 0);
    size_t base = o->n;
    char name[64];
    if (opnum == 15) {                                   // NetrShareEnum
        nr_str(&r, 1, name, sizeof(name));
        uint32_t level = nr_u32(&r);
        nr_u32(&r); nr_u32(&r); nr_u32(&r); nr_u32(&r);   // switch, container ptr, EntriesRead, Buffer
        nr_u32(&r);                                       // PreferedMaximumLength
        uint32_t resume = nr_u32(&r);
        if (r.bad) { o->n = s; fault(o, call_id, 0x1c010003); return 0; }
        if (level != 0 && level != 1) {
            buf_u32(o, level); buf_u32(o, level); buf_u32(o, 0);
            buf_u32(o, 0); buf_u32(o, resume ? 0x0002ffff : 0); if (resume) buf_u32(o, 0);
            buf_u32(o, 124);                              // ERROR_INVALID_LEVEL
        } else {
            buf_u32(o, level); buf_u32(o, level);
            buf_u32(o, 0x00020000);                       // container
            buf_u32(o, 2); buf_u32(o, 0x00020004);        // EntriesRead, Buffer
            share_info(o, base, sh, 2, level);
            buf_u32(o, 2);                                // TotalEntries
            if (resume) { buf_u32(o, 0x0002ffff); buf_u32(o, 0); } else buf_u32(o, 0);
            buf_u32(o, 0);                                // WERR_OK
        }
    } else if (opnum == 16) {                            // NetrShareGetInfo
        nr_str(&r, 1, name, sizeof(name));
        char net[64];
        nr_str(&r, 0, net, sizeof(net));
        uint32_t level = nr_u32(&r);
        if (r.bad) { o->n = s; fault(o, call_id, 0x1c010003); return 0; }
        int idx = streq_nocase(net, sh[0].name) ? 0 : streq_nocase(net, "IPC$") ? 1 : -1;
        buf_u32(o, level);
        if (idx < 0) { buf_u32(o, 0); buf_u32(o, 2310); }                 // NERR_NetNameNotFound
        else if (level == 0 || level == 1) {
            buf_u32(o, 0x00020000);
            buf_u32(o, 0x00020004);
            if (level == 1) { buf_u32(o, sh[idx].type); buf_u32(o, 0x00020008); }
            ndr_str(o, sh[idx].name, base);
            if (level == 1) ndr_str(o, sh[idx].remark, base);
            buf_u32(o, 0);
        } else if (level == 1005) {
            buf_u32(o, 0x00020000); buf_u32(o, 0); buf_u32(o, 0);
        } else { buf_u32(o, 0); buf_u32(o, 124); }
    } else if (opnum == 21) {                            // NetrServerGetInfo
        nr_str(&r, 1, name, sizeof(name));
        uint32_t level = nr_u32(&r);
        if (r.bad) { o->n = s; fault(o, call_id, 0x1c010003); return 0; }
        buf_u32(o, level);
        if (level == 100 || level == 101) {
            buf_u32(o, 0x00020000);
            buf_u32(o, 500);                              // PLATFORM_ID_NT
            buf_u32(o, 0x00020004);
            if (level == 101) {
                buf_u32(o, 6); buf_u32(o, 1);
                buf_u32(o, 0x00009003);                   // workstation | server | NT
                buf_u32(o, 0x00020008);
            }
            ndr_str(o, srv->computer, base);
            if (level == 101) ndr_str(o, "SmolOS", base);
            buf_u32(o, 0);
        } else { buf_u32(o, 0); buf_u32(o, 124); }
    } else {
        o->n = s;
        fault(o, call_id, 0x1c010002);                   // nca_s_op_rng_error
        return 0;
    }
    if (!o->bad) put32(o->d + s + 16, (uint32_t)(o->n - base));   // alloc_hint
    finish(o, s);
    return o->bad ? -1 : 0;
}
