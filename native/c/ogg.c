/* Ogg files with Opus, Vorbis or FLAC. Every page is checked before anything is decoded: Telegram leaves out the
 * end-of-stream flag, so completeness is judged by checksums, page numbers and packet ends instead. */
#include "uv_internal.h"
#include <AudioToolbox/AudioToolbox.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

#define BAD(why) return uv_fail(err, UV_ERR_FORMAT, "invalid OGG: " why)
#define PAGE_MAX (27 + 255 + 255 * 255)

typedef struct { uint8_t raw[PAGE_MAX]; uint32_t serial, sequence, lacings; uint8_t flags; int64_t granule; const uint8_t *lacing, *body; size_t size; } Page;
enum { CONTINUED = 1, FIRST = 2, LAST = 4 };

static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* Reads through one buffer, which is what makes small pages cheap. */
typedef struct { int fd; int64_t at; size_t from, to; uint8_t data[1 << 18]; } Reader;
static size_t take(Reader *r, void *out, size_t n) {
    size_t done = 0;
    while (done < n) {
        if (r->from == r->to) {
            ssize_t got = pread(r->fd, r->data, sizeof r->data, r->at);
            if (got <= 0) break;
            r->from = 0, r->to = (size_t)got, r->at += got;
        }
        size_t part = r->to - r->from < n - done ? r->to - r->from : n - done;
        memcpy((uint8_t *)out + done, r->data + r->from, part);
        r->from += part, done += part;
    }
    return done;
}

/* *end is set at a clean end of the file. */
static bool next_page(Reader *r, Page *p, bool *end, uv_error *err) {
    size_t got = take(r, p->raw, 27);
    *end = got == 0;
    if (*end) return true;
    if (got < 27) BAD("truncated page header");
    if (memcmp(p->raw, "OggS", 4) || p->raw[4] || p->raw[5] & ~7) BAD("unsupported or corrupt page header");
    p->lacings = p->raw[26];
    p->lacing = p->raw + 27;
    if (take(r, p->raw + 27, p->lacings) < p->lacings) BAD("truncated segment table");
    p->body = p->lacing + p->lacings;
    p->size = 0;
    for (uint32_t i = 0; i < p->lacings; i++) p->size += p->lacing[i];
    if (take(r, p->raw + 27 + p->lacings, p->size) < p->size) BAD("truncated page payload");
    p->flags = p->raw[5];
    p->granule = (int64_t)(le32(p->raw + 6) | (uint64_t)le32(p->raw + 10) << 32);
    p->serial = le32(p->raw + 14);
    p->sequence = le32(p->raw + 18);
    return true;
}

static bool check_pages(int fd, uv_error *err) {
    typedef struct { uint32_t serial, sequence; bool open; } Stream;
    uint32_t table[256];
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t crc = i << 24;
        for (int k = 0; k < 8; k++) crc = crc & 0x80000000u ? crc << 1 ^ 0x04c11db7u : crc << 1;
        table[i] = crc;
    }
    Reader *r = uv_alloc(sizeof *r);
    Page *p = uv_alloc(sizeof *p);
    Stream *streams = NULL;
    size_t count = 0;
    bool ok = true, end = false;
    r->fd = fd;
    while (ok && (ok = next_page(r, p, &end, err)) && !end) {
        uint32_t wanted = le32(p->raw + 22), crc = 0;
        size_t i = 0;
        memset(p->raw + 22, 0, 4);
        for (const uint8_t *b = p->raw, *e = p->body + p->size; b < e; b++) crc = crc << 8 ^ table[(crc >> 24 ^ *b) & 255];
        while (i < count && streams[i].serial != p->serial) i++;
        if (i < count ? p->sequence != streams[i].sequence + 1 || (p->flags & CONTINUED) != streams[i].open : 0)
            ok = uv_fail(err, UV_ERR_FORMAT, "invalid OGG: missing page or broken packet continuation");
        else if (i == count && p->flags & CONTINUED) ok = uv_fail(err, UV_ERR_FORMAT, "invalid OGG: input starts with an incomplete packet");
        else if (crc != wanted) ok = uv_fail(err, UV_ERR_FORMAT, "invalid OGG: page checksum mismatch");
        else {
            if (i == count) streams = uv_grow(streams, ++count * sizeof *streams);
            streams[i] = (Stream){p->serial, p->sequence, p->lacings && p->lacing[p->lacings - 1] == 255};
        }
    }
    for (size_t i = 0; ok && i < count; i++)
        if (streams[i].open) ok = uv_fail(err, UV_ERR_FORMAT, "invalid OGG: audio ends with an incomplete packet");
    free(streams), free(p), free(r);
    return ok;
}

