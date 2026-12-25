/* Recording with a source of its own: no microphone is opened. */
#include "../c/uv_internal.h"
#include "check.h"
#ifdef _WIN32
#include <malloc.h>
#elif defined __APPLE__
#include <malloc/malloc.h>
#elif defined __linux__
#include <malloc.h>
#endif
#include <pthread.h>
#include <stdatomic.h>

typedef struct {
    uv_input in[3];
    int count;
    const char *list_error, *default_error, *open_error;
    bool hang, fail_early;              /* open waits for `release` */
    _Atomic bool release;
    _Atomic int opened, closed;
    uint32_t rate, channels;
    char name[256];
    uv_sink *sink;
} Fake;

static int32_t fake_list(void *ctx, uv_input *out, int32_t cap, uv_error *err) {
    Fake *f = ctx;
    if (f->list_error) return uv_fail(err, UV_ERR_DEVICE, "%s", f->list_error), -1;
    for (int i = 0; i < f->count && i < cap; i++) out[i] = f->in[i];
    return f->count;
}
static bool fake_default(void *ctx, uv_input *out, uv_error *err) {
    Fake *f = ctx;
    if (f->default_error) return uv_fail(err, UV_ERR_DEVICE, "%s", f->default_error);
    for (int i = 0; i < f->count; i++)
        if (f->in[i].is_default) return *out = f->in[i], true;
    return uv_fail(err, UV_ERR_DEVICE, "no default input device");
}
static void *fake_open(void *ctx, const uv_input *in, uint32_t rate, uint32_t channels, uv_sink *sink, uv_error *err) {
    Fake *f = ctx;
    atomic_fetch_add(&f->opened, 1);
    f->rate = rate, f->channels = channels, f->sink = sink;
    strcpy(f->name, in->name);
    while (f->hang && !atomic_load(&f->release)) usleep(1000);
    if (f->open_error) return uv_fail(err, UV_ERR_STREAM, "%s", f->open_error), NULL;
    if (f->fail_early) uv_sink_failed(sink, "The requested device is no longer available.");
    return f;
}
static void fake_close(void *stream) { atomic_fetch_add(&((Fake *)stream)->closed, 1); }

/* A name the list does not show, as the ALSA names that UltraVox 0.13 saved on Linux. */
static bool fake_find(void *ctx, const char *name, uv_input *out) {
    Fake *f = ctx;
    return !strcmp(name, "hidden") && (*out = f->in[2], true);
}

static uv_input input(const char *name, bool preferred, uint32_t channels, double low, double high, uint32_t rate) {
    uv_input in = {.is_default = preferred, .channels = channels, .rates = 1, .rate = {{low, high}}, .default_rate = rate, .default_channels = channels};
    strcpy(in.name, name);
    return in;
}
#define FAKE(...) Fake f = {.in = {input("Built-in", true, 1, 48000, 48000, 48000), input("USB Mic", false, 2, 44100, 44100, 44100), input("Headset", false, 1, 16000, 16000, 16000)}, .count = 3, __VA_ARGS__}; \
    uv_source source = {&f, fake_list, fake_default, fake_open, fake_close, fake_find}; uv_recorder *r = uv_recorder_new_with(&source); uv_error err = {0}; uv_recording rec = {0}; (void)rec; (void)err

static char dir[700], path[800];
static void push(Fake *f, float value, uint32_t frames) {
    float block[4096];
    for (uint32_t i = 0; i < frames * f->channels; i++) block[i] = value;
    uv_sink_samples(f->sink, block, frames * f->channels);
}
static float *read_wav(size_t *count) {
    FILE *in = fopen(path, "rb");
    uint8_t h[68];
    uint32_t bytes = 0;
    float *data = NULL;
    *count = 0;
    if (in && fread(h, 68, 1, in) == 1) {
        memcpy(&bytes, h + 64, 4);
        data = malloc(bytes + 1);
        *count = fread(data, 4, bytes / 4, in);
        CHECK(*count == bytes / 4 && !memcmp(h + 60, "data", 4) && h[22] == 1 && h[34] == 32);
    }
    if (in) fclose(in);
    return data;
}
static bool wait_until(bool (*done)(uv_recorder *), uv_recorder *r) {
    for (int i = 0; i < 2000 && !done(r); i++) usleep(1000);
    return done(r);
}
static bool ended(uv_recorder *r) { return !uv_recorder_is_recording(r); }

