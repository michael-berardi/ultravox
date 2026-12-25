/* uv_codec on Linux and Windows: the decoders of codecs.h behind one interface. */
#include "codecs.h"

struct uv_codec {
    uint32_t format, rate, channels;
    Aac *aac;
    Alac *alac;
    Flac *flac;
    Mp3 *mp3;
    Opus *opus;
    float *samples;
};

static uv_codec *refuse(uv_codec *c, const char *why, uv_error *err) {
    uv_codec_close(c);
    uv_fail(err, UV_ERR_FORMAT, "no decoder for this audio codec: %s", why);
    return NULL;
}

uv_codec *uv_codec_open(uint32_t format, uint32_t rate, uint32_t channels, uint32_t frames_per_packet, const void *cookie, size_t cookie_size, uv_error *err) {
    uv_codec *c = uv_alloc(sizeof *c);
    uint32_t longest = 0;
    const char *why = NULL;
    (void)frames_per_packet;
    c->format = format, c->rate = rate, c->channels = channels;
    if (format == UV_AAC) {
        uint8_t made[5];
        if (cookie_size < 2) {      /* the container only says rate and channels */
            uint64_t bits = (uint64_t)2 << 35 | (uint64_t)15 << 31 | (uint64_t)(rate & 0xffffff) << 7 | (channels == 8 ? 7 : channels & 15) << 3;
            for (int i = 0; i < 5; i++) made[i] = (uint8_t)(bits >> (32 - 8 * i));
            cookie = made, cookie_size = 5;
        }
        if (!(c->aac = aac_open(cookie, cookie_size, &why))) return refuse(c, why, err);
        aac_format(c->aac, &c->rate, &c->channels);
        longest = AAC_FRAME;
    } else if (format == UV_ALAC) {
        if (!(c->alac = alac_open(cookie, cookie_size))) return refuse(c, "Apple Lossless with a damaged header", err);
        alac_format(c->alac, &c->rate, &c->channels, &longest);
    } else if (format == UV_FLAC) {
        if (cookie_size != 34 || !(c->flac = flac_open(cookie))) return refuse(c, "FLAC with a damaged header", err);
        flac_format(c->flac, &c->rate, &c->channels, &longest);
    } else if (format == UV_MP3) c->mp3 = mp3_open(), longest = MP3_FRAME;
    else if (format == UV_OPUS) {
        if (!(c->opus = opus_open(rate, channels))) return refuse(c, "Opus with another rate or number of channels than there are", err);
        longest = UV_ROOM;
    } else return refuse(c, "unknown", err);
    c->samples = uv_alloc((size_t)longest * (c->channels > AAC_CHANNELS ? c->channels : AAC_CHANNELS) * sizeof(float));
    return c;
}

const float *uv_codec_decode(uv_codec *c, const void *packet, size_t size, uint32_t packet_frames, size_t *frames, uv_error *err) {
    int n = -1;
    size_t used;
    uint32_t rate = c->rate, channels = c->channels;
    const char *why = NULL;
    (void)packet_frames;
    *frames = 0;
    if (c->aac) n = aac_decode(c->aac, packet, size, c->samples, &why), aac_format(c->aac, &rate, &channels);
    else if (c->alac) n = alac_decode(c->alac, packet, size, c->samples);
    else if (c->flac) n = flac_decode(c->flac, packet, size, c->samples, &used);
    else if (c->mp3) n = mp3_decode(c->mp3, packet, size, c->samples, &used, &rate, &channels);
    else if (c->opus) n = opus_packet(c->opus, packet, size, c->samples, UV_ROOM);
    if (n < 0) return uv_fail(err, UV_ERR_FORMAT, "audio decode failed: %s", why ? why : "damaged packet"), NULL;
    if (!c->channels) c->channels = channels;       /* AAC that says it only in its packets */
    if (n && (rate != c->rate || channels != c->channels)) return uv_fail(err, UV_ERR_FORMAT, "media file changes audio format mid-stream"), NULL;
    *frames = (size_t)n;
    return c->samples;
}

void uv_codec_format(const uv_codec *c, uint32_t *rate, uint32_t *channels) { *rate = c->rate, *channels = c->channels; }

void uv_codec_close(uv_codec *c) {
    if (c) aac_close(c->aac), alac_close(c->alac), flac_close(c->flac), mp3_close(c->mp3), opus_close(c->opus), free(c->samples);
    free(c);
}
