/* Shared by the C files of this folder. */
#ifndef UV_INTERNAL_H
#define UV_INTERNAL_H
#include "../include/uv_native.h"
#include "port.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UV_RATE 16000u
#define UV_MAX_BYTES (2ull * 1024 * 1024 * 1024)

/* Fills err with the message for this kind of error; always returns false. */
UV_HIDDEN bool uv_fail(uv_error *err, int code, const char *format, ...) __attribute__((format(printf, 3, 4)));
UV_HIDDEN bool uv_fail_errno(uv_error *err, int number);
UV_HIDDEN void *uv_alloc(size_t bytes);              /* aborts without memory */
UV_HIDDEN void *uv_grow(void *p, size_t bytes);

/* SHA-256: the system's on macOS, port_other.c elsewhere. */
#ifdef __APPLE__
#include <CommonCrypto/CommonDigest.h>
typedef CC_SHA256_CTX uv_sha256;
#define uv_sha256_begin(s) CC_SHA256_Init(s)
#define uv_sha256_add(s, data, n) CC_SHA256_Update(s, data, (CC_LONG)(n))
#define uv_sha256_end(s, digest) CC_SHA256_Final(digest, s)
#else
typedef struct uv_sha256 { uint32_t h[8]; uint8_t block[64]; uint64_t bytes; } uv_sha256;
UV_HIDDEN void uv_sha256_begin(uv_sha256 *s);
UV_HIDDEN void uv_sha256_add(uv_sha256 *s, const void *data, size_t n);
UV_HIDDEN void uv_sha256_end(uv_sha256 *s, uint8_t digest[32]);
#endif

/* Receives mono samples. */
typedef bool (*uv_emit)(void *ctx, const float *samples, size_t count, uv_error *err);

/* Mixes to mono and interpolates linearly, chunk by chunk. */
typedef struct uv_resampler { uint32_t from, to; uint64_t in, out, base; float *held; size_t count, cap; } uv_resampler;
UV_HIDDEN bool uv_resampler_init(uv_resampler *r, uint32_t from, uint32_t to, uv_error *err);
UV_HIDDEN bool uv_resampler_push(uv_resampler *r, const float *interleaved, size_t samples, uint32_t channels, uv_emit emit, void *ctx, uv_error *err);
UV_HIDDEN bool uv_resampler_finish(uv_resampler *r, uv_emit emit, void *ctx, uv_error *err);
UV_HIDDEN void uv_resampler_free(uv_resampler *r);

UV_HIDDEN float uv_level(const float *interleaved, size_t samples, uint32_t channels);
UV_HIDDEN void uv_sink_dropped(uv_sink *s);          /* realtime safe */

/* For tests: a shorter wait than 10 s, and the device list of another source. */
UV_HIDDEN void uv_recorder_startup_limit(uv_recorder *r, uint32_t ms);
UV_HIDDEN int32_t uv_devices_of(const uv_source *source, uv_device *out, int32_t cap, uv_error *err);

/* A mono WAV being written: PCM16, or 32-bit float. */
typedef struct uv_wav { int fd; bool is_float; uint32_t rate; uint64_t bytes; size_t used; uint8_t buffer[65536]; } uv_wav;
UV_HIDDEN bool uv_wav_begin(uv_wav *w, int fd, uint32_t rate, bool is_float, uv_error *err);
UV_HIDDEN bool uv_wav_write(uv_wav *w, const void *samples, size_t bytes, uv_error *err);
UV_HIDDEN bool uv_wav_end(uv_wav *w, uv_error *err);   /* completes the header; the caller closes fd */

typedef struct uv_wav_info { uint32_t channels, rate, bits, bytes; bool is_float; int64_t offset; uint64_t samples; } uv_wav_info;
/* 1: a complete, valid WAV; 0: not RIFF; -1: a damaged or unsupported WAV. */
UV_HIDDEN int uv_wav_check(int fd, uv_wav_info *info, uv_error *err);

