// Host test for lib/crypto: every primitive SmolOS uses for SSH and SMB
// against published test vectors (RFC 1320, 1321, 2104, 4231, 6234,
// 7748, 7914, 8032, 8439). Build and run:
//   gcc -O2 -DSMOL_HOST_TEST -Ilib/crypto/compat -Ilib/crypto/openssh -Ilib/crypto/smol \
//       tools/test_crypto.c lib/crypto/openssh/*.c lib/crypto/openssh/openbsd-compat/{sha2,md5}.c \
//       lib/crypto/smol/*.c -o build/test_crypto && build/test_crypto
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "includes.h"
#include "crypto_api.h"
#include "chacha.h"
#include "poly1305.h"
#include "md4.h"
#include "hmac.h"
#include "pbkdf2.h"

int crypto_scalarmult_curve25519(unsigned char *, const unsigned char *, const unsigned char *);

// cipher-chachapoly.c frees its context with OpenBSD's freezero (SmolOS: user/libc/random.c)
void freezero(void *p, size_t n) { if (p) { explicit_bzero(p, n); free(p); } }

static int fails, checks;
static void hex(const char *h, uint8_t *out, size_t n) { for (size_t i = 0; i < n; i++) { unsigned v; sscanf(h + 2 * i, "%2x", &v); out[i] = (uint8_t)v; } }
static void check(const char *what, const uint8_t *got, const char *want) {
    size_t n = strlen(want) / 2; uint8_t w[256]; hex(want, w, n); checks++;
    if (memcmp(got, w, n)) { fails++; printf("FAIL %s\n  got  ", what); for (size_t i = 0; i < n; i++) printf("%02x", got[i]); printf("\n  want %s\n", want); }
    else printf("ok   %s\n", what);
}

// ed25519 keypair takes its seed from randombytes(): feed a fixed one
static uint8_t g_seed[32]; static int g_use_seed;
void arc4random_buf(void *b, size_t n) { if (g_use_seed) { memcpy(b, g_seed, n); return; } for (size_t i = 0; i < n; i++) ((uint8_t *)b)[i] = (uint8_t)rand(); }
uint32_t arc4random(void) { return (uint32_t)rand(); }

