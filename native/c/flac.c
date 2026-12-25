/* FLAC frames (RFC 9639), 4 to 32 bits, up to 8 channels. */
#include "codecs.h"

struct Flac { uint32_t rate, channels, bits, longest; int64_t *samples[8]; };

Flac *flac_open(const uint8_t info[34]) {
    Flac f = {.longest = be16(info + 2), .rate = be32(info + 10) >> 12, .channels = (info[12] >> 1 & 7) + 1u, .bits = ((info[12] & 1u) << 4 | info[13] >> 4) + 1};
    if (f.longest < 16 || !f.rate || f.bits < 4) return NULL;
    Flac *made = uv_alloc(sizeof *made);
    *made = f;
    for (uint32_t c = 0; c < f.channels; c++) made->samples[c] = uv_alloc(f.longest * sizeof(int64_t));
    return made;
}
void flac_format(const Flac *f, uint32_t *rate, uint32_t *channels, uint32_t *longest) { *rate = f->rate, *channels = f->channels, *longest = f->longest; }
void flac_close(Flac *f) {
    for (int c = 0; f && c < 8; c++) free(f->samples[c]);
    free(f);
}

static uint32_t crc(const uint8_t *p, size_t n, uint32_t polynomial, int width) {
    uint32_t v = 0, top = 1u << (width - 1);
    for (; n; n--) {
        v ^= (uint32_t)*p++ << (width - 8);
        for (int i = 0; i < 8; i++) v = v & top ? v << 1 ^ polynomial : v << 1;
    }
    return v & ((top << 1) - 1);
}
/* CRC-16 of a whole frame, a byte at a time. */
static uint32_t crc16(const uint8_t *p, size_t n) {
    uint32_t v = 0;
    for (; n; n--) {
        uint32_t x = (v >> 8 ^ *p++) & 255, parity = (uint32_t)__builtin_parity(x);
        v = (v << 8 ^ x << 1 ^ x << 2 ^ (parity ? 0x8003u : 0)) & 0xffff;
    }
    return v;
}

static int64_t wide_signed(Bits *b, uint32_t n) { return n <= 32 ? bits_signed(b, n) : (int64_t)bits_signed(b, n - 32) * ((int64_t)1 << 32) + bits_take(b, 32); }

static bool residual(Bits *b, int64_t *to, uint32_t n, uint32_t order) {
    uint32_t method = bits_take(b, 2), partitions = bits_take(b, 4), size = n >> partitions, wide = method ? 5 : 4;
    if (method > 1 || size << partitions != n || size < order) return false;
    int64_t *end = to + n;
    to += order;
    for (uint32_t p = 0; p < 1u << partitions; p++) {
        uint32_t k = bits_take(b, wide), count = p ? size : size - order;
        if (k == (1u << wide) - 1) {
            uint32_t raw = bits_take(b, 5);
            for (; count; count--) *to++ = bits_signed(b, raw);
        } else
            for (; count; count--) {
                uint32_t q = 0, run;
                while ((run = bits_run(b, false, 32)) == 32) {
                    q += 32, b->at += 32;
                    if (bits_over(b)) return false;
                }
                q += run, b->at += run + 1;
                uint32_t v = q << k | bits_take(b, k);
                *to++ = (int64_t)(v >> 1) ^ -(int64_t)(v & 1);
            }
        if (bits_over(b)) return false;
    }
    return to == end;
}