/* Interleaved samples from a decoder; the first call fixes rate and channels. */
typedef struct uv_out uv_out;
UV_HIDDEN bool uv_out_format(uv_out *o, uint32_t rate, uint32_t channels, uv_error *err);
UV_HIDDEN bool uv_out_push(uv_out *o, const float *interleaved, size_t frames, uv_error *err);
/* The whole file as 16 kHz mono PCM16 in memory; free *samples. */
UV_HIDDEN bool uv_decode_samples(const char *source, int16_t **samples, size_t *count, uv_error *err);

/* 1: decoded; 0: not this container; -1: failed. */
UV_HIDDEN int uv_ogg_decode(int fd, uv_out *out, uv_error *err);
UV_HIDDEN int uv_mkv_decode(int fd, uv_out *out, uv_error *err);

/* Every other file: media_macos.c with AudioToolbox, media.c elsewhere. */
UV_HIDDEN bool uv_file_decode(const char *path, int fd, uv_out *out, uv_error *err);
/* What the encoder of an MP3 file added: frames to drop at the start and how many count after them. False: it does not say. */
UV_HIDDEN bool uv_mp3_trim(int fd, int64_t *skip, int64_t *count);

/* Packets through the system's codecs on macOS, codecs.c elsewhere. The names of the formats are those of CoreAudio. */
enum { UV_OPUS = 0x6f707573, UV_FLAC = 0x666c6163, UV_AAC = 0x61616320, UV_MP3 = 0x2e6d7033, UV_ALAC = 0x616c6163 };
#define UV_ROOM 8192   /* frames of one read; the longest Opus packet has 5760 (120 ms) */
typedef struct uv_codec uv_codec;
UV_HIDDEN uv_codec *uv_codec_open(uint32_t format, uint32_t rate, uint32_t channels, uint32_t frames_per_packet, const void *cookie, size_t cookie_size, uv_error *err);
/* Decodes one packet; *frames interleaved float frames stay valid until the next call. */
UV_HIDDEN const float *uv_codec_decode(uv_codec *c, const void *packet, size_t size, uint32_t packet_frames, size_t *frames, uv_error *err);
/* What it really gives: AAC may differ from what a container says. */
UV_HIDDEN void uv_codec_format(const uv_codec *c, uint32_t *rate, uint32_t *channels);
UV_HIDDEN void uv_codec_close(uv_codec *c);
UV_HIDDEN uint32_t uv_opus_frames(const uint8_t *packet, size_t size);   /* at 48 kHz; 0: invalid */

typedef struct uv_vorbis uv_vorbis;
UV_HIDDEN uv_vorbis *uv_vorbis_open(void);
UV_HIDDEN bool uv_vorbis_header(uv_vorbis *v, const void *packet, size_t size, uv_error *err);     /* three times */
UV_HIDDEN void uv_vorbis_format(uv_vorbis *v, uint32_t *rate, uint32_t *channels);
UV_HIDDEN const float *uv_vorbis_decode(uv_vorbis *v, const void *packet, size_t size, int64_t granule, bool last, size_t *frames, uv_error *err);
UV_HIDDEN void uv_vorbis_close(uv_vorbis *v);

/* A cancelled run; `forget` when it has ended. */
UV_HIDDEN bool uv_is_cancelled(const char *id, bool forget);
/* A media file as 16 kHz mono floats; free it. */
UV_HIDDEN float *uv_read_audio(const char *path, size_t *count, uv_error *err);

/* Speech features: [frames][128], the bits the model was measured with. */
#define UV_MELS 128
typedef struct uv_mel uv_mel;
UV_HIDDEN uv_mel *uv_mel_new(void);
UV_HIDDEN float *uv_mel_run(const uv_mel *m, const float *wave, size_t count, size_t *frames);
UV_HIDDEN void uv_mel_free(uv_mel *m);
/* Windows of 25-35 s cut in pauses: `ends` gets the end of each; returns how many. */
UV_HIDDEN size_t uv_plan(const float *audio, size_t count, size_t **ends);
#endif
