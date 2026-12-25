/* Log-mel features for Parakeet: pre-emphasis 0.97, 512-point transform, hop 160, 400-sample Hann window, 128 Slaney mels,
 * log(x + 2^-24), normalised per feature over the utterance.
 *
 * The result has the bits the model was measured with, so the order of every float operation matters: the transform follows
 * realfft 3.5.0 (512 real = 256 complex + a last pass) and the NEON radix-4 path of rustfft 6.4.1 with 16-point base
 * transforms (both MIT or Apache-2.0). Sums stay in order and the compiler may not fuse a multiply with an add. */
#pragma STDC FP_CONTRACT OFF
#include "uv_internal.h"
#include <arm_neon.h>
#include <math.h>

#define N 512
#define HALF 256
#define HOP 160
#define WIN 400
#define BINS (HALF + 1)

typedef float32x4_t V;   /* two complex numbers */
typedef struct { V a, b, c, d; } V4;

struct uv_mel {
    float window[WIN];
    float filter[UV_MELS][BINS];
    int from[UV_MELS], to[UV_MELS];   /* the bins where a filter is not zero */
    V tw1, tw3, tw9;
    V layer1[24], layer2[96];
    float last_re[HALF / 2], last_im[HALF / 2];
};

static void twiddle(size_t i, size_t n, float *re, float *im) {
    double angle = -2.0 * M_PI / (double)n * (double)i;
    *re = (float)cos(angle);
    *im = (float)sin(angle);
}

static V twiddles(size_t i, size_t j, size_t n) {
    float t[4];
    twiddle(i, n, t, t + 1);
    twiddle(j, n, t + 2, t + 3);
    return vld1q_f32(t);
}

static inline V mul(V left, V right) {
    V t1 = vtrn1q_f32(right, right), t2 = vtrn2q_f32(right, vnegq_f32(right));
    return vfmaq_f32(vrev64q_f32(vmulq_f32(t2, left)), t1, left);
}
static inline V rot90(V v) {
    const uint32x4_t sign = {0, 0x80000000u, 0, 0x80000000u};
    return vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(vrev64q_f32(v)), sign));
}
static inline V rot45(V v) { return vmulq_f32(vaddq_f32(rot90(v), v), vmovq_n_f32(sqrtf(0.5f))); }
static inline V rot135(V v) { return vmulq_f32(vsubq_f32(rot90(v), v), vmovq_n_f32(sqrtf(0.5f))); }
static inline V4 fft4(V a, V b, V c, V d) {
    V m0 = vaddq_f32(a, c), m2 = vsubq_f32(a, c), m1 = vaddq_f32(b, d), m3 = rot90(vsubq_f32(b, d));
    return (V4){vaddq_f32(m0, m1), vaddq_f32(m2, m3), vsubq_f32(m0, m1), vsubq_f32(m2, m3)};
}
static inline V lo(V a, V b) { return vreinterpretq_f32_f64(vtrn1q_f64(vreinterpretq_f64_f32(a), vreinterpretq_f64_f32(b))); }
static inline V hi(V a, V b) { return vreinterpretq_f32_f64(vtrn2q_f64(vreinterpretq_f64_f32(a), vreinterpretq_f64_f32(b))); }
#define AT(i) vld1q_f32(x + 2 * (i))
#define PUT(i, v) vst1q_f32(x + 2 * (i), v)

