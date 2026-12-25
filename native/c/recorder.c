/* Recording: one thread per recording takes samples from a source (the system's microphones, or a test's own) through a
 * lock-free ring and writes a mono float WAV. */
#include "uv_internal.h"
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { RING_SECONDS = 11, STARTUP_MS = 10000, WAKE_MS = 100 };   /* the writer may stall this long before audio is lost */
enum { IDLE, STARTING, RUNNING, ENDED, ABANDONED };              /* ABANDONED: a start that timed out and is still shutting down */

struct uv_sink {
    uint32_t channels;
    float *ring;
    size_t size;
    _Atomic size_t written, read;       /* counts that only grow */
    _Atomic uint32_t dropped;
    _Atomic float level;
    _Atomic int failed;                 /* 1: `why` is being written, 2: it can be read */
    char why[512];
    dispatch_semaphore_t wake;
};

struct uv_recorder {
    uv_sink sink;
    const uv_source *source;
    _Atomic int refs, state;            /* state changes under lock */
    atomic_bool stop;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    uint32_t startup_ms;
    /* The recording. The worker owns these from start to end. */
    char *path, *device;
    uint32_t rate, channels;
    bool ok;
    uv_error err;
    uv_recording result;
};

/* ---- The realtime side ---- */

void uv_sink_samples(uv_sink *s, const float *in, uint32_t count) {
    atomic_store_explicit(&s->level, uv_level(in, count, s->channels), memory_order_relaxed);
    size_t at = atomic_load_explicit(&s->written, memory_order_relaxed), read = atomic_load_explicit(&s->read, memory_order_acquire);
    if (s->size - (at - read) < count) {
        atomic_fetch_add_explicit(&s->dropped, 1, memory_order_relaxed);
        return;
    }
    size_t from = at % s->size, first = s->size - from < count ? s->size - from : count;
    memcpy(s->ring + from, in, first * sizeof(float));
    memcpy(s->ring, in + first, (count - first) * sizeof(float));
    atomic_store_explicit(&s->written, at + count, memory_order_release);
}

void uv_sink_dropped(uv_sink *s) {
    atomic_fetch_add_explicit(&s->dropped, 1, memory_order_relaxed);
}

void uv_sink_failed(uv_sink *s, const char *why) {
    int none = 0;
    if (!atomic_compare_exchange_strong(&s->failed, &none, 1)) return;
    strlcpy(s->why, why, sizeof s->why);
    atomic_store(&s->failed, 2);
    dispatch_semaphore_signal(s->wake);
}

/* ---- The worker ---- */

typedef struct { uv_wav wav; uv_resampler resampler; uint64_t frames; float peak; } Capture;

static bool save(void *ctx, const float *samples, size_t count, uv_error *err) {
    Capture *c = ctx;
    float block[1024];
    while (count) {
        size_t n = count < 1024 ? count : 1024;
        for (size_t i = 0; i < n; i++) {
            float x = samples[i] < -1 ? -1 : samples[i] > 1 ? 1 : samples[i], size = fabsf(x);
            block[i] = x;
            c->peak = size > c->peak ? size : c->peak;
        }
        if (!uv_wav_write(&c->wav, block, n * sizeof(float), err)) return false;
        c->frames += n, samples += n, count -= n;
    }
    return true;
}

static bool drain(uv_sink *s, Capture *c, uv_error *err) {
    size_t end = atomic_load_explicit(&s->written, memory_order_acquire), at = atomic_load_explicit(&s->read, memory_order_relaxed);
    while (at != end) {
        size_t from = at % s->size, n = end - at < s->size - from ? end - at : s->size - from;
        if (!uv_resampler_push(&c->resampler, s->ring + from, n, s->channels, save, c, err)) return false;
        atomic_store_explicit(&s->read, at += n, memory_order_release);
    }
    return true;
}

static bool cancelled(uv_recorder *r, uv_error *err) { return atomic_load(&r->stop) && (uv_fail(err, UV_ERR_STARTUP, "startup cancelled"), true); }