enum { NONE, OPUS, VORBIS, FLAC };
typedef struct {
    int kind;
    uint32_t headers, channels, rate;       /* headers: how many are still to come */
    size_t skip;                            /* frames to drop at the start */
    int64_t position;                       /* granule at the end of the last page, or -1 */
    uv_codec *codec;
    uv_vorbis *vorbis;
    float *page;                            /* what one page decoded to */
    size_t frames, cap;
} Track;

static int kind_of(const uint8_t *p, size_t n) {
    if (n >= 19 && !memcmp(p, "OpusHead", 8) && p[8] < 16) return OPUS;
    if (n >= 30 && !memcmp(p, "\1vorbis", 7)) return VORBIS;
    if (n >= 51 && !memcmp(p, "\177FLAC", 5) && !memcmp(p + 9, "fLaC", 4)) return FLAC;
    return NONE;
}

static bool begin(Track *t, const uint8_t *p, size_t n, uv_error *err) {
    t->position = -1;
    if (t->kind == OPUS) {
        t->channels = p[9], t->rate = 48000, t->skip = p[10] | (size_t)p[11] << 8, t->headers = 1;
        if (t->channels < 1 || t->channels > 2) return uv_fail(err, UV_ERR_FORMAT, "no decoder for this audio codec: opus: unsupported number of channels");
        return (t->codec = uv_codec_open(kAudioFormatOpus, 48000, t->channels, 0, NULL, 0, err)) != NULL;
    }
    if (t->kind == VORBIS) {
        t->headers = 2, t->vorbis = uv_vorbis_open();
        if (!uv_vorbis_header(t->vorbis, p, n, err)) return false;
        uv_vorbis_format(t->vorbis, &t->rate, &t->channels);
        return true;
    }
    const uint8_t *info = p + 17;           /* STREAMINFO after its 4-byte block header */
    t->headers = (uint32_t)p[7] << 8 | p[8];
    t->rate = (uint32_t)info[10] << 12 | (uint32_t)info[11] << 4 | info[12] >> 4;
    t->channels = (info[12] >> 1 & 7) + 1u;
    return (t->codec = uv_codec_open(kAudioFormatFLAC, t->rate, t->channels, (uint32_t)info[2] << 8 | info[3], info, 34, err)) != NULL;
}

static uint32_t flac_frames(const uint8_t *p, size_t n) {
    if (n < 6 || p[0] != 0xff || (p[1] & 0xfc) != 0xf8) return 0;
    uint32_t code = p[2] >> 4;
    if (code == 1) return 192;
    if (code >= 2 && code <= 5) return 576u << (code - 2);
    if (code >= 8) return 256u << (code - 8);
    size_t at = 4;                          /* after the coded frame number */
    for (uint8_t lead = p[4]; lead & 0x80; lead <<= 1) at++;
    if (!(p[4] & 0x80)) at++;
    if (code == 6) return at < n ? p[at] + 1u : 0;
    return code == 7 && at + 1 < n ? ((uint32_t)p[at] << 8 | p[at + 1]) + 1u : 0;
}

static bool decode(Track *t, const uint8_t *p, size_t n, int64_t granule, bool last, uv_error *err) {
    if (t->headers) {
        t->headers--;
        return t->kind == VORBIS ? uv_vorbis_header(t->vorbis, p, n, err) : true;
    }
    size_t frames;
    const float *pcm;
    if (t->kind == VORBIS) pcm = uv_vorbis_decode(t->vorbis, p, n, granule, last, &frames, err);
    else {
        uint32_t length = t->kind == OPUS ? uv_opus_frames(p, n) : flac_frames(p, n);
        if (!length) return uv_fail(err, UV_ERR_FORMAT, "audio decode failed: damaged %s packet", t->kind == OPUS ? "Opus" : "FLAC");
        pcm = uv_codec_decode(t->codec, p, n, length, &frames, err);
    }
    if (!pcm) return false;
    size_t need = (t->frames + frames) * t->channels;
    if (need > t->cap) t->page = uv_grow(t->page, (t->cap = need * 2) * sizeof(float));
    memcpy(t->page + t->frames * t->channels, pcm, frames * t->channels * sizeof(float));
    t->frames += frames;
    return true;
}

