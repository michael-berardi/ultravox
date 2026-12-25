/* Streaming SHA-256 on Linux and Windows through the vendored libsodium in library/sodium. */
#include "clack_rt.h"
#include <string.h>

typedef struct { uint32_t state[8]; uint64_t count; uint8_t buf[64]; } clk_sha256_state;

extern int crypto_hash_sha256_init(clk_sha256_state *state);
extern int crypto_hash_sha256_update(clk_sha256_state *state, const unsigned char *in, unsigned long long inlen);
extern int crypto_hash_sha256_final(clk_sha256_state *state, unsigned char *out);
extern void sodium_memzero(void *const pnt, const size_t len);

int64_t clk_ring_sha256_size(void) { return (int64_t)sizeof(clk_sha256_state); }

void clk_ring_sha256_start(ClackVec *state) {
    clk_sha256_state c;
    crypto_hash_sha256_init(&c);
    memcpy(state->data, &c, sizeof c);
    sodium_memzero(&c, sizeof c);
}

void clk_ring_sha256_more(ClackVec *state, const ClackVec *data) {
    clk_sha256_state c;
    memcpy(&c, state->data, sizeof c);
    if (data->len) crypto_hash_sha256_update(&c, data->data, (unsigned long long)data->len);
    memcpy(state->data, &c, sizeof c);
    sodium_memzero(&c, sizeof c);
}

void clk_ring_sha256_end(const ClackVec *state, ClackVec *out) {
    clk_sha256_state c;
    memcpy(&c, state->data, sizeof c);
    crypto_hash_sha256_final(&c, out->data);
    sodium_memzero(&c, sizeof c);
}