static bool find_input(uv_recorder *r, uv_input *in, uv_error *err) {
    const uv_source *source = r->source;
    if (!r->device) return source->default_input(source->ctx, in, err);
    const char *name = strncmp(r->device, "cpal:", 5) ? r->device : r->device + 5;
    uv_input *list = NULL;
    int32_t cap = 0, n = 32;
    while (n > cap) {
        list = uv_grow(list, (size_t)(cap = n + 8) * sizeof *list);
        n = source->list(source->ctx, list, cap, err);
    }
    int32_t i = 0;
    while (i < n && strcmp(list[i].name, name)) i++;
    if (i < n) *in = list[i];
    free(list);
    return n >= 0 && (i < n || uv_fail(err, UV_ERR_DEVICE, "input device not found: %s", name));
}

/* The wanted format where the device has it, else the device's own; the resampler does the rest. */
static bool choose_format(const uv_recorder *r, const uv_input *in, uint32_t *rate, uint32_t *channels, uv_error *err) {
    *rate = r->rate, *channels = r->channels;
    for (uint32_t i = 0; i < in->rates; i++)
        if (in->channels == r->channels && (uint32_t)in->rate[i].min <= r->rate && (uint32_t)in->rate[i].max >= r->rate) return true;
    *rate = in->default_rate, *channels = in->default_channels;
    return (*rate && *channels) || uv_fail(err, UV_ERR_DEVICE, "query default input config: %s has no usable format", in->name);
}

static int create_private(const char *path, uv_error *err) {
    struct stat st;
    int fd = open(path, O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    if (fd < 0 && errno != ELOOP) return uv_fail(err, UV_ERR_FORMAT, "wav writer: %s (os error %d)", strerror(errno), errno), -1;
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode)) uv_fail(err, UV_ERR_IO, "not a private file: %s", path);
    else if (fchmod(fd, 0600) || ftruncate(fd, 0)) uv_fail_errno(err, errno);
    else return fd;
    if (fd >= 0) close(fd);
    return -1;
}

static bool capture(uv_recorder *r, Capture *c, uv_error *err) {
    uv_sink *s = &r->sink;
    uv_input in;
    uint32_t rate;
    if (cancelled(r, err)) return false;
    if (!r->rate || !r->channels) return uv_fail(err, UV_ERR_FORMAT, "sample rate and channels must be nonzero");
    if (!find_input(r, &in, err) || cancelled(r, err) || !choose_format(r, &in, &rate, &s->channels, err)) return false;
    s->size = (size_t)rate * RING_SECONDS * s->channels;
    s->ring = uv_alloc(s->size * sizeof(float));
    void *stream = r->source->open(r->source->ctx, &in, rate, s->channels, s, err);
    if (!stream) return false;
    int fd = create_private(r->path, err);
    bool ok = fd >= 0 && uv_wav_begin(&c->wav, fd, r->rate, true, err) && uv_resampler_init(&c->resampler, rate, r->rate, err) && !cancelled(r, err);
    if (ok && atomic_load(&s->failed) == 2) ok = uv_fail(err, UV_ERR_STREAM, "%s", s->why);
    if (ok) {
        pthread_mutex_lock(&r->lock);
        if (atomic_load(&r->state) == STARTING) atomic_store(&r->state, RUNNING);
        else ok = uv_fail(err, UV_ERR_STARTUP, "startup cancelled");
        pthread_cond_broadcast(&r->changed);
        pthread_mutex_unlock(&r->lock);
    }
    bool started = ok;   /* from here on the file belongs to the caller */
    while (ok && atomic_load(&s->failed) != 2 && !atomic_load(&r->stop)) {
        dispatch_semaphore_wait(s->wake, dispatch_time(DISPATCH_TIME_NOW, (int64_t)WAKE_MS * 1000000));
        ok = drain(s, c, err);
    }
    r->source->close(stream);
    ok = ok && drain(s, c, err) && uv_resampler_finish(&c->resampler, save, c, err);
    uint32_t dropped = atomic_load(&s->dropped);
    /* What was recorded before a device disappeared is kept; its error only counts when there is nothing. */
    if (ok && (!c->frames || c->peak < 1e-8f))
        ok = atomic_load(&s->failed) == 2 ? uv_fail(err, UV_ERR_STREAM, "%s", s->why) : uv_fail(err, UV_ERR_SILENT, "no audio was captured; check that the microphone is selected and not muted");
    if (ok && dropped) ok = uv_fail(err, UV_ERR_FORMAT, "audio capture buffer overflowed; dropped %u chunks", dropped);
    ok = ok && uv_wav_end(&c->wav, err);
    if (fd >= 0) close(fd);
    if (fd >= 0 && !started) unlink(r->path);
    r->result.duration_ms = c->frames * 1000 / r->rate;
    return ok;
}

