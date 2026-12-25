/* Decoding and preparing audio, on the files in test/fixtures. */
#include "../c/uv_internal.h"
#include "check.h"
#ifdef _WIN32
#include <windows.h>
#endif

static char dir[700], fixtures[1024];
typedef struct { uint8_t *p; size_t n; } Bytes;
static const char *in_dir(const char *name) {
    static char ring[8][800];
    static int at;
    char *out = ring[at++ % 8];
    snprintf(out, sizeof ring[0], "%s/%s", dir, name);
    return out;
}
static const char *fixture(const char *name) {
    static char out[1200];
    snprintf(out, sizeof out, "%s/%s", fixtures, name);
    return out;
}
static Bytes load(const char *path) {
    Bytes b = {0};
    FILE *f = fopen(path, "rb");
    if (!f) return b;
    fseek(f, 0, SEEK_END), b.n = (size_t)ftell(f), rewind(f);
    b.p = malloc(b.n + 1);
    if (fread(b.p, 1, b.n, f) != b.n) b.n = 0;
    fclose(f);
    return b;
}
static const char *save(const char *name, const void *p, size_t n) {
    const char *path = in_dir(name);
    FILE *f = fopen(path, "wb");
    fwrite(p, 1, n, f), fclose(f);
    return path;
}
static bool same(const char *path, const void *p, size_t n) {
    Bytes b = load(path);
    bool equal = b.p && b.n == n && !memcmp(b.p, p, n);
    free(b.p);
    return equal;
}
static bool exists(const char *path) { return !access(path, F_OK); }
static uint32_t get(const uint8_t *p, int n) { uint32_t v = 0; memcpy(&v, p, (size_t)n); return v; }

static void loud(const char *name, const Bytes w) {
    int peak = 0;
    for (size_t i = 100; i + 1 < w.n; i += 2) { int v = abs((int16_t)get(w.p + i, 2)); peak = v > peak ? v : peak; }
    CHECK(peak > 327, "%s is silent", name);
}
static void good_wav(const char *name, const char *path) {
    Bytes w = load(path);
    CHECK(w.n > 44 && !memcmp(w.p, "RIFF", 4) && get(w.p + 4, 4) == w.n - 8 && get(w.p + 20, 2) == 1 && get(w.p + 22, 2) == 1 && get(w.p + 24, 4) == 16000 && get(w.p + 34, 2) == 16 && get(w.p + 40, 4) == w.n - 44, "%s", name);
    loud(name, w);
    CHECK(only_mine(path), "%s", name);
    free(w.p);
}
static void decodes(const char *name) {
    uv_error err = {0};
    const char *to = in_dir("out.wav");
    int64_t ms = uv_decode_to_wav(fixture(name), to, &err);
    CHECK(ms >= 2500 && ms <= 3500, "%s: %lld %s", name, (long long)ms, err.text);
    if (ms >= 0) good_wav(name, to);
    unlink(to);
}
#define DECODES(id, file) static void id(void) { decodes(file); }
DECODES(decodes_wav, "speech.wav") DECODES(decodes_mp3, "speech.mp3") DECODES(decodes_m4a_aac, "speech.m4a") DECODES(decodes_mp4, "speech.mp4")
DECODES(decodes_flac, "speech.flac") DECODES(decodes_ogg_vorbis, "speech.ogg") DECODES(decodes_whatsapp_opus, "speech.opus") DECODES(decodes_webm_opus, "speech.webm")

/* Made with ffmpeg from the same speech.wav: containers the old tests did not cover. */
static void decodes_mov_and_mkv(void) {
    const char *names[] = {"video.mov", "vorbis.mkv", "aac.mkv"};
    char old[1024], link[256];
    strcpy(old, fixtures), strcpy(fixtures, "tests/fixtures");
    for (int i = 0; i < 3; i++) decodes(names[i]);
    Bytes b = load(fixture("video.mov"));
    strcpy(link, save("movie.mp3", b.p, b.n));     /* the content counts, not the name */
    strcpy(fixtures, dir), decodes("movie.mp3"), strcpy(fixtures, old);
    unlink(link), free(b.p);
}

