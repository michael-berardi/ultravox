/* The calls of uv_native.h with Clack's strings. */
#include "uv_internal.h"

typedef struct { char *data; size_t len, cap; } Text;                 /* &str and String of clack_rt.h */

static void set(Text *out, const char *text) {
    size_t n = strlen(text);
    if (out->cap) free(out->data);
    if (!n) {
        *out = (Text){"", 0, 0};
        return;
    }
    *out = (Text){uv_alloc(n + 1), n, n};
    memcpy(out->data, text, n + 1);
}
static char *c_text(Text t) {
    char *s = uv_alloc(t.len + 1);
    if (t.len) memcpy(s, t.data, t.len);
    return s;
}
/* 0, or the code of the error with its message in `msg`. */
static int64_t done(bool ok, const uv_error *err, Text *msg) {
    if (ok) return UV_OK;
    set(msg, err->text);
    return err->code;
}

int64_t uvk_decode_to_wav(Text source, Text dest, int64_t *ms, Text *msg) {
    uv_error err = {0};
    char *from = c_text(source), *to = c_text(dest);
    *ms = uv_decode_to_wav(from, to, &err);
    free(from), free(to);
    return done(*ms >= 0, &err, msg);
}
int64_t uvk_prepare_audio(Text source, Text *out, Text *msg) {
    uv_error err = {0};
    char *from = c_text(source), *ready = uv_prepare_audio(from, &err);
    if (ready) set(out, ready);
    free(from), free(ready);
    return done(ready, &err, msg);
}
void uvk_release_audio(Text prepared, Text source) {
    char *from = c_text(source);
    uv_release_audio(c_text(prepared), from);
    free(from);
}

/* The list of the last uvk_devices call on this thread; cleared by uvk_devices_free or on thread exit. */
typedef struct { uv_device *list; int32_t count; } DeviceSlot;
static pthread_key_t device_key;
static pthread_once_t device_once = PTHREAD_ONCE_INIT;
static void free_slot(void *p) {
    DeviceSlot *s = p;
    if (!s) return;
    free(s->list);
    free(s);
}
static void init_device_key(void) { pthread_key_create(&device_key, free_slot); }
static DeviceSlot *device_slot(bool create) {
    pthread_once(&device_once, init_device_key);
    DeviceSlot *s = pthread_getspecific(device_key);
    if (!s && create) {
        s = uv_alloc(sizeof *s);
        pthread_setspecific(device_key, s);
    }
    return s;
}
void uvk_devices_free(void) {
    DeviceSlot *s = device_slot(false);
    if (!s) return;
    pthread_setspecific(device_key, NULL);
    free_slot(s);
}
int64_t uvk_devices(int64_t *count, Text *msg) {
    uv_error err = {0};
    DeviceSlot *s = device_slot(true);
    int32_t cap = 0, n = 16;
    while (n > cap) s->list = uv_grow(s->list, (size_t)(cap = n + 4) * sizeof *s->list), n = uv_devices(s->list, cap, &err);
    if (n <= 0) {
        pthread_setspecific(device_key, NULL);
        free_slot(s);
        *count = 0;
        return done(n >= 0, &err, msg);
    }
    *count = s->count = n;
    return done(true, &err, msg);
}
bool uvk_device(int64_t i, Text *id, Text *name) {
    DeviceSlot *s = device_slot(false);
    if (!s || i < 0 || i >= s->count) return false;
    set(id, s->list[i].id), set(name, s->list[i].name);
    return s->list[i].is_default;
}
int64_t uvk_devices_generation(void) { return (int64_t)uv_devices_generation(); }

