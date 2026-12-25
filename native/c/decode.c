/* Media files to 16 kHz mono PCM16. WAV is read here, Ogg and Matroska by their own files, everything else by AudioToolbox. */
#pragma STDC FP_CONTRACT OFF
#include "uv_internal.h"
#include <AudioToolbox/AudioToolbox.h>
#include <arm_neon.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#include <uuid/uuid.h>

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

/* ---- System codecs, one packet at a time ---- */

#define ROOM 8192   /* frames; the longest packet is 5760 (Opus, 120 ms) */
struct uv_codec {
    AudioConverterRef converter;
    uint32_t channels;
    const void *packet;
    uint32_t size;
    AudioStreamPacketDescription description;
    float *samples;
    size_t cap;
};
enum { NO_MORE = 'none' };

uv_codec *uv_codec_open(uint32_t format, uint32_t rate, uint32_t channels, uint32_t frames_per_packet, const void *cookie, size_t cookie_size, uv_error *err) {
    AudioStreamBasicDescription in = {.mSampleRate = rate, .mFormatID = format, .mFramesPerPacket = frames_per_packet, .mChannelsPerFrame = channels};
    AudioStreamBasicDescription out = {.mSampleRate = rate, .mFormatID = kAudioFormatLinearPCM, .mFormatFlags = kAudioFormatFlagsNativeFloatPacked, .mBytesPerPacket = 4 * channels, .mFramesPerPacket = 1, .mBytesPerFrame = 4 * channels, .mChannelsPerFrame = channels, .mBitsPerChannel = 32};
    uint8_t box[256];
    if (format == kAudioFormatMPEG4AAC && cookie_size && cookie_size < 64) {   /* the decoder wants an ES descriptor around the AudioSpecificConfig */
        uint8_t n = (uint8_t)cookie_size, head[] = {3, (uint8_t)(n + 23), 0, 0, 0, 4, (uint8_t)(n + 15), 0x40, 0x15, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5, n}, tail[] = {6, 1, 2};
        memcpy(box, head, sizeof head);
        memcpy(box + sizeof head, cookie, n);
        memcpy(box + sizeof head + n, tail, 3);
        cookie = box, cookie_size = sizeof head + n + 3;
        UInt32 size = sizeof in;
        AudioFormatGetProperty(kAudioFormatProperty_FormatInfo, (UInt32)cookie_size, cookie, &size, &in);
        in.mSampleRate = rate, in.mChannelsPerFrame = channels;
    } else if (format == kAudioFormatFLAC && cookie_size == 34) {              /* and here the 'dfLa' box */
        static const uint8_t head[] = {0, 0, 0, 50, 'd', 'f', 'L', 'a', 0, 0, 0, 0, 0x80, 0, 0, 34};
        memcpy(box, head, sizeof head);
        memcpy(box + sizeof head, cookie, 34);
        uint32_t bits = ((((const uint8_t *)cookie)[12] & 1u) << 4 | ((const uint8_t *)cookie)[13] >> 4) + 1;
        in.mFormatFlags = bits <= 16 ? 1 : bits <= 20 ? 2 : bits <= 24 ? 3 : 4;
        cookie = box, cookie_size = 50;
    }
    uv_codec *c = uv_alloc(sizeof *c);
    OSStatus status = AudioConverterNew(&in, &out, &c->converter);
    if (status == noErr && cookie_size) status = AudioConverterSetProperty(c->converter, kAudioConverterDecompressionMagicCookie, (UInt32)cookie_size, cookie);
    /* Nothing is dropped here: the callers know what the container says about priming. */
    AudioConverterPrimeInfo none = {0, 0};
    if (status == noErr) AudioConverterSetProperty(c->converter, kAudioConverterPrimeInfo, sizeof none, &none);
    if (status != noErr) {
        uv_codec_close(c);
        uv_fail(err, UV_ERR_FORMAT, "no decoder for this audio codec: system error %d", (int)status);
        return NULL;
    }
    c->channels = channels;
    return c;
}

void uv_codec_close(uv_codec *c) {
    if (!c) return;
    if (c->converter) AudioConverterDispose(c->converter);
    free(c->samples);
    free(c);
}

