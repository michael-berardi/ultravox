extern void clack_free(void *);
/* One translation unit: the unchanged libsodium files in ../libsodium, then the calls that Clack makes.
 * libsodium's own configure script is not run; what it would have found out is set here. */
#define __STDC_WANT_LIB_EXT1__ 1
#include <stdbool.h>

#define CONFIGURED 1
#define DEV_MODE 1
#define SODIUM_STATIC 1
#if defined(__SIZEOF_INT128__) && !defined(_MSC_VER)
# define HAVE_TI_MODE 1
#endif
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
# define NATIVE_LITTLE_ENDIAN 1
#endif
#if defined(__GNUC__) || defined(__clang__)
# define HAVE_INLINE_ASM 1
#endif

/* Only key generation and guarded allocation ask for random bytes, and neither is offered here.
 * The new name keeps this from clashing with another copy of libsodium. */
#define randombytes_buf clk_sodium_no_random

/* Three files each have a static `implementation`; in one translation unit they need their own names. */
#define implementation clk_scalarmult_implementation
#include "../libsodium/crypto_scalarmult/curve25519/scalarmult_curve25519.c"
#undef implementation
#include "../libsodium/crypto_scalarmult/curve25519/ref10/x25519_ref10.c"
#define implementation clk_chacha20_implementation
#include "../libsodium/crypto_stream/chacha20/stream_chacha20.c"
#undef implementation
#include "../libsodium/crypto_stream/chacha20/ref/chacha20_ref.c"
#define implementation clk_poly1305_implementation
#include "../libsodium/crypto_onetimeauth/poly1305/onetimeauth_poly1305.c"
#undef implementation
#include "../libsodium/crypto_onetimeauth/poly1305/donna/poly1305_donna.c"
#undef SHR /* sha512 has its own */
#include "../libsodium/crypto_aead/chacha20poly1305/aead_chacha20poly1305.c"
#include "../libsodium/crypto_core/ed25519/ref10/ed25519_ref10.c"
#include "../libsodium/crypto_hash/sha512/cp/hash_sha512_cp.c"
#undef Ch
#undef Maj
#undef SHR
#undef ROTR
#undef S0
#undef S1
#undef s0
#undef s1
#undef RND
#undef RNDr
#undef MSCH
#define Krnd clk_sha256_Krnd
#define PAD clk_sha256_PAD
#include "../libsodium/crypto_hash/sha256/cp/hash_sha256_cp.c"
#undef Krnd
#undef PAD
#include "../libsodium/crypto_auth/hmacsha256/auth_hmacsha256.c"
#include "../libsodium/crypto_sign/ed25519/ref10/keypair.c"
#include "../libsodium/crypto_sign/ed25519/ref10/sign.c"
#include "../libsodium/crypto_sign/ed25519/ref10/open.c"
#include "../libsodium/crypto_verify/verify.c"
#include "../libsodium/sodium/utils.c"

void clk_sodium_no_random(void *const buf, const size_t size) { (void)buf; (void)size; abort(); }
void sodium_misuse(void) { abort(); } /* a length beyond what the algorithm allows */

/* The layout of a Clack Vec. */
typedef struct { uint8_t *data; size_t len, cap, elem_size; } Vec;

/* Hands `n` new bytes to `out`, which must be an empty Vec<u8>. */
static uint8_t *room(Vec *out, size_t n) {
    uint8_t *p = malloc(n ? n : 1);
    if (!p) abort();
    clack_free(out->data);
    out->data = p;
    out->len = out->cap = n;
    out->elem_size = 1;
    return p;
}

/* An empty Vec may have no memory. */
static const uint8_t *bytes(const Vec *v) {
    static const uint8_t none[1];
    return v->len ? v->data : none;
}

/* The lengths of keys, seeds, nonces and signatures are checked by the Clack side. */

void clk_sodium_ed25519_public(Vec *seed, Vec *out) {
    uint8_t secret[64];
    crypto_sign_ed25519_seed_keypair(room(out, 32), secret, seed->data);
    sodium_memzero(secret, sizeof secret);
}

void clk_sodium_ed25519_sign(Vec *seed, Vec *message, Vec *out) {
    uint8_t public_key[32], secret[64];
    crypto_sign_ed25519_seed_keypair(public_key, secret, seed->data);
    crypto_sign_ed25519_detached(room(out, 64), NULL, bytes(message), message->len, secret);
    sodium_memzero(secret, sizeof secret);
}

bool clk_sodium_ed25519_verify(Vec *public_key, Vec *message, Vec *signature) {
    return crypto_sign_ed25519_verify_detached(signature->data, bytes(message), message->len, public_key->data) == 0;
}

void clk_sodium_x25519_public(Vec *secret, Vec *out) {
    if (crypto_scalarmult_curve25519_base(room(out, 32), secret->data) != 0) abort();
}

int32_t clk_sodium_x25519(Vec *secret, Vec *peer, Vec *out) {
    uint8_t shared[32];
    int refused = crypto_scalarmult_curve25519(shared, secret->data, peer->data);
    if (!refused) memcpy(room(out, 32), shared, 32);
    sodium_memzero(shared, sizeof shared);
    return refused ? 1 : 0;
}

void clk_sodium_seal(Vec *key, Vec *nonce, Vec *aad, Vec *plaintext, Vec *out) {
    crypto_aead_chacha20poly1305_ietf_encrypt(room(out, plaintext->len + 16), NULL, bytes(plaintext), plaintext->len,
                                              bytes(aad), aad->len, NULL, nonce->data, key->data);
}

/* `sealed` has at least the 16 bytes of the tag. */
int32_t clk_sodium_open(Vec *key, Vec *nonce, Vec *aad, Vec *sealed, Vec *out) {
    uint8_t *to = room(out, sealed->len - 16);
    if (crypto_aead_chacha20poly1305_ietf_decrypt(to, NULL, NULL, sealed->data, sealed->len,
                                                  bytes(aad), aad->len, nonce->data, key->data) != 0) {
        out->len = 0;
        return 1;
    }
    return 0;
}

void clk_sodium_wipe(Vec *secret) {
    if (secret->cap) sodium_memzero(secret->data, secret->cap);
}
