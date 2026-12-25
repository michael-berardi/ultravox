/* The model file, the cutting of long audio, edge cases, and features and texts recorded from UltraVox 0.13.
 * Those with the real model run where Phonon-2 is installed (ULTRAVOX_MODELS_DIR, or the app's own folder). */
#include "../c/phonon.c"
#include "check.h"

static char dir[700], models[1024], fixtures[1024], libraries[1024];

static void half_precision(void) {
    CHECK(half(0x3c00) == 1 && half(0xc000) == -2 && half(0) == 0 && fabsf(half(1) - 5.9604645e-8f) < 1e-12f && isinf(half(0x7c00)));
}
static void five_values(void) {
    static const uint8_t digit[8] = {2, 1, 0, 2, 1, 1, 0, 2}, large[8] = {2, 1, 1, 1, 1, 1, 0, 1};
    /* 5 digits per byte; values 0, 2, 3, 6 and 7 are not zero, of which 0 and 6 are large; row scales 1 and 2 */
    uint8_t blob[] = {2 + 1 * 3 + 0 * 9 + 2 * 27 + 1 * 81, 1 + 0 * 3 + 2 * 9, 0x09, 0, 0x3c, 0, 0x40};
    Record r = {.kind = "five_value", .rows = 1, .cols = 8, .total = 8, .blob = blob, .size = sizeof blob};
    five_value(&r);
    CHECK(!r.bad && !memcmp(r.lo, "\0\x3c", 2) && !memcmp(r.hi, "\0\x40", 2));
    for (int i = 0; !r.bad && i < 8; i++) {
        CHECK((r.made[i / 4] >> i % 4 * 2 & 3) == digit[i], "%d", i);
        CHECK((r.made[2 + i / 4] >> i % 4 * 2 & 3) == large[i], "%d", i);
    }
    free(r.made), r.made = NULL;
    for (size_t n = 0; n < sizeof blob; n++) {
        uint8_t *cut = malloc(n + 1);
        memcpy(cut, blob, n);
        Record broken = {.kind = "five_value", .rows = 1, .cols = 8, .total = 8, .blob = cut, .size = n};
        five_value(&broken);
        CHECK(broken.bad, "%zu bytes", n);
        free(cut);
    }
}
static void six_bits(void) {
    uint32_t packed = 0 | 63 << 6 | 32 << 12 | 1 << 18;
    uint8_t blob[] = {(uint8_t)packed, (uint8_t)(packed >> 8), (uint8_t)(packed >> 16), 0, 0x38};
    Record r = {.kind = "int6", .rows = 1, .cols = 4, .total = 4, .blob = blob, .size = 5};
    integers(&r);
    const int8_t *q = (const int8_t *)r.made;
    CHECK(!r.bad && q[0] == -32 && q[1] == 31 && q[2] == 0 && q[3] == -31 && !memcmp(r.lo, blob + 3, 2));
    free(r.made);
}
static void json(void) {
    const char *text = "{\"a\":[1,{\"x\":\"]}\"}], \"b\" : {\"c\":\"\\u2581h\\u00e9\\n\\ud83d\\ude00\"},\"d\":[]}";
    char out[64];
    CHECK(string(member(member(text, "b"), "c"), out) && !strcmp(out, "\xe2\x96\x81h\xc3\xa9\n\xf0\x9f\x98\x80"));
    CHECK(*first(member(text, "a")) == '1' && *next(first(member(text, "a"))) == '{' && !next(next(first(member(text, "a")))));
    CHECK(!first(member(text, "d")) && !member(text, "x") && !member("{\"a\"", "a") && !member("[]", "a") && !skip("[1,\"") && !string("\"\\u12", NULL));
}

static float *constant(size_t n, float v) { float *x = malloc(n * sizeof *x); for (size_t i = 0; i < n; i++) x[i] = v; return x; }
static void windows(void) {
    size_t *ends, n = 80 * SR, count;
    float *x = constant(n, .3f);
    count = uv_plan(x, 20 * SR, &ends);
    CHECK(count == 1 && ends[0] == 20 * SR);
    free(ends);
    count = uv_plan(x, 70 * SR, &ends);
    CHECK(count == 3 && ends[0] == 30 * SR && ends[count - 1] == 70 * SR, "%zu", count);
    free(ends);
    for (size_t i = 28 * SR - 4800; i < 28 * SR + 4800; i++) x[i] = 0;
    count = uv_plan(x, n, &ends);
    CHECK(labs((long)ends[0] - 28 * (long)SR) < 800 && ends[count - 1] == n);
    for (size_t i = 1; i < count; i++) CHECK(ends[i] > ends[i - 1] && ends[i] - ends[i - 1] <= SINGLE_MAX);
    free(ends), free(x);
}

