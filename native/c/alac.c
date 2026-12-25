/* Apple Lossless, written after the reference decoder that Apple published under the Apache License 2.0
 * (github.com/macosforge/alac): 16 to 32 bits, up to 8 channels. */
#include "codecs.h"

struct Alac { uint32_t longest, bits, pb, mb, kb, channels, rate; int32_t *mixed[2], *predicted; uint16_t *low; };

/* The 24 bytes of the ALACSpecificConfig, which old files wrap into 'frma' and 'alac' atoms. */
Alac *alac_open(const uint8_t *p, size_t size) {
    if (size >= 12 && !memcmp(p + 4, "frma", 4)) p += 12, size -= 12;
    if (size >= 12 && !memcmp(p + 4, "alac", 4)) p += 12, size -= 12;
    if (size < 24) return NULL;
    Alac a = {.longest = be32(p), .bits = p[5], .pb = p[6], .mb = p[7], .kb = p[8], .channels = p[9], .rate = be32(p + 20)};
    if (p[4] || !a.longest || a.longest > 1 << 16 || (a.bits != 16 && a.bits != 20 && a.bits != 24 && a.bits != 32) || !a.channels || a.channels > 8 || !a.rate || !a.kb || a.kb > 24) return NULL;
    Alac *made = uv_alloc(sizeof *made);
    *made = a;
    for (int i = 0; i < 2; i++) made->mixed[i] = uv_alloc(a.longest * sizeof(int32_t));
    made->predicted = uv_alloc(a.longest * sizeof(int32_t)), made->low = uv_alloc(a.longest * 2 * sizeof(uint16_t));
    return made;
}
void alac_format(const Alac *a, uint32_t *rate, uint32_t *channels, uint32_t *longest) { *rate = a->rate, *channels = a->channels, *longest = a->longest; }
void alac_close(Alac *a) {
    if (a) free(a->mixed[0]), free(a->mixed[1]), free(a->predicted), free(a->low);
    free(a);
}

/* An adaptive Golomb code: ones, a zero and `k` bits, or nine ones and `raw` bits. */
static uint32_t golomb(Bits *b, uint32_t m, uint32_t k, uint32_t raw) {
    uint32_t ones = bits_run(b, true, 9);
    if (ones == 9) return b->at += 9, bits_take(b, raw);
    b->at += ones + 1;
    uint32_t v = bits_peek(b, k);
    b->at += v >= 2 ? k : k - 1;
    return ones * m + (v >= 2 ? v - 1 : 0);
}

static bool residual(const Alac *a, Bits *b, uint32_t pb, int32_t *to, uint32_t n, uint32_t bits) {
    uint32_t mb = a->mb, low = (1u << a->kb) - 1, zero_mode = 0;
    for (uint32_t i = 0; i < n;) {
        uint32_t k = 31 - (uint32_t)__builtin_clz((mb >> 9) + 3);
        if (k > a->kb) k = a->kb;
        uint32_t v = golomb(b, (1u << k) - 1, k, bits), coded = v + zero_mode;
        to[i++] = coded & 1 ? -(int32_t)(coded / 2 + 1) : (int32_t)(coded / 2);
        mb = v > 0xffff ? 0xffff : pb * coded + mb - (pb * mb >> 9);
        zero_mode = 0;
        if (mb << 2 < 512 && i < n) {
            k = (mb ? (uint32_t)__builtin_clz(mb) : 32) - 24 + ((mb + 16) >> 6);
            uint32_t zeros = golomb(b, ((1u << k) - 1) & low, k, 16);
            if (zeros > n - i) return false;
            memset(to + i, 0, zeros * sizeof *to);
            i += zeros, zero_mode = zeros < 65535, mb = 0;
        }
        if (bits_over(b)) return false;
    }
    return true;
}

static int32_t cut(uint32_t v, uint32_t bits) { return (int32_t)(v << (32 - bits)) >> (32 - bits); }
static int sign(int32_t v) { return (v > 0) - (v < 0); }

static void predict(const int32_t *in, int32_t *out, uint32_t n, int16_t *c, uint32_t order, uint32_t bits, uint32_t shift) {
    uint32_t half = shift ? 1u << (shift - 1) : 0;
    out[0] = in[0];
    if (!order) {
        if (in != out) memcpy(out, in, n * sizeof *out);
        return;
    }
    if (order == 31) {                          /* plain differences */
        for (uint32_t i = 1; i < n; i++) out[i] = cut((uint32_t)in[i] + (uint32_t)out[i - 1], bits);
        return;
    }
    for (uint32_t i = 1; i <= order && i < n; i++) out[i] = cut((uint32_t)in[i] + (uint32_t)out[i - 1], bits);
    for (uint32_t i = order + 1; i < n; i++) {
        const int32_t *last = out + i - 1;
        int32_t top = out[i - order - 1], rest = in[i];
        uint32_t sum = half;
        for (uint32_t k = 0; k < order; k++) sum += (uint32_t)c[k] * ((uint32_t)last[-(int64_t)k] - (uint32_t)top);
        out[i] = cut((uint32_t)rest + (uint32_t)top + (uint32_t)((int32_t)sum >> shift), bits);
        /* The coefficients follow the sign of what was left. */
        int way = sign(rest);
        for (uint32_t k = order; way && k--;) {
            int32_t far = (int32_t)((uint32_t)top - (uint32_t)last[-(int64_t)k]);
            int s = sign(far) * way;
            c[k] = (int16_t)(c[k] - s);
            rest -= (int32_t)(order - k) * ((int32_t)((uint32_t)s * (uint32_t)far) >> shift);
            if (way > 0 ? rest <= 0 : rest >= 0) break;
        }
    }
}