int main(void) {
    uint8_t out[128];
    const char *abc = "abc";
    sha256(abc, 3, out); check("SHA-256 abc (FIPS 180)", out, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    sha512(abc, 3, out); check("SHA-512 abc (FIPS 180)", out, "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
    md5(abc, 3, out); check("MD5 abc (RFC 1321)", out, "900150983cd24fb0d6963f7d28e17f72");
    md4("", 0, out); check("MD4 \"\" (RFC 1320)", out, "31d6cfe0d16ae931b73c59d7e0c089c0");
    md4("a", 1, out); check("MD4 a", out, "bde52cb31de33e46245e05fbdbd6fb24");
    md4("abc", 3, out); check("MD4 abc", out, "a448017aaf21d8525fc10ae87aa6729d");
    md4("message digest", 14, out); check("MD4 message digest", out, "d9130a8164549fe818874806e1c7014b");
    md4("abcdefghijklmnopqrstuvwxyz", 26, out); check("MD4 alphabet", out, "d79e1c308aa5bbcdeea8ed63df412da9");
    const char *m80 = "12345678901234567890123456789012345678901234567890123456789012345678901234567890";
    md4(m80, 80, out); check("MD4 80 digits", out, "e33b4ddc9c38f2199c3e7b164fcc0536");
    // NT hash of "Password" (MS-NLMP 4.2.2.1.2 NTOWFv1)
    uint8_t u16[16] = { 'P',0,'a',0,'s',0,'s',0,'w',0,'o',0,'r',0,'d',0 };
    md4(u16, 16, out); check("NT hash of Password (MS-NLMP)", out, "a4f49c406510bdcab6824ee7c30fd852");
    hmac_sha256("Jefe", 4, "what do ya want for nothing?", 28, out); check("HMAC-SHA256 (RFC 4231 #2)", out, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    hmac_md5("Jefe", 4, "what do ya want for nothing?", 28, out); check("HMAC-MD5 (RFC 2104)", out, "750c783e6ab0b503eaa86e310a5db738");
    uint8_t key131[131]; memset(key131, 0xaa, 131);
    const char *big = "Test Using Larger Than Block-Size Key - Hash Key First";
    hmac_sha256(key131, 131, big, strlen(big), out); check("HMAC-SHA256 long key (RFC 4231 #6)", out, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
    // X25519 (RFC 7748 5.2)
    uint8_t sc[32], u[32];
    hex("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4", sc, 32);
    hex("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c", u, 32);
    crypto_scalarmult_curve25519(out, sc, u); check("X25519 (RFC 7748 5.2)", out, "c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552");
    // Ed25519 (RFC 8032 7.1 test 1 and test 3)
    uint8_t pk[32], sk[64], sm[256]; unsigned long long smlen;
    hex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", g_seed, 32); g_use_seed = 1;
    crypto_sign_ed25519_keypair(pk, sk); g_use_seed = 0;
    check("Ed25519 public key (RFC 8032 #1)", pk, "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
    crypto_sign_ed25519(sm, &smlen, (const uint8_t *)"", 0, sk);
    check("Ed25519 signature (RFC 8032 #1)", sm, "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");
    uint8_t m2[2] = { 0xaf, 0x82 };
    hex("c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7", g_seed, 32); g_use_seed = 1;
    crypto_sign_ed25519_keypair(pk, sk); g_use_seed = 0;
    crypto_sign_ed25519(sm, &smlen, m2, 2, sk);
    check("Ed25519 signature (RFC 8032 #3)", sm, "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a");
    uint8_t opened[256]; unsigned long long olen;
    checks++; if (crypto_sign_ed25519_open(opened, &olen, sm, smlen, pk) != 0 || olen != 2) { fails++; printf("FAIL Ed25519 verify\n"); } else printf("ok   Ed25519 verify\n");
    sm[5] ^= 1;
    checks++; if (crypto_sign_ed25519_open(opened, &olen, sm, smlen, pk) == 0) { fails++; printf("FAIL Ed25519 rejects a bad signature\n"); } else printf("ok   Ed25519 rejects a bad signature\n");
    // ChaCha20 (DJB 64-bit nonce variant, as in SSH): zero key/nonce block 0
    struct chacha_ctx cc; uint8_t zk[32] = {0}, ziv[8] = {0}, zero[64] = {0};
    chacha_keysetup(&cc, zk, 256); chacha_ivsetup(&cc, ziv, NULL); chacha_encrypt_bytes(&cc, zero, out, 64);
    check("ChaCha20 zero key block 0", out, "76b8e0ada0f13d90405d6ae55386bd28bdd219b8a08ded1aa836efcc8b770dc7da41597c5157488d7724e03fb8d84a376a43b8f41518a11cc387b669b2ee6586");
    // Poly1305 (RFC 8439 2.5.2)
    uint8_t pkey[32];
    hex("85d6be7857556d337f4452fe42d506a80103808afb0db2fd4abff6af4149f51b", pkey, 32);
    const char *pm = "Cryptographic Forum Research Group";
    poly1305_auth(out, (const uint8_t *)pm, strlen(pm), pkey); check("Poly1305 (RFC 8439 2.5.2)", out, "a8061dc1305136c6c22b8baf0c0127a9");
    // PBKDF2-HMAC-SHA256 (RFC 7914 section 11; the third checked against Python's hashlib)
    uint8_t dk[64];
    pbkdf2_sha256("passwd", 6, "salt", 4, 1, dk, 64);
    check("PBKDF2-SHA256 c=1 (RFC 7914)", dk, "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc49ca9cccf179b645991664b39d77ef317c71b845b1e30bd509112041d3a19783");
    pbkdf2_sha256("Password", 8, "NaCl", 4, 80000, dk, 64);
    check("PBKDF2-SHA256 c=80000 (RFC 7914)", dk, "4ddcd8f60b98be21830cee5ef22701f9641a4418d04c0414aeff08876b34ab56a1d425a1225833549adb841b51c9b3176a272bdebba1d078478f62b397f33c8d");
    char longpw[101]; memset(longpw, 'x', 100); longpw[100] = 0;
    pbkdf2_sha256(longpw, 100, "smol-salt-16byte", 16, 1000, dk, 32);
    check("PBKDF2-SHA256 long password (hashlib)", dk, "fe3140f8a961426cfe03cb29ad5d2e54986e30218cf660a9199b802add790973");
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
