/* c/whisper.c. Those with a real model run where ULTRAVOX_TEST_WHISPER_MODEL names ggml-base.bin (or another multilingual one). */
#include "../c/uv_internal.h"
#include "check.h"

static char dir[700], fixtures[1024];
static const char *model;
static const uv_whisper_options usual = {.language = "en", .suppress_blank = true, .no_speech_threshold = .6f, .beam_size = 5};

static const char *fixture(const char *name) {
    static char out[1200];
    snprintf(out, sizeof out, "%s/%s", fixtures, name);
    return out;
}
static void says(const char *what, const char *file, uv_whisper_options o, const char *want) {
    uv_error err = {0};
    char *text = uv_whisper_transcribe(model, fixture(file), &o, NULL, &err);
    CHECK(text && strstr(text, want) && *text != ' ', "%s: %s", what, text ? text : err.text);
    uv_free(text);
}
static void refuses(const char *from, const char *file, const char *language, const char *cause) {
    uv_error err = {0};
    uv_whisper_options o = usual;
    o.language = language;
    CHECK(!uv_whisper_transcribe(from, file, &o, NULL, &err) && err.code == UV_ERR_WHISPER); SAYS(err, cause);
}
static void bad_models(void) {
    char path[800];
    snprintf(path, sizeof path, "%s/model.bin", dir);
    refuses(path, fixture("speech.wav"), "en", "Whisper model is not downloaded");
    refuses(dir, fixture("speech.wav"), "en", "Whisper model is not downloaded");
    static const char *const contents[] = {"", "lmg", "not a model at all"};
    for (int i = 0; i < 3; i++) {
        FILE *f = fopen(path, "wb");
        fputs(contents[i], f), fclose(f);
        refuses(path, fixture("speech.wav"), "en", "failed to load Whisper model: ");
    }
    unlink(path);
}
static void texts(void) {
    uv_whisper_options o = usual;
    says("greedy", "speech.wav", o, "fellow Americans");
    says("another format", "speech.opus", o, "fellow Americans");
    o.beam_search = true, says("beam search", "speech.wav", o, "fellow Americans");
    o.beam_search = false, o.timestamps = true, says("timestamps", "speech.wav", o, "fellow Americans");
    o.timestamps = false, o.language = "auto", says("language found out", "speech.wav", o, "fellow Americans");
    o.language = NULL, o.prompt = "Kennedy", o.translate = true, says("prompt and translation", "speech.wav", o, "fellow Americans");
}
static void bad_input(void) {
    refuses(model, fixture("no-such.wav"), "en", "No such file");
    refuses(model, fixture("speech.wav"), "xx", "does not know the language \"xx\"");
}
static void *cancel_soon(void *unused) { return usleep(1500000), uv_speech_cancel("run"), unused; }
static void cancelling(void) {
    uv_error err = {0};
    uv_speech_cancel("run");
    CHECK(!uv_whisper_transcribe(model, fixture("speech.wav"), &usual, "run", &err) && err.code == UV_ERR_CANCELLED); SAYS(err, "transcription cancelled");
    pthread_t t;
    pthread_create(&t, NULL, cancel_soon, NULL);
    char *text = uv_whisper_transcribe(model, fixture("speech.wav"), &usual, "run", &err);
    pthread_join(t, NULL);
    CHECK(text || err.code == UV_ERR_CANCELLED, "%s", err.text);        /* a fast machine is done before */
    uv_free(text);
}

int main(int argc, char **argv) {
    snprintf(fixtures, sizeof fixtures, "%s", argc > 1 ? argv[1] : "../test/fixtures");
    model = getenv("ULTRAVOX_TEST_WHISPER_MODEL");
    temp_dir(dir, sizeof dir, "whisper");
    TEST(bad_models);
    if (model && *model) { TEST(texts); TEST(bad_input); TEST(cancelling); }
    else puts("SKIPPED 3 tests: ULTRAVOX_TEST_WHISPER_MODEL is not set");
    rmdir(dir);
    return report("whisper");
}