/* One or two channels. Returns their frames, or -1. */
static int element(Alac *a, Bits *b, uint32_t pair, float *out, uint32_t at) {
    bits_take(b, 4);
    if (bits_take(b, 12)) return -1;
    uint32_t head = bits_take(b, 4), n = head & 8 ? bits_take(b, 32) : a->longest, low = (head >> 1 & 3) * 8, count = pair + 1;
    if (low == 24 || low >= a->bits || !n || n > a->longest) return -1;
    int32_t mix = 0;
    uint32_t mix_shift = 0;
    if (head & 1) {                             /* not compressed */
        low = 0;
        if (n * count * a->bits > (b->size * 8 - (b->at < b->size * 8 ? b->at : b->size * 8))) return -1;
        for (uint32_t i = 0; i < n; i++)
            for (uint32_t c = 0; c < count; c++) a->mixed[c][i] = bits_signed(b, a->bits);
    } else {
        struct { uint32_t mode, shift, pb, order; int16_t c[32]; } p[2];
        uint32_t bits = a->bits - low + pair;
        if (bits > 32) return -1;
        mix_shift = bits_take(b, 8), mix = bits_signed(b, 8);
        if (mix_shift > 31) return -1;
        for (uint32_t c = 0; c < count; c++) {
            p[c].mode = bits_take(b, 4), p[c].shift = bits_take(b, 4), p[c].pb = bits_take(b, 3), p[c].order = bits_take(b, 5);
            for (uint32_t i = 0; i < p[c].order; i++) p[c].c[i] = (int16_t)bits_take(b, 16);
        }
        Bits lows = *b;
        b->at += (size_t)low * n * count;
        for (uint32_t c = 0; c < count; c++) {
            if (bits_over(b) || !residual(a, b, a->pb * p[c].pb / 4, a->predicted, n, bits)) return -1;
            if (p[c].mode) predict(a->predicted, a->predicted, n, NULL, 31, bits, 0);
            predict(a->predicted, a->mixed[c], n, p[c].c, p[c].order, bits, p[c].shift);
        }
        for (uint32_t i = 0; low && i < n * count; i++) a->low[i] = (uint16_t)bits_take(&lows, low);
    }
    if (bits_over(b)) return -1;
    float scale = 1.0f / (float)(1u << (a->bits - 1));
    for (uint32_t i = 0; i < n; i++) {
        uint32_t v[2] = {(uint32_t)a->mixed[0][i], pair ? (uint32_t)a->mixed[1][i] : 0};
        if (pair && mix) v[0] = v[0] + v[1] - (uint32_t)((int32_t)((uint32_t)mix * v[1]) >> mix_shift), v[1] = v[0] - v[1];
        for (uint32_t c = 0; c < count; c++) out[i * a->channels + at + c] = (float)cut(v[c] << low | (low ? a->low[i * count + c] : 0u), a->bits) * scale;
    }
    return (int)n;
}

int alac_decode(Alac *a, const uint8_t *data, size_t size, float *out) {
    Bits b = {data, size, 0};
    int frames = 0;
    for (uint32_t at = 0; at < a->channels;) {
        uint32_t tag = bits_take(&b, 3);
        if (tag == 0 || tag == 1 || tag == 3) {
            uint32_t pair = tag == 1;
            if (at + pair >= a->channels) return -1;
            int n = element(a, &b, pair, out, at);
            if (n < 0 || (frames && n != frames)) return -1;
            frames = n, at += pair + 1;
        } else if (tag == 4) {                  /* data that is not audio */
            bits_take(&b, 4);
            bool align = bits_take(&b, 1);
            uint32_t bytes = bits_take(&b, 8);
            if (bytes == 255) bytes += bits_take(&b, 8);
            if (align) bits_align(&b);
            b.at += bytes * 8;
        } else if (tag == 6) {
            uint32_t bytes = bits_take(&b, 4);
            if (bytes == 15) bytes += bits_take(&b, 8) - 1;
            b.at += bytes * 8;
        } else return -1;
        if (bits_over(&b)) return -1;
    }
    return frames;
}
