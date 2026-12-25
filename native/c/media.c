/* Media files on Linux and Windows: MP3, AAC (ADTS), FLAC, AIFF, CAF, MP4 and QuickTime. What the containers hold goes to the
 * decoders in codecs.c; PCM is read here. A damaged or cut-off file is an error, as it always was. */
#include "codecs.h"

/* ---- The file: pieces of it through one buffer ---- */

typedef struct { int fd; int64_t size, from; size_t held, cap; uint8_t *data; } File;

/* `n` bytes at `at`, valid until the next call; NULL past the end or when it cannot be read. */
static const uint8_t *view(File *f, int64_t at, size_t n) {
    if (at < 0 || at > f->size || (uint64_t)(f->size - at) < n) return NULL;
    if (at < f->from || at + (int64_t)n > f->from + (int64_t)f->held) {
        size_t want = n > 1 << 18 ? n : 1 << 18;
        if (f->size - at < (int64_t)want) want = (size_t)(f->size - at);
        if (want + 8 > f->cap) f->data = uv_grow(f->data, f->cap = want + 8);
        size_t got = 0;
        for (ssize_t part; got < want && (part = uv_pread(f->fd, f->data + got, want - got, at + (int64_t)got)) > 0;) got += (size_t)part;
        f->from = at, f->held = got;
        if (got < n) return NULL;
    }
    return f->data + (at - f->from);
}
static bool cut_off(uv_error *err) { return uv_fail(err, UV_ERR_FORMAT, "could not read media: the file is damaged or cut off"); }

/* ---- One sound: packets or PCM, to the output ---- */

enum { PCM = 1 };
typedef struct {
    uint32_t format, rate, channels;                /* format: PCM or one of UV_... */
    uint32_t bytes;                                 /* PCM: of a sample */
    bool little, real, natural;                     /* natural: from 0 up */
    char law;                                       /* 'a' or 'u' */
    const uint8_t *cookie;
    size_t cookie_size;
    int64_t skip, count;                            /* frames at `time` per second; count -1: all */
    uint32_t time;
} Sound;
typedef struct { Sound s; uv_codec *codec; uv_out *out; float *samples; size_t cap; int64_t skip, left; bool ready; } Player;

static bool scaled(int64_t *v, uint32_t to, uint32_t from) {
    if (*v < 0 || to == from || !from) return true;
    *v = (int64_t)((double)*v * to / from + 0.5);
    return true;
}
static bool player_open(Player *p, const Sound *s, uv_out *out, uv_error *err) {
    *p = (Player){.s = *s, .out = out};
    if (s->format != PCM && !(p->codec = uv_codec_open(s->format, s->rate, s->channels, 0, s->cookie, s->cookie_size, err))) return false;
    if (s->format == PCM && (!s->channels || s->channels > 64)) return uv_fail(err, UV_ERR_FORMAT, "audio track has no channels");
    if (p->codec) uv_codec_format(p->codec, &p->s.rate, &p->s.channels);
    p->skip = s->skip, p->left = s->count;
    /* HE-AAC counts at twice the rate of the part that is decoded. */
    return scaled(&p->skip, p->s.rate, s->time) && scaled(&p->left, p->s.rate, s->time);
}
static void player_close(Player *p) { uv_codec_close(p->codec), free(p->samples); }
static bool player_done(const Player *p) { return !p->left; }

static bool play(Player *p, const float *samples, size_t frames, uv_error *err) {
    if (!p->ready && !(p->ready = uv_out_format(p->out, p->s.rate, p->s.channels, err))) return false;
    int64_t from = p->skip < (int64_t)frames ? p->skip : (int64_t)frames, n = (int64_t)frames - from;
    p->skip -= from;
    if (p->left >= 0) n = n < p->left ? n : p->left, p->left -= n;
    return !n || uv_out_push(p->out, samples + (size_t)from * p->s.channels, (size_t)n, err);
}

