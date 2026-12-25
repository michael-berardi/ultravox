/* Reading bits, most significant first. Past the end there are zeros, and `over` says so. */
#ifndef UV_BITS_H
#define UV_BITS_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef struct Bits { const uint8_t *data; size_t size, at; } Bits;     /* size in bytes, at in bits */

/* The next 57 bits or more, from the top. */
static inline uint64_t bits_window(const Bits *b) {
    size_t i = b->at >> 3;
    uint64_t v = 0;
    if (i + 8 <= b->size) memcpy(&v, b->data + i, 8), v = __builtin_bswap64(v);
    else
        for (size_t k = 0; k < 8 && i + k < b->size; k++) v |= (uint64_t)b->data[i + k] << (56 - 8 * k);
    return v << (b->at & 7);
}
static inline uint32_t bits_peek(const Bits *b, uint32_t n) { return n ? (uint32_t)(bits_window(b) >> (64 - n)) : 0; }   /* n <= 32 */
static inline uint32_t bits_take(Bits *b, uint32_t n) {
    uint32_t v = bits_peek(b, n);
    b->at += n;
    return v;
}
static inline int32_t bits_signed(Bits *b, uint32_t n) { return n ? (int32_t)(bits_take(b, n) << (32 - n)) >> (32 - n) : 0; }
/* How many equal bits come next, up to `most`; they are not taken. */
static inline uint32_t bits_run(const Bits *b, bool ones, uint32_t most) {
    uint64_t v = bits_window(b);
    if (ones) v = ~v;
    uint32_t n = v ? (uint32_t)__builtin_clzll(v) : 64;
    return n < most ? n : most;
}
static inline void bits_align(Bits *b) { b->at = (b->at + 7) & ~(size_t)7; }
static inline bool bits_over(const Bits *b) { return b->at > b->size * 8; }

static inline uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static inline uint32_t be32(const uint8_t *p) { return be16(p) << 16 | be16(p + 2); }
static inline uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
#endif