static void unref(uv_recorder *r) {
    if (atomic_fetch_sub(&r->refs, 1) != 1) return;
    pthread_mutex_destroy(&r->lock);
    pthread_cond_destroy(&r->changed);
    dispatch_release(r->sink.wake);
    free(r);
}

static void *work(void *ctx) {
    uv_recorder *r = ctx;
    pthread_setname_np("ultravox-recorder");
    Capture *c = uv_alloc(sizeof *c);
    bool ok = capture(r, c, &r->err);
    uv_resampler_free(&c->resampler);
    free(c), free(r->sink.ring), free(r->path), free(r->device);
    pthread_mutex_lock(&r->lock);
    r->ok = ok;
    atomic_store(&r->sink.level, 0);
    atomic_store(&r->state, atomic_load(&r->state) == ABANDONED ? IDLE : ENDED);
    pthread_cond_broadcast(&r->changed);
    pthread_mutex_unlock(&r->lock);
    unref(r);
    return NULL;
}

/* ---- What the app calls ---- */

uv_recorder *uv_recorder_new_with(const uv_source *source) {
    uv_recorder *r = uv_alloc(sizeof *r);
    r->source = source, r->startup_ms = STARTUP_MS;
    atomic_store(&r->refs, 1);
    pthread_mutex_init(&r->lock, NULL);
    pthread_cond_init(&r->changed, NULL);
    r->sink.wake = dispatch_semaphore_create(0);
    return r;
}
uv_recorder *uv_recorder_new(void) { return uv_recorder_new_with(uv_system_source()); }
void uv_recorder_startup_limit(uv_recorder *r, uint32_t ms) { r->startup_ms = ms; }

static bool private_parent(const char *path, uv_error *err) {
    char dir[4096];
    struct stat st;
    if (strlcpy(dir, path, sizeof dir) >= sizeof dir) return uv_fail_errno(err, ENAMETOOLONG);
    char *end = strrchr(dir, '/');
    if (!end || end == dir) return true;
    *end = 0;
    for (char *p = dir + 1; p <= end; p++)
        if (p == end || *p == '/') {
            *p = 0;
            if (mkdir(dir, 0777) && errno != EEXIST && stat(dir, &st)) return uv_fail_errno(err, errno);
            if (p != end) *p = '/';
        }
    if (lstat(dir, &st)) return uv_fail_errno(err, errno);
    if (S_ISLNK(st.st_mode)) return true;       /* the user's own layout */
    if (!S_ISDIR(st.st_mode)) return uv_fail(err, UV_ERR_IO, "not a private directory: %s", dir);
    return (st.st_mode & 0777) == 0700 || !chmod(dir, 0700) || uv_fail_errno(err, errno);
}

static void request_stop(uv_recorder *r) {
    atomic_store(&r->stop, true);
    dispatch_semaphore_signal(r->sink.wake);
}