static float companded(uint8_t v, char law) {       /* G.711 */
    int x, e;
    if (law == 'u') {
        v = (uint8_t)~v, e = v >> 4 & 7, x = (((v & 15) << 3 | 0x84) << e) - 0x84;
        return (float)(v & 0x80 ? -x : x) / 32768.0f;
    }
    v ^= 0x55, e = v >> 4 & 7, x = (v & 15) << 4 | 8;
    if (e) x = (x | 0x100) << (e - 1);
    return (float)(v & 0x80 ? x : -x) / 32768.0f;
}
static bool play_pcm(Player *p, const uint8_t *in, size_t size, uv_error *err) {
    uint32_t bytes = p->s.bytes;
    size_t n = size / bytes;
    if (n > p->cap) p->samples = uv_grow(p->samples, (p->cap = n) * sizeof(float));
    for (size_t i = 0; i < n; i++, in += bytes) {
        uint64_t v = 0;
        for (uint32_t k = 0; k < bytes; k++) v |= (uint64_t)in[p->s.little ? bytes - 1 - k : k] << (56 - 8 * k);
        if (p->s.law) p->samples[i] = companded(*in, p->s.law);
        else if (p->s.real && bytes == 8) {
            double d;
            memcpy(&d, &v, 8);
            p->samples[i] = (float)d;
        } else if (p->s.real) {
            uint32_t half = (uint32_t)(v >> 32);
            memcpy(&p->samples[i], &half, 4);
        } else p->samples[i] = (float)(int32_t)((uint32_t)(v >> 32) ^ (p->s.natural ? 0x80000000u : 0)) / 2147483648.0f;
    }
    return play(p, p->samples, n / p->s.channels, err);
}
static bool play_packet(Player *p, const uint8_t *data, size_t size, uv_error *err) {
    size_t frames;
    if (!size) return true;
    const float *samples = uv_codec_decode(p->codec, data, size, 0, &frames, err);
    if (!samples) return false;
    if (!p->ready) uv_codec_format(p->codec, &p->s.rate, &p->s.channels);
    return !frames || play(p, samples, frames, err);
}
/* PCM from one place in the file. */
static bool play_range(Player *p, File *f, int64_t at, int64_t bytes, uv_error *err) {
    int64_t frame = (int64_t)p->s.bytes * p->s.channels, step = 65536 / frame ? 65536 / frame * frame : frame;
    for (bytes -= bytes % frame; bytes && !player_done(p);) {
        int64_t n = bytes < step ? bytes : step;
        const uint8_t *data = view(f, at, (size_t)n);
        if (!data) return cut_off(err);
        if (!play_pcm(p, data, (size_t)n, err)) return false;
        at += n, bytes -= n;
    }
    return true;
}

static bool known_pcm(Sound *s, uint32_t bits, bool real, bool little, uv_error *err) {
    s->format = PCM, s->bytes = (bits + 7) / 8, s->real = real, s->little = little;
    if (!bits || s->bytes > 8 || (real ? bits != 32 && bits != 64 : s->bytes > 4)) return uv_fail(err, UV_ERR_FORMAT, "no decoder for this audio codec: %u-bit PCM", bits);
    return true;
}
static bool unknown(uint32_t name, uv_error *err) {
    char text[5] = {(char)(name >> 24), (char)(name >> 16), (char)(name >> 8), (char)name, 0};
    for (int i = 0; i < 4; i++) if (text[i] < 32 || text[i] > 126) text[i] = '?';
    return uv_fail(err, UV_ERR_FORMAT, "no decoder for this audio codec: '%s'", text);
}
#define NAME(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

/* The names of codecs that AIFF, CAF and QuickTime share. False: none of them. */
static bool named(Sound *s, uint32_t name, uint32_t bits, uv_error *err, bool *ok) {
    *ok = true;
    switch (name) {
    case NAME('N', 'O', 'N', 'E'): case NAME('t', 'w', 'o', 's'): *ok = known_pcm(s, bits, false, false, err); return true;
    case NAME('s', 'o', 'w', 't'): *ok = known_pcm(s, bits, false, true, err); return true;
    case NAME('r', 'a', 'w', ' '): *ok = known_pcm(s, bits, false, false, err), s->natural = bits <= 8; return true;
    case NAME('i', 'n', '2', '4'): *ok = known_pcm(s, 24, false, s->little, err); return true;
    case NAME('4', '2', 'n', 'i'): *ok = known_pcm(s, 24, false, true, err); return true;
    case NAME('i', 'n', '3', '2'): *ok = known_pcm(s, 32, false, s->little, err); return true;
    case NAME('2', '3', 'n', 'i'): *ok = known_pcm(s, 32, false, true, err); return true;
    case NAME('f', 'l', '3', '2'): case NAME('F', 'L', '3', '2'): *ok = known_pcm(s, 32, true, s->little, err); return true;
    case NAME('f', 'l', '6', '4'): case NAME('F', 'L', '6', '4'): *ok = known_pcm(s, 64, true, s->little, err); return true;
    case NAME('u', 'l', 'a', 'w'): case NAME('U', 'L', 'A', 'W'): *ok = known_pcm(s, 8, false, false, err), s->law = 'u'; return true;
    case NAME('a', 'l', 'a', 'w'): case NAME('A', 'L', 'A', 'W'): *ok = known_pcm(s, 8, false, false, err), s->law = 'a'; return true;
    default: return false;
    }
}

/* What an ES descriptor holds: the kind of codec and its config. */
static uint32_t descriptor(const uint8_t **p, const uint8_t *end, uint32_t *size) {
    uint32_t tag = *p < end ? *(*p)++ : 0, n = 0;
    for (int i = 0; i < 4 && *p < end; i++) {
        uint8_t v = *(*p)++;
        n = n << 7 | (v & 127);
        if (!(v & 128)) break;
    }
    *size = (size_t)(end - *p) < n ? (uint32_t)(end - *p) : n;
    return tag;
}
static bool es_descriptor(Sound *s, const uint8_t *p, size_t size, uv_error *err) {
    const uint8_t *end = p + size;
    uint32_t n, kind = 0;
    if (descriptor(&p, end, &n) == 3 && end - p >= 3) {
        uint8_t flags = p[2];
        p += 3 + (flags & 0x80 ? 2 : 0);
        if (flags & 0x40 && p < end) p += 1 + *p;
        if (flags & 0x20) p += 2;
        if (p < end && descriptor(&p, end, &n) == 4 && end - p >= 13) {
            kind = *p, p += 13;
            if (p < end && descriptor(&p, end, &n) == 5) s->cookie = p, s->cookie_size = n;
        }
    }
    if (kind == 0x69 || kind == 0x6b) s->format = UV_MP3;
    else if (kind == 0x40 || (kind >= 0x66 && kind <= 0x68)) s->format = UV_AAC;
    else return uv_fail(err, UV_ERR_FORMAT, "no decoder for this audio codec: MPEG-4 object type 0x%02x", kind);
    return true;
}