static float *speech(size_t *n) {
    char path[1200];
    int16_t *s;
    uv_error err;
    snprintf(path, sizeof path, "%s/speech.wav", fixtures);
    if (!uv_decode_samples(path, &s, n, &err)) return NULL;
    float *x = malloc(*n * sizeof *x);
    for (size_t i = 0; i < *n; i++) x[i] = (float)s[i] / 32768;
    free(s);
    return x;
}
/* SHA-256 of the features UltraVox 0.13 makes from speech.wav. */
static void features_match_rust(void) {
    size_t n, frames;
    float *x = speech(&n);
    CHECK(x && n == 48000);
    if (!x) return;
    uv_mel *m = uv_mel_new();
    float *f = uv_mel_run(m, x, n, &frames);
    uint8_t digest[32];
    char hex[65];
    uv_sha256 sum;
    uv_sha256_begin(&sum), uv_sha256_add(&sum, f, frames * UV_MELS * sizeof(float)), uv_sha256_end(&sum, digest);
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    CHECK(!strcmp(hex, "f86a56288e10dab8a7b2adafc4c8696c88de3164fe533bc7595e1e29056250a1"), "%s, %zu frames", hex, frames);
    free(f), free(x), uv_mel_free(m);
}
static void pinned_libraries(void) {
    char path[1200], text[4096] = "";
    snprintf(path, sizeof path, "%s/SHA256SUMS.txt", libraries);
    FILE *f = fopen(path, "r");
    if (f) text[fread(text, 1, sizeof text - 1, f)] = 0, fclose(f);
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof path, "%s/%s", libraries, LIBRARY[i]);
        CHECK(same_sha256(path, LIBRARY_SHA256[i]) && strstr(text, LIBRARY_SHA256[i]), "%s", path);
    }
}
static void refuses_other_libraries(void) {
    char path[2][UV_PATH], file[800];
    uv_error err;
    uv_speech_library_dir(NULL);
    CHECK(!library_paths(path, &err) && err.code == UV_ERR_NATIVE);
    uv_speech_library_dir(dir);
    CHECK(!library_paths(path, &err)); SAYS(err, "is missing");
    for (int i = 0; i < 2; i++) {
        snprintf(file, sizeof file, "%s/%s", dir, LIBRARY[i]);
        FILE *f = fopen(file, "w");
        fputs("not a library", f), fclose(f);
    }
    CHECK(!library_paths(path, &err)); SAYS(err, "does not match its pinned sha256");
    for (int i = 0; i < 2; i++) snprintf(file, sizeof file, "%s/%s", dir, LIBRARY[i]), unlink(file);
    uv_speech_library_dir(libraries);
    CHECK(library_paths(path, &err));
}
static void damaged_model(void) {
    char path[800];
    snprintf(path, sizeof path, "%s/model.fermion", dir);
    static const char *const good = "{\"format\":\"fermion-five-value-parakeet-v1\",\"index\":[{\"n\":\"a.weight\",\"k\":\"fp16\",\"b\":4,\"shape\":[1,2]}]}";
    struct { const char *json; uint64_t claim; int extra; const char *cause; } t[] = {
        {good, 0, 4, NULL}, {good, 0, 3, "cut off"}, {good, 0, 6, "trailing bytes"}, {good, 1000, 4, "header is damaged"}, {"{\"format\":\"other\"}", 0, 0, "unexpected container format other"},
        {"{\"format\":\"fermion-five-value-parakeet-v1\"}", 0, 0, "no index"}, {"{\"format\":\"fermion-five-value-parakeet-v1\",\"index\":[{\"n\":\"a\"}]}", 0, 0, "index is damaged"},
        {"{\"format\":\"fermion-five-value-parakeet-v1\",\"index\":[{\"n\":\"a\",\"k\":\"five_value\",\"b\":4,\"shape\":[1,8]}]}", 0, 4, "record a: damaged"},
    };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) {
        Container c = {0};
        uv_error err = {0};
        uint64_t length = t[i].claim ? t[i].claim : strlen(t[i].json);
        FILE *f = fopen(path, "wb");
        fwrite(&length, 8, 1, f), fputs(t[i].json, f), fwrite("\0\x3c\0\x40\0\0\0", 1, (size_t)t[i].extra, f), fclose(f);
        bool ok = open_container(&c, path, &err);
        if (t[i].cause) CHECK(!ok && err.code == UV_ERR_MODEL && strstr(err.text, t[i].cause), "%zu: %s", i, err.text);
        else {
            size_t n = 0;
            float *x = ok ? floats(&c, "a.weight", &n, &err) : NULL;
            CHECK(ok && n == 2 && x[0] == 1 && x[1] == 2, "%s", err.text);
            CHECK(!floats(&c, "b", &n, &err)); SAYS(err, "model is missing tensor b");
            free(x);
        }
        close_container(&c);
    }
    unlink(path);
}

/* ---- With the model ---- */

