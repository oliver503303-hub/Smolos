// SmolOS Pi-hole Edition v2.0 — DNSSEC validator (stub).
//
// What this *is*: a hookable entry point so the resolver can ask "is
// this RRset secure?" before deciding whether to set the AD bit on the
// reply. The function signature is final.
//
// What this *is not*: an actual validator. We don't ship an asymmetric
// crypto library, we don't have a trust anchor, and we don't fetch
// DS / DNSKEY / RRSIG records. Every call returns INDETERMINATE so the
// resolver clears AD and behaves identically to v1.x.
//
// To turn this on: implement RFC 4033/4034/4035 verification (RSA-SHA256
// + ECDSA-P256 minimum), bake in the IANA root KSK as the trust anchor,
// and replace the body of pihole2_dnssec_validate.
//
// Until then, treat this file as the contract — calling code can switch
// to a real validator without changing call sites.

#include "kernel.h"
#include "pihole2.h"

void pihole2_dnssec_init(void) {
    kprintf("[pihole2/dnssec] stub — validation disabled, AD always 0\n");
}

pihole2_dnssec_result_t pihole2_dnssec_validate(const char *qname,
                                                uint16_t qtype,
                                                const uint8_t *rrset,
                                                uint32_t rrset_len) {
    (void)qname;
    (void)qtype;
    (void)rrset;
    (void)rrset_len;
    return PIHOLE2_DNSSEC_INDETERMINATE;
}