/* ---- MP3, AAC and FLAC as they are ---- */

/* The start of the sound after ID3 tags, and its end before those at the end. */
static int64_t untagged(File *f, int64_t *end) {
    int64_t at = 0;
    const uint8_t *p;
    while ((p = view(f, at, 10)) && !memcmp(p, "ID3", 3)) at += 10 + ((int64_t)(p[6] & 127) << 21 | (p[7] & 127) << 14 | (p[8] & 127) << 7 | (p[9] & 127)) + (p[5] & 16 ? 10 : 0);
    *end = f->size;
    if (*end - at > 128 && (p = view(f, *end - 128, 3)) && !memcmp(p, "TAG", 3)) *end -= 128;
    if (*end - at > 32 && (p = view(f, *end - 32, 32)) && !memcmp(p, "APETAGEX", 8)) {
        int64_t n = (int64_t)((uint32_t)p[12] | (uint32_t)p[13] << 8 | (uint32_t)p[14] << 16 | (uint32_t)p[15] << 24) + (p[23] & 0x80 ? 32 : 0);
        if (n < *end - at) *end -= n;
    }
    return at;
}

static bool mp3_header(const uint8_t *p) { return p[0] == 0xff && (p[1] & 0xe0) == 0xe0 && (p[1] & 0x18) != 8 && (p[1] & 6) && (p[2] & 0xf0) != 0xf0 && (p[2] & 12) != 12; }

static bool mp3_file(File *f, uv_out *out, uv_error *err) {
    enum { WINDOW = 1 << 14, DELAY = 529 };          /* DELAY: of every MP3 decoder; the tag does not count it */
    float samples[MP3_FRAME * 2];
    int64_t end, at = untagged(f, &end), skip = 0, left = -1;
    if (uv_mp3_trim(f->fd, &skip, &left)) skip += DELAY;
    Mp3 *m = mp3_open();
    bool ok = true, first = true;
    while (ok && at < end && left) {
        size_t n = end - at < WINDOW ? (size_t)(end - at) : WINDOW, used;
        uint32_t rate, channels;
        const uint8_t *data = view(f, at, n);
        if (!data) {
            ok = cut_off(err);
            break;
        }
        bool table = false;                         /* a first frame that only says how long the file is */
        for (size_t i = 13; first && n > 200 && i <= 36; i++) table = table || !memcmp(data + i, "Xing", 4) || !memcmp(data + i, "Info", 4) || !memcmp(data + i, "VBRI", 4);
        int frames = mp3_decode(m, data, n, samples, &used, &rate, &channels);
        if (!used) break;
        at += (int64_t)used;
        if (!frames) continue;
        first = false;
        if (table) continue;
        int64_t from = skip < frames ? skip : frames, count = left >= 0 && left < frames - from ? left : frames - from;
        skip -= from;
        if (left >= 0) left -= count;
        ok = uv_out_format(out, rate, channels, err) && (!count || uv_out_push(out, samples + from * channels, (size_t)count, err));
    }
    mp3_close(m);
    return ok;
}

static bool adts_file(File *f, uv_out *out, uv_error *err) {
    int64_t end, at = untagged(f, &end);
    Player p = {0};
    bool ok = true;
    while (ok && at < end) {
        const uint8_t *h = view(f, at, 7);
        if (!h || h[0] != 0xff || (h[1] & 0xf6) != 0xf0) ok = cut_off(err);
        if (!ok) break;
        uint32_t size = (h[3] & 3u) << 11 | (uint32_t)h[4] << 3 | h[5] >> 5, head = h[1] & 1 ? 7 : 9, blocks = h[6] & 3, rate = h[2] >> 2 & 15, layout = (h[2] & 1u) << 2 | h[3] >> 6;
        const uint8_t config[2] = {(uint8_t)(((h[2] >> 6) + 1) << 3 | rate >> 1), (uint8_t)(rate << 7 | layout << 3)};
        if (blocks) ok = uv_fail(err, UV_ERR_FORMAT, "no decoder for this audio codec: AAC with several blocks in a frame");
        else if (size < head) ok = cut_off(err);
        else if (!p.out) ok = player_open(&p, &(Sound){.format = UV_AAC, .cookie = config, .cookie_size = 2, .count = -1}, out, err);
        const uint8_t *data = ok ? view(f, at, size) : NULL;
        if (ok) ok = data ? play_packet(&p, data + head, size - head, err) : cut_off(err);
        at += size;
    }
    player_close(&p);
    return ok;
}