static char *said(const char *name, const char *id, uv_error *err) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", *name == '/' ? "" : fixtures, name);
    return uv_transcribe(models, path, id, err);
}
static void texts_match_rust(void) {
    static const char *const files[] = {"speech.wav", "speech.mp3", "speech.m4a", "speech.mp4", "speech.flac", "speech.ogg", "speech.opus", "speech.webm"};
    for (int i = 0; i < 8; i++) {
        uv_error err = {0};
        char *text = said(files[i], NULL, &err);
        CHECK(text && !strcmp(text, "And so my fellow Americans."), "%s: %s", files[i], text ? text : err.text);
        uv_free(text);
    }
}
/* strcasestr, which Windows lacks; `want` is lower case. */
static bool has(const char *text, const char *want) {
    size_t n = strlen(want);
    for (;; text++) {
        size_t i = 0;
        while (i < n && (text[i] | (text[i] >= 'A' && text[i] <= 'Z' ? 32 : 0)) == want[i]) i++;
        if (i == n || !*text) return i == n;
    }
}
static void edge(const char *name, const float *x, size_t n, float gain, const char *want) {
    char path[800];
    uv_error err = {0};
    uv_wav w;
    snprintf(path, sizeof path, "%s/edge.wav", dir);
    int fd = uv_open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    uv_wav_begin(&w, fd, 16000, false, &err);
    for (size_t i = 0; i < n; i++) {
        float v = x[i] * gain;
        int16_t s = (int16_t)roundf((v > 1 ? 1 : v < -1 ? -1 : v) * 32767);
        uv_wav_write(&w, &s, 2, &err);
    }
    uv_wav_end(&w, &err), close(fd);
    char *text = uv_transcribe(models, path, NULL, &err);
    CHECK(text && *text && has(text, want), "%s: %s", name, text ? text : err.text);
    uv_free(text), unlink(path);
}
static void quiet_and_cut_off_speech(void) {
    size_t n;
    float *x = speech(&n), q30 = powf(10, -1.5f), q40 = powf(10, -2), q35 = powf(10, -1.75f);
    size_t words = n * 62 / 100;
    edge("full", x, n, 1, "fellow americans"), edge("quiet-30", x, n, q30, "fellow americans"), edge("quiet-40", x, n, q40, "fellow americans");
    edge("cut-at-words", x, words, 1, ""), edge("cut-quiet-30", x, words, q30, ""), edge("cut-quiet-40", x, words, q40, "");
    edge("cut-both-ends-quiet", x + SR / 3, words - SR / 3, q35, ""), edge("clipped", x, n, 8, "");
    free(x);
}
static void cancelling(void) {
    uv_error err = {0};
    uv_speech_cancel(NULL), uv_speech_cancel("note-1"), uv_speech_cancel("note-1");
    CHECK(!said("speech.wav", "note-1", &err) && err.code == UV_ERR_CANCELLED);
    SAYS(err, "transcription cancelled");
    char *text = said("speech.wav", "note-1", &err);
    CHECK(text, "a request ends with its run: %s", err.text);
    uv_free(text);
}
static void *user(void *ctx) {
    long wrong = 0;
    for (int i = 0; i < 6; i++) {
        uv_error err = {0};
        char *text = said(i % 2 ? "speech.opus" : "speech.wav", NULL, &err);
        wrong += !text || strcmp(text, "And so my fellow Americans.");
        uv_free(text);
        if (ctx && i % 3 == 1) uv_speech_unload();
    }
    return (void *)(intptr_t)wrong;
}
static void many_callers_and_unloading(void) {
    pthread_t t[4];
    for (long i = 0; i < 4; i++) pthread_create(&t[i], NULL, user, i ? NULL : dir);
    for (int i = 0; i < 4; i++) {
        void *wrong;
        pthread_join(t[i], &wrong);
        CHECK(!wrong, "%d wrong texts", (int)(intptr_t)wrong);
    }
    uv_error err;
    CHECK(uv_speech_prepare(models, &err) && slot && slot->users == 1);
    uv_speech_unload(), uv_speech_unload();
    CHECK(!slot);
}

int main(int argc, char **argv) {
    const char *home = getenv("HOME"), *given = getenv("ULTRAVOX_MODELS_DIR");
    snprintf(fixtures, sizeof fixtures, "%s", argc > 1 ? argv[1] : "../test/fixtures");
    snprintf(libraries, sizeof libraries, "%s", argc > 2 ? argv[2] : "../third_party/phonon2");
    if (given) strlcpy(models, given, sizeof models);
    else snprintf(models, sizeof models, "%s/Library/Application Support/com.paretocybernetics.ultravox/models", home ? home : "");
    temp_dir(dir, sizeof dir, "speech");
    TEST(half_precision); TEST(five_values); TEST(six_bits); TEST(json); TEST(windows); TEST(features_match_rust); TEST(pinned_libraries); TEST(refuses_other_libraries); TEST(damaged_model);
    uv_error err;
    CHECK(!uv_speech_prepare(dir, &err) && err.code == UV_ERR_MODEL); SAYS(err, "is not downloaded");
    if (uv_speech_installed(models)) {
        TEST(texts_match_rust); TEST(quiet_and_cut_off_speech); TEST(cancelling); TEST(many_callers_and_unloading);
    } else puts("SKIPPED 4 tests: Phonon-2 is not installed");
    rmdir(dir);
    return report("speech");
}
