extern void clack_free(void *);
/* Secure random bytes, SHA-256, HMAC-SHA256, HKDF-SHA256, wipe and constant-time compare
 * on Linux and Windows, using the vendored libsodium and the OS CSPRNG. */
#define _DEFAULT_SOURCE
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#else
#include <unistd.h>
#include <sys/random.h>
#endif

typedef struct { uint8_t *data; size_t len, cap, elem_size; } Vec;

/* From library/sodium (libsodium 1.0.23). */
typedef struct { uint32_t state[8]; uint64_t count; uint8_t buf[64]; } clk_sha256_state;
typedef struct { clk_sha256_state ictx; clk_sha256_state octx; } clk_hmac_sha256_state;

extern int crypto_hash_sha256(unsigned char *out, const unsigned char *in, unsigned long long inlen);
extern int crypto_auth_hmacsha256_init(clk_hmac_sha256_state *state, const unsigned char *key, size_t keylen);
extern int crypto_auth_hmacsha256_update(clk_hmac_sha256_state *state, const unsigned char *in, unsigned long long inlen);
extern int crypto_auth_hmacsha256_final(clk_hmac_sha256_state *state, unsigned char *out);
extern void sodium_memzero(void *const pnt, const size_t len);
extern int sodium_memcmp(const void *const b1_, const void *const b2_, size_t len);

static uint8_t *room(Vec *out, size_t n) {
    uint8_t *p = malloc(n ? n : 1);
    if (!p) abort();
    clack_free(out->data);
    out->data = p;
    out->len = out->cap = n;
    out->elem_size = 1;
    return p;
}

static const uint8_t *bytes(const Vec *v) {
    static const uint8_t none[1];
    return v->len ? v->data : none;
}

int32_t clk_crypto_random(size_t n, Vec *out) {
    if (n > (1u << 24)) return 1;
    uint8_t *p = room(out, n);
#ifdef _WIN32
    if (n > 0 && BCryptGenRandom(NULL, p, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return 2;
#else
    for (size_t at = 0; at < n; at += 256)
        if (getentropy(p + at, n - at < 256 ? n - at : 256) != 0) return 2;
#endif
    return 0;
}

void clk_crypto_sha256(Vec *data, Vec *out) {
    crypto_hash_sha256(room(out, 32), bytes(data), (unsigned long long)data->len);
}

void clk_crypto_hmac_sha256(Vec *key, Vec *message, Vec *out) {
    clk_hmac_sha256_state st;
    crypto_auth_hmacsha256_init(&st, bytes(key), key->len);
    crypto_auth_hmacsha256_update(&st, bytes(message), (unsigned long long)message->len);
    crypto_auth_hmacsha256_final(&st, room(out, 32));
    sodium_memzero(&st, sizeof st);
}

int32_t clk_crypto_hkdf_sha256_expand(Vec *prk, Vec *info, size_t length, Vec *out) {
    enum { H = 32 };
    if (prk->len < H || length > 255 * H) return 1;
    uint8_t *to = room(out, length), block[H];
    clk_hmac_sha256_state st;
    uint8_t counter = 1;
    for (size_t at = 0; at < length; at += H, ++counter) {
        crypto_auth_hmacsha256_init(&st, bytes(prk), prk->len);
        if (at) crypto_auth_hmacsha256_update(&st, block, H);
        crypto_auth_hmacsha256_update(&st, bytes(info), (unsigned long long)info->len);
        crypto_auth_hmacsha256_update(&st, &counter, 1);
        crypto_auth_hmacsha256_final(&st, block);
        memcpy(to + at, block, length - at < H ? length - at : H);
    }
    sodium_memzero(block, sizeof block);
    sodium_memzero(&st, sizeof st);
    return 0;
}

void clk_crypto_wipe(Vec *secret) {
    if (secret->cap) sodium_memzero(secret->data, secret->cap);
}

bool clk_crypto_equal(Vec *a, Vec *b) {
    return a->len == b->len && (a->len == 0 || sodium_memcmp(a->data, b->data, a->len) == 0);
}