static bool flac_file(File *f, uv_out *out, uv_error *err) {
    int64_t end, at = untagged(f, &end) + 4;
    uint8_t info[34];
    const uint8_t *p;
    bool last = false, known = false, ok = true;
    while (!last) {
        if (!(p = view(f, at, 4))) return cut_off(err);
        uint32_t size = be32(p) & 0xffffff, kind = p[0] & 127;
        last = p[0] >> 7, at += 4;
        if (kind == 0 && size >= 34) {
            if (!(p = view(f, at, 34))) return cut_off(err);
            memcpy(info, p, 34), known = true;
        }
        at += size;
    }
    Flac *flac = known ? flac_open(info) : NULL;
    if (!flac) return uv_fail(err, UV_ERR_FORMAT, "no decoder for this audio codec: FLAC with a damaged header");
    uint32_t rate, channels, longest;
    flac_format(flac, &rate, &channels, &longest);
    uint64_t total = (uint64_t)(info[13] & 15) << 32 | be32(info + 14), done = 0;
    size_t most = (size_t)longest * channels * 5 + 1024;    /* more than a frame that is not compressed at all */
    float *samples = uv_alloc((size_t)longest * channels * sizeof(float));
    ok = uv_out_format(out, rate, channels, err);
    while (ok && at < end && !(total && done >= total)) {
        size_t n = end - at < (int64_t)most ? (size_t)(end - at) : most, used;
        const uint8_t *data = view(f, at, n);
        int frames = data ? flac_decode(flac, data, n, samples, &used) : -1;
        if (frames < 0) ok = cut_off(err);
        else ok = uv_out_push(out, samples, (size_t)frames, err), at += (int64_t)used, done += (uint64_t)frames;
    }
    if (ok && done < total) ok = cut_off(err);
    free(samples), flac_close(flac);
    return ok;
}

/* ---- AIFF and CAF ---- */

static bool aiff_file(File *f, uv_out *out, uv_error *err) {
    const uint8_t *p = view(f, 0, 12);
    bool extended = p && !memcmp(p + 8, "AIFC", 4), described = false;
    Sound s = {.count = -1};
    int64_t data = 0, bytes = 0, frames = 0;
    for (int64_t at = 12; (p = view(f, at, 8)) && !(described && data);) {
        int64_t size = be32(p + 4), body = at + 8;
        if (!memcmp(p, "COMM", 4)) {
            uint32_t n = size < 22 ? 18 : 22, bits, name = NAME('N', 'O', 'N', 'E');
            if (size < 18 || !(p = view(f, body, n))) return cut_off(err);
            s.channels = be16(p), frames = be32(p + 2), bits = be16(p + 6);
            int exponent = (int)(be16(p + 8) & 0x7fff) - 16383 - 31;
            uint32_t top = be32(p + 10);
            s.rate = exponent > 0 || exponent < -31 ? 0 : top >> -exponent;
            if (extended && n == 22) name = be32(p + 18);
            bool ok;
            if (!named(&s, name, bits, err, &ok)) return unknown(name, err);
            if (!ok) return false;
            described = true;
        } else if (!memcmp(p, "SSND", 4)) {
            if (size < 8 || !(p = view(f, body, 8))) return cut_off(err);
            data = body + 8 + be32(p), bytes = size - 8 - be32(p);
        }
        at = body + size + (size & 1);
    }
    if (!described || !s.channels) return uv_fail(err, UV_ERR_FORMAT, "audio track is missing codec parameters");
    if (frames && !data) return cut_off(err);
    if (bytes > frames * s.bytes * s.channels) bytes = frames * s.bytes * s.channels;
    Player player;
    bool ok = player_open(&player, &s, out, err) && play_range(&player, f, data, bytes, err);
    player_close(&player);
    return ok;
}

