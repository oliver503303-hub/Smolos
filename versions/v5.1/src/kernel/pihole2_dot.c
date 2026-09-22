// SmolOS Pi-hole Edition v2.0 — DNS-over-TLS upstream client (stub).
//
// RFC 7858 DoT runs DNS over a TLS-on-TCP/853 connection with a 2-byte
// length prefix per message. We have neither TCP nor TLS in a state
// usable for an outbound resolver client, so this file scaffolds the
// API and returns -1 with a one-shot warning.
//
// When the TLS layer arrives, the wire side is straightforward: open
// TCP/853, complete TLS handshake (verifying upstream cert against a
// pinned set of public keys — Cloudflare 1.1.1.1, Quad9 9.9.9.9), then
// loop {2-byte BE len, wire-format DNS message}. The cache layer above
// us doesn't need to know which transport was used.

#include "kernel.h"
#include "pihole2.h"

int pihole2_dot_send(const char *qname, uint16_t qtype,
                     uint8_t *out, uint32_t cap) {
    (void)qname;
    (void)qtype;
    (void)out;
    (void)cap;
    static int g_warned;
    if (!g_warned) {
        g_warned = 1;
        kprintf("[pihole2/dot] DoT path requested but TCP+TLS are not "
                "implemented; falling back to UDP/53 upstream\n");
    }
    return -1;
}