int64_t uvk_recorder_new(void) { return (int64_t)(intptr_t)uv_recorder_new(); }
void uvk_recorder_free(int64_t r) { uv_recorder_free((uv_recorder *)(intptr_t)r); }
int64_t uvk_recorder_start(int64_t r, Text path, Text device, int64_t rate, int64_t channels, int64_t *start_ms, Text *msg) {
    uv_error err = {0};
    uint64_t start = 0;
    char *file = c_text(path), *name = c_text(device);
    bool ok = uv_recorder_start((uv_recorder *)(intptr_t)r, file, name, rate > 0 && rate <= UINT32_MAX ? (uint32_t)rate : 0, channels > 0 && channels <= UINT16_MAX ? (uint16_t)channels : 0, &start, &err);
    free(file), free(name);
    *start_ms = (int64_t)start;
    return done(ok, &err, msg);
}
int64_t uvk_recorder_stop(int64_t r, int64_t *start_ms, int64_t *duration_ms, Text *msg) {
    uv_error err = {0};
    uv_recording rec = {0};
    bool ok = uv_recorder_stop((uv_recorder *)(intptr_t)r, &rec, &err);
    *start_ms = (int64_t)rec.start_time_ms, *duration_ms = (int64_t)rec.duration_ms;
    return done(ok, &err, msg);
}
bool uvk_recorder_is_recording(int64_t r) { return uv_recorder_is_recording((uv_recorder *)(intptr_t)r); }
double uvk_recorder_level(int64_t r) { return (double)uv_recorder_level((uv_recorder *)(intptr_t)r); }

void uvk_speech_library_dir(Text dir) {
    char *path = c_text(dir);
    uv_speech_library_dir(path);
    free(path);
}
bool uvk_speech_installed(Text models) {
    char *dir = c_text(models);
    bool yes = uv_speech_installed(dir);
    free(dir);
    return yes;
}
int64_t uvk_speech_prepare(Text models, Text *msg) {
    uv_error err = {0};
    char *dir = c_text(models);
    bool ok = uv_speech_prepare(dir, &err);
    free(dir);
    return done(ok, &err, msg);
}
int64_t uvk_transcribe(Text models, Text path, Text id, Text *out, Text *msg) {
    uv_error err = {0};
    char *dir = c_text(models), *file = c_text(path), *name = c_text(id), *text = uv_transcribe(dir, file, *name ? name : NULL, &err);
    if (text) set(out, text);
    free(dir), free(file), free(name), free(text);
    return done(text, &err, msg);
}
void uvk_speech_cancel(Text id) {
    char *name = c_text(id);
    if (*name) uv_speech_cancel(name);
    free(name);
}
void uvk_explain_empty(Text path, Text *out) {
    char *file = c_text(path), *text = uv_explain_empty(file);
    set(out, text);
    free(file), free(text);
}
#ifndef __APPLE__
/* `flags`: 1 translate, 2 suppress blanks, 4 timestamps, 8 beam search. */
int64_t uvk_whisper_transcribe(Text model, Text path, Text language, Text prompt, int64_t flags, double temperature, double no_speech, int64_t beam, Text id, Text *out, Text *msg) {
    uv_error err = {0};
    char *from = c_text(model), *file = c_text(path), *lang = c_text(language), *words = c_text(prompt), *name = c_text(id);
    uv_whisper_options o = {.language = lang, .prompt = words, .translate = flags & 1, .suppress_blank = flags & 2, .timestamps = flags & 4, .beam_search = flags & 8,
                            .temperature = (float)temperature, .no_speech_threshold = (float)no_speech, .beam_size = beam > 0 && beam < 100 ? (int32_t)beam : 1};
    char *text = uv_whisper_transcribe(from, file, &o, *name ? name : NULL, &err);
    if (text) set(out, text);
    free(from), free(file), free(lang), free(words), free(name), free(text);
    return done(text, &err, msg);
}
#endif
void uvk_speech_unload(void) { uv_speech_unload(); }
/* `names` has one name per line. */
int64_t uvk_unpack(Text archive, Text dir, Text names, Text *msg) {
    uv_error err = {0};
    char *from = c_text(archive), *to = c_text(dir), *all = c_text(names), *list[17] = {0};
    size_t n = 0;
    for (char *one = all, *end; n < 16 && one; one = end) {
        if ((end = strchr(one, '\n'))) *end++ = 0;
        list[n++] = one;
    }
    bool ok = uv_unpack(from, to, (const char *const *)list, &err);
    free(from), free(to), free(all);
    return done(ok, &err, msg);
}