static bool varint(const uint8_t **p, const uint8_t *end, uint32_t *v) {
    *v = 0;
    while (*p < end) {
        uint8_t b = *(*p)++;
        *v = *v << 7 | (b & 127);
        if (!(b & 128)) return true;
    }
    return false;
}
static bool caf_file(File *f, uv_out *out, uv_error *err) {
    Sound s = {.count = -1};
    const uint8_t *p;
    int64_t data = 0, bytes = 0, table = 0, table_size = 0;
    uint32_t name = 0, flags = 0, bits = 0, packet = 0;
    uint8_t *cookie = NULL, *sizes = NULL;
    size_t cookie_size = 0;
    for (int64_t at = 8; (p = view(f, at, 12));) {
        int64_t size = (int64_t)be64(p + 4), body = at + 12;
        bool sound = !memcmp(p, "data", 4);
        if (size < 0 && sound) size = f->size - body;       /* not closed: until the end */
        if (size < 0 || size > f->size - body) {
            free(cookie);
            return cut_off(err);
        }
        if (!memcmp(p, "desc", 4) && size >= 32 && (p = view(f, body, 32))) {
            double rate;
            uint64_t v = be64(p);
            memcpy(&rate, &v, 8);
            s.rate = rate >= 1 && rate < 1e7 ? (uint32_t)rate : 0;
            name = be32(p + 8), flags = be32(p + 12), packet = be32(p + 16), s.channels = be32(p + 24), bits = be32(p + 28);
        } else if (sound) data = body + 4, bytes = size - 4;
        else if (!memcmp(p, "pakt", 4) && size >= 24) table = body, table_size = size;
        else if (!memcmp(p, "kuki", 4) && size && size < 1 << 16 && (p = view(f, body, (size_t)size))) cookie = uv_grow(cookie, (size_t)size), memcpy(cookie, p, cookie_size = (size_t)size);
        at = body + size;
    }
    bool ok = name && s.rate ? true : uv_fail(err, UV_ERR_FORMAT, "audio track is missing codec parameters"), pcm = false;
    s.cookie = cookie, s.cookie_size = cookie_size, s.time = s.rate, s.little = flags & 2;
    if (ok && name == NAME('l', 'p', 'c', 'm')) pcm = true, ok = known_pcm(&s, packet && s.channels && packet / s.channels * 8 > bits ? packet / s.channels * 8 : bits, flags & 1, s.little, err);
    else if (ok && !(pcm = named(&s, name, bits, err, &ok))) {
        if (name == UV_AAC) {
            if (cookie_size && *cookie == 3) ok = es_descriptor(&s, cookie, cookie_size, err);
            s.format = UV_AAC;
        } else if (name == UV_ALAC || name == UV_MP3 || name == UV_OPUS) s.format = name;
        else if (name == UV_FLAC && cookie_size >= 34) s.format = UV_FLAC, s.cookie = cookie + cookie_size - 34, s.cookie_size = 34;
        else ok = unknown(name, err);
    }
    if (ok && !data) ok = uv_fail(err, UV_ERR_FORMAT, "media file has no audio track");
    Player player = {0};
    if (ok && table && !pcm && (p = view(f, table, 24))) {
        s.count = (int64_t)be64(p + 8), s.skip = (int32_t)be32(p + 16);
        if (s.count <= 0) s.count = -1;
        if (s.skip < 0) s.skip = 0;
    }
    ok = ok && player_open(&player, &s, out, err);
    if (ok && pcm) ok = play_range(&player, f, data, bytes, err);
    else if (ok) {
        int64_t packets = 0, at = data;
        if (table_size > 1 << 28 || !table || !(p = view(f, table, (size_t)table_size))) ok = cut_off(err);
        if (ok) packets = (int64_t)be64(p), sizes = uv_alloc((size_t)table_size), memcpy(sizes, p, (size_t)table_size);
        const uint8_t *next = sizes + 24, *end = sizes + table_size;
        bool own_frames = false;
        if (ok) own_frames = (p = view(f, 20, 32)) && !be32(p + 20);        /* 'desc' always comes first */
        for (int64_t i = 0; ok && i < packets && !player_done(&player); i++) {
            uint32_t size = packet, frames;
            if ((!packet && !varint(&next, end, &size)) || (own_frames && !varint(&next, end, &frames)) || at + size > data + bytes || !(p = view(f, at, size))) ok = cut_off(err);
            else ok = play_packet(&player, p, size, err), at += size;
        }
    }
    player_close(&player), free(cookie), free(sizes);
    return ok;
}

/* ---- MP4 and QuickTime ---- */

typedef struct { const uint8_t *p, *end; } Span;
static size_t length(Span s) { return (size_t)(s.end - s.p); }
/* Takes the next box from `in`. */
static bool next_box(Span *in, uint32_t *type, Span *body) {
    if (length(*in) < 8) return false;
    uint64_t size = be32(in->p), head = 8;
    *type = be32(in->p + 4);
    if (size == 1 && length(*in) >= 16) size = be64(in->p + 8), head = 16;
    else if (!size) size = length(*in);
    if (size < head || size > length(*in)) return false;
    *body = (Span){in->p + head, in->p + size};
    in->p += size;
    return true;
}
static Span box(Span in, uint32_t type) {
    uint32_t t;
    for (Span body; next_box(&in, &t, &body);)
        if (t == type) return body;
    return (Span){NULL, NULL};
}
#define BOX(in, a, b, c, d) box(in, NAME(a, b, c, d))

typedef struct { Span table, sizes, runs, chunks; bool wide; uint32_t id, movie_time, time; Sound sound; int64_t frames; uint32_t default_size; } Track;

