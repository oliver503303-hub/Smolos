// SmolOS Pi-hole Edition v2.0 — DNS-over-HTTPS upstream client (stub).
//
// Scaffolds RFC 8484 GET / POST construction so a future TLS layer can
// drop in. The packet builder is real and unit-testable; the network
// path returns -1 because TLS isn't wired.
//
// Wire format:
//   GET  https://1.1.1.1/dns-query?dns=<base64url(wireformat)>
//   POST https://1.1.1.1/dns-query  (Content-Type: application/dns-message)
//
// We use POST below because base64url encoding of a 512-byte query
// almost always exceeds the GET URL length most middleware will pass
// through.

#include "kernel.h"
#include "pihole2.h"
#include "net.h"

// Build the wire-format DNS query for (qname, qtype) into buf.
// Returns bytes written, or -1 on overflow.
static int build_wire_query(const char *qname, uint16_t qtype,
                            uint8_t *buf, uint32_t cap) {
    if (cap < 32) return -1;
    // Header. ID, RD=1, opcode=0, QDCOUNT=1.
    buf[0] = 0xab; buf[1] = 0xcd;
    buf[2] = 0x01; buf[3] = 0x00;
    buf[4] = 0;    buf[5] = 1;
    buf[6] = 0;    buf[7] = 0;
    buf[8] = 0;    buf[9] = 0;
    buf[10] = 0;   buf[11] = 0;
    uint32_t p = 12;
    // QNAME labels.
    int label_start = 0, rp = 0;
    while (1) {
        char c = qname[rp];
        if (c == '.' || c == 0) {
            int len = rp - label_start;
            if (len < 0 || len > 63) return -1;
            if (p + 1u + (uint32_t)len > cap - 5) return -1;
            buf[p++] = (uint8_t)len;
            for (int i = 0; i < len; i++) buf[p++] = (uint8_t)qname[label_start + i];
            label_start = rp + 1;
            if (c == 0) break;
        }
        rp++;
        if (rp > 250) return -1;
    }
    if (p + 5 > cap) return -1;
    buf[p++] = 0;
    buf[p++] = (uint8_t)(qtype >> 8);
    buf[p++] = (uint8_t)(qtype & 0xFF);
    buf[p++] = 0; buf[p++] = 1;        // class IN
    return (int)p;
}

int pihole2_doh_send(const char *qname, uint16_t qtype,
                     uint8_t *out, uint32_t cap) {
    uint8_t wire[512];
    int wlen = build_wire_query(qname, qtype, wire, sizeof(wire));
    if (wlen <= 0) return -1;
    (void)out;
    (void)cap;

    // No TLS. Bail with a clear message; the resolver falls back to the
    // plain-text upstream forwarder (UDP/53). Marked verbose so an
    // operator who turns DoH on in the web UI sees exactly why it
    // didn't fire.
    static int g_warned;
    if (!g_warned) {
        g_warned = 1;
        kprintf("[pihole2/doh] DoH path requested but TLS is not "
                "implemented; falling back to UDP/53 upstream\n");
    }
    return -1;
}
