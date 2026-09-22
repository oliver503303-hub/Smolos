SmolOS cryptography (lib/crypto)
================================

openssh/  Files copied UNCHANGED from the OpenSSH 9.9p2 portable release:
            https://cdn.openbsd.org/pub/OpenBSD/OpenSSH/portable/openssh-9.9p2.tar.gz
            sha256 91aadb603e08cc285eddf965e1199d02585fa94d994d6cae5b41e1721e215673
          The tarball's GPG signature was checked against the OpenSSH
          release key (Damien Miller, 7168 B983 815A 5EEF 59A4 ADFD 2A3F
          414E 7360 60BA). Licences: see openssh/LICENCE (public domain
          for chacha, poly1305, curve25519, ed25519; ISC/BSD for the rest).
          Do not edit these files: put what they need from the portable
          build into compat/ instead. Check them with
              tar xzf openssh-9.9p2.tar.gz
              for f in $(cd lib/crypto/openssh && find . -type f); do
                  cmp openssh-9.9p2/$f lib/crypto/openssh/$f; done

          file                                  sha256
          LICENCE                               5bb5b160726ef5756e4f32fe95b35249c294962419650f48d05134b486d27ccb
          PROTOCOL.chacha20poly1305             360c459325d5b5b683b6ddaf26a5a45af2dbf32eef95cdefe83dd25a40e34e5e
          chacha.c                              2d307c89fe590b31fb8928348eeae1a1d0d7fde8e2a3643827c735f28471f08c
          chacha.h                              973365da4c42cd30564b90a415b1eb1658c1d81099337b7d4c33dc9c33f44998
          cipher-chachapoly.c                   97719334d0a47131f89a6ce41cdfc4f6a1dedc348f8c39b422018aa3c1564c93
          cipher-chachapoly.h                   bd32366093db2a7f3ede2bc8b40510614478fc575cdcc218c8ba3c0c04a066b3
          crypto_api.h                          6e56b26e4689f82a0ed218344de67c55aba55849b78b0a994a94cd49a5f757e3
          ed25519.c                             445c5c9a1ca83e518eca26ec1874bacce29af63474a8c18490f21b1e86a1e18e
          hash.c                                b3f7bdf0e03d55d59c09690e542d0ed382b42d90585793457fe681e082c54a91
          openbsd-compat/chacha_private.h       5f88997ae88f43283ed09285df5b3bc6822941117b3c44ed5642d1560e98ea06
          openbsd-compat/md5.c                  81f19dfe7f2be2242b138468ee105b828ded1fcf4f4ec9482104b0198452d657
          openbsd-compat/md5.h                  1d86c6a9040003c1cc0d2c0711a08b9191a8b69c2415a83d6508a430ee28de11
          openbsd-compat/sha2.c                 da9f162036fa868ad8ce20866b6a69266de08c264b6afcf2dfd86560c5eeaf75
          openbsd-compat/sha2.h                 aaad971cb86b13ac9ddb725fc09c2c96a46392cea27574158bc219470078f086
          poly1305.c                            aad27d0b14586f37d1882a2aa1a7a906912a463fc1e97f8bbfca1be37ee4bc8f
          poly1305.h                            2e1a85eb64d0bcb3ba03ec530408c1cd93c40c2babad4312e3f06ef7bc439d54
          smult_curve25519_ref.c                a1cc9711185fcfcc07a7f68c401287aa0be51aaf6abf1cb056cbbe8e9d82e30c
          ssherr.h                              92dbf3af7da0cdd0260804f3cc88f9aff3e8befa844cef5607f0782d3d6592ea

compat/   What the portable build normally supplies (config.h, defines.h,
          openbsd-compat.h), for a freestanding x86-64 target: includes.h,
          sys/types.h, log.h (empty), sshbuf.h (only the byte-order macros,
          copied from sshbuf.h). compat-kernel/ has the string.h/stdlib.h
          the kernel build needs.

smol/     Written for SmolOS and checked against published test vectors
          in tools/test_crypto.c (24 checks):
            md4.c      MD4 from RFC 1320 (only for the NT hash of the SMB
                       sharing password, which NTLM requires)
            hmac.c     HMAC (RFC 2104) over the vendored SHA-256/512, MD5
            pbkdf2.c   PBKDF2-HMAC-SHA256 (RFC 8018) for account passwords
            util.c     explicit_bzero, timingsafe_bcmp

Where each piece is used
  kernel      sha2.c (the CSPRNG pool in src/kernel/rand.c), chacha_private.h
              (the CSPRNG), pbkdf2.c (setup.c), md4.c (Control Panel >
              File Sharing), util.c
  sshd        curve25519-sha256 key exchange, ssh-ed25519 host key,
              chacha20-poly1305@openssh.com (cipher-chachapoly.c)
  smbd        MD4/MD5/HMAC-MD5 (NTLMv2), HMAC-SHA256 (SMB2 signing)