static bool sound_entry(Track *t, Span entry, uint32_t name, uv_error *err) {
    Sound *s = &t->sound;
    if (length(entry) < 28) return cut_off(err);
    const uint8_t *p = entry.p;
    uint32_t version = be16(p + 8), bits = be16(p + 18);
    size_t head = 28;
    s->channels = be16(p + 16), s->rate = be32(p + 24) >> 16;
    if (version == 1) head = 44;
    else if (version == 2 && length(entry) >= 64) {
        double rate;
        uint64_t v = be64(p + 32);
        memcpy(&rate, &v, 8);
        s->rate = rate >= 1 && rate < 1e7 ? (uint32_t)rate : 0, s->channels = be32(p + 40), bits = be32(p + 48), head = 64;
    }
    Span in = {p + (head < length(entry) ? head : length(entry)), entry.end}, wave = BOX(in, 'w', 'a', 'v', 'e'), found;
    if (wave.p) in = wave;
    found = BOX(in, 'e', 'n', 'd', 'a');
    s->little = length(found) >= 2 && be16(found.p) == 1;
    bool ok;
    if (name == NAME('l', 'p', 'c', 'm') && version == 2) return known_pcm(s, bits, be32(p + 52) & 1, !(be32(p + 52) & 2), err);
    if (name == NAME('i', 'p', 'c', 'm') || name == NAME('f', 'p', 'c', 'm')) {
        found = BOX(in, 'p', 'c', 'm', 'C');
        return length(found) >= 6 ? known_pcm(s, found.p[5], name == NAME('f', 'p', 'c', 'm'), found.p[4] & 1, err) : cut_off(err);
    }
    if (named(s, name, name == NAME('s', 'o', 'w', 't') || name == NAME('t', 'w', 'o', 's') ? (bits == 8 ? 8 : bits > 16 ? bits : 16) : bits, err, &ok)) return ok;
    if (name == NAME('m', 'p', '4', 'a')) {
        found = BOX(in, 'e', 's', 'd', 's');
        return length(found) > 4 ? es_descriptor(s, found.p + 4, length(found) - 4, err) : cut_off(err);
    }
    if (name == UV_MP3 || name == NAME('m', 's', 0, 'U')) return s->format = UV_MP3, true;
    if (name == UV_ALAC) {
        found = BOX(in, 'a', 'l', 'a', 'c');
        if (length(found) < 28) return cut_off(err);
        return s->format = UV_ALAC, s->cookie = found.p + 4, s->cookie_size = length(found) - 4, true;
    }
    if (name == NAME('f', 'L', 'a', 'C')) {
        found = BOX(in, 'd', 'f', 'L', 'a');
        if (length(found) < 42) return cut_off(err);
        return s->format = UV_FLAC, s->cookie = found.p + 8, s->cookie_size = 34, true;
    }
    if (name == NAME('O', 'p', 'u', 's')) {
        found = BOX(in, 'd', 'O', 'p', 's');
        if (length(found) < 11) return cut_off(err);
        s->format = UV_OPUS, s->rate = 48000, s->channels = found.p[1];
        if (s->channels < 1 || s->channels > 2) return uv_fail(err, UV_ERR_FORMAT, "no decoder for this audio codec: opus: unsupported number of channels");
        return true;
    }
    return unknown(name, err);
}

/* Which part of the track plays: the first edit that is not empty. */
static void edits(Track *t, Span trak, Span meta) {
    Span list = BOX(BOX(trak, 'e', 'd', 't', 's'), 'e', 'l', 's', 't');
    t->sound.count = -1, t->sound.time = t->time;
    if (length(list) >= 8) {
        bool wide = *list.p == 1;
        uint32_t n = be32(list.p + 4), size = wide ? 20 : 12;
        const uint8_t *p = list.p + 8;
        for (int64_t used = 0; n && (size_t)(list.end - p) >= size; n--, p += size) {
            int64_t duration = wide ? (int64_t)be64(p) : be32(p), from = wide ? (int64_t)be64(p + 8) : (int32_t)be32(p + 4);
            if (from < 0) continue;
            if (!used++) t->sound.skip = from;
            if (duration > 0 && t->movie_time) {
                int64_t part = (int64_t)((double)duration * t->time / t->movie_time + 0.5), slack = t->time / t->movie_time + 1, rest = t->frames - from;
                /* The movie often counts in ms only, and the track knows better. */
                if (used == 1) t->sound.count = t->frames && llabs(part - rest) <= slack ? rest : part;
                else t->sound.count += part;
            }
        }
        if (t->sound.skip || t->sound.count >= 0) return;
    }
    /* iTunes writes what the encoder added into a text. */
    static const char mark[] = "iTunSMPB";
    for (const uint8_t *p = meta.p; p && meta.end - p >= 84; p++) {
        if (memcmp(p, mark, 8)) continue;
        char text[64] = "";
        memcpy(text, p + 24, 60);
        unsigned delay, padding;
        unsigned long long count;
        if (sscanf(text, " %*x %x %x %llx", &delay, &padding, &count) == 3 && count) t->sound.skip = delay, t->sound.count = (int64_t)count;
        return;
    }
}

