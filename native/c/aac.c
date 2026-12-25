/* AAC-LC (ISO/IEC 14496-3), up to 8 channels, frames of 1024. The code words are in vendor/aac/tables.h.
 *
 * Of HE-AAC it decodes the LC part, which holds everything up to half the sample rate of that part. As the result goes to
 * 16 kHz mono, nothing of the spectral copies above it would be heard anyway. */
#include "codecs.h"
#include "../vendor/aac/tables.h"
#include <math.h>

enum { LONG = 1024, SHORT = 128, NOISE = 13, INTENSITY2 = 14, INTENSITY = 15, ONLY_LONG = 0, LONG_START, EIGHT_SHORT, LONG_STOP };

typedef struct { const uint32_t *words; uint32_t count; uint16_t fast[1024]; } Book;      /* fast: index << 5 | length of codes up to 10 bits */
static Book books[12];                  /* 1 to 11, and 0 for the scale factors */
static float power43[8192], windows[2][LONG], short_windows[2][SHORT];
typedef struct { uint32_t n; float turn[LONG / 2][2], root[LONG / 4][2]; uint16_t order[LONG / 2]; } Transform;    /* n outputs: 2048 or 256 */
static Transform long_transform, short_transform;
static pthread_once_t once = PTHREAD_ONCE_INIT;