static bool finish_page(Track *t, const Page *p, bool ended, uv_out *out, uv_error *err) {
    size_t frames = t->frames, from = t->skip < frames ? t->skip : frames;
    if (t->kind != VORBIS && ended && p->flags & LAST && p->granule >= 0) {   /* libvorbis does this by itself */
        /* Only the last page may hold more than it counts: the rest is padding. */
        int64_t extra = (t->position > 0 ? t->position : 0) + (int64_t)frames - p->granule;
        if (extra > 0) frames = (size_t)extra < frames - from ? frames - (size_t)extra : from;
    }
    if (ended && p->granule >= 0) t->position = p->granule;
    t->skip -= from < t->skip ? from : t->skip;
    t->frames = 0;
    return frames == from || uv_out_push(out, t->page + from * t->channels, frames - from, err);
}

static bool decode_track(int fd, uv_out *out, uv_error *err) {
    Reader *r = uv_alloc(sizeof *r);
    Page *p = uv_alloc(sizeof *p);
    Track t = {0};
    uint32_t serial = 0;
    uint8_t *packet = NULL, *head = NULL;
    size_t held = 0, cap = 0, head_size = 0;
    bool ok = true, end = false, started = false;
    r->fd = fd;
    while (ok && (ok = next_page(r, p, &end, err)) && !end) {
        if (p->flags & FIRST) {
            if (started) {
                ok = uv_fail(err, UV_ERR_FORMAT, "chained audio streams are not supported");
                break;
            }
            int kind = p->lacings ? kind_of(p->body, p->size) : NONE;
            if (kind && (!t.kind || p->serial < serial)) {
                t.kind = kind, serial = p->serial;
                head = uv_grow(head, head_size = p->size);
                memcpy(head, p->body, p->size);
            }
            continue;
        }
        if (!started) {
            started = true;
            if (!t.kind) ok = uv_fail(err, UV_ERR_FORMAT, "media file has no audio track");
            else ok = begin(&t, head, head_size, err) && uv_out_format(out, t.rate, t.channels, err);
            if (!ok) break;
        }
        if (p->serial != serial) continue;
        const uint8_t *body = p->body;
        uint32_t final = p->lacings;            /* the last lacing that ends a packet */
        while (final && p->lacing[final - 1] == 255) final--;
        for (uint32_t i = 0; ok && i < p->lacings; i++) {
            uint8_t size = p->lacing[i];
            if (held + size > cap) packet = uv_grow(packet, cap = (held + size) * 2);
            memcpy(packet + held, body, size);
            held += size, body += size;
            if (size == 255) continue;
            bool closes = i + 1 == final;
            ok = decode(&t, packet, held, closes ? p->granule : -1, closes && p->flags & LAST, err);
            held = 0;
        }
        if (ok) ok = finish_page(&t, p, final > 0, out, err);
    }
    if (ok && !started) ok = uv_fail(err, UV_ERR_FORMAT, "media file has no audio track");
    uv_codec_close(t.codec);
    uv_vorbis_close(t.vorbis);
    free(t.page), free(packet), free(head), free(p), free(r);
    return ok;
}

int uv_ogg_decode(int fd, uv_out *out, uv_error *err) {
    uint8_t magic[4];
    struct stat st;
    if (pread(fd, magic, 4, 0) != 4 || memcmp(magic, "OggS", 4)) return 0;
    if (fstat(fd, &st)) return uv_fail_errno(err, errno), -1;
    if ((uint64_t)st.st_size > UV_MAX_BYTES) return uv_fail(err, UV_ERR_FORMAT, "invalid OGG: input exceeds the 2 GB limit"), -1;
    return check_pages(fd, err) && decode_track(fd, out, err) ? 1 : -1;
}