static bool find_track(Span moov, Track *t, uv_error *err) {
    uint32_t type;
    Span body, chosen = {NULL, NULL}, all = moov, head = BOX(moov, 'm', 'v', 'h', 'd');
    if (BOX(moov, 'c', 'm', 'o', 'v').p) return uv_fail(err, UV_ERR_FORMAT, "unsupported media file: a QuickTime movie with a compressed header");
    if (length(head) >= 32) t->movie_time = be32(head.p + (*head.p == 1 ? 20 : 12));
    bool on = false;
    while (!on && next_box(&all, &type, &body)) {
        if (type != NAME('t', 'r', 'a', 'k')) continue;
        Span kind = BOX(BOX(body, 'm', 'd', 'i', 'a'), 'h', 'd', 'l', 'r'), about = BOX(body, 't', 'k', 'h', 'd');
        if (length(kind) < 12 || be32(kind.p + 8) != NAME('s', 'o', 'u', 'n')) continue;
        on = length(about) >= 4 && about.p[3] & 1;          /* the first one that is on, else the first */
        if (on || !chosen.p) chosen = body;
    }
    if (!chosen.p) return uv_fail(err, UV_ERR_FORMAT, "media file has no audio track");
    Span media = BOX(chosen, 'm', 'd', 'i', 'a'), about = BOX(chosen, 't', 'k', 'h', 'd'), time = BOX(media, 'm', 'd', 'h', 'd'), table = BOX(BOX(media, 'm', 'i', 'n', 'f'), 's', 't', 'b', 'l'), entries = BOX(table, 's', 't', 's', 'd'), entry;
    if (length(time) < 24 || length(about) < 24 || length(entries) < 16) return uv_fail(err, UV_ERR_FORMAT, "audio track is missing codec parameters");
    t->id = be32(about.p + (*about.p == 1 ? 20 : 12)), t->time = be32(time.p + (*time.p == 1 ? 20 : 12));
    entries.p += 8;
    if (!next_box(&entries, &type, &entry)) return cut_off(err);
    Span steps = BOX(table, 's', 't', 't', 's');
    if (length(steps) >= 8)
        for (const uint8_t *p = steps.p + 8; steps.end - p >= 8; p += 8) {
            int64_t part;
            if (__builtin_mul_overflow(be32(p), be32(p + 4), &part) || __builtin_add_overflow(t->frames, part, &t->frames)) return cut_off(err);
        }
    edits(t, chosen, moov);
    t->sizes = BOX(table, 's', 't', 's', 'z'), t->runs = BOX(table, 's', 't', 's', 'c'), t->chunks = BOX(table, 's', 't', 'c', 'o');
    if (!t->chunks.p) t->chunks = BOX(table, 'c', 'o', '6', '4'), t->wide = true;
    if (!t->sizes.p && BOX(table, 's', 't', 'z', '2').p) return uv_fail(err, UV_ERR_FORMAT, "unsupported media file: compact sample sizes");
    return sound_entry(t, entry, type, err);
}

static bool play_samples(Player *player, File *f, const Track *t, uv_error *err) {
    Span sizes = t->sizes, runs = t->runs, chunks = t->chunks;
    if (length(sizes) < 12 || length(runs) < 8 || length(chunks) < 8) return true;      /* all of it is in fragments */
    uint32_t same = be32(sizes.p + 4), samples = be32(sizes.p + 8), each = t->wide ? 8 : 4, count = be32(chunks.p + 4), run = 0, sample = 0;
    uint32_t run_count = (uint32_t)((length(runs) - 8) / 12);
    if (be32(runs.p + 4) < run_count) run_count = be32(runs.p + 4);
    if ((length(chunks) - 8) / each < count || (!same && player->codec && (length(sizes) - 12) / 4 < samples) || (count && samples && (!run_count || be32(runs.p + 8) != 1))) return cut_off(err);
    for (uint32_t c = 0; c < count && sample < samples && !player_done(player); c++) {
        while (run + 1 < run_count && be32(runs.p + 8 + 12 * (run + 1)) <= c + 1) run++;
        uint32_t n = be32(runs.p + 8 + 12 * run + 4);
        int64_t at = t->wide ? (int64_t)be64(chunks.p + 8 + 8 * (size_t)c) : be32(chunks.p + 8 + 4 * (size_t)c);
        if (n > samples - sample) n = samples - sample;
        if (!player->codec) {                       /* a sample is a frame, whatever the table of sizes says */
            if (!play_range(player, f, at, (int64_t)n * player->s.bytes * player->s.channels, err)) return false;
            sample += n;
            continue;
        }
        for (; n && !player_done(player); n--, sample++) {
            uint32_t size = same ? same : be32(sizes.p + 12 + 4 * (size_t)sample);
            const uint8_t *data = view(f, at, size);
            if (!data) return cut_off(err);
            if (!play_packet(player, data, size, err)) return false;
            at += size;
        }
    }
    return true;
}

/* One 'moof': the samples of our track in it. */
static bool play_fragment(Player *player, File *f, const Track *t, Span moof, int64_t start, uv_error *err) {
    uint32_t type;
    for (Span traf; next_box(&moof, &type, &traf);) {
        Span head = BOX(traf, 't', 'f', 'h', 'd'), run;
        if (type != NAME('t', 'r', 'a', 'f') || length(head) < 8 || be32(head.p + 4) != t->id) continue;
        uint32_t flags = be32(head.p) & 0xffffff, size = t->default_size;
        Bits b = {head.p, length(head), 64};
        int64_t base = start, at;
        if (flags & 1) base = (int64_t)((uint64_t)bits_take(&b, 32) << 32), base |= bits_take(&b, 32);
        if (flags & 2) b.at += 32;
        if (flags & 8) b.at += 32;
        if (flags & 16) size = bits_take(&b, 32);
        at = base;
        while (next_box(&traf, &type, &run)) {
            if (type != NAME('t', 'r', 'u', 'n') || length(run) < 8) continue;
            uint32_t what = be32(run.p) & 0xffffff, n = be32(run.p + 4);
            Bits r = {run.p, length(run), 64};
            if (what & 1) at = base + (int32_t)bits_take(&r, 32);
            if (what & 4) r.at += 32;
            for (; n && !player_done(player); n--) {
                if (what & 0x100) r.at += 32;
                uint32_t bytes = what & 0x200 ? bits_take(&r, 32) : size;
                if (what & 0x400) r.at += 32;
                if (what & 0x800) r.at += 32;
                const uint8_t *data = bits_over(&r) ? NULL : view(f, at, bytes);
                if (!data) return cut_off(err);
                if (!(player->codec ? play_packet(player, data, bytes, err) : play_pcm(player, data, bytes, err))) return false;
                at += bytes;
            }
        }
    }
    return true;
}

