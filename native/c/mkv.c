/* Matroska and WebM through nestegg (vendor/UPSTREAM.txt), which is included here to reach the codec name and private data
 * of codecs it has no constant for. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wextra"
#ifndef __clang__
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
#include "vendor.h"
#pragma GCC visibility push(hidden)
#include "../vendor/nestegg/src/nestegg.c"
#pragma GCC visibility pop
#pragma GCC diagnostic pop
#include "uv_internal.h"

typedef struct { int fd; int64_t at, size; bool failed; } File;
static int64_t file_read(void *out, size_t n, void *u) {
    File *f = u;
    ssize_t got = uv_pread(f->fd, out, n, f->at);
    if (got < 0) return f->failed = true, -1;
    f->at += got;
    return got;
}
static int file_seek(int64_t offset, int whence, void *u) {
    File *f = u;
    int64_t to = whence == NESTEGG_SEEK_SET ? offset : whence == NESTEGG_SEEK_CUR ? f->at + offset : f->size + offset;
    if (to < 0) return -1;
    f->at = to;
    return 0;
}
static int64_t file_tell(void *u) { return ((File *)u)->at; }

typedef struct {
    uv_codec *codec;
    uv_vorbis *vorbis;
    bool opus, big, real;
    uint32_t pcm, frames, channels, rate;   /* pcm: bytes per sample; frames: per packet */
    size_t skip;
    float *samples;
    size_t cap;
} Audio;

/* Finds the track that plays by default and its codec. */
static bool begin(nestegg *ne, unsigned *track, Audio *a, uv_error *err) {
    unsigned count = 0;
    int found = -1;
    nestegg_track_count(ne, &count);
    for (unsigned i = 0; i < count; i++) {
        struct track_entry *e = ne_find_track_entry(ne, i);
        uint64_t flag = 1;
        if (!e || nestegg_track_type(ne, i) != NESTEGG_TRACK_AUDIO) continue;
        ne_get_uint(e->flag_default, &flag);
        if (found < 0) found = (int)i;
        if (flag) {
            found = (int)i;
            break;
        }
    }
    if (found < 0) return uv_fail(err, UV_ERR_FORMAT, "media file has no audio track");
    *track = (unsigned)found;
    struct track_entry *e = ne_find_track_entry(ne, *track);
    nestegg_audio_params params;
    char *name = NULL;
    struct ebml_binary private = {0};
    if (nestegg_track_audio_params(ne, *track, &params) || ne_get_string(e->codec_id, &name) || !name)
        return uv_fail(err, UV_ERR_FORMAT, "audio track is missing codec parameters");
    if (e->content_encodings.content_encoding.head) return uv_fail(err, UV_ERR_FORMAT, "no decoder for this audio codec: compressed or encrypted track");
    ne_get_binary(e->codec_private, &private);
    a->rate = params.rate > 0 && params.rate < 1e6 ? (uint32_t)params.rate : 0, a->channels = params.channels;
    if (!a->channels || a->channels > 64) return uv_fail(err, UV_ERR_FORMAT, "audio track has no channels");
#define IS(id) (!strcmp(name, id))
    if (IS("A_OPUS")) {
        /* Opus decodes at any of its own rates; the file names the one of the original. */
        a->opus = true;
        if (a->rate != 8000 && a->rate != 12000 && a->rate != 16000 && a->rate != 24000) a->rate = 48000;
        if (private.length >= 12) a->skip = (private.data[10] | (size_t)private.data[11] << 8) * a->rate / 48000, a->channels = private.data[9];
        if (a->channels < 1 || a->channels > 2) return uv_fail(err, UV_ERR_FORMAT, "no decoder for this audio codec: opus: unsupported number of channels");
        a->codec = uv_codec_open(UV_OPUS, a->rate, a->channels, 0, NULL, 0, err);
    } else if (IS("A_VORBIS")) {
        a->vorbis = uv_vorbis_open();
        for (unsigned i = 0; i < 3; i++) {
            unsigned char *data;
            size_t size;
            if (nestegg_track_codec_data(ne, *track, i, &data, &size)) return uv_fail(err, UV_ERR_FORMAT, "damaged Vorbis header");
            if (!uv_vorbis_header(a->vorbis, data, size, err)) return false;
        }
        uv_vorbis_format(a->vorbis, &a->rate, &a->channels);
    } else if (!strncmp(name, "A_AAC", 5) && (!name[5] || name[5] == '/')) {
        a->frames = 1024;
        a->codec = uv_codec_open(UV_AAC, a->rate, a->channels, 1024, private.data, private.length, err);
        if (a->codec) uv_codec_format(a->codec, &a->rate, &a->channels);
    } else if (IS("A_MPEG/L3")) {
        a->frames = a->rate >= 32000 ? 1152 : 576;
        a->codec = uv_codec_open(UV_MP3, a->rate, a->channels, a->frames, NULL, 0, err);
    } else if (IS("A_FLAC") && private.length >= 42 && !memcmp(private.data, "fLaC", 4)) {
        a->frames = (uint32_t)private.data[10] << 8 | private.data[11];   /* the largest block */
        a->codec = uv_codec_open(UV_FLAC, a->rate, a->channels, a->frames, private.data + 8, 34, err);
    } else if (IS("A_ALAC") && private.length >= 24) {
        const uint8_t *c = private.data;
        a->frames = (uint32_t)c[0] << 24 | (uint32_t)c[1] << 16 | (uint32_t)c[2] << 8 | c[3];
        a->codec = uv_codec_open(UV_ALAC, a->rate, a->channels, a->frames, c, private.length, err);
    } else if (!strncmp(name, "A_PCM/", 6)) {
        a->real = IS("A_PCM/FLOAT/IEEE"), a->big = IS("A_PCM/INT/BIG"), a->pcm = params.depth / 8;
        if (params.depth % 8 || a->pcm < 1 || a->pcm > 4 || (a->real && a->pcm != 4))
            return uv_fail(err, UV_ERR_FORMAT, "no decoder for this audio codec: %u-bit PCM", params.depth);
        return true;
    } else return uv_fail(err, UV_ERR_FORMAT, "no decoder for this audio codec: %s", name);
    return a->codec || a->vorbis;
}