static OSStatus feed(AudioConverterRef converter, UInt32 *packets, AudioBufferList *data, AudioStreamPacketDescription **descriptions, void *ctx) {
    (void)converter;
    uv_codec *c = ctx;
    if (!c->packet) return *packets = 0, NO_MORE;
    *packets = 1;
    data->mNumberBuffers = 1;
    data->mBuffers[0] = (AudioBuffer){c->channels, c->size, (void *)(uintptr_t)c->packet};
    if (descriptions) *descriptions = &c->description;
    c->packet = NULL;
    return noErr;
}

const float *uv_codec_decode(uv_codec *c, const void *packet, size_t size, uint32_t packet_frames, size_t *frames, uv_error *err) {
    *frames = 0;
    if (size > UINT32_MAX) return uv_fail(err, UV_ERR_FORMAT, "audio decode failed: packet too large"), NULL;
    c->packet = packet, c->size = (uint32_t)size;
    c->description = (AudioStreamPacketDescription){0, packet_frames, (UInt32)size};
    for (;;) {
        if ((*frames + ROOM) * c->channels > c->cap) c->samples = uv_grow(c->samples, (c->cap = (*frames + ROOM) * c->channels) * sizeof(float));
        UInt32 got = ROOM;
        AudioBufferList list = {1, {{c->channels, ROOM * 4 * c->channels, c->samples + *frames * c->channels}}};
        OSStatus status = AudioConverterFillComplexBuffer(c->converter, feed, c, &got, &list, NULL);
        *frames += got;
        if (status == NO_MORE || (status == noErr && got < ROOM)) return c->samples;
        if (status != noErr) return uv_fail(err, UV_ERR_FORMAT, "audio decode failed: system error %d", (int)status), NULL;
    }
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
        if (pread(fd, raw, n * w->bytes, w->offset + (int64_t)(done * w->bytes)) != (ssize_t)(n * w->bytes)) {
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

/* ---- AudioToolbox ---- */

typedef struct { int fd; int64_t size; int error; } Input;
static OSStatus input_read(void *ctx, SInt64 at, UInt32 wanted, void *out, UInt32 *got) {
    Input *in = ctx;
    ssize_t n = pread(in->fd, out, wanted, at);
    if (n < 0) return in->error = errno, *got = 0, kAudioFileUnspecifiedError;
    *got = (UInt32)n;
    return noErr;
}
static SInt64 input_size(void *ctx) { return ((Input *)ctx)->size; }

/* The type comes from the content, never from the file name. */
static AudioFileTypeID sniff(int fd) {
    uint8_t h[16] = {0};
    if (pread(fd, h, 16, 0) < 4) return 0;
    if (!memcmp(h, "FORM", 4)) return !memcmp(h + 8, "AIFC", 4) ? kAudioFileAIFCType : kAudioFileAIFFType;
    if (!memcmp(h, "caff", 4)) return kAudioFileCAFType;
    if (!memcmp(h, "fLaC", 4)) return kAudioFileFLACType;
    if (!memcmp(h + 4, "ftyp", 4)) return kAudioFileMPEG4Type;
    if (!memcmp(h, "ID3", 3)) {   /* the tag may stand before MP3, AAC or FLAC */
        uint8_t t[10] = {0}, n[4] = {0};
        pread(fd, t, 10, 0);
        pread(fd, n, 4, 10 + ((int64_t)(t[6] & 127) << 21 | (t[7] & 127) << 14 | (t[8] & 127) << 7 | (t[9] & 127)));
        return !memcmp(n, "fLaC", 4) ? kAudioFileFLACType : n[0] == 0xff && (n[1] & 0xf6) == 0xf0 ? kAudioFileAAC_ADTSType : kAudioFileMP3Type;
    }
    if (h[0] == 0xff && (h[1] & 0xf6) == 0xf0) return kAudioFileAAC_ADTSType;
    if (h[0] == 0xff && (h[1] & 0xe0) == 0xe0) return kAudioFileMP3Type;
    return 0;
}

/* Encoders of MP3 write how many frames they added into a tag in the first frame. The system reads it from some files only,
 * so it is read here. */
static bool mp3_table(int fd, AudioFilePacketTableInfo *table) {
    uint8_t b[4096], t[10];
    int64_t at = 0;
    if (pread(fd, t, 10, 0) == 10 && !memcmp(t, "ID3", 3)) at = 10 + ((int64_t)(t[6] & 127) << 21 | (t[7] & 127) << 14 | (t[8] & 127) << 7 | (t[9] & 127));
    ssize_t n = pread(fd, b, sizeof b, at);
    if (n < 300 || b[0] != 0xff || (b[1] & 0xe0) != 0xe0) return false;
    bool v1 = (b[1] & 0x18) == 0x18, mono = (b[3] & 0xc0) == 0xc0;
    const uint8_t *p = b + 4 + (v1 ? (mono ? 17 : 32) : (mono ? 9 : 17));
    if ((memcmp(p, "Xing", 4) && memcmp(p, "Info", 4)) || !(p[7] & 1)) return false;
    int64_t frames = (int64_t)p[8] << 24 | p[9] << 16 | p[10] << 8 | p[11];
    const uint8_t *tag = p + 12 + (p[7] & 2 ? 4 : 0) + (p[7] & 4 ? 100 : 0) + (p[7] & 8 ? 4 : 0);
    if (memcmp(tag, "LAME", 4) && memcmp(tag, "Lavc", 4) && memcmp(tag, "Lavf", 4)) return false;
    int32_t delay = tag[21] << 4 | tag[22] >> 4, padding = (tag[22] & 15) << 8 | tag[23];
    *table = (AudioFilePacketTableInfo){frames * (v1 ? 1152 : 576) - delay - padding, delay, padding};
    return table->mNumberValidFrames > 0;
}

/* A QuickTime movie. */
static bool is_movie(int fd) {
    uint8_t h[12];
    if (pread(fd, h, 12, 0) != 12) return false;
    if (!memcmp(h + 4, "ftyp", 4)) return !memcmp(h + 8, "qt  ", 4);
    static const char atoms[][5] = {"moov", "mdat", "wide", "free", "skip", "pnot"};
    for (size_t i = 0; i < sizeof atoms / sizeof *atoms; i++)
        if (!memcmp(h + 4, atoms[i], 4)) return true;
    return false;
}

/* AudioToolbox opens movies only by a name that ends in .mov, so one with another name gets a link that does. */
static OSStatus open_movie(const char *path, AudioFileID *file) {
    char dir[PATH_MAX] = "", real[PATH_MAX], link[PATH_MAX + 8];
    size_t n = strlen(path);
    if (n < 4 || strcasecmp(path + n - 4, ".mov")) {
        if (!realpath(path, real) || !confstr(_CS_DARWIN_USER_TEMP_DIR, dir, sizeof dir) || strlcat(dir, "ultravox-XXXXXX", sizeof dir) >= sizeof dir || !mkdtemp(dir)) return kAudioFileUnspecifiedError;
        snprintf(link, sizeof link, "%s/a.mov", dir);
        path = symlink(real, link) ? NULL : link;
    }
    OSStatus status = kAudioFileUnspecifiedError;
    CFURLRef url = path ? CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false) : NULL;
    if (url) {
        status = AudioFileOpenURL(url, kAudioFileReadPermission, 0, file);
        CFRelease(url);
    }
    if (*dir) unlink(link), rmdir(dir);
    return status;
}

static bool system_decode(const char *path, int fd, uv_out *out, uv_error *err) {
    struct stat st;
    if (fstat(fd, &st)) return uv_fail_errno(err, errno);
    Input input = {fd, st.st_size, 0};
    AudioFileID file = NULL;
    ExtAudioFileRef reader = NULL;
    AudioFileTypeID type = sniff(fd);
    OSStatus status = is_movie(fd) ? open_movie(path, &file) : AudioFileOpenWithCallbacks(&input, input_read, NULL, input_size, NULL, type, &file);
    if (status != noErr && type) status = AudioFileOpenWithCallbacks(&input, input_read, NULL, input_size, NULL, 0, &file);
    if (status == noErr) status = ExtAudioFileWrapAudioFileID(file, false, &reader);
    if (status != noErr) {
        if (file) AudioFileClose(file);
        return uv_fail(err, UV_ERR_FORMAT, "unsupported or unreadable media file, or it has no audio track (system error %d)", (int)status);
    }
    AudioStreamBasicDescription in = {0};
    UInt32 size = sizeof in;
    status = ExtAudioFileGetProperty(reader, kExtAudioFileProperty_FileDataFormat, &size, &in);
    uint32_t channels = in.mChannelsPerFrame;
    bool ok = status == noErr ? uv_out_format(out, (uint32_t)in.mSampleRate, channels, err) : uv_fail(err, UV_ERR_FORMAT, "audio track is missing codec parameters");
    if (ok) {
        AudioStreamBasicDescription pcm = {.mSampleRate = in.mSampleRate, .mFormatID = kAudioFormatLinearPCM, .mFormatFlags = kAudioFormatFlagsNativeFloatPacked, .mBytesPerPacket = 4 * channels, .mFramesPerPacket = 1, .mBytesPerFrame = 4 * channels, .mChannelsPerFrame = channels, .mBitsPerChannel = 32};
        status = ExtAudioFileSetProperty(reader, kExtAudioFileProperty_ClientDataFormat, sizeof pcm, &pcm);
        if (status != noErr) ok = uv_fail(err, UV_ERR_FORMAT, "no decoder for this audio codec: system error %d", (int)status);
    }
    int64_t skip = 0, left = INT64_MAX;
    AudioFilePacketTableInfo table, known = {0};
    size = sizeof known;
    if (in.mFormatID == kAudioFormatMPEGLayer3 && mp3_table(fd, &table) && (AudioFileGetProperty(file, kAudioFilePropertyPacketTableInfo, &size, &known) != noErr || !known.mPrimingFrames))
        skip = table.mPrimingFrames, left = table.mNumberValidFrames;
    float *samples = ok ? uv_alloc((size_t)ROOM * channels * sizeof(float)) : NULL;
    while (ok && left > 0) {
        UInt32 frames = ROOM;
        AudioBufferList list = {1, {{channels, ROOM * 4 * channels, samples}}};
        status = ExtAudioFileRead(reader, &frames, &list);
        if (status != noErr || input.error) ok = uv_fail(err, UV_ERR_FORMAT, "could not read media: system error %d", (int)status);
        else if (!frames) break;
        else {
            int64_t from = skip < frames ? skip : frames, count = frames - from < left ? frames - from : left;
            skip -= from, left -= count;
            ok = !count || uv_out_push(out, samples + from * channels, (size_t)count, err);
        }
    }
    free(samples);
    ExtAudioFileDispose(reader);
    AudioFileClose(file);
    return ok;
}

/* ---- The whole way ---- */

static bool decode_fd(const char *path, int fd, uv_emit emit, void *ctx, uv_error *err) {
    uv_out out = {.emit = emit, .ctx = ctx};
    uv_wav_info wav;
    int state = uv_wav_check(fd, &wav, err);
    if (state > 0) state = wav_decode(fd, &wav, &out, err) ? 1 : -1;
    if (!state) state = uv_ogg_decode(fd, &out, err);
    if (!state) state = uv_mkv_decode(fd, &out, err);
    if (!state) state = system_decode(path, fd, &out, err) ? 1 : -1;
    bool ok = state > 0 && uv_resampler_finish(&out.to16k, emit, ctx, err);
    if (ok && !out.to16k.out) ok = uv_fail(err, UV_ERR_FORMAT, "media file decoded to no audio samples");
    uv_resampler_free(&out.to16k);
    return ok;
}

/* round(clamp(x) * 32767), halves away from zero */
static void to_pcm16(const float *in, int16_t *out, size_t n) {
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        float32x4_t one = vdupq_n_f32(1), minus = vdupq_n_f32(-1), scale = vdupq_n_f32(32767);
        int32x4_t a = vcvtaq_s32_f32(vmulq_f32(vminq_f32(vmaxq_f32(vld1q_f32(in + i), minus), one), scale));
        int32x4_t b = vcvtaq_s32_f32(vmulq_f32(vminq_f32(vmaxq_f32(vld1q_f32(in + i + 4), minus), one), scale));
        vst1q_s16(out + i, vcombine_s16(vmovn_s32(a), vmovn_s32(b)));
    }
    for (; i < n; i++) {
        float v = in[i] < -1 ? -1 : in[i] > 1 ? 1 : in[i];
        out[i] = (int16_t)vcvtas_s32_f32(v * 32767.0f);
    }
}