/* Decoding must fail with `cause`, leave nothing behind and keep the source as it is. */
static void refuses(const char *name, const void *p, size_t n, const char *cause) {
    uv_error err = {0};
    const char *from = save(name, p, n), *to = in_dir("refused.wav");
    CHECK(uv_decode_to_wav(from, to, &err) == -1, "%s", name);
    CHECK(strstr(err.text, cause), "%s: %s", name, err.text);
    CHECK(!exists(to) && same(from, p, n), "%s", name);
    unlink(from);
}
static void rejects_garbage(void) { refuses("garbage.mp3", "this is not audio at all, just text bytes", 41, "unsupported or unreadable"); }
static void rejects_missing_file(void) {
    uv_error err;
    const char *to = in_dir("missing.wav");
    CHECK(uv_decode_to_wav("/nonexistent/no-such-file.opus", to, &err) == -1 && !exists(to));
    CHECK(uv_decode_to_wav("/nonexistent/no-such-file.opus", to, NULL) == -1);
}
static void truncated_ogg(void) {
    const char *names[] = {"speech.opus", "speech.ogg"};
    for (int i = 0; i < 2; i++) {
        Bytes b = load(fixture(names[i]));
        refuses(names[i], b.p, b.n - 37, "invalid OGG");
        free(b.p);
    }
}
static void ogg_without_end_flag(void) {
    const char *names[] = {"speech.ogg", "speech.opus"};
    for (int i = 0; i < 2; i++) {
        Bytes b = load(fixture(names[i]));
        for (size_t at = 0, size; at < b.n; at += size) {
            uint8_t *page = b.p + at;
            size = 27u + page[26];
            for (int k = 0; k < page[26]; k++) size += page[27 + k];
            page[5] &= (uint8_t)~4;
            memset(page + 22, 0, 4);
            uint32_t crc = 0;
            for (size_t k = 0; k < size; k++) {
                crc ^= (uint32_t)page[k] << 24;
                for (int bit = 0; bit < 8; bit++) crc = crc & 0x80000000u ? crc << 1 ^ 0x04c11db7u : crc << 1;
            }
            memcpy(page + 22, &crc, 4);
        }
        uv_error err = {0};
        const char *from = save("no-eos.ogg", b.p, b.n), *to = in_dir("no-eos.wav");
        CHECK(uv_decode_to_wav(from, to, &err) > 2500 && same(from, b.p, b.n), "%s", err.text);
        unlink(to), unlink(from);
        b.p[b.n - 1] ^= 1;
        refuses("bad-sum.ogg", b.p, b.n, "checksum mismatch");
        free(b.p);
    }
}
static int hard_link(const char *from, const char *to) {
#ifdef _WIN32
    return !CreateHardLinkA(to, from, NULL);
#else
    return link(from, to);
#endif
}
static void never_overwrites(void) {
    Bytes b = load(fixture("speech.wav"));
    const char *from = save("source.wav", b.p, b.n), *to = save("existing.wav", "mine", 4);
    uv_error err;
    CHECK(uv_decode_to_wav(from, from, &err) == -1 && same(from, b.p, b.n));
    CHECK(uv_decode_to_wav(from, to, &err) == -1 && same(to, "mine", 4) && same(from, b.p, b.n));
    unlink(to);
    CHECK(!hard_link(from, to) && uv_decode_to_wav(from, to, &err) == -1 && same(to, b.p, b.n) && same(from, b.p, b.n));
    unlink(to), unlink(from), free(b.p);
}
static void malformed_wav(void) {
    Bytes b = load(fixture("speech.wav"));
    refuses("truncated.ogg", b.p, b.n - 37, "invalid WAV");      /* RIFF counts, not the name */
    refuses("header-only.ogg", b.p, 44, "invalid WAV");
    refuses("short-riff.ogg", "RIFF", 4, "invalid WAV");
    uint32_t data = (uint32_t)b.n - 1 - 44, riff = (uint32_t)b.n - 8;
    memcpy(b.p + 40, &data, 4), memcpy(b.p + 4, &riff, 4), b.p[b.n - 1] = 0;
    refuses("partial-frame.ogg", b.p, b.n, "invalid WAV");
    free(b.p);
}
static size_t wav(uint8_t *to, uint16_t tag, uint16_t channels, uint32_t rate, uint16_t bits, const void *data, uint32_t bytes) {
    uint32_t riff = bytes + 36, sixteen = 16, per_second = rate * channels * bits / 8;
    uint16_t align = (uint16_t)(channels * bits / 8);
    memcpy(to, "RIFF", 4), memcpy(to + 4, &riff, 4), memcpy(to + 8, "WAVEfmt ", 8), memcpy(to + 16, &sixteen, 4), memcpy(to + 20, &tag, 2);
    memcpy(to + 22, &channels, 2), memcpy(to + 24, &rate, 4), memcpy(to + 28, &per_second, 4), memcpy(to + 32, &align, 2), memcpy(to + 34, &bits, 2);
    memcpy(to + 36, "data", 4), memcpy(to + 40, &bytes, 4), memcpy(to + 44, data, bytes);
    return 44 + bytes;
}
static const float odd[3] = {NAN, INFINITY, -INFINITY};
static void nonfinite_wav(void) {
    uint8_t b[64];
    for (int i = 0; i < 3; i++) refuses("odd.wav", b, wav(b, 3, 1, 48000, 32, &odd[i], 4), "non-finite");
}
static void nonfinite_caf(void) {
    for (int i = 0; i < 3; i++) {
        uint8_t b[72] = {'c', 'a', 'f', 'f', 0, 1, 0, 0, 'd', 'e', 's', 'c', 0, 0, 0, 0, 0, 0, 0, 32, 0x40, 0xcf, 0x40, 0, 0, 0, 0, 0, 'l', 'p', 'c', 'm',
                         0, 0, 0, 1, 0, 0, 0, 4, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 32, 'd', 'a', 't', 'a', 0, 0, 0, 0, 0, 0, 0, 12, 0, 0, 0, 0, 0x3e, 0x80, 0, 0};
        uint8_t whole[76];
        uint32_t bits;
        memcpy(&bits, &odd[i], 4), bits = __builtin_bswap32(bits);
        memcpy(whole, b, 72), memcpy(whole + 72, &bits, 4);
        refuses("odd.caf", whole, 76, "non-finite");
    }
}