static void level_meter(void) {
    float quiet[4] = {0}, floor[4] = {1e-3f, 1e-3f, 1e-3f, 1e-3f}, full[4] = {1, 1, 1, 1}, opposite[4] = {.5f, -.5f, .5f, -.5f}, mid[2] = {.03f, -.03f};
    CHECK(uv_level(quiet, 4, 1) == 0 && uv_level(floor, 4, 1) == 0 && uv_level(full, 4, 1) == 1 && uv_level(full, 0, 1) == 0 && uv_level(full, 4, 0) == 0);
    CHECK(uv_level(opposite, 4, 2) == 0);           /* mixed to mono first */
    CHECK(fabsf(uv_level(mid, 2, 1) - .5183f) < 1e-3f, "%f", (double)uv_level(mid, 2, 1));
}

typedef struct { float out[200000]; size_t count; } Kept;
static bool keep(void *ctx, const float *x, size_t n, uv_error *err) { (void)err; Kept *k = ctx; memcpy(k->out + k->count, x, n * 4), k->count += n; return true; }

static void resampler_ignores_chunk_borders(void) {
    static float in[96000];
    static Kept whole, parts;
    for (int i = 0; i < 96000; i++) in[i] = sinf((float)i * .05f) * .4f;
    static const uint32_t rates[][3] = {{44100, 16000, 2}, {48000, 16000, 2}, {48000, 16000, 1}, {8000, 16000, 1}, {96000, 16000, 2}, {16000, 16000, 1}, {22050, 48000, 1}};
    for (size_t t = 0; t < sizeof rates / sizeof *rates; t++) {
        uint32_t from = rates[t][0], to = rates[t][1], channels = rates[t][2];
        size_t count = to > from ? 48000 : 96000;
        uv_resampler a, b;
        uv_error err;
        whole.count = parts.count = 0;
        CHECK(uv_resampler_init(&a, from, to, &err) && uv_resampler_init(&b, from, to, &err));
        CHECK(uv_resampler_push(&a, in, count, channels, keep, &whole, &err) && uv_resampler_finish(&a, keep, &whole, &err));
        size_t largest = 0;
        for (size_t at = 0, n = 1; at < count; at += n, n = n * 7 % 1000 + 1) {
            n *= channels, n = n < count - at ? n : count - at;
            uv_resampler_push(&b, in + at, n, channels, keep, &parts, &err);
            largest = b.count > largest ? b.count : largest;
            n /= channels, at += n * (channels - 1);
        }
        uv_resampler_finish(&b, keep, &parts, &err);
        CHECK(whole.count == (size_t)((uint64_t)(count / channels) * to / from), "%zu", whole.count);
        CHECK(whole.count == parts.count && !memcmp(whole.out, parts.out, whole.count * 4), "%u to %u", from, to);
        CHECK(largest < 1100, "holds %zu frames", largest);
        uv_resampler_free(&a), uv_resampler_free(&b);
    }
}
static void resampler_refuses_bad_input(void) {
    float bad[3] = {NAN, INFINITY, -INFINITY}, huge[2] = {3e38f, 3e38f};
    static Kept k;
    uv_resampler r;
    uv_error err;
    CHECK(!uv_resampler_init(&r, 0, 1, &err) && !uv_resampler_init(&r, 1, 0, &err));
    SAYS(err, "sample rates must be greater than zero");
    uv_resampler_init(&r, 16000, 16000, &err);
    for (int i = 0; i < 3; i++) CHECK(!uv_resampler_push(&r, bad + i, 1, 1, keep, &k, &err));
    SAYS(err, "audio contains non-finite samples");
    CHECK(!uv_resampler_push(&r, huge, 2, 2, keep, &k, &err));
    SAYS(err, "resampler mix contains non-finite samples");
    CHECK(!uv_resampler_push(&r, huge, 1, 2, keep, &k, &err));
    SAYS(err, "incomplete audio frame");
    CHECK(!uv_resampler_push(&r, huge, 1, 0, keep, &k, &err));
    SAYS(err, "zero channels");
    uv_resampler_free(&r);
}

