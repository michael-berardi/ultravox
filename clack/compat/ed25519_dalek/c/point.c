/* Canonical Ed25519 point check via libsodium's ref10 functions linked through the sodium package. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Matches libsodium's ge25519_p3 (4 x fe25519 = 160 bytes in both 64-bit and 32-bit ref10 builds). */
typedef struct {
    uint64_t limbs[20];
} clk_ge25519_p3;

typedef struct { uint8_t *data; size_t len, cap, elem_size; } Vec;

extern int ge25519_is_canonical(const unsigned char *s);
extern int ge25519_frombytes(clk_ge25519_p3 *h, const unsigned char *s);
extern int ge25519_is_on_curve(const clk_ge25519_p3 *p);

bool clk_ed25519_is_valid_key(const Vec *bytes) {
    if (!bytes || bytes->len != 32 || !bytes->data) return false;
    clk_ge25519_p3 p;
    return ge25519_is_canonical(bytes->data) == 1 &&
           ge25519_frombytes(&p, bytes->data) == 0 &&
           ge25519_is_on_curve(&p) == 1;
}