typedef struct { uv_wav wav; const char *path; bool created; uint64_t samples; } Target;

static bool to_file(void *ctx, const float *in, size_t n, uv_error *err) {
    Target *t = ctx;
    int16_t block[1024];
    if (!t->created) {
        /* Never over the source, a link to it, or any file of the caller. */
        int fd = open(t->path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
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
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) uv_fail_errno(err, errno);
    return fd;
}

int64_t uv_decode_to_wav(const char *source, const char *dest, uv_error *err) {
    int fd = open_source(source, err);
    if (fd < 0) return -1;
    struct stat st;
    if (!lstat(dest, &st)) {   /* before the work; O_EXCL decides */
        uv_fail(err, UV_ERR_FORMAT, "cannot create new normalized WAV: %s (os error %d)", strerror(EEXIST), EEXIST);
        close(fd);
        return -1;
    }
    Target *t = uv_alloc(sizeof *t);
    t->path = dest;
    bool ok = decode_fd(source, fd, to_file, t, err) && uv_wav_end(&t->wav, err);
    close(fd);
    if (t->created && close(t->wav.fd) && ok) ok = uv_fail(err, UV_ERR_FORMAT, "wav finalize: %s (os error %d)", strerror(errno), errno);
    if (t->created && !ok) unlink(dest);
    int64_t ms = ok ? (int64_t)(t->samples * 1000 / UV_RATE) : -1;
    free(t);
    return ms;
}

/* The outer message names the file, as before. */
static bool name_file(const char *source, uv_error *err) { return err ? uv_fail(err, UV_ERR_FORMAT, "%s: %s", source, err->text) : false; }

static int open_input(const char *source, uv_wav_info *wav, bool *ready, uv_error *err) {
    struct stat st;
    int fd = -1;
    if (stat(source, &st)) uv_fail_errno(err, errno);
    else if (!S_ISREG(st.st_mode)) uv_fail(err, UV_ERR_FORMAT, "input is not a regular audio file");
    else if (!st.st_size) uv_fail(err, UV_ERR_FORMAT, "audio input is empty");
    else if ((uint64_t)st.st_size > UV_MAX_BYTES) uv_fail(err, UV_ERR_FORMAT, "audio input exceeds the 2 GB limit");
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
    uuid_t uuid;
    size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, base, sizeof base);
    const char *tmp = getenv("TMPDIR");
    if (tmp && *tmp) strlcpy(base, tmp, sizeof base);
    else if (!n || n > sizeof base) strlcpy(base, "/tmp", sizeof base);
    uuid_generate_random(uuid);
    uuid_unparse_lower(uuid, id);
    if (asprintf(&path, "%s%sultravox-audio-%s/input.wav", base, base[strlen(base) - 1] == '/' ? "" : "/", id) < 0) abort();
    char *slash = strrchr(path, '/');
    *slash = 0;
    int made = mkdir(path, 0700);
    *slash = '/';
    if (made) uv_fail_errno(err, errno);
    else if (uv_decode_to_wav(source, path, err) >= 0) return path;
    else {
        *slash = 0;
        rmdir(path);
    }
    free(path);
    name_file(source, err);
    return NULL;
}

void uv_release_audio(char *prepared, const char *source) {
    if (!prepared) return;
    char *slash = strrchr(prepared, '/');
    if (strcmp(prepared, source) && slash && strstr(prepared, "/ultravox-audio-") && !strcmp(slash, "/input.wav")) {
        unlink(prepared);
        *slash = 0;
        rmdir(prepared);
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
        ok = pread(fd, m.samples, m.count * 2, wav.offset) == (ssize_t)(m.count * 2) || uv_fail(err, UV_ERR_FORMAT, "invalid WAV: truncated sample data");
    } else ok = decode_fd(source, fd, to_memory, &m, err);
    close(fd);
    if (!ok) {
        free(m.samples);
        return name_file(source, err);
    }
    *samples = m.samples, *count = m.count;
    return true;
}
