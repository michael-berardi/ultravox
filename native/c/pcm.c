/* Samples: errors, the streaming resampler, the level meter, and WAV files in and out. */
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif
#include "uv_internal.h"
#include <math.h>
#include <stdarg.h>

void uv_free(void *p) { free(p); }

bool uv_fail(uv_error *err, int code, const char *format, ...) {
    if (!err) return false;
    static const char *const kinds[] = {
        [UV_ERR_DEVICE] = "audio device error: ", [UV_ERR_STARTUP] = "audio startup error: ", [UV_ERR_STREAM] = "audio stream error: ",
        [UV_ERR_FORMAT] = "audio format error: ", [UV_ERR_IO] = "IO error: ", [UV_ERR_UNSUPPORTED] = "Phonon-2 is not supported here: ",
        [UV_ERR_MODEL] = "Phonon-2 model problem: ", [UV_ERR_NATIVE] = "Phonon-2 native engine: ", [UV_ERR_AUDIO] = "Phonon-2 audio: ",
        [UV_ERR_DOWNLOAD] = "", [UV_ERR_CANCELLED] = "", [UV_ERR_WHISPER] = "",
    };
    const char *kind = kinds[code] ? kinds[code] : "";
    char text[sizeof err->text];   /* the arguments may point into err */
    size_t n = strlcpy(text, kind, sizeof text);
    va_list args;
    va_start(args, format);
    vsnprintf(text + n, sizeof text - n, format, args);
    va_end(args);
    memcpy(err->text, text, sizeof text);
    err->code = code;
    return false;
}

bool uv_fail_errno(uv_error *err, int number) { return uv_fail(err, UV_ERR_IO, "%s (os error %d)", strerror(number), number); }

void *uv_alloc(size_t bytes) {
    void *p = calloc(1, bytes ? bytes : 1);
    if (!p) abort();
    return p;
}

void *uv_grow(void *p, size_t bytes) {
    p = realloc(p, bytes ? bytes : 1);
    if (!p) abort();
    return p;
}

/* ---- Resampler ---- */

#define BLOCK 4096

bool uv_resampler_init(uv_resampler *r, uint32_t from, uint32_t to, uv_error *err) {
    if (!from || !to) return uv_fail(err, UV_ERR_FORMAT, "sample rates must be greater than zero");
    *r = (uv_resampler){.from = from, .to = to};
    return true;
}

void uv_resampler_free(uv_resampler *r) {
    free(r->held);
    r->held = NULL;
    r->count = r->cap = 0;
}

static bool flush(uv_resampler *r, bool last, uv_emit emit, void *ctx, uv_error *err) {
    if (!r->from) return true;                  /* no audio came at all, so there never was a rate */
    uint64_t wanted = (uint64_t)((unsigned __int128)r->in * r->to / r->from);
    float block[BLOCK];
    double from = (double)r->from, to = (double)r->to;
    while (r->out < wanted) {
        size_t n = 0;
        float check = 0;
        while (n < BLOCK && r->out < wanted) {
            double position = (double)r->out * from / to;
            uint64_t index = (uint64_t)position;   /* positive, so this is floor */
            size_t at = (size_t)(index - r->base);
            if (at >= r->count || (at + 1 >= r->count && !last)) {
                wanted = r->out;
                break;
            }
            float first = r->held[at], second = at + 1 < r->count ? r->held[at + 1] : first;
            float sample = first + (second - first) * (float)(position - (double)index);
            check += sample * 0.0f;   /* NaN once any sample is not finite */
            block[n++] = sample;
            r->out++;
        }
        if (check != 0) return uv_fail(err, UV_ERR_FORMAT, "resampler output contains non-finite samples");
        if (n && !emit(ctx, block, n, err)) return false;
    }
    uint64_t next = (uint64_t)((double)r->out * from / to);
    size_t drop = next > r->base ? (size_t)(next - r->base) : 0;
    if (r->count && drop >= r->count) drop = r->count - 1;
    if (drop) {
        memmove(r->held, r->held + drop, (r->count - drop) * sizeof(float));
        r->count -= drop;
        r->base += drop;
    }
    return true;
}