static const uint32_t RATES[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
static const struct { const uint16_t *lines; const uint16_t *short_lines; uint8_t bands, short_bands, tns, short_tns; } LAYOUT[13] = {
#define L(l, n, s, m, t, u) {LONG_##l, SHORT_##s, n, m, t, u}
    L(96, 41, 96, 12, 31, 9), L(96, 41, 96, 12, 31, 9), L(64, 47, 96, 12, 34, 10), L(48, 49, 48, 14, 40, 14), L(48, 49, 48, 14, 42, 14), L(32, 51, 48, 14, 51, 14),
    L(24, 47, 24, 15, 46, 14), L(24, 47, 24, 15, 46, 14), L(16, 43, 16, 15, 42, 14), L(16, 43, 16, 15, 42, 14), L(16, 43, 16, 15, 42, 14), L(8, 40, 8, 15, 39, 14), L(8, 40, 8, 15, 39, 14),
#undef L
};

/* ---- Tables ---- */

static void kaiser(float *to, int n, double alpha) {        /* the rising half of a Kaiser-Bessel derived window */
    double sum = 0, total = 0, part[LONG + 1];
    for (int i = 0; i <= n; i++) {
        double r = 2.0 * i / n - 1, x = M_PI * alpha * sqrt(1 - r * r) / 2, term = 1, bessel = 1;
        for (int k = 1; k < 60; k++) term *= x / k * (x / k), bessel += term;
        total += part[i] = bessel;
    }
    for (int i = 0; i < n; i++) to[i] = (float)sqrt((sum += part[i]) / total);
}
static void transform_init(Transform *t, uint32_t n) {
    uint32_t q = n / 4, bits = (uint32_t)__builtin_ctz(q);
    t->n = n;
    for (uint32_t i = 0; i < q; i++) {
        double a = 2 * M_PI * (i + 0.125) / n;
        t->turn[i][0] = (float)cos(a), t->turn[i][1] = (float)sin(a);
        uint32_t r = 0;
        for (uint32_t b = 0; b < bits; b++) r |= (i >> b & 1) << (bits - 1 - b);
        t->order[i] = (uint16_t)r;
    }
    for (uint32_t i = 0; i < q / 2; i++) t->root[i][0] = (float)cos(2 * M_PI * i / q), t->root[i][1] = (float)sin(2 * M_PI * i / q);
}
static void init(void) {
    static const struct { const uint32_t *words; uint32_t count; } all[12] = {{BOOK_SCALE, 121}, {BOOK1, 81}, {BOOK2, 81}, {BOOK3, 81}, {BOOK4, 81}, {BOOK5, 81}, {BOOK6, 81}, {BOOK7, 64}, {BOOK8, 64}, {BOOK9, 169}, {BOOK10, 169}, {BOOK11, 289}};
    for (int k = 0; k < 12; k++) {
        books[k].words = all[k].words, books[k].count = all[k].count;
        for (uint32_t i = 0; i < all[k].count; i++) {
            uint32_t length = all[k].words[i] >> 24, code = all[k].words[i] & 0xffffff;
            for (uint32_t j = 0; length <= 10 && j < 1u << (10 - length); j++) books[k].fast[code << (10 - length) | j] = (uint16_t)(i << 5 | length);
        }
    }
    for (int i = 0; i < 8192; i++) power43[i] = (float)pow(i, 4.0 / 3);
    for (int i = 0; i < LONG; i++) windows[0][i] = (float)sin(M_PI * (i + 0.5) / (2 * LONG));
    for (int i = 0; i < SHORT; i++) short_windows[0][i] = (float)sin(M_PI * (i + 0.5) / (2 * SHORT));
    kaiser(windows[1], LONG, 4), kaiser(short_windows[1], SHORT, 6);
    transform_init(&long_transform, 2 * LONG), transform_init(&short_transform, 2 * SHORT);
}

/* n/2 lines to n samples: x[i] = 2/n * sum X[k] cos(2pi/n (i + 1/2 + n/4) (k + 1/2)). */
static void inverse(const Transform *t, const float *in, float *out) {
    uint32_t n = t->n, q = n / 4, half = n / 2, e = n / 8;
    float z[LONG / 2][2];
    for (uint32_t k = 0; k < q; k++) {
        float re = in[half - 1 - 2 * k], im = in[2 * k], c = t->turn[k][0], s = t->turn[k][1];
        float *to = z[t->order[k]];
        to[0] = re * c - im * s, to[1] = im * c + re * s;
    }
    for (uint32_t size = 2; size <= q; size *= 2)
        for (uint32_t from = 0; from < q; from += size)
            for (uint32_t i = 0, step = q / size; i < size / 2; i++) {
                float *a = z[from + i], *b = z[from + i + size / 2], c = t->root[i * step][0], s = t->root[i * step][1];
                float re = b[0] * c - b[1] * s, im = b[1] * c + b[0] * s;
                b[0] = a[0] - re, b[1] = a[1] - im, a[0] += re, a[1] += im;
            }
    float scale = 2.0f / (float)n;
    for (uint32_t k = 0; k < q; k++) {
        float re = z[k][0] * scale, im = z[k][1] * scale, c = t->turn[k][0], s = t->turn[k][1];
        z[k][0] = re * c - im * s, z[k][1] = im * c + re * s;
    }
    for (uint32_t k = 0; k < e; k++) {
        out[2 * k] = z[e + k][1], out[2 * k + 1] = -z[e - 1 - k][0];
        out[q + 2 * k] = z[k][0], out[q + 2 * k + 1] = -z[q - 1 - k][1];
        out[half + 2 * k] = z[e + k][0], out[half + 2 * k + 1] = -z[e - 1 - k][1];
        out[half + q + 2 * k] = -z[k][1], out[half + q + 2 * k + 1] = z[q - 1 - k][0];
    }
}

/* ---- The bit stream ---- */

typedef struct {
    uint32_t sequence, shape, bands, groups, windows;       /* bands: how many are coded */
    uint8_t length[8];                                      /* windows of each group */
} Frame;
typedef struct {
    Frame f;
    uint8_t book[8][51];
    int16_t factor[8][51];
    struct { uint8_t count; struct { uint8_t length, order, down; float c[20]; } filter[3]; } tns[8];
    float lines[LONG];
} Channel;
struct Aac {
    uint32_t rate, layout, channels;                        /* channels: 0 while unknown */
    uint32_t seed;
    uint8_t shape[AAC_CHANNELS];
    float overlap[AAC_CHANNELS][LONG];
    Channel c[2];
};

static uint32_t code(Bits *b, const Book *book) {
    uint32_t v = bits_peek(b, 24), quick = book->fast[v >> 14];
    if (quick) return b->at += quick & 31, quick >> 5;
    for (uint32_t i = 0; i < book->count; i++) {
        uint32_t length = book->words[i] >> 24;
        if (length > 10 && v >> (24 - length) == (book->words[i] & 0xffffff)) return b->at += length, i;
    }
    return b->at = b->size * 8 + 1, 0;                      /* no such word: all codes are complete, so never */
}

static bool frame_info(Bits *b, const Aac *a, Frame *f) {
    *f = (Frame){.groups = 1, .windows = 1, .length = {1}};
    bits_take(b, 1);
    f->sequence = bits_take(b, 2), f->shape = bits_take(b, 1);
    if (f->sequence != EIGHT_SHORT) {
        f->bands = bits_take(b, 6);
        return !bits_take(b, 1) && f->bands <= LAYOUT[a->layout].bands;      /* prediction is not part of LC */
    }
    f->bands = bits_take(b, 4), f->windows = 8;
    uint32_t grouping = bits_take(b, 7);
    for (int i = 6; i >= 0; i--)
        if (grouping >> i & 1) f->length[f->groups - 1]++;
        else f->length[f->groups++] = 1;
    return f->bands <= LAYOUT[a->layout].short_bands;
}

static bool sections(Bits *b, Channel *c) {
    uint32_t wide = c->f.sequence == EIGHT_SHORT ? 3 : 5;
    for (uint32_t g = 0; g < c->f.groups; g++)
        for (uint32_t at = 0; at < c->f.bands;) {
            uint32_t book = bits_take(b, 4), length = 0, more;
            do length += more = bits_take(b, wide);
            while (more == (1u << wide) - 1 && !bits_over(b));
            if (book == 12 || !length || at + length > c->f.bands || bits_over(b)) return false;
            while (length--) c->book[g][at++] = (uint8_t)book;
        }
    return true;
}
static bool factors(Bits *b, Channel *c, int gain) {
    int noise = gain - 90, position = 0;
    bool first = true;
    for (uint32_t g = 0; g < c->f.groups; g++)
        for (uint32_t s = 0; s < c->f.bands; s++) {
            int *of = &gain;
            uint32_t book = c->book[g][s];
            c->factor[g][s] = 0;
            if (!book) continue;
            if (book == NOISE) of = &noise;
            else if (book > NOISE) of = &position;
            if (book == NOISE && first) noise += (int)bits_take(b, 9) - 256, first = false;
            else *of += (int)code(b, &books[0]) - 60;
            if (of == &gain ? gain < 0 || gain > 255 : *of < -400 || *of > 400) return false;
            c->factor[g][s] = (int16_t)*of;
        }
    return !bits_over(b);
}

/* Quantised lines of one codebook: four or two at a time. */
static bool lines(Bits *b, uint32_t book, float *to, uint32_t n) {
    static const uint8_t base[12] = {0, 3, 3, 3, 3, 9, 9, 8, 8, 13, 13, 17};
    uint32_t each = base[book], step = book < 5 ? 4 : 2;
    bool with_sign = book < 3 || book == 5 || book == 6;
    int middle = with_sign ? (int)each / 2 : 0;
    for (uint32_t i = 0; i < n; i += step) {
        uint32_t word = code(b, &books[book]);
        int v[4];
        for (uint32_t k = step; k--; word /= each) v[k] = (int)(word % each) - middle;
        bool minus[4];
        for (uint32_t k = 0; k < step; k++) minus[k] = with_sign ? v[k] < 0 : v[k] && bits_take(b, 1);
        for (uint32_t k = 0; k < step; k++) {
            if (v[k] == 16 && book == 11) {
                uint32_t ones = bits_run(b, true, 9);
                if (ones > 8) return false;
                b->at += ones + 1;
                v[k] = (int)(1u << (ones + 4) | bits_take(b, ones + 4));
            }
            float x = power43[v[k] < 0 ? -v[k] : v[k]];
            to[i + k] = minus[k] ? -x : x;
        }
    }
    return !bits_over(b);
}

static void noise(Aac *a, float *to, uint32_t n, float level) {
    float sum = 0;
    for (uint32_t i = 0; i < n; i++) {
        a->seed = a->seed * 1664525 + 1013904223;
        to[i] = (float)(int32_t)a->seed * 0x1p-31f;
        sum += to[i] * to[i];
    }
    float scale = sum > 0 ? level / sqrtf(sum) : 0;
    for (uint32_t i = 0; i < n; i++) to[i] *= scale;
}

static const uint16_t *band_lines(const Aac *a, const Frame *f) { return f->sequence == EIGHT_SHORT ? LAYOUT[a->layout].short_lines : LAYOUT[a->layout].lines; }

static bool channel_stream(Aac *a, Bits *b, Channel *c, bool common, const char **why) {
    int gain = (int)bits_take(b, 8);
    struct { uint32_t at, by; } pulse[4];
    uint32_t pulses = 0;
    if (!common && !frame_info(b, a, &c->f)) return false;
    if (!sections(b, c) || !factors(b, c, gain)) return false;
    const uint16_t *line = band_lines(a, &c->f);
    if (bits_take(b, 1)) {
        pulses = bits_take(b, 2) + 1;
        uint32_t band = bits_take(b, 6), at;
        if (c->f.sequence == EIGHT_SHORT || band >= LAYOUT[a->layout].bands) return false;
        at = line[band];
        for (uint32_t i = 0; i < pulses; i++) {
            pulse[i].at = at += bits_take(b, 5), pulse[i].by = bits_take(b, 4);
            if (at >= LONG) return false;
        }
    }
    memset(c->tns, 0, sizeof c->tns);
    if (bits_take(b, 1)) {
        bool shorter = c->f.sequence == EIGHT_SHORT;
        for (uint32_t w = 0; w < c->f.windows; w++) {
            uint32_t count = bits_take(b, shorter ? 1 : 2), fine = count ? bits_take(b, 1) : 0;
            c->tns[w].count = (uint8_t)count;
            for (uint32_t i = 0; i < count; i++) {
                uint32_t length = bits_take(b, shorter ? 4 : 6), order = bits_take(b, shorter ? 3 : 5);
                if (order > (shorter ? 7 : 12)) return false;
                c->tns[w].filter[i].length = (uint8_t)length, c->tns[w].filter[i].order = (uint8_t)order;
                if (!order) continue;
                c->tns[w].filter[i].down = (uint8_t)bits_take(b, 1);
                uint32_t width = fine + 3 - bits_take(b, 1);
                for (uint32_t k = 0; k < order; k++) {
                    int v = bits_signed(b, width);
                    c->tns[w].filter[i].c[k] = sinf((float)v * (float)M_PI / ((float)(1u << (fine + 3)) + (v < 0 ? 1 : -1)));
                }
            }
        }
    }
    if (bits_take(b, 1)) return *why = "AAC with gain control", false;
    memset(c->lines, 0, sizeof c->lines);
    for (uint32_t g = 0, w = 0; g < c->f.groups; w += c->f.length[g++])
        for (uint32_t s = 0; s < c->f.bands; s++)
            for (uint32_t i = 0; i < c->f.length[g]; i++) {
                float *to = c->lines + (w + i) * SHORT + line[s];
                uint32_t book = c->book[g][s], n = line[s + 1] - (uint32_t)line[s];
                if (book && book < NOISE && !lines(b, book, to, n)) return false;
            }
    for (uint32_t i = 0, s = 0; i < pulses; i++) {          /* added to the quantised value */
        while (s + 1 < c->f.bands && line[s + 1] <= pulse[i].at) s++;
        if (!c->f.bands || pulse[i].at >= line[c->f.bands] || c->book[0][s] >= NOISE) continue;
        float *x = &c->lines[pulse[i].at], size = roundf(powf(fabsf(*x), 0.75f)) + (float)pulse[i].by;
        *x = *x < 0 || (*x == 0) ? -power43[(uint32_t)size & 8191] : power43[(uint32_t)size & 8191];
    }
    for (uint32_t g = 0, w = 0; g < c->f.groups; w += c->f.length[g++])
        for (uint32_t s = 0; s < c->f.bands; s++) {
            uint32_t book = c->book[g][s], n = line[s + 1] - (uint32_t)line[s];
            if (!book || book > NOISE) continue;
            float level = exp2f(0.25f * (float)(c->factor[g][s] - (book == NOISE ? 0 : 100)));
            for (uint32_t i = 0; i < c->f.length[g]; i++) {
                float *x = c->lines + (w + i) * SHORT + line[s];
                if (book == NOISE) noise(a, x, n, level);
                else
                    for (uint32_t k = 0; k < n; k++) x[k] *= level;
            }
        }
    return !bits_over(b);
}

/* Sum and difference, and channels that are a scaled copy of the left one. */
static void stereo(const Aac *a, Channel *l, Channel *r, bool common, bool all, uint8_t used[8][51]) {
    const uint16_t *line = band_lines(a, &r->f);
    for (uint32_t g = 0, w = 0; g < r->f.groups; w += r->f.length[g++])
        for (uint32_t s = 0; s < r->f.bands; s++) {
            uint32_t of = r->book[g][s], n = line[s + 1] - (uint32_t)line[s];
            bool ms = common && (all || used[g][s]), copy = of >= INTENSITY2, same = of == NOISE && l->book[g][s] == NOISE;
            if (!copy && !(ms && (same || (of != NOISE && l->book[g][s] != NOISE)))) continue;
            float level = copy ? exp2f(-0.25f * (float)r->factor[g][s]) * ((of == INTENSITY) == (ms && !all) ? -1 : 1) : same ? exp2f(0.25f * (float)(r->factor[g][s] - l->factor[g][s])) : 0;
            for (uint32_t i = 0; i < r->f.length[g]; i++) {
                float *x = l->lines + (w + i) * SHORT + line[s], *y = r->lines + (w + i) * SHORT + line[s];
                for (uint32_t k = 0; k < n; k++) {
                    float u = x[k], v = y[k];
                    if (copy || same) y[k] = u * level;
                    else x[k] = u + v, y[k] = u - v;
                }
            }
        }
}

static void shape_noise(const Aac *a, Channel *c) {         /* TNS: an all-pole filter along the lines */
    bool shorter = c->f.sequence == EIGHT_SHORT;
    const uint16_t *line = band_lines(a, &c->f);
    uint32_t most = shorter ? LAYOUT[a->layout].short_tns : LAYOUT[a->layout].tns;
    if (most > c->f.bands) most = c->f.bands;
    for (uint32_t w = 0; w < c->f.windows; w++) {
        uint32_t bottom = shorter ? LAYOUT[a->layout].short_bands : LAYOUT[a->layout].bands;
        for (uint32_t i = 0; i < c->tns[w].count; i++) {
            uint32_t top = bottom, order = c->tns[w].filter[i].order, length = c->tns[w].filter[i].length;
            bottom = top > length ? top - length : 0;
            uint32_t from = line[bottom < most ? bottom : most], to = line[top < most ? top : most];
            if (!order || to <= from) continue;
            float p[21] = {1}, q[21];
            for (uint32_t m = 1; m <= order; m++) {
                float k = c->tns[w].filter[i].c[m - 1];
                for (uint32_t j = 1; j < m; j++) q[j] = p[j] + k * p[m - j];
                memcpy(p + 1, q + 1, (m - 1) * sizeof *p);
                p[m] = k;
            }
            float *x = c->lines + w * SHORT + (c->tns[w].filter[i].down ? to - 1 : from);
            int step = c->tns[w].filter[i].down ? -1 : 1;
            for (uint32_t j = 0; j < to - from; j++, x += step)
                for (uint32_t k = 1; k <= order && k <= j; k++) *x -= p[k] * x[-step * (int)k];
        }
    }
}

/* Lines to samples, joined with the end of the frame before. */
static void synthesis(Aac *a, Channel *c, uint32_t at, float *out) {
    enum { FLAT = (LONG - SHORT) / 2 };
    float x[2 * LONG] = {0}, part[2 * SHORT], *over = a->overlap[at];
    const float *before = windows[a->shape[at]], *before_short = short_windows[a->shape[at]], *now = windows[c->f.shape], *now_short = short_windows[c->f.shape];
    uint32_t kind = c->f.sequence;
    a->shape[at] = (uint8_t)c->f.shape;
    if (kind == EIGHT_SHORT) {
        for (uint32_t w = 0; w < 8; w++) {
            inverse(&short_transform, c->lines + w * SHORT, part);
            float *to = x + FLAT + w * SHORT;
            for (uint32_t i = 0; i < SHORT; i++) to[i] += part[i] * (w ? now_short : before_short)[i], to[SHORT + i] += part[SHORT + i] * now_short[SHORT - 1 - i];
        }
    } else {
        inverse(&long_transform, c->lines, x);
        if (kind == LONG_STOP) {
            memset(x, 0, FLAT * sizeof *x);
            for (uint32_t i = 0; i < SHORT; i++) x[FLAT + i] *= before_short[i];
        } else for (uint32_t i = 0; i < LONG; i++) x[i] *= before[i];
        if (kind == LONG_START) {
            for (uint32_t i = 0; i < SHORT; i++) x[LONG + FLAT + i] *= now_short[SHORT - 1 - i];
            memset(x + LONG + FLAT + SHORT, 0, FLAT * sizeof *x);
        } else for (uint32_t i = 0; i < LONG; i++) x[LONG + i] *= now[LONG - 1 - i];
    }
    for (uint32_t i = 0; i < LONG; i++) out[i] = (over[i] + x[i]) * (1 / 32768.0f);
    memcpy(over, x + LONG, sizeof a->overlap[at]);
}

static uint32_t program(Bits *b) {                          /* a program config: only how many channels there are */
    bits_take(b, 6);
    uint32_t front = bits_take(b, 4), side = bits_take(b, 4), back = bits_take(b, 4), low = bits_take(b, 2), data = bits_take(b, 3), coupled = bits_take(b, 4), channels = low;
    if (bits_take(b, 1)) bits_take(b, 4);
    if (bits_take(b, 1)) bits_take(b, 4);
    if (bits_take(b, 1)) bits_take(b, 3);
    for (uint32_t i = 0; i < front + side + back; i++) channels += 1 + bits_take(b, 1), bits_take(b, 4);
    b->at += 4 * (low + data) + 5 * coupled;
    return channels;
}

int aac_decode(Aac *a, const uint8_t *data, size_t size, float *out, const char **why) {
    Bits b = {data, size, 0};
    float x[AAC_CHANNELS][LONG];
    uint32_t count = 0;
    *why = NULL;
    for (uint32_t id; (id = bits_take(&b, 3)) != 7;) {
        if (bits_over(&b)) return -1;
        if (id == 0 || id == 1 || id == 3) {
            uint32_t pair = id == 1, mask = 0;
            uint8_t used[8][51] = {{0}};
            bool common = false;
            bits_take(&b, 4);
            if (count + pair >= AAC_CHANNELS) return -1;
            if (pair && (common = bits_take(&b, 1))) {
                if (!frame_info(&b, a, &a->c[0].f)) return -1;
                a->c[1].f = a->c[0].f;
                mask = bits_take(&b, 2);
                if (mask == 3) return -1;
                for (uint32_t g = 0; mask == 1 && g < a->c[0].f.groups; g++)
                    for (uint32_t s = 0; s < a->c[0].f.bands; s++) used[g][s] = (uint8_t)bits_take(&b, 1);
            }
            for (uint32_t c = 0; c <= pair; c++)
                if (!channel_stream(a, &b, &a->c[c], common, why)) return -1;
            if (common) stereo(a, &a->c[0], &a->c[1], common, mask == 2, used);
            for (uint32_t c = 0; c <= pair; c++) shape_noise(a, &a->c[c]), synthesis(a, &a->c[c], count, x[count]), count++;
        } else if (id == 2) return *why = "AAC with coupled channels", -1;
        else if (id == 4) {
            bits_take(&b, 4);
            bool align = bits_take(&b, 1);
            uint32_t bytes = bits_take(&b, 8);
            if (bytes == 255) bytes += bits_take(&b, 8);
            if (align) bits_align(&b);
            b.at += bytes * 8;
        } else if (id == 5) {
            bits_take(&b, 4);
            program(&b);
            bits_align(&b);
            uint32_t comment = bits_take(&b, 8);
            b.at += comment * 8;
        } else {                                            /* padding, or the upper half of HE-AAC */
            uint32_t bytes = bits_take(&b, 4);
            if (bytes == 15) bytes += bits_take(&b, 8) - 1;
            b.at += bytes * 8;
        }
    }
    if (bits_over(&b) || !count) return -1;
    if (!a->channels) a->channels = count;
    if (count > a->channels) return -1;
    for (uint32_t c = 0; c < a->channels; c++)
        for (uint32_t i = 0; i < LONG; i++) out[i * a->channels + c] = c < count ? x[c][i] : 0;
    return LONG;
}

/* ---- Opening ---- */

static uint32_t read_rate(Bits *b) {
    uint32_t i = bits_take(b, 4);
    return i == 15 ? bits_take(b, 24) : i < 13 ? RATES[i] : 0;
}
static uint32_t read_type(Bits *b) {
    uint32_t type = bits_take(b, 5);
    return type == 31 ? 32 + bits_take(b, 6) : type;
}
Aac *aac_open(const uint8_t *config, size_t size, const char **why) {
    Bits b = {config, size, 0};
    uint32_t type = read_type(&b), rate = read_rate(&b), layout = bits_take(&b, 4), channels;
    if (type == 5 || type == 29) {                          /* HE-AAC: this is the rate of the LC part */
        read_rate(&b);
        type = read_type(&b);
    }
    *why = NULL;
    if (type != 2) return *why = "AAC of another kind than LC and HE", NULL;
    if (bits_take(&b, 1)) return *why = "AAC with frames of 960 samples", NULL;
    if (bits_take(&b, 1)) bits_take(&b, 14);
    bits_take(&b, 1);
    static const uint8_t counts[16] = {0, 1, 2, 3, 4, 5, 6, 8, 0, 0, 0, 7, 8, 0, 8, 0};
    channels = counts[layout];
    if (!layout) bits_take(&b, 4), channels = size > 3 ? program(&b) : 0;     /* ADTS says it in the first packet */
    if ((layout && !channels) || channels > AAC_CHANNELS || !rate || (bits_over(&b) && size > 3)) return *why = "AAC with a damaged header", NULL;
    pthread_once(&once, init);
    Aac *a = uv_alloc(sizeof *a);
    a->rate = rate, a->channels = channels, a->seed = 1;
    while (a->layout < 11 && rate < (RATES[a->layout] + RATES[a->layout + 1]) / 2) a->layout++;
    return a;
}
void aac_format(const Aac *a, uint32_t *rate, uint32_t *channels) { *rate = a->rate, *channels = a->channels; }
void aac_close(Aac *a) { free(a); }
