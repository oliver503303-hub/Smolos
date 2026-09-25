Trusted root certificates (lib/certs)
=====================================

cacert.pem  Mozilla's list of trusted certificate authorities (the one
            Firefox uses) in the PEM form published by the curl project:
                https://curl.se/ca/cacert.pem
            "Certificate data from Mozilla as of: Thu Aug 13 03:12:01 2026 GMT"
            sha256 f66dff1bdf8f96060b8177976f8b7d9254bc89bc4db933d769f7384d28480bc9
            121 certificates. Before it was added it was compared with the
            Mozilla bundle of an independent source (Debian's
            ca-certificates package): 104 certificates identical, the 17
            others are roots Mozilla added later; none is unknown to
            Mozilla.

The browser does not read this file at run time: tools/gen_trust_anchors.sh
turns it into user/browser/roots.c (BearSSL trust anchors: name and public
key of each CA) with BearSSL's "brssl ta".

Extra roots on a SmolOS computer: put PEM or DER certificates into
C:\system\certs (for example your own test CA, or a company CA). The
browser trusts them in addition to the built-in list. Delete the file to
stop trusting it.

To update:
    curl -o lib/certs/cacert.pem https://curl.se/ca/cacert.pem
    curl https://curl.se/ca/cacert.pem.sha256     # compare
    sh tools/gen_trust_anchors.sh
and record the new date and checksum here.
