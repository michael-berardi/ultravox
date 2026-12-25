/* SHA-256 in pieces, by the system's CommonCrypto; syscrypto only has it for one buffer. The state lives in a Clack Vec<u8>. */
#define __STDC_WANT_LIB_EXT1__ 1
#include "clack_rt.h"
#include <CommonCrypto/CommonDigest.h>
#include <string.h>

int64_t clk_ring_sha256_size(void) { return sizeof(CC_SHA256_CTX); }

/* `state` has clk_ring_sha256_size bytes. Copied in and out: the memory of a Vec<u8> need not be aligned for the struct. */
void clk_ring_sha256_start(ClackVec *state) {
    CC_SHA256_CTX c;
    CC_SHA256_Init(&c);
    memcpy(state->data, &c, sizeof c);
    memset_s(&c, sizeof c, 0, sizeof c);
}

void clk_ring_sha256_more(ClackVec *state, const ClackVec *data) {
    CC_SHA256_CTX c;
    memcpy(&c, state->data, sizeof c);
    for (size_t at = 0; at < data->len;) { /* CC_LONG has 32 bits */
        size_t n = data->len - at < (1u << 30) ? data->len - at : (1u << 30);
        CC_SHA256_Update(&c, data->data + at, (CC_LONG)n);
        at += n;
    }
    memcpy(state->data, &c, sizeof c);
    memset_s(&c, sizeof c, 0, sizeof c);
}

/* `out` has 32 bytes. */
void clk_ring_sha256_end(const ClackVec *state, ClackVec *out) {
    CC_SHA256_CTX c;
    memcpy(&c, state->data, sizeof c);
    CC_SHA256_Final(out->data, &c);
    memset_s(&c, sizeof c, 0, sizeof c);
}