/* ---- audio for transcription ---- */

static void content_beats_extension(void) {
    const char *names[] = {"speech.ogg", "speech.opus"};
    uv_error err = {0};
    for (int i = 0; i < 2; i++) {
        Bytes b = load(fixture(names[i]));
        const char *from = save("voice.wav", b.p, b.n);
        char *ready = uv_prepare_audio(from, &err);
        CHECK(ready && strcmp(ready, from), "%s", err.text);
        if (!ready) continue;
        good_wav(names[i], ready);
        char file[1024], folder[1024];
        strlcpy(file, ready, sizeof file), strlcpy(folder, ready, sizeof folder), *uv_last_slash(folder) = 0;
        uv_release_audio(ready, from);
        CHECK(!exists(file) && (strlen(folder) < 20 || !strstr(folder, "ultravox") || !exists(folder)) && same(from, b.p, b.n), "%s", folder);
        unlink(from), free(b.p);
    }
}
static void ready_wav_is_used_as_is(void) {
    Bytes b = load(fixture("speech.wav"));
    uv_error err = {0};
    const char *from = save("actually-wav.ogg", b.p, b.n);
    char *ready = uv_prepare_audio(from, &err);
    CHECK(ready && !strcmp(ready, from), "%s", err.text);
    loud("wav", b);
    uv_release_audio(ready, from);
    CHECK(same(from, b.p, b.n));
    unlink(from), free(b.p);
}
static void decodes_wav_24_in_32(void) {
    /* 24-bit PCM stored MSB-aligned in 32-bit WAVEFORMATEXTENSIBLE containers, with non-zero LSB padding. */
    enum { N = 160 };
    uint32_t raw[N];
    for (int i = 0; i < N; i++) raw[i] = i % 3 == 0 ? 0x400000abu : i % 3 == 1 ? 0xc0000055u : 0x000000ffu;
    uint32_t data_bytes = sizeof raw, fmt_size = 40, riff = 4 + 8 + fmt_size + 8 + data_bytes, rate = 16000, byte_rate = rate * 4, mask = 4;
    uint16_t tag = 0xfffe, ch = 1, align = 4, bits = 32, extra = 22, valid = 24;
    const uint8_t pcm_guid[16] = {1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71};
    uint8_t b[12 + 8 + 40 + 8 + sizeof raw];
    memcpy(b, "RIFF", 4), memcpy(b + 4, &riff, 4), memcpy(b + 8, "WAVEfmt ", 8), memcpy(b + 16, &fmt_size, 4);
    memcpy(b + 20, &tag, 2), memcpy(b + 22, &ch, 2), memcpy(b + 24, &rate, 4), memcpy(b + 28, &byte_rate, 4);
    memcpy(b + 32, &align, 2), memcpy(b + 34, &bits, 2), memcpy(b + 36, &extra, 2), memcpy(b + 38, &valid, 2);
    memcpy(b + 40, &mask, 4), memcpy(b + 44, pcm_guid, 16), memcpy(b + 60, "data", 4), memcpy(b + 64, &data_bytes, 4);
    memcpy(b + 68, raw, sizeof raw);
    const char *from = save("pcm24in32.wav", b, sizeof b);
    uv_error err = {0};
    int16_t *samples = NULL;
    size_t count = 0;
    CHECK(uv_decode_samples(from, &samples, &count, &err) && count == N, "%s", err.text);
    for (size_t i = 0; i < count; i++) {
        int want = i % 3 == 0 ? 16384 : i % 3 == 1 ? -16384 : 0;
        CHECK(abs((int)samples[i] - want) <= 1, "24-in-32 sample %zu: got %d want %d", i, samples[i], want);
    }
    free(samples);
    unlink(from);

    /* Packed 24-bit PCM in 3-byte samples must keep working too. */
    uint8_t packed[N * 3];
    for (int i = 0; i < N; i++) {
        packed[3 * i] = 0;
        packed[3 * i + 1] = 0;
        packed[3 * i + 2] = i % 2 == 0 ? 0x40 : 0xc0;
    }
    uint8_t b3[44 + sizeof packed];
    from = save("pcm24in24.wav", b3, wav(b3, 1, 1, 16000, 24, packed, sizeof packed));
    samples = NULL, count = 0;
    CHECK(uv_decode_samples(from, &samples, &count, &err) && count == N, "%s", err.text);
    for (size_t i = 0; i < count; i++) {
        int want = i % 2 == 0 ? 16384 : -16384;
        CHECK(abs((int)samples[i] - want) <= 1, "24-in-24 sample %zu: got %d want %d", i, samples[i], want);
    }
    free(samples);
    unlink(from);
}
static void other_wav_is_converted(void) {
    static float x[96000];
    static uint8_t b[96000 * 4 + 44];
    uv_error err = {0};
    for (int i = 0; i < 48000; i++) x[2 * i] = x[2 * i + 1] = sinf((float)i * .02f) * .2f;
    size_t n = wav(b, 3, 2, 48000, 32, x, sizeof x);
    const char *from = save("stereo-48k.wav", b, n);
    char *ready = uv_prepare_audio(from, &err);
    CHECK(ready && strcmp(ready, from), "%s", err.text);
    good_wav("stereo", ready);
    uv_release_audio(ready, from);
    CHECK(same(from, b, n));
    unlink(from);
}
static void bad_input_is_named(void) {
    Bytes speech = load(fixture("speech.wav")), opus = load(fixture("speech.opus"));
    struct { const char *name; const void *p; size_t n; const char *cause; } t[] = {
        {"empty.ogg", "", 0, "empty"}, {"garbage.wav", "this is not audio", 17, "unsupported or unreadable"}, {"short-riff.wav", "RIFF", 4, "missing WAVE header"},
        {"truncated.wav", speech.p, speech.n - 37, "invalid WAV"}, {"truncated.ogg", opus.p, 20, "invalid OGG"}, {"header-only.wav", speech.p, 44, "invalid WAV"},
    };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) {
        uv_error err = {0};
        const char *from = save(t[i].name, t[i].p, t[i].n);
        CHECK(!uv_prepare_audio(from, &err) && strstr(err.text, t[i].cause) && strstr(err.text, t[i].name), "%s: %s", t[i].name, err.text);
        CHECK(!uv_transcribe(in_dir("no-model"), from, NULL, &err) && err.code == UV_ERR_AUDIO && strstr(err.text, t[i].cause), "%s: %s", t[i].name, err.text);
        CHECK(same(from, t[i].p, t[i].n));
        unlink(from);
    }
    free(speech.p), free(opus.p);
}
static void silence_fails_before_the_model(void) {
    static int16_t quiet[48000];
    static uint8_t b[96044];
    for (int pass = 0; pass < 2; pass++) {
        uv_error err = {0};
        for (int i = 0; pass && i < 48000; i++) quiet[i] = (int16_t)lrintf(((float)(i * 7919 % 255) / 255 - .5f) * 1e-4f * 32767);
        size_t n = wav(b, 1, 1, 16000, 16, quiet, sizeof quiet);
        const char *from = save("silent.wav", b, n);
        CHECK(!uv_speech_installed(in_dir("no-model")) && !uv_transcribe(in_dir("no-model"), from, NULL, &err) && err.code == UV_ERR_AUDIO);
        SAYS(err, "no speech"); SAYS(err, "silent");
        char *why = uv_explain_empty(from);
        CHECK(!strcmp(why, "the audio is silent (3.00s, peak below -80 dBFS)"), "%s", why);
        uv_free(why);
        CHECK(same(from, b, n));
        unlink(from);
    }
}
static void nonfinite_and_empty_input(void) {
    uint8_t b[64];
    uv_error err;
    const char *from = save("nan.wav", b, wav(b, 3, 1, 16000, 32, &odd[0], 4));
    CHECK(!uv_prepare_audio(from, &err)); SAYS(err, "non-finite");
    unlink(from);
    from = save("no.wav", b, wav(b, 3, 1, 16000, 32, "", 0));
    CHECK(!uv_prepare_audio(from, &err)); SAYS(err, "no samples");
    unlink(from);
}