/* Two 16-point transforms next to each other, in place. */
static inline void fft16x2(const uv_mel *m, float *x) {
#define COLUMNS(i, p, q) \
    V p##0 = AT(i), p##1 = AT(i + 4), p##2 = AT(i + 8), p##3 = AT(i + 12); \
    V q##0 = AT(i + 16), q##1 = AT(i + 20), q##2 = AT(i + 24), q##3 = AT(i + 28);
    COLUMNS(0, a, b) COLUMNS(2, c, d)
    V4 t0 = fft4(lo(a0, b0), lo(a1, b1), lo(a2, b2), lo(a3, b3));
    V4 t1 = fft4(hi(a0, b0), hi(a1, b1), hi(a2, b2), hi(a3, b3));
    V4 t2 = fft4(lo(c0, d0), lo(c1, d1), lo(c2, d2), lo(c3, d3));
    V4 t3 = fft4(hi(c0, d0), hi(c1, d1), hi(c2, d2), hi(c3, d3));
    t1.b = mul(t1.b, m->tw1), t1.c = rot45(t1.c), t1.d = mul(t1.d, m->tw3);
    t2.b = rot45(t2.b), t2.c = rot90(t2.c), t2.d = rot135(t2.d);
    t3.b = mul(t3.b, m->tw3), t3.c = rot135(t3.c), t3.d = mul(t3.d, m->tw9);
    V4 r0 = fft4(t0.a, t1.a, t2.a, t3.a), r1 = fft4(t0.b, t1.b, t2.b, t3.b);
    V4 r2 = fft4(t0.c, t1.c, t2.c, t3.c), r3 = fft4(t0.d, t1.d, t2.d, t3.d);
#define ROWS(i, p, q) \
    PUT(i, lo(p.a, q.a)), PUT(i + 16, hi(p.a, q.a)), PUT(i + 4, lo(p.b, q.b)), PUT(i + 20, hi(p.b, q.b)); \
    PUT(i + 8, lo(p.c, q.c)), PUT(i + 24, hi(p.c, q.c)), PUT(i + 12, lo(p.d, q.d)), PUT(i + 28, hi(p.d, q.d));
    ROWS(0, r0, r1) ROWS(2, r2, r3)
}

static inline void combine(float *x, const V *tw, size_t columns) {
    for (size_t i = 0; i < columns; i += 2, tw += 3) {
        V4 r = fft4(AT(i), mul(AT(i + columns), tw[0]), mul(AT(i + 2 * columns), tw[1]), mul(AT(i + 3 * columns), tw[2]));
        PUT(i, r.a), PUT(i + columns, r.b), PUT(i + 2 * columns, r.c), PUT(i + 3 * columns, r.d);
    }
}

/* power[0..256] of the spectrum of 512 real samples. */
static void power_spectrum(const uv_mel *m, const float *in, float *power) {
    float x[2 * BINS];
    for (size_t column = 0; column < 16; column++) {
        float *to = x + 2 * 16 * ((column & 3) << 2 | column >> 2);
        for (size_t row = 0; row < 16; row++) memcpy(to + 2 * row, in + 2 * (column + 16 * row), 8);
    }
    for (size_t i = 0; i < HALF; i += 32) fft16x2(m, x + 2 * i);
    for (size_t i = 0; i < HALF; i += 64) combine(x + 2 * i, m->layer1, 16);
    combine(x, m->layer2, 64);
    float re = x[0], im = x[1];
    power[0] = (re + im) * (re + im);
    power[HALF] = (re - im) * (re - im);
    for (size_t i = 1; i < HALF / 2; i++) {
        float *a = x + 2 * i, *b = x + 2 * (HALF - i), wr = m->last_re[i], wi = m->last_im[i];
        float sum_re = a[0] + b[0], sum_im = a[1] + b[1], diff_re = a[0] - b[0], diff_im = a[1] - b[1];
        float half_re = 0.5f * sum_re, half_im = 0.5f * diff_im;
        float real = sum_im * wr + diff_re * wi, imag = sum_im * wi - diff_re * wr;
        float ar = half_re + real, ai = half_im + imag, br = half_re - real, bi = imag - half_im;
        power[i] = ar * ar + ai * ai;
        power[HALF - i] = br * br + bi * bi;
    }
    re = x[HALF], im = x[HALF + 1];
    power[HALF / 2] = re * re + im * im;
}

static const double F_SP = 200.0 / 3.0, MIN_LOG_HZ = 1000.0;
static double hz_to_mel(double f) {
    double min_log_mel = MIN_LOG_HZ / F_SP, step = log(6.4) / 27.0;
    return f >= MIN_LOG_HZ ? min_log_mel + log(f / MIN_LOG_HZ) / step : f / F_SP;
}
static double mel_to_hz(double m) {
    double min_log_mel = MIN_LOG_HZ / F_SP, step = log(6.4) / 27.0;
    return m >= min_log_mel ? MIN_LOG_HZ * exp(step * (m - min_log_mel)) : F_SP * m;
}

