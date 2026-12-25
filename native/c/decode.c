/* Media files to 16 kHz mono PCM16. WAV is read here, Ogg and Matroska by their own files, everything else by
 * media_macos.c (AudioToolbox) or media.c (Linux and Windows). */
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif
#include "uv_internal.h"
#ifdef __aarch64__
#include <arm_neon.h>
#endif

struct uv_out { uv_resampler to16k; uint32_t rate, channels; uint64_t frames; uv_emit emit; void *ctx; };

bool uv_out_format(uv_out *o, uint32_t rate, uint32_t channels, uv_error *err) {
    if (o->rate) return rate == o->rate && channels == o->channels ? true : uv_fail(err, UV_ERR_FORMAT, "media file changes audio format mid-stream");
    if (!rate) return uv_fail(err, UV_ERR_FORMAT, "audio track has no sample rate");
    if (!channels) return uv_fail(err, UV_ERR_FORMAT, "audio track has no channels");
    o->rate = rate, o->channels = channels;
    return uv_resampler_init(&o->to16k, rate, UV_RATE, err);
}

bool uv_out_push(uv_out *o, const float *in, size_t frames, uv_error *err) {
    return uv_resampler_push(&o->to16k, in, frames * o->channels, o->channels, o->emit, o->ctx, err);
}

uint32_t uv_opus_frames(const uint8_t *p, size_t size) {
    static const uint16_t silk[] = {480, 960, 1920, 2880}, celt[] = {120, 240, 480, 960};
    if (!size) return 0;
    uint32_t config = p[0] >> 3, length = config < 12 ? silk[config & 3] : config < 16 ? silk[config & 1] : celt[config & 3];
    uint32_t count = (p[0] & 3) == 0 ? 1 : (p[0] & 3) < 3 ? 2 : size > 1 ? p[1] & 63u : 0;
    return length * count <= 5760 ? length * count : 0;
}

/* ---- WAV ---- */