/* Beyond the old tests: no damaged file may crash or hang the decoders. A sanitizer build makes this count. */
/* What fuzzing found: a mark of iTunes at the very end of the header, and a length that no number holds. */
static void crafted_movies(void) {
    for (int which = 0; which < 2; which++) {
        Bytes b = load("tests/fixtures/video.mov");
        if (!which) memcpy(b.p + b.n - 82, "iTunSMPB", 8);          /* the header is the last thing in the file */
        for (size_t i = 0; i + 24 < b.n; i++)
            if (!which && !memcmp(b.p + i, "elst", 4)) b.p[i] = 'x';    /* the mark is asked for where there is no edit list */
            else if (which && !memcmp(b.p + i, "stts", 4)) memset(b.p + i + 12, 0xff, 8), b.p[i + 11] = 1;
        uv_error err = {0};
        const char *from = save("crafted.mov", b.p, b.n), *to = in_dir("crafted.wav");
        int64_t ms = uv_decode_to_wav(from, to, &err);
        CHECK(ms >= 0 ? exists(to) : !exists(to) && *err.text, "crafted movie %d", which);
        unlink(to), unlink(from), free(b.p);
    }
}
static void damaged_files(void) {
    const char *names[] = {"speech.wav", "speech.mp3", "speech.m4a", "speech.mp4", "speech.flac", "speech.ogg", "speech.opus", "speech.webm"};
    uint32_t seed = 1;
    for (size_t f = 0; f < 8; f++) {
        Bytes b = load(fixture(names[f]));
        uint8_t *copy = malloc(b.n);
        for (int round = 0; round < 60; round++) {
            memcpy(copy, b.p, b.n);
            size_t n = b.n;
            for (int k = 0; k < 1 + round % 8; k++) {
                seed = seed * 1664525 + 1013904223;
                size_t at = seed % (round % 2 ? (uint32_t)n : 600);
                copy[at] = (uint8_t)(seed >> 24);
            }
            if (round % 5 == 4) n = seed % n;
            uv_error err = {0};
            const char *from = save("damaged", copy, n), *to = in_dir("damaged.wav");
            int64_t ms = uv_decode_to_wav(from, to, &err);
            CHECK(ms >= 0 ? exists(to) : !exists(to) && *err.text, "%s round %d", names[f], round);
            unlink(to), unlink(from);
        }
        free(copy), free(b.p);
    }
}

int main(int argc, char **argv) {
    snprintf(fixtures, sizeof fixtures, "%s", argc > 1 ? argv[1] : "../test/fixtures");
    temp_dir(dir, sizeof dir, "media");
    TEST(decodes_wav); TEST(decodes_mp3); TEST(decodes_m4a_aac); TEST(decodes_mp4); TEST(decodes_flac); TEST(decodes_ogg_vorbis); TEST(decodes_whatsapp_opus); TEST(decodes_webm_opus); TEST(decodes_mov_and_mkv);
    TEST(rejects_garbage); TEST(rejects_missing_file); TEST(truncated_ogg); TEST(ogg_without_end_flag); TEST(never_overwrites); TEST(malformed_wav); TEST(nonfinite_wav); TEST(nonfinite_caf);
    TEST(content_beats_extension); TEST(ready_wav_is_used_as_is); TEST(decodes_wav_24_in_32); TEST(other_wav_is_converted); TEST(bad_input_is_named); TEST(silence_fails_before_the_model); TEST(nonfinite_and_empty_input);
    TEST(damaged_files); TEST(crafted_movies);
    rmdir(dir);
    CHECK(!exists(dir), "files left in %s", dir);
    return report("media");
}
