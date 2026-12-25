#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <stdint.h>
#include <stdbool.h>
#include "clack_rt.h"

bool clk_tempfile_random(ClackVec *out, int64_t n) {
    if (n <= 0) return true;
    clack_vec_reserve(out, (size_t)n);
    if (BCryptGenRandom(NULL, out->data + out->len, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        return false;
    out->len += (size_t)n;
    return true;
}
