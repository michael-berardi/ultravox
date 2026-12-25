extern void clack_free(void *);
/* Thin calls into the macOS system libraries: CommonCrypto (SHA-256, HMAC), getentropy and timingsafe_bcmp.
 * HKDF is the two steps of RFC 5869 over the system's HMAC; macOS has no public C function for it. */
#define __STDC_WANT_LIB_EXT1__ 1
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <CommonCrypto/CommonDigest.h>
#include <CommonCrypto/CommonHMAC.h>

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

int32_t clk_crypto_random(size_t n, Vec *out) {
    if (n > (1u << 24)) return 1;
    uint8_t *p = room(out, n);
    for (size_t at = 0; at < n; at += 256) /* getentropy gives at most 256 bytes a call */
        if (getentropy(p + at, n - at < 256 ? n - at : 256) != 0) return 2;
    return 0;
}

void clk_crypto_sha256(Vec *data, Vec *out) {
    CC_SHA256_CTX c;
    CC_SHA256_Init(&c);
    for (size_t at = 0; at < data->len;) { /* CC_LONG has 32 bits */
        size_t n = data->len - at < (1u << 30) ? data->len - at : (1u << 30);
        CC_SHA256_Update(&c, data->data + at, (CC_LONG)n);
        at += n;
    }
    CC_SHA256_Final(room(out, CC_SHA256_DIGEST_LENGTH), &c);
    memset_s(&c, sizeof c, 0, sizeof c);
}

void clk_crypto_hmac_sha256(Vec *key, Vec *message, Vec *out) {
    CCHmac(kCCHmacAlgSHA256, key->data, key->len, message->data, message->len, room(out, CC_SHA256_DIGEST_LENGTH));
}

int32_t clk_crypto_hkdf_sha256_expand(Vec *prk, Vec *info, size_t length, Vec *out) {
    enum { H = CC_SHA256_DIGEST_LENGTH };
    if (prk->len < H || length > 255 * H) return 1;
    uint8_t *to = room(out, length), block[H];
    CCHmacContext c;
    uint8_t counter = 1;
    for (size_t at = 0; at < length; at += H, ++counter) {
        CCHmacInit(&c, kCCHmacAlgSHA256, prk->data, prk->len);
        if (at) CCHmacUpdate(&c, block, H);
        CCHmacUpdate(&c, info->data, info->len);
        CCHmacUpdate(&c, &counter, 1);
        CCHmacFinal(&c, block);
        memcpy(to + at, block, length - at < H ? length - at : H);
    }
    memset_s(block, sizeof block, 0, sizeof block);
    memset_s(&c, sizeof c, 0, sizeof c);
    return 0;
}

/* All of the reserved memory, not only the part in use. */
void clk_crypto_wipe(Vec *secret) {
    if (secret->cap) memset_s(secret->data, secret->cap, 0, secret->cap);
}

bool clk_crypto_equal(Vec *a, Vec *b) {
    return a->len == b->len && (a->len == 0 || timingsafe_bcmp(a->data, b->data, a->len) == 0);
}