bool uv_resampler_push(uv_resampler *r, const float *in, size_t samples, uint32_t channels, uv_emit emit, void *ctx, uv_error *err) {
    if (!channels) return uv_fail(err, UV_ERR_FORMAT, "audio input reported zero channels");
    if (samples % channels) return uv_fail(err, UV_ERR_FORMAT, "incomplete audio frame");
    float check = 0;
    for (size_t i = 0; i < samples; i++) check += in[i] * 0.0f;
    if (check != 0) return uv_fail(err, UV_ERR_FORMAT, "audio contains non-finite samples");
    for (size_t frames = samples / channels; frames;) {
        size_t n = frames < BLOCK ? frames : BLOCK;
        if (r->count + n > r->cap) r->held = uv_grow(r->held, (r->cap = r->count + n + BLOCK) * sizeof(float));
        float *mono = r->held + r->count;
        check = 0;
        if (channels == 1) memcpy(mono, in, n * sizeof(float));
        else
            for (size_t i = 0; i < n; i++) {
                float sum = -0.0f;
                for (uint32_t c = 0; c < channels; c++) sum += in[i * channels + c];
                mono[i] = sum / (float)channels;
                check += mono[i] * 0.0f;
            }
        if (check != 0) return uv_fail(err, UV_ERR_FORMAT, "resampler mix contains non-finite samples");
        r->count += n;
        r->in += n;
        in += n * channels;
        frames -= n;
        if (!flush(r, false, emit, ctx, err)) return false;
    }
    return true;
}

bool uv_resampler_finish(uv_resampler *r, uv_emit emit, void *ctx, uv_error *err) { return flush(r, true, emit, ctx, err); }

/* -60 dB (room noise) is 0 and -3 dB is 1, so normal speech sits in the middle. */
float uv_level(const float *in, size_t samples, uint32_t channels) {
    size_t frames = channels ? samples / channels : 0;
    if (!frames) return 0;
    double sum = 0;
    for (size_t i = 0; i < frames; i++) {
        double mix = 0;
        for (uint32_t c = 0; c < channels; c++) mix += (double)in[i * channels + c];
        mix /= (double)channels;
        sum += mix * mix;
    }
    float rms = (float)sqrt(sum / (double)frames);
    if (rms <= 1e-3f) return 0;
    float level = (20.0f * log10f(rms) - -60.0f) / (-3.0f - -60.0f);
    return level < 0 ? 0 : level > 1 ? 1 : level;
}

/* ---- WAV files ---- */

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v), put16(p + 2, v >> 16); }
static uint32_t get16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }

static bool write_all(int fd, const uint8_t *p, size_t n, uv_error *err) {
    while (n) {
        ssize_t done = write(fd, p, n);
        if (done < 0 && errno == EINTR) continue;
        if (done < 0) return uv_fail(err, UV_ERR_FORMAT, "wav write: %s (os error %d)", strerror(errno), errno);
        p += done, n -= (size_t)done;
    }
    return true;
}

static const uint8_t float_guid[16] = {3, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71};
static const uint8_t pcm_guid[16] = {1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71};

bool uv_wav_begin(uv_wav *w, int fd, uint32_t rate, bool is_float, uv_error *err) {
    uint8_t h[68] = "RIFF\0\0\0\0WAVEfmt ";
    uint32_t width = is_float ? 4 : 2, end = is_float ? 60 : 36;
    w->fd = fd, w->is_float = is_float, w->rate = rate, w->bytes = 0, w->used = 0;
    put32(h + 16, is_float ? 40 : 16);
    put16(h + 20, is_float ? 0xfffe : 1);
    put16(h + 22, 1);
    put32(h + 24, rate);
    put32(h + 28, rate * width);
    put16(h + 32, width);
    put16(h + 34, width * 8);
    if (is_float) {
        put16(h + 36, 22);
        put16(h + 38, 32);
        put32(h + 40, 1);
        memcpy(h + 44, float_guid, 16);
    }
    memcpy(h + end, "data", 4);
    return write_all(fd, h, end + 8, err);
}

bool uv_wav_write(uv_wav *w, const void *samples, size_t bytes, uv_error *err) {
    if (w->bytes + bytes > UINT32_MAX - 68) return uv_fail(err, UV_ERR_FORMAT, "wav write: the recording exceeds 4 GB");
    w->bytes += bytes;
    for (const uint8_t *p = samples; bytes;) {
        size_t n = sizeof w->buffer - w->used < bytes ? sizeof w->buffer - w->used : bytes;
        memcpy(w->buffer + w->used, p, n);
        w->used += n, p += n, bytes -= n;
        if (w->used == sizeof w->buffer) {
            if (!write_all(w->fd, w->buffer, w->used, err)) return false;
            w->used = 0;
        }
    }
    return true;
}

bool uv_wav_end(uv_wav *w, uv_error *err) {
    uint32_t header = w->is_float ? 68 : 44;
    uint8_t size[4];
    if (!write_all(w->fd, w->buffer, w->used, err)) return false;
    w->used = 0;
    put32(size, (uint32_t)w->bytes + header - 8);
    if (uv_pwrite(w->fd, size, 4, 4) == 4) {
        put32(size, (uint32_t)w->bytes);
        if (uv_pwrite(w->fd, size, 4, header - 4) == 4) return true;
    }
    return uv_fail(err, UV_ERR_FORMAT, "wav finalize: %s (os error %d)", strerror(errno), errno);
}