static const float *pcm(Audio *a, const uint8_t *p, size_t size, size_t *frames) {
    size_t n = size / a->pcm;
    if (n > a->cap) a->samples = uv_grow(a->samples, (a->cap = n) * sizeof(float));
    for (size_t i = 0; i < n; i++, p += a->pcm) {
        uint32_t v = 0;
        for (uint32_t k = 0; k < a->pcm; k++) v |= (uint32_t)p[a->big ? k : a->pcm - 1 - k] << (24 - 8 * k);
        if (a->real) memcpy(&a->samples[i], &v, 4);
        else a->samples[i] = (float)(int32_t)(a->pcm == 1 ? v ^ 0x80000000u : v) / 2147483648.0f;
    }
    *frames = n / a->channels;
    return a->samples;
}

int uv_mkv_decode(int fd, uv_out *out, uv_error *err) {
    uint8_t magic[4];
    uv_stat st;
    if (uv_pread(fd, magic, 4, 0) != 4 || memcmp(magic, "\x1a\x45\xdf\xa3", 4)) return 0;
    if (uv_stat_fd(fd, &st)) return uv_fail_errno(err, errno), -1;
    File file = {fd, 0, st.size, false};
    nestegg *ne = NULL;
    unsigned track = 0;
    Audio a = {0};
    if (nestegg_init(&ne, (nestegg_io){file_read, file_seek, file_tell, &file}, NULL, -1))
        return uv_fail(err, UV_ERR_FORMAT, "unsupported or unreadable media file: damaged Matroska or WebM header"), -1;
    bool ok = begin(ne, &track, &a, err) && uv_out_format(out, a.rate, a.channels, err);
    while (ok) {
        nestegg_packet *packet = NULL;
        unsigned of = 0, count = 0;
        int more = nestegg_read_packet(ne, &packet);
        if (more <= 0) {
            if (more < 0) ok = uv_fail(err, UV_ERR_FORMAT, "could not read media: damaged or cut-off Matroska file");
            break;
        }
        if (!nestegg_packet_track(packet, &of) && of == track) nestegg_packet_count(packet, &count);
        for (unsigned i = 0; ok && i < count; i++) {
            unsigned char *data;
            size_t size, frames = 0;
            const float *samples = NULL;
            if (nestegg_packet_data(packet, i, &data, &size)) ok = uv_fail(err, UV_ERR_FORMAT, "could not read media: damaged Matroska block");
            else if (a.pcm) samples = pcm(&a, data, size, &frames);
            else if (a.vorbis) samples = uv_vorbis_decode(a.vorbis, data, size, -1, false, &frames, err);
            else {
                uint32_t length = a.opus ? uv_opus_frames(data, size) * a.rate / 48000 : a.frames;
                if (!length) ok = uv_fail(err, UV_ERR_FORMAT, "audio decode failed: damaged packet");
                else samples = uv_codec_decode(a.codec, data, size, length, &frames, err);
            }
            ok = ok && samples;
            if (!ok) break;
            size_t skip = a.skip < frames ? a.skip : frames;
            a.skip -= skip;
            if (frames > skip) ok = uv_out_push(out, samples + skip * a.channels, frames - skip, err);
        }
        nestegg_free_packet(packet);
    }
    uv_codec_close(a.codec);
    uv_vorbis_close(a.vorbis);
    free(a.samples);
    nestegg_destroy(ne);
    return ok ? 1 : -1;
}