uv_mel *uv_mel_new(void) {
    uv_mel *m = uv_alloc(sizeof *m);
    for (int n = 0; n < WIN; n++) m->window[n] = (float)(0.5 - 0.5 * cos(2.0 * M_PI * (double)n / (double)(WIN - 1)));
    double low = hz_to_mel(0.0), high = hz_to_mel(8000.0), edge[UV_MELS + 2];
    for (int i = 0; i < UV_MELS + 2; i++) edge[i] = mel_to_hz(low + (high - low) * (double)i / (double)(UV_MELS + 1));
    for (int i = 0; i < UV_MELS; i++) {
        double norm = 2.0 / (edge[i + 2] - edge[i]);
        m->from[i] = m->to[i] = 0;
        for (int j = 0; j < BINS; j++) {
            double f = (double)j * 8000.0 / (double)(BINS - 1);
            double lower = (f - edge[i]) / (edge[i + 1] - edge[i]), upper = (edge[i + 2] - f) / (edge[i + 2] - edge[i + 1]);
            m->filter[i][j] = (float)(fmax(fmin(lower, upper), 0.0) * norm);
            if (m->filter[i][j] != 0) {
                if (!m->to[i]) m->from[i] = j;
                m->to[i] = j + 1;
            }
        }
    }
    m->tw1 = twiddles(1, 1, 16), m->tw3 = twiddles(3, 3, 16), m->tw9 = twiddles(9, 9, 16);
    for (size_t i = 0; i < 8; i++)
        for (size_t k = 1; k < 4; k++) m->layer1[3 * i + k - 1] = twiddles(k * 2 * i, k * (2 * i + 1), 64);
    for (size_t i = 0; i < 32; i++)
        for (size_t k = 1; k < 4; k++) m->layer2[3 * i + k - 1] = twiddles(k * 2 * i, k * (2 * i + 1), 256);
    for (size_t i = 0; i < HALF / 2; i++) {
        twiddle(i, N, &m->last_re[i], &m->last_im[i]);
        m->last_re[i] *= 0.5f, m->last_im[i] *= 0.5f;
    }
    return m;
}

void uv_mel_free(uv_mel *m) { free(m); }

float *uv_mel_run(const uv_mel *m, const float *wave, size_t n, size_t *out_frames) {
    size_t frames = 1 + n / HOP;
    float *feats = uv_alloc(frames * UV_MELS * sizeof(float));
    float *x = uv_alloc((n + 1) * sizeof(float));
    if (n) x[0] = wave[0];
    for (size_t i = 1; i < n; i++) x[i] = wave[i] - 0.97f * wave[i - 1];
    for (size_t t = 0; t < frames; t++) {
        float in[N] = {0}, power[BINS];
        int64_t start = (int64_t)(t * HOP) + (N - WIN) / 2 - N / 2;   /* sample of the first window tap */
        int64_t from = start < 0 ? -start : 0, to = (int64_t)n - start < WIN ? (int64_t)n - start : WIN;
        for (int64_t j = from; j < to; j++) in[(N - WIN) / 2 + j] = x[start + j] * m->window[j];
        power_spectrum(m, in, power);
        for (int k = 0; k < UV_MELS; k++) {
            float sum = 0;
            for (int j = m->from[k]; j < m->to[k]; j++) sum += m->filter[k][j] * power[j];
            feats[t * UV_MELS + k] = logf(sum + 0x1p-24f);
        }
    }
    free(x);
    if (frames > 1) {
        double mean[UV_MELS] = {0}, var[UV_MELS] = {0};
        float shift[UV_MELS], scale[UV_MELS];
        for (size_t t = 0; t < frames; t++)
            for (int k = 0; k < UV_MELS; k++) mean[k] += (double)feats[t * UV_MELS + k];
        for (int k = 0; k < UV_MELS; k++) mean[k] /= (double)frames;
        for (size_t t = 0; t < frames; t++)
            for (int k = 0; k < UV_MELS; k++) {
                double d = (double)feats[t * UV_MELS + k] - mean[k];
                var[k] += d * d;
            }
        for (int k = 0; k < UV_MELS; k++) {
            shift[k] = (float)mean[k];
            scale[k] = (float)sqrt(var[k] / (double)(frames - 1)) + 1e-5f;
        }
        for (size_t t = 0; t < frames; t++)
            for (int k = 0; k < UV_MELS; k++) feats[t * UV_MELS + k] = (feats[t * UV_MELS + k] - shift[k]) / scale[k];
    }
    *out_frames = frames;
    return feats;
}