bool uv_recorder_start(uv_recorder *r, const char *path, const char *device, uint32_t rate, uint16_t channels, uint64_t *start_time_ms, uv_error *err) {
    struct timespec now;
    pthread_attr_t attr;
    pthread_t thread;
    pthread_mutex_lock(&r->lock);
    int state = atomic_load(&r->state);
    bool ok = state == IDLE;
    if (state == RUNNING || state == ENDED) uv_fail(err, UV_ERR_ALREADY_RECORDING, "recording already in progress");
    else if (!ok) uv_fail(err, UV_ERR_STARTUP, "previous recorder is still shutting down");
    if (!ok || !private_parent(path, err)) {
        pthread_mutex_unlock(&r->lock);
        return false;
    }
    uv_sink *s = &r->sink;
    atomic_store(&s->written, 0), atomic_store(&s->read, 0), atomic_store(&s->dropped, 0), atomic_store(&s->level, 0), atomic_store(&s->failed, 0);
    while (!dispatch_semaphore_wait(s->wake, DISPATCH_TIME_NOW)) {}
    clock_gettime(CLOCK_REALTIME, &now);
    r->result = (uv_recording){.start_time_ms = (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000};
    r->path = strdup(path), r->device = device && *device ? strdup(device) : NULL;
    r->rate = rate, r->channels = channels;
    s->ring = NULL;
    atomic_store(&r->stop, false);
    atomic_store(&r->state, STARTING);
    atomic_fetch_add(&r->refs, 1);
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_set_qos_class_np(&attr, QOS_CLASS_USER_INITIATED, 0);
    int rc = pthread_create(&thread, &attr, work, r);
    pthread_attr_destroy(&attr);
    if (rc) {
        free(r->path), free(r->device);
        atomic_store(&r->state, IDLE);
        atomic_fetch_sub(&r->refs, 1);
        ok = uv_fail(err, UV_ERR_STARTUP, "spawn recorder thread: %s (os error %d)", strerror(rc), rc);
    }
    uint64_t end = clock_gettime_nsec_np(CLOCK_MONOTONIC) + r->startup_ms * 1000000ull;
    while (ok && atomic_load(&r->state) == STARTING) {
        uint64_t t = clock_gettime_nsec_np(CLOCK_MONOTONIC);
        if (t >= end) {
            atomic_store(&r->state, ABANDONED);
            request_stop(r);
            ok = uv_fail(err, UV_ERR_STARTUP, "recorder readiness timed out after %u ms", r->startup_ms);
        } else {
            struct timespec wait = {.tv_sec = (time_t)((end - t) / 1000000000), .tv_nsec = (long)((end - t) % 1000000000)};
            pthread_cond_timedwait_relative_np(&r->changed, &r->lock, &wait);
        }
    }
    /* ENDED with an error before anyone saw it running is a failed start; after that it waits for uv_recorder_stop. */
    if (ok && atomic_load(&r->state) == ENDED && !r->ok) {
        atomic_store(&r->state, IDLE);
        if (err) *err = r->err;
        ok = false;
    }
    if (ok && start_time_ms) *start_time_ms = r->result.start_time_ms;
    pthread_mutex_unlock(&r->lock);
    return ok;
}

bool uv_recorder_stop(uv_recorder *r, uv_recording *out, uv_error *err) {
    pthread_mutex_lock(&r->lock);
    int state = atomic_load(&r->state);
    if (state != RUNNING && state != ENDED) {
        pthread_mutex_unlock(&r->lock);
        return uv_fail(err, UV_ERR_NOT_RECORDING, "not recording");
    }
    request_stop(r);
    while (atomic_load(&r->state) != ENDED) pthread_cond_wait(&r->changed, &r->lock);
    bool ok = r->ok;
    uv_recording result = r->result;
    if (!ok && err) *err = r->err;
    atomic_store(&r->state, IDLE);
    pthread_mutex_unlock(&r->lock);
    if (ok && result.duration_ms < 100) ok = uv_fail(err, UV_ERR_FORMAT, "recording too short (less than 100ms)");
    if (ok && out) *out = result;
    return ok;
}

bool uv_recorder_is_recording(uv_recorder *r) { return atomic_load(&r->state) == RUNNING; }
float uv_recorder_level(uv_recorder *r) { return uv_recorder_is_recording(r) ? atomic_load_explicit(&r->sink.level, memory_order_relaxed) : 0; }

void uv_recorder_free(uv_recorder *r) {
    if (!r) return;
    request_stop(r);
    unref(r);
}

int32_t uv_devices_of(const uv_source *source, uv_device *out, int32_t cap, uv_error *err) {
    uv_input preferred, *list = uv_alloc((size_t)(cap > 0 ? cap : 1) * sizeof *list);
    if (!source->default_input(source->ctx, &preferred, NULL)) *preferred.name = 0;
    int32_t n = source->list(source->ctx, list, cap, err);
    for (int32_t i = 0; i < n && i < cap; i++) {
        snprintf(out[i].id, sizeof out[i].id, "cpal:%s", list[i].name);
        strlcpy(out[i].name, list[i].name, sizeof out[i].name);
        out[i].is_default = !strcmp(list[i].name, preferred.name);
    }
    free(list);
    return n;
}
int32_t uv_devices(uv_device *out, int32_t cap, uv_error *err) { return uv_devices_of(uv_system_source(), out, cap, err); }