static bool movie_file(File *f, uv_out *out, uv_error *err) {
    enum { MOST = 1 << 28 };
    uint8_t *moov = NULL;
    Track t = {0};
    Player player = {0};
    bool ok = true, open = false, fragments = false;
    /* First the header, which may come last; then what it says, then the fragments. */
    for (int pass = 0; ok && pass < 2; pass++) {
        const uint8_t *p;
        for (int64_t at = 0; ok && (p = view(f, at, 8));) {
            uint64_t size = be32(p), head = 8;
            uint32_t type = be32(p + 4);
            if (size == 1) {
                if (!(p = view(f, at, 16))) break;
                size = be64(p + 8), head = 16;
            } else if (!size) size = (uint64_t)(f->size - at);
            if (size < head) {
                ok = cut_off(err);
                break;
            }
            bool wanted = pass ? type == NAME('m', 'o', 'o', 'f') : type == NAME('m', 'o', 'o', 'v') && !moov;
            if (wanted) {
                const uint8_t *data = size <= MOST ? view(f, at + (int64_t)head, (size_t)(size - head)) : NULL;
                if (!data) {
                    ok = cut_off(err);
                    break;
                }
                uint8_t *copy = uv_alloc((size_t)(size - head));
                memcpy(copy, data, (size_t)(size - head));
                Span all = {copy, copy + (size - head)};
                if (pass) ok = play_fragment(&player, f, &t, all, at, err), free(copy);
                else {
                    moov = copy;
                    Span more = BOX(all, 'm', 'v', 'e', 'x'), preset;
                    fragments = more.p != NULL;
                    ok = find_track(all, &t, err) && (open = player_open(&player, &t.sound, out, err));
                    for (uint32_t kind; ok && next_box(&more, &kind, &preset);)
                        if (kind == NAME('t', 'r', 'e', 'x') && length(preset) >= 24 && be32(preset.p + 4) == t.id) t.default_size = be32(preset.p + 16);
                }
            }
            if (size > (uint64_t)(f->size - at)) break;     /* the last box is cut: its samples will say so */
            at += (int64_t)size;
        }
        if (ok && !pass) ok = moov ? play_samples(&player, f, &t, err) : uv_fail(err, UV_ERR_FORMAT, "unsupported or unreadable media file: the movie has no header");
        if (!fragments) break;
    }
    (void)open;
    player_close(&player), free(moov);
    return ok;
}

/* ---- Which one it is ---- */

typedef bool (*Reader)(File *f, uv_out *out, uv_error *err);

/* The content decides, never the name. */
static Reader reader(File *f) {
    static const char atoms[][5] = {"ftyp", "moov", "mdat", "wide", "free", "skip", "pnot"};
    const uint8_t *p = view(f, 0, 12);
    if (!p) return NULL;
    if (!memcmp(p, "FORM", 4) && (!memcmp(p + 8, "AIFF", 4) || !memcmp(p + 8, "AIFC", 4))) return aiff_file;
    if (!memcmp(p, "caff", 4)) return caf_file;
    for (size_t i = 0; i < sizeof atoms / sizeof *atoms; i++)
        if (!memcmp(p + 4, atoms[i], 4)) return movie_file;
    int64_t end, at = untagged(f, &end);
    if (!(p = view(f, at, 4))) return NULL;
    if (!memcmp(p, "fLaC", 4)) return flac_file;
    if (p[0] == 0xff && (p[1] & 0xf6) == 0xf0) return adts_file;
    if (mp3_header(p)) return mp3_file;
    /* Some MP3 files begin with something else: then two frames in a row must follow soon. */
    static const uint16_t rates[2][15] = {{0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320}, {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}};
    static const uint16_t hertz[3] = {44100, 48000, 32000};
    size_t n = end - at < 1 << 16 ? (size_t)(end - at) : 1 << 16;
    p = view(f, at, n);
    for (size_t i = 0; p && i + 4 < n; i++) {
        if (!mp3_header(p + i) || (p[i + 1] & 6) != 2 || !(p[i + 2] >> 4)) continue;
        uint32_t half = !(p[i + 1] & 8), quarter = !(p[i + 1] & 16), rate = hertz[p[i + 2] >> 2 & 3] >> half >> quarter;
        size_t size = (half || quarter ? 72000u : 144000u) * rates[half || quarter][p[i + 2] >> 4] / rate + (p[i + 2] >> 1 & 1);
        if (i + size + 4 < n && mp3_header(p + i + size) && p[i + size + 1] == p[i + 1] && !((p[i + size + 2] ^ p[i + 2]) & 12)) return mp3_file;
    }
    return NULL;
}

bool uv_file_decode(const char *path, int fd, uv_out *out, uv_error *err) {
    uv_stat st;
    (void)path;
    if (uv_stat_fd(fd, &st)) return uv_fail_errno(err, errno);
    File f = {.fd = fd, .size = st.size};
    Reader read = reader(&f);
    bool ok = read ? read(&f, out, err) : uv_fail(err, UV_ERR_FORMAT, "unsupported or unreadable media file, or it has no audio track");
    free(f.data);
    return ok;
}