static void device_list(void) {
    FAKE(0);
    uv_device d[3];
    CHECK(uv_devices_of(&source, d, 3, &err) == 3);
    CHECK(!strcmp(d[0].id, "cpal:Built-in") && !strcmp(d[1].name, "USB Mic") && d[0].is_default && !d[1].is_default && !d[2].is_default);
    CHECK(uv_devices_of(&source, d, 1, &err) == 3);
    f.default_error = "none";
    CHECK(uv_devices_of(&source, d, 3, &err) == 3 && !d[0].is_default);
    f.list_error = "enumerate input devices: synthetic";
    CHECK(uv_devices_of(&source, d, 3, &err) == -1);
    SAYS(err, "audio device error: enumerate input devices: synthetic");
    uv_recorder_free(r);
}

static void records_default_device(void) {
    FAKE(0);
    uint64_t start = 0;
    CHECK(uv_recorder_start(r, path, NULL, 16000, 1, &start, &err), "%s", err.text);
    CHECK(start > 1700000000000ull && uv_recorder_is_recording(r) && uv_recorder_level(r) == 0);
    CHECK(!strcmp(f.name, "Built-in") && f.rate == 48000 && f.channels == 1);
    for (int i = 0; i < 100; i++) push(&f, .25f, 480);
    CHECK(fabsf(uv_recorder_level(r) - uv_level((float[]){.25f}, 1, 1)) < 1e-6f);
    CHECK(!uv_recorder_start(r, path, NULL, 16000, 1, NULL, &err) && err.code == UV_ERR_ALREADY_RECORDING);
    CHECK(uv_recorder_stop(r, &rec, &err), "%s", err.text);
    CHECK(rec.duration_ms == 1000 && rec.start_time_ms == start && f.closed == 1);
    CHECK(!uv_recorder_is_recording(r) && uv_recorder_level(r) == 0);
    CHECK(!uv_recorder_stop(r, NULL, &err) && err.code == UV_ERR_NOT_RECORDING);
    size_t n;
    float *x = read_wav(&n);
    CHECK(n == 16000 && x[0] == .25f && x[15999] == .25f);
    CHECK(only_mine(path) && only_mine(dir));
    free(x), uv_recorder_free(r);
}
static void hidden_device_is_found_by_name(void) {
    FAKE(0);
    CHECK(uv_recorder_start(r, path, "cpal:hidden", 16000, 1, NULL, &err) && !strcmp(f.name, "Headset"), "%s", err.text);
    push(&f, .5f, 3200);
    CHECK(uv_recorder_stop(r, &rec, &err) && rec.duration_ms == 200);
    CHECK(!uv_recorder_start(r, path, "cpal:gone", 16000, 1, NULL, &err));
    SAYS(err, "input device not found: gone");
    uv_recorder_free(r);
}
static void default_change_is_used_next_time(void) {
    FAKE(0);
    CHECK(uv_recorder_start(r, path, "", 16000, 1, NULL, &err));
    f.in[0].is_default = false, f.in[2].is_default = true;
    push(&f, .5f, 4800 * 2 / 3), push(&f, .5f, 4096), push(&f, .5f, 4096);
    CHECK(uv_recorder_is_recording(r) && uv_recorder_stop(r, &rec, &err) && !strcmp(f.name, "Built-in"));
    CHECK(uv_recorder_start(r, path, NULL, 16000, 1, NULL, &err) && !strcmp(f.name, "Headset") && f.rate == 16000);
    push(&f, .5f, 3200);
    CHECK(uv_recorder_stop(r, &rec, &err) && rec.duration_ms == 200);
    uv_recorder_free(r);
}
static void chosen_device_and_mixing(void) {
    FAKE(0);
    CHECK(uv_recorder_start(r, path, "cpal:USB Mic", 16000, 1, NULL, &err) && !strcmp(f.name, "USB Mic") && f.rate == 44100 && f.channels == 2);
    float block[882];
    for (int i = 0; i < 441; i++) block[2 * i] = 3, block[2 * i + 1] = i < 220 ? -2.5f : 3;     /* mono .25, then 3, which is cut to 1 */
    for (int i = 0; i < 100; i++) uv_sink_samples(f.sink, block, 882);
    CHECK(uv_recorder_stop(r, &rec, &err) && rec.duration_ms == 1000);
    size_t n;
    float *x = read_wav(&n);
    CHECK(n == 16000 && x[0] == .25f && x[100] == 1);
    free(x);
    CHECK(uv_recorder_start(r, path, "Headset", 16000, 1, NULL, &err) && !strcmp(f.name, "Headset"));
    CHECK(!uv_recorder_stop(r, NULL, &err) && err.code == UV_ERR_SILENT);
    CHECK(!uv_recorder_start(r, path, "cpal:Missing Mic", 16000, 1, NULL, &err));
    SAYS(err, "audio device error: input device not found: Missing Mic");
    uv_recorder_free(r);
}
static void lost_device_keeps_the_audio(void) {
    FAKE(0);
    CHECK(uv_recorder_start(r, path, "Headset", 16000, 1, NULL, &err));
    push(&f, .25f, 800), push(&f, -.25f, 800);
    uv_sink_failed(f.sink, "gone"), uv_sink_failed(f.sink, "again");
    CHECK(wait_until(ended, r) && uv_recorder_level(r) == 0 && f.closed == 1);
    CHECK(!uv_recorder_start(r, path, NULL, 16000, 1, NULL, &err) && err.code == UV_ERR_ALREADY_RECORDING);
    CHECK(uv_recorder_stop(r, &rec, &err) && rec.duration_ms == 100);
    size_t n;
    float *x = read_wav(&n);
    CHECK(n == 1600 && x[0] == .25f && x[1599] == -.25f);
    free(x), uv_recorder_free(r);
}
static void lost_device_without_audio_names_the_cause(void) {
    FAKE(0);
    CHECK(uv_recorder_start(r, path, "Headset", 16000, 1, NULL, &err));
    uv_sink_failed(f.sink, "The requested device is no longer available.");
    CHECK(!uv_recorder_stop(r, &rec, &err) && err.code == UV_ERR_STREAM);
    SAYS(err, "audio stream error: The requested device is no longer available.");
    uv_recorder_free(r);
}
static void silence_short_and_overflow(void) {
    FAKE(0);
    uv_recorder_start(r, path, "Headset", 16000, 1, NULL, &err);
    push(&f, 0, 3200);
    CHECK(!uv_recorder_stop(r, NULL, &err));
    SAYS(err, "no audio was captured; check that the microphone is selected and not muted");
    uv_recorder_start(r, path, "Headset", 16000, 1, NULL, &err);
    push(&f, .5f, 1599);
    CHECK(!uv_recorder_stop(r, NULL, &err));
    SAYS(err, "audio format error: recording too short (less than 100ms)");
    uv_recorder_start(r, path, "Headset", 16000, 1, NULL, &err);
    for (int i = 0; i < 400; i++) push(&f, .5f, 4096);       /* 102 s at once */
    CHECK(!uv_recorder_stop(r, NULL, &err));
    SAYS(err, "audio format error: audio capture buffer overflowed; dropped ");
    uv_recorder_start(r, path, "Headset", 16000, 1, NULL, &err);
    push(&f, NAN, 100);
    CHECK(!uv_recorder_stop(r, NULL, &err));
    SAYS(err, "non-finite");
    uv_recorder_free(r);
}
static void failed_starts(void) {
    FAKE(.open_error = "build input stream: synthetic");
    unlink(path);
    CHECK(!uv_recorder_start(r, path, NULL, 16000, 1, NULL, &err) && !uv_recorder_is_recording(r));
    SAYS(err, "audio stream error: build input stream: synthetic");
    f.open_error = NULL, f.default_error = "no default input device";
    CHECK(!uv_recorder_start(r, path, NULL, 16000, 1, NULL, &err));
    SAYS(err, "audio device error: no default input device");
    f.default_error = NULL, f.list_error = "enumerate input devices: synthetic";
    CHECK(!uv_recorder_start(r, path, "Headset", 16000, 1, NULL, &err));
    SAYS(err, "audio device error: enumerate input devices: synthetic");
    f.list_error = NULL, f.in[0].default_rate = 0;
    CHECK(!uv_recorder_start(r, path, NULL, 16000, 1, NULL, &err));
    SAYS(err, "audio device error: query default input config: ");
    f.in[0].default_rate = 48000;
    CHECK(!uv_recorder_start(r, path, NULL, 0, 1, NULL, &err) && !uv_recorder_start(r, path, NULL, 16000, 0, NULL, &err));
    SAYS(err, "sample rate and channels must be nonzero");
    CHECK(access(path, F_OK));
    f.fail_early = true;
    CHECK(!uv_recorder_start(r, path, NULL, 16000, 1, NULL, &err) && err.code == UV_ERR_STREAM && access(path, F_OK));
    f.fail_early = false;
    int before = f.opened - f.closed;
#ifdef _WIN32
    (void)before;                       /* only administrators may make links there */
#else
    char link[820], target[820];
    snprintf(link, sizeof link, "%s.link", path), snprintf(target, sizeof target, "%s.target", path);
    FILE *t = fopen(target, "w");
    fputs("mine", t), fclose(t), symlink(target, link);
    CHECK(!uv_recorder_start(r, link, NULL, 16000, 1, NULL, &err));
    SAYS(err, "not a private file");
    struct stat st;
    CHECK(!stat(target, &st) && st.st_size == 4 && f.opened - f.closed == before);
    unlink(link), unlink(target);
#endif
    uv_recorder_free(r);
}
static void slow_start_times_out(void) {
    FAKE(.hang = true);
    uv_recorder_startup_limit(r, 20);
    unlink(path);
    CHECK(!uv_recorder_start(r, path, NULL, 16000, 1, NULL, &err) && err.code == UV_ERR_STARTUP && !uv_recorder_is_recording(r));
    SAYS(err, "recorder readiness timed out after 20 ms");
    CHECK(!uv_recorder_start(r, path, NULL, 16000, 1, NULL, &err) && f.opened == 1);
    SAYS(err, "previous recorder is still shutting down");
    CHECK(!uv_recorder_stop(r, NULL, &err) && err.code == UV_ERR_NOT_RECORDING);
    f.release = true;
    for (int i = 0; i < 2000 && !f.closed; i++) usleep(1000);
    CHECK(f.closed == 1);
    bool again = false;
    uv_recorder_startup_limit(r, 5000);
    for (int i = 0; i < 2000 && !(again = uv_recorder_start(r, path, NULL, 16000, 1, NULL, &err)); i++) usleep(1000);
    CHECK(again, "%s", err.text);
    uv_recorder_stop(r, NULL, &err), unlink(path);
    f.release = false;
    f.closed = 0;
    uv_recorder_startup_limit(r, 20);
    CHECK(!uv_recorder_start(r, path, NULL, 16000, 1, NULL, &err));
    uv_recorder_free(r);                        /* while its thread still starts */
    f.release = true;
    for (int i = 0; i < 2000 && !f.closed; i++) usleep(1000);
    CHECK(f.closed == 1);
    usleep(20000);
    CHECK(access(path, F_OK));
}
static void free_ends_a_recording(void) {
    FAKE(0);
    CHECK(uv_recorder_start(r, path, NULL, 16000, 1, NULL, &err));
    push(&f, .5f, 4096);
    uv_recorder_free(r);
    for (int i = 0; i < 2000 && !f.closed; i++) usleep(1000);
    CHECK(f.closed == 1);
    usleep(20000);
}
static void *feed(void *ctx) {
    Fake *f = ctx;
    float block[128];
    static const uint32_t total = 160000;
    for (uint32_t at = 0; at < total;) {
        for (int i = 0; i < 128; i++) block[i] = (float)((at + (uint32_t)i) % 1000 + 1) / 2000;
        uv_sink_samples(f->sink, block, 128), at += 128;
        if (at % 3200 == 0) usleep(1000);
    }
    return NULL;
}
static void every_sample_arrives_once(void) {
    FAKE(0);
    pthread_t t;
    CHECK(uv_recorder_start(r, path, "Headset", 16000, 1, NULL, &err));
    pthread_create(&t, NULL, feed, &f);
    pthread_join(t, NULL);
    CHECK(uv_recorder_stop(r, &rec, &err) && rec.duration_ms == 10000, "%s", err.text);
    size_t n, wrong = 0;
    float *x = read_wav(&n);
    for (size_t i = 0; i < n; i++) wrong += x[i] != (float)(i % 1000 + 1) / 2000;
    CHECK(n == 160000 && !wrong, "%zu samples, %zu wrong", n, wrong);
    free(x), uv_recorder_free(r);
}