static bool subframe(Bits *b, int64_t *x, uint32_t n, uint32_t bits) {
    uint32_t head = bits_take(b, 8), type = head >> 1 & 63, wasted = 0;
    if (head & 0x80) return false;
    if (head & 1) {
        wasted = bits_run(b, false, 32) + 1;
        b->at += wasted;
        if (wasted >= bits) return false;
        bits -= wasted;
    }
    if (type == 0) {
        x[0] = wide_signed(b, bits);
        for (uint32_t i = 1; i < n; i++) x[i] = x[0];
    } else if (type == 1) for (uint32_t i = 0; i < n; i++) x[i] = wide_signed(b, bits);
    else if (type >= 8 && type <= 12) {
        uint32_t order = type - 8;
        if (order > n) return false;
        for (uint32_t i = 0; i < order; i++) x[i] = wide_signed(b, bits);
        if (!residual(b, x, n, order)) return false;
        for (uint32_t i = order; i < n; i++)
            x[i] += order == 0 ? 0 : order == 1 ? x[i - 1] : order == 2 ? 2 * x[i - 1] - x[i - 2] : order == 3 ? 3 * (x[i - 1] - x[i - 2]) + x[i - 3] : 4 * (x[i - 1] + x[i - 3]) - 6 * x[i - 2] - x[i - 4];
    } else if (type >= 32) {
        uint32_t order = type - 31;
        int64_t c[32];
        if (order > n) return false;
        for (uint32_t i = 0; i < order; i++) x[i] = wide_signed(b, bits);
        uint32_t precision = bits_take(b, 4) + 1;
        int32_t shift = bits_signed(b, 5);
        if (precision == 16 || shift < 0) return false;
        for (uint32_t i = 0; i < order; i++) c[i] = bits_signed(b, precision);
        if (!residual(b, x, n, order)) return false;
        for (uint32_t i = order; i < n; i++) {
            uint64_t sum = 0;       /* damaged files may wrap */
            for (uint32_t k = 0; k < order; k++) sum += (uint64_t)c[k] * (uint64_t)x[i - 1 - k];
            x[i] = (int64_t)((uint64_t)x[i] + (uint64_t)((int64_t)sum >> shift));
            if (x[i] > (int64_t)1 << 34 || x[i] < -((int64_t)1 << 34)) return false;
        }
    } else return false;
    for (uint32_t i = 0; wasted && i < n; i++) x[i] = (int64_t)((uint64_t)x[i] << wasted);
    return !bits_over(b);
}

int flac_decode(Flac *f, const uint8_t *data, size_t size, float *out, size_t *used) {
    static const uint8_t depths[8] = {0, 8, 12, 0, 16, 20, 24, 32};
    Bits b = {data, size, 0};
    uint32_t sync = bits_take(&b, 16), length = bits_take(&b, 4), rate = bits_take(&b, 4), layout = bits_take(&b, 4), depth = bits_take(&b, 3), n;
    if ((sync & 0xfffe) != 0xfff8 || bits_take(&b, 1)) return -1;
    uint32_t more = bits_run(&b, true, 8);      /* the number of the frame, written like UTF-8 */
    if (more == 1 || more == 8) return -1;
    b.at += 8 * (more ? more : 1);
    if (length == 0) return -1;
    n = length == 1 ? 192 : length <= 5 ? 576u << (length - 2) : length == 6 ? bits_take(&b, 8) + 1 : length == 7 ? bits_take(&b, 16) + 1 : 256u << (length - 8);
    if (rate == 15) return -1;
    if (rate >= 12) b.at += rate == 12 ? 8 : 16;
    size_t head = b.at / 8;
    uint32_t bits = depth ? depths[depth] : f->bits, channels = layout < 8 ? layout + 1 : 2;
    if (bits_take(&b, 8) != crc(data, head < size ? head : size, 7, 8) || bits_over(&b)) return -1;
    if (n > f->longest || channels != f->channels || layout > 10 || !bits) return -1;
    for (uint32_t c = 0; c < channels; c++)
        if (!subframe(&b, f->samples[c], n, bits + ((layout == 8 && c == 1) || (layout == 9 && c == 0) || (layout == 10 && c == 1)))) return -1;
    bits_align(&b);
    size_t end = b.at / 8;
    if (end + 2 > size || crc16(data, end) != be16(data + end)) return -1;
    *used = end + 2;
    int64_t *l = f->samples[0], *r = f->samples[1];
    for (uint32_t i = 0; layout >= 8 && i < n; i++) {
        if (layout == 8) r[i] = l[i] - r[i];
        else if (layout == 9) l[i] += r[i];
        else {
            int64_t sum = l[i] * 2 | (r[i] & 1), side = r[i];
            l[i] = (sum + side) >> 1, r[i] = (sum - side) >> 1;
        }
    }
    float scale = 1.0f / (float)((int64_t)1 << (bits - 1));
    for (uint32_t c = 0; c < channels; c++)
        for (uint32_t i = 0; i < n; i++) out[i * channels + c] = (float)f->samples[c][i] * scale;
    return (int)n;
}