static bool wav_decode(int fd, const uv_wav_info *w, uv_out *out, uv_error *err) {
    enum { SAMPLES = 32768 };
    if (!uv_out_format(out, w->rate, w->channels, err)) return false;
    size_t step = SAMPLES / w->channels * w->channels;
    if (!step) step = w->channels;
    uint8_t *raw = uv_alloc(step * w->bytes);
    float *samples = uv_alloc(step * sizeof(float));
    bool ok = true;
    for (uint64_t done = 0; ok && done < w->samples;) {
        size_t n = w->samples - done < step ? (size_t)(w->samples - done) : step;
        const uint8_t *p = raw;
        if (uv_pread(fd, raw, n * w->bytes, w->offset + (int64_t)(done * w->bytes)) != (ssize_t)(n * w->bytes)) {
            ok = uv_fail(err, UV_ERR_FORMAT, "invalid WAV: truncated sample data");
            break;
        }
        if (w->is_float) memcpy(samples, raw, n * 4);
        else if (w->bits == 16) for (size_t i = 0; i < n; i++) samples[i] = (float)((const int16_t *)(const void *)raw)[i] / 32768.0f;
        else if (w->bits == 8) for (size_t i = 0; i < n; i++) samples[i] = (float)((int)p[i] - 128) / 128.0f;
        else for (size_t i = 0; i < n; i++, p += w->bytes) {
            uint32_t v = w->bytes == 3 ? (uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24
                                       : ((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24) & (w->bits == 24 ? 0xffffff00u : 0xffffffffu);
            samples[i] = (float)(int32_t)v / 2147483648.0f;
        }
        ok = uv_out_push(out, samples, n / w->channels, err);
        done += n;
    }
    free(raw), free(samples);
    return ok;
}

/* ---- MP3 ---- */

/* Encoders of MP3 write how many frames they added into a tag in the first frame. The system of macOS
 * reads it from some files only, so it is read here. */
bool uv_mp3_trim(int fd, int64_t *skip, int64_t *count) {
    uint8_t b[4096], t[10];
    int64_t at = 0;
    if (uv_pread(fd, t, 10, 0) == 10 && !memcmp(t, "ID3", 3)) at = 10 + ((int64_t)(t[6] & 127) << 21 | (t[7] & 127) << 14 | (t[8] & 127) << 7 | (t[9] & 127));
    ssize_t n = uv_pread(fd, b, sizeof b, at);
    if (n < 300 || b[0] != 0xff || (b[1] & 0xe0) != 0xe0) return false;
    bool v1 = (b[1] & 0x18) == 0x18, mono = (b[3] & 0xc0) == 0xc0;
    const uint8_t *p = b + 4 + (v1 ? (mono ? 17 : 32) : (mono ? 9 : 17));
    if ((memcmp(p, "Xing", 4) && memcmp(p, "Info", 4)) || !(p[7] & 1)) return false;
    int64_t frames = (int64_t)p[8] << 24 | p[9] << 16 | p[10] << 8 | p[11];
    const uint8_t *tag = p + 12 + (p[7] & 2 ? 4 : 0) + (p[7] & 4 ? 100 : 0) + (p[7] & 8 ? 4 : 0);
    if (memcmp(tag, "LAME", 4) && memcmp(tag, "Lavc", 4) && memcmp(tag, "Lavf", 4)) return false;
    int32_t delay = tag[21] << 4 | tag[22] >> 4, padding = (tag[22] & 15) << 8 | tag[23];
    *skip = delay, *count = frames * (v1 ? 1152 : 576) - delay - padding;
    return *count > 0;
}

/* ---- The whole way ---- */

static bool decode_fd(const char *path, int fd, uv_emit emit, void *ctx, uv_error *err) {
    uv_out out = {.emit = emit, .ctx = ctx};
    uv_wav_info wav;
    int state = uv_wav_check(fd, &wav, err);
    if (state > 0) state = wav_decode(fd, &wav, &out, err) ? 1 : -1;
    if (!state) state = uv_ogg_decode(fd, &out, err);
    if (!state) state = uv_mkv_decode(fd, &out, err);
    if (!state) state = uv_file_decode(path, fd, &out, err) ? 1 : -1;
    bool ok = state > 0 && uv_resampler_finish(&out.to16k, emit, ctx, err);
    if (ok && !out.to16k.out) ok = uv_fail(err, UV_ERR_FORMAT, "media file decoded to no audio samples");
    uv_resampler_free(&out.to16k);
    return ok;
}

/* round(clamp(x) * 32767), halves away from zero */
static void to_pcm16(const float *in, int16_t *out, size_t n) {
    size_t i = 0;
#ifdef __aarch64__
    for (; i + 8 <= n; i += 8) {
        float32x4_t one = vdupq_n_f32(1), minus = vdupq_n_f32(-1), scale = vdupq_n_f32(32767);
        int32x4_t a = vcvtaq_s32_f32(vmulq_f32(vminq_f32(vmaxq_f32(vld1q_f32(in + i), minus), one), scale));
        int32x4_t b = vcvtaq_s32_f32(vmulq_f32(vminq_f32(vmaxq_f32(vld1q_f32(in + i + 4), minus), one), scale));
        vst1q_s16(out + i, vcombine_s16(vmovn_s32(a), vmovn_s32(b)));
    }
#endif
    for (; i < n; i++) {
        float v = (in[i] < -1 ? -1 : in[i] > 1 ? 1 : in[i]) * 32767.0f, whole = (float)(int32_t)v, rest = v - whole;   /* exact */
        out[i] = (int16_t)((int32_t)whole + (rest >= 0.5f) - (rest <= -0.5f));
    }
}

typedef struct { uv_wav wav; const char *path; bool created; uint64_t samples; } Target;

static bool to_file(void *ctx, const float *in, size_t n, uv_error *err) {
    Target *t = ctx;
    int16_t block[1024];
    if (!t->created) {
        /* Never over the source, a link to it, or any file of the caller. */
        int fd = uv_open(t->path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0) return uv_fail(err, UV_ERR_FORMAT, "cannot create new normalized WAV: %s (os error %d)", strerror(errno), errno);
        t->created = true;
        t->wav.fd = fd;
        if (!uv_wav_begin(&t->wav, fd, UV_RATE, false, err)) return false;
    }
    while (n) {
        size_t part = n < 1024 ? n : 1024;
        to_pcm16(in, block, part);
        if (!uv_wav_write(&t->wav, block, part * 2, err)) return false;
        t->samples += part, in += part, n -= part;
    }
    return true;
}

static int open_source(const char *path, uv_error *err) {
    int fd = uv_open(path, O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) uv_fail_errno(err, errno);
    return fd;
}

int64_t uv_decode_to_wav(const char *source, const char *dest, uv_error *err) {
    int fd = open_source(source, err);
    if (fd < 0) return -1;
    uv_stat st;
    if (!uv_stat_path(dest, false, &st)) {   /* before the work; O_EXCL decides */
        uv_fail(err, UV_ERR_FORMAT, "cannot create new normalized WAV: %s (os error %d)", strerror(EEXIST), EEXIST);
        close(fd);
        return -1;
    }
    Target *t = uv_alloc(sizeof *t);
    t->path = dest;
    bool ok = decode_fd(source, fd, to_file, t, err) && uv_wav_end(&t->wav, err);
    close(fd);
    if (t->created && close(t->wav.fd) && ok) ok = uv_fail(err, UV_ERR_FORMAT, "wav finalize: %s (os error %d)", strerror(errno), errno);
    if (t->created && !ok) uv_unlink(dest);
    int64_t ms = ok ? (int64_t)(t->samples * 1000 / UV_RATE) : -1;
    free(t);
    return ms;
}

/* The outer message names the file, as before. */
static bool name_file(const char *source, uv_error *err) { return err ? uv_fail(err, UV_ERR_FORMAT, "%s: %s", source, err->text) : false; }

static int open_input(const char *source, uv_wav_info *wav, bool *ready, uv_error *err) {
    uv_stat st;
    int fd = -1;
    if (uv_stat_path(source, true, &st)) uv_fail_errno(err, errno);
    else if (!st.file) uv_fail(err, UV_ERR_FORMAT, "input is not a regular audio file");
    else if (!st.size) uv_fail(err, UV_ERR_FORMAT, "audio input is empty");
    else if ((uint64_t)st.size > UV_MAX_BYTES) uv_fail(err, UV_ERR_FORMAT, "audio input exceeds the 2 GB limit");
    else fd = open_source(source, err);
    if (fd >= 0) {
        int state = uv_wav_check(fd, wav, err);
        *ready = state > 0 && wav->channels == 1 && wav->rate == UV_RATE && !wav->is_float && wav->bits == 16;
        if (state >= 0) return fd;
        close(fd);
    }
    name_file(source, err);
    return -1;
}

char *uv_prepare_audio(const char *source, uv_error *err) {
    uv_wav_info wav;
    bool ready = false;
    int fd = open_input(source, &wav, &ready, err);
    if (fd < 0) return NULL;
    close(fd);
    if (ready) return strdup(source);
    char base[1024], id[37], *path = NULL;
    uint8_t r[16];
    uv_temp_dir(base, sizeof base);
    if (!uv_random(r, sizeof r)) {
        uv_fail(err, UV_ERR_IO, "no random numbers from the system");
        name_file(source, err);
        return NULL;
    }
    r[6] = (r[6] & 15) | 0x40, r[8] = (r[8] & 63) | 0x80;   /* a random UUID */
    for (int i = 0, at = 0; i < 16; i++) at += snprintf(id + at, sizeof id - (size_t)at, i == 4 || i == 6 || i == 8 || i == 10 ? "-%02x" : "%02x", r[i]);
    char *last = uv_last_slash(base);
    if (asprintf(&path, "%s%sultravox-audio-%s/input.wav", base, last && !last[1] ? "" : "/", id) < 0) abort();
    char *slash = strrchr(path, '/');
    *slash = 0;
    int made = uv_mkdir(path, 0700);
    *slash = '/';
    if (made) uv_fail_errno(err, errno);
    else if (uv_decode_to_wav(source, path, err) >= 0) return path;
    else {
        *slash = 0;
        uv_rmdir(path);
    }
    free(path);
    name_file(source, err);
    return NULL;
}

void uv_release_audio(char *prepared, const char *source) {
    if (!prepared) return;
    char *slash = strrchr(prepared, '/');
    if (strcmp(prepared, source) && slash && strstr(prepared, "ultravox-audio-") && !strcmp(slash, "/input.wav")) {
        uv_unlink(prepared);
        *slash = 0;
        uv_rmdir(prepared);
    }
    free(prepared);
}

typedef struct { int16_t *samples; size_t count, cap; } Memory;
static bool to_memory(void *ctx, const float *in, size_t n, uv_error *err) {
    (void)err;
    Memory *m = ctx;
    if (m->count + n > m->cap) m->samples = uv_grow(m->samples, (m->cap = (m->count + n) * 3 / 2) * 2);
    to_pcm16(in, m->samples + m->count, n);
    m->count += n;
    return true;
}

bool uv_decode_samples(const char *source, int16_t **samples, size_t *count, uv_error *err) {
    uv_wav_info wav;
    bool ready = false, ok;
    Memory m = {0};
    int fd = open_input(source, &wav, &ready, err);
    if (fd < 0) return false;
    if (ready) {
        m.count = (size_t)wav.samples;
        m.samples = uv_alloc(m.count * 2);
        ok = uv_pread(fd, m.samples, m.count * 2, wav.offset) == (ssize_t)(m.count * 2) || uv_fail(err, UV_ERR_FORMAT, "invalid WAV: truncated sample data");
    } else ok = decode_fd(source, fd, to_memory, &m, err);
    close(fd);
    if (!ok) {
        free(m.samples);
        return name_file(source, err);
    }
    *samples = m.samples, *count = m.count;
    return true;
}
