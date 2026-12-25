/* The parts of port.h and the checksum that macOS has in its system, for Linux and Windows. */
#include "uv_internal.h"
#include <stdatomic.h>

size_t uv_strlcpy(char *to, const char *from, size_t size) {
    size_t n = strlen(from);
    if (size) {
        size_t part = n < size ? n : size - 1;
        memmove(to, from, part);
        to[part] = 0;
    }
    return n;
}

/* ---- Work side by side ---- */

typedef struct { size_t count; void *ctx; void (*run)(void *, size_t); _Atomic size_t next; } Apply;
static void *apply(void *p) {
    Apply *a = p;
    for (size_t i; (i = atomic_fetch_add(&a->next, 1)) < a->count;) a->run(a->ctx, i);
    return NULL;
}
void uv_apply(size_t count, void *ctx, void (*run)(void *, size_t)) {
    enum { MOST = 16 };
    pthread_t threads[MOST];
    bool fast;
    size_t cores = (size_t)uv_cores(&fast), n = count < cores ? count : cores, made = 0;
    Apply a = {.count = count, .ctx = ctx, .run = run};
    while (made + 1 < n && made < MOST && !pthread_create(&threads[made], NULL, apply, &a)) made++;   /* without threads this one does it all */
    apply(&a);
    while (made) pthread_join(threads[--made], NULL);
}

/* ---- SHA-256 (FIPS 180-4) ---- */

static uint32_t turn(uint32_t x, int n) { return x >> n | x << (32 - n); }
static void sha_block(uint32_t h[8], const uint8_t *p) {
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
    };
    uint32_t w[64], s[8];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) w[i] = w[i - 16] + w[i - 7] + (turn(w[i - 15], 7) ^ turn(w[i - 15], 18) ^ w[i - 15] >> 3) + (turn(w[i - 2], 17) ^ turn(w[i - 2], 19) ^ w[i - 2] >> 10);
    memcpy(s, h, 32);
    for (int i = 0; i < 64; i++) {
        uint32_t a = s[0], e = s[4], x = s[7] + (turn(e, 6) ^ turn(e, 11) ^ turn(e, 25)) + ((e & s[5]) ^ (~e & s[6])) + K[i] + w[i];
        uint32_t y = (turn(a, 2) ^ turn(a, 13) ^ turn(a, 22)) + ((a & s[1]) ^ (a & s[2]) ^ (s[1] & s[2]));
        memmove(s + 1, s, 28);
        s[4] += x, s[0] = x + y;
    }
    for (int i = 0; i < 8; i++) h[i] += s[i];
}
void uv_sha256_begin(uv_sha256 *s) {
    static const uint32_t first[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(s->h, first, 32), s->bytes = 0;
}
void uv_sha256_add(uv_sha256 *s, const void *data, size_t n) {
    for (const uint8_t *p = data; n;) {
        size_t at = s->bytes % 64, part = 64 - at < n ? 64 - at : n;
        memcpy(s->block + at, p, part);
        s->bytes += part, p += part, n -= part;
        if (at + part == 64) sha_block(s->h, s->block);
    }
}
void uv_sha256_end(uv_sha256 *s, uint8_t digest[32]) {
    uint64_t bits = s->bytes * 8;
    uint8_t length[8];
    for (int i = 0; i < 8; i++) length[i] = (uint8_t)(bits >> (56 - 8 * i));
    uv_sha256_add(s, "\x80", 1);
    while (s->bytes % 64 != 56) uv_sha256_add(s, "", 1);
    uv_sha256_add(s, length, 8);
    for (int i = 0; i < 32; i++) digest[i] = (uint8_t)(s->h[i / 4] >> (24 - 8 * (i % 4)));
}