#ifndef __APPLE__
/* c/clack.c names it; test_whisper.c has its tests. */
char *uv_whisper_transcribe(const char *model, const char *path, const uv_whisper_options *o, const char *id, uv_error *err) { return (void)model, (void)path, (void)o, (void)id, (void)err, NULL; }
#endif
typedef struct { char *data; size_t len, cap; } ClackText;
extern int64_t uvk_devices(int64_t *count, ClackText *msg);
extern bool uvk_device(int64_t i, ClackText *id, ClackText *name);
extern void uvk_devices_free(void);

static void free_text(ClackText *t) {
    if (t->cap) free(t->data);
    *t = (ClackText){0};
}
static void *list_devices_thread(void *arg) {
    bool explicit_free = *(bool *)arg;
    int64_t count = 0;
    ClackText msg = {0};
    int64_t code = uvk_devices(&count, &msg);
#ifdef __APPLE__
    CHECK(code == UV_OK, "%s", msg.data ? msg.data : "");
#else
    CHECK(code == UV_OK || (code == UV_ERR_DEVICE && msg.len > 0 && !count), "%s", msg.data ? msg.data : "");      /* a machine without a sound system */
#endif
    CHECK(count >= 0);
    for (int64_t i = 0; i < count; i++) {
        ClackText id = {0}, name = {0};
        (void)uvk_device(i, &id, &name);
        CHECK(id.len > 0 && name.len > 0);
        free_text(&id), free_text(&name);
    }
    if (explicit_free) {
        uvk_devices_free();
        ClackText id = {0}, name = {0};
        CHECK(!uvk_device(0, &id, &name));
        free_text(&id), free_text(&name);
    }
    free_text(&msg);
    return NULL;
}
#ifndef SANITIZED
static size_t heap_used(void) {
#ifdef __APPLE__
    malloc_statistics_t now = {0};
    malloc_zone_statistics(NULL, &now);
    return now.size_in_use;
#elif defined __linux__
    return mallinfo2().uordblks;
#else
    size_t sum = 0;
    _HEAPINFO at = {0};
    while (_heapwalk(&at) == _HEAPOK) sum += at._useflag == _USEDENTRY ? at._size : 0;
    return sum;
#endif
}
#endif
static void device_list_releases_thread_memory(void) {
    /* Runs the real uvk_devices/uvk_device/uvk_devices_free path (properties only, no recording) on short-lived threads. */
    bool free_now = true, free_on_exit = false;
    for (int i = 0; i < 4; i++) {
        pthread_t t;
        pthread_create(&t, NULL, list_devices_thread, &free_now);
        pthread_join(t, NULL);
    }
#ifndef SANITIZED
    size_t before = heap_used();
    const int rounds = 120;
#else
    const int rounds = 8;
#endif
    for (int i = 0; i < rounds; i++) {
        pthread_t t;
        pthread_create(&t, NULL, list_devices_thread, i % 2 == 0 ? &free_now : &free_on_exit);
        pthread_join(t, NULL);
    }
#ifndef SANITIZED
    size_t after = heap_used();
    /* Previously each thread leaked >= 20 * sizeof(uv_device) (~10.4 KB, >1.2 MB over 120 threads). */
    size_t growth = after > before ? after - before : 0;
    CHECK(growth < (size_t)rounds * 2048, "heap grew by %zu bytes over %d threads", growth, rounds);
#endif
}

int main(void) {
    temp_dir(dir, sizeof dir - 10, "record");
    strcat(dir, "/deep/er");
    snprintf(path, sizeof path, "%s/r.wav", dir);
    TEST(level_meter); TEST(resampler_ignores_chunk_borders); TEST(resampler_refuses_bad_input); TEST(device_list);
    TEST(records_default_device); TEST(hidden_device_is_found_by_name); TEST(default_change_is_used_next_time); TEST(chosen_device_and_mixing);
    TEST(lost_device_keeps_the_audio); TEST(lost_device_without_audio_names_the_cause); TEST(silence_short_and_overflow);
    TEST(failed_starts); TEST(slow_start_times_out); TEST(free_ends_a_recording); TEST(every_sample_arrives_once); TEST(device_list_releases_thread_memory);
    unlink(path), rmdir(dir);
    *strrchr(dir, '/') = 0, rmdir(dir);
    *strrchr(dir, '/') = 0, rmdir(dir);
    return report("record");
}