#define BAD(...) return uv_fail(err, UV_ERR_FORMAT, "invalid WAV: " __VA_ARGS__), -1

/* What a WAV file must be to be read as it is. */
static int read_format(int fd, int64_t at, uint32_t size, uv_wav_info *w, uv_error *err) {
    uint8_t f[40] = {0};
    if (uv_pread(fd, f, size < 40 ? size : 40, at) < 16) BAD("incomplete format chunk");
    uint32_t tag = get16(f), align = get16(f + 12), bits = get16(f + 14);
    w->channels = get16(f + 2), w->rate = get32(f + 4), w->is_float = false;
    if (!align) BAD("zero sample-frame alignment");
    if (!w->channels) BAD("Ill-formed WAVE file: file contains zero channels");
    w->bytes = align / w->channels;
    if (bits > w->bytes * 8) BAD("Ill-formed WAVE file: sample bits exceeds size of sample");
    if ((uint64_t)align * w->rate != get32(f + 8)) BAD("Ill-formed WAVE file: inconsistent fmt chunk");
    if (bits % 8) BAD("Ill-formed WAVE file: bits per sample is not a multiple of 8");
    if (!bits) BAD("Ill-formed WAVE file: bits per sample is 0");
    if (tag == 1) {
        if (size != 16 && size != 18 && size != 40) BAD("Ill-formed WAVE file: unexpected fmt chunk size");
    } else if (tag == 3) {
        if (bits != 32) BAD("Ill-formed WAVE file: bits per sample is not 32");
        w->is_float = true;
    } else if (tag == 0xfffe) {
        if (size < 40) BAD("Ill-formed WAVE file: unexpected fmt chunk size");
        if (get16(f + 18)) bits = get16(f + 18);
        w->is_float = !memcmp(f + 24, float_guid, 16);
        if (!w->is_float && memcmp(f + 24, pcm_guid, 16)) BAD("The wave format of the file is not supported.");
    } else BAD("The wave format of the file is not supported.");
    if (!w->rate) BAD("sample rate and channel count must be nonzero");
    w->bits = bits;
    bool known = w->is_float ? bits == 32 && w->bytes == 4
                             : (bits == 8 && w->bytes == 1) || (bits == 16 && w->bytes == 2) || (bits == 24 && (w->bytes == 3 || w->bytes == 4)) || (bits == 32 && w->bytes == 4);
    if (!known || align != w->bytes * w->channels) BAD("unsupported sample format: %u bits in %u bytes", bits, w->bytes);
    return 1;
}

int uv_wav_check(int fd, uv_wav_info *w, uv_error *err) {
    uint8_t h[12];
    uv_stat st;
    *w = (uv_wav_info){0};
    ssize_t got = uv_pread(fd, h, 12, 0);
    if (got < 0 || uv_stat_fd(fd, &st)) return uv_fail_errno(err, errno), -1;
    if (got < 4 || memcmp(h, "RIFF", 4)) return 0;
    if (got < 12 || memcmp(h + 8, "WAVE", 4)) BAD("missing WAVE header");
    int64_t end = (int64_t)get32(h + 4) + 8, at = 12;
    if (end != st.size || end < 12) BAD("RIFF size does not match file length");
    while (at < end) {
        if (end - at < 8) BAD("truncated chunk header");
        if (uv_pread(fd, h, 8, at) != 8) BAD("truncated chunk header");
        uint32_t size = get32(h + 4);
        int64_t next = at + 8 + size + (size & 1);
        if (next > end) BAD("truncated chunk data");
        if (!memcmp(h, "fmt ", 4) && !w->offset) {
            if (size < 16) BAD("incomplete format chunk");
            if (read_format(fd, at + 8, size, w, err) < 0) return -1;
        } else if (!memcmp(h, "data", 4) && !w->offset) {
            if (!w->channels) BAD("data precedes format chunk");
            if (size % (w->bytes * w->channels)) BAD("incomplete audio frame");
            w->offset = at + 8;
            w->samples = size / w->bytes;
        }
        at = next;
    }
    if (!w->offset) BAD("there is no data chunk");
    if (!w->samples) BAD("audio has no samples");
    if (w->is_float) {
        float block[16384];
        for (uint64_t done = 0; done < w->samples;) {
            size_t n = w->samples - done < 16384 ? (size_t)(w->samples - done) : 16384;
            if (uv_pread(fd, block, n * 4, w->offset + (int64_t)done * 4) != (ssize_t)(n * 4)) BAD("truncated sample data");
            float check = 0;
            for (size_t i = 0; i < n; i++) check += block[i] * 0.0f;
            if (check != 0) BAD("audio contains non-finite samples");
            done += n;
        }
    }
    return 1;
}
