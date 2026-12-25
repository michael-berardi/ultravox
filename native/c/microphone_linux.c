/* Microphones on Linux: PulseAudio, which PipeWire speaks too, and ALSA where neither runs. Both libraries are opened when needed,
 * so the program starts without them. The declarations are the parts of their C interface that are used here. */
#include "uv_internal.h"
#include <dlfcn.h>
#include <stdatomic.h>

static _Atomic uint64_t generation = 1;
static const char GONE[] = "The requested device is no longer available. For example, it has been unplugged.";

/* Fills a table of functions; false when one is missing. */
static bool symbols(void *library, const char *const *names, void *table) {
    for (char *to = table; *names; names++, to += sizeof(void *)) {
        void *found = dlsym(library, *names);
        if (!found) return false;
        memcpy(to, &found, sizeof found);
    }
    return true;
}

/* ---- PulseAudio ---- */

typedef struct pa_threaded_mainloop pa_threaded_mainloop;
typedef struct pa_mainloop_api pa_mainloop_api;
typedef struct pa_context pa_context;
typedef struct pa_stream pa_stream;
typedef struct pa_operation pa_operation;
typedef struct { int format; uint32_t rate; uint8_t channels; } pa_sample_spec;
typedef struct { uint8_t channels; int map[32]; } pa_channel_map;
typedef struct { uint8_t channels; uint32_t values[32]; } pa_cvolume;
typedef struct { uint32_t maxlength, tlength, prebuf, minreq, fragsize; } pa_buffer_attr;
typedef struct {            /* the beginning of it */
    const char *name;
    uint32_t index;
    const char *description;
    pa_sample_spec sample_spec;
    pa_channel_map channel_map;
    uint32_t owner_module;
    pa_cvolume volume;
    int mute;
    uint32_t monitor_of_sink;
} pa_source_info;
typedef struct {
    const char *user_name, *host_name, *server_version, *server_name;
    pa_sample_spec sample_spec;
    const char *default_sink_name, *default_source_name;
} pa_server_info;
enum { CONTEXT_READY = 4, CONTEXT_FAILED = 5, STREAM_READY = 2, STREAM_FAILED = 3, OPERATION_RUNNING = 0, FLOAT32LE = 5, DONT_MOVE = 0x200, ADJUST_LATENCY = 0x2000, WATCH_SOURCES = 2, WATCH_SERVER = 0x80 };

#define PULSE(X) \
    X(pa_threaded_mainloop *, threaded_mainloop_new, (void)) \
    X(int, threaded_mainloop_start, (pa_threaded_mainloop *)) \
    X(void, threaded_mainloop_stop, (pa_threaded_mainloop *)) \
    X(void, threaded_mainloop_free, (pa_threaded_mainloop *)) \
    X(void, threaded_mainloop_lock, (pa_threaded_mainloop *)) \
    X(void, threaded_mainloop_unlock, (pa_threaded_mainloop *)) \
    X(pa_mainloop_api *, threaded_mainloop_get_api, (pa_threaded_mainloop *)) \
    X(pa_context *, context_new, (pa_mainloop_api *, const char *name)) \
    X(int, context_connect, (pa_context *, const char *server, int flags, const void *spawn)) \
    X(int, context_get_state, (pa_context *)) \
    X(int, context_errno, (pa_context *)) \
    X(void, context_disconnect, (pa_context *)) \
    X(void, context_unref, (pa_context *)) \
    X(void, context_set_state_callback, (pa_context *, void (*)(pa_context *, void *), void *)) \
    X(void, context_set_subscribe_callback, (pa_context *, void (*)(pa_context *, int event, uint32_t index, void *), void *)) \
    X(pa_operation *, context_subscribe, (pa_context *, int mask, void (*)(pa_context *, int, void *), void *)) \
    X(pa_operation *, context_get_source_info_list, (pa_context *, void (*)(pa_context *, const pa_source_info *, int end, void *), void *)) \
    X(pa_operation *, context_get_server_info, (pa_context *, void (*)(pa_context *, const pa_server_info *, void *), void *)) \
    X(int, operation_get_state, (pa_operation *)) \
    X(void, operation_cancel, (pa_operation *)) \
    X(void, operation_unref, (pa_operation *)) \
    X(pa_stream *, stream_new, (pa_context *, const char *name, const pa_sample_spec *, const pa_channel_map *)) \
    X(void, stream_set_state_callback, (pa_stream *, void (*)(pa_stream *, void *), void *)) \
    X(void, stream_set_read_callback, (pa_stream *, void (*)(pa_stream *, size_t, void *), void *)) \
    X(int, stream_connect_record, (pa_stream *, const char *device, const pa_buffer_attr *, int flags)) \
    X(int, stream_get_state, (pa_stream *)) \
    X(int, stream_peek, (pa_stream *, const void **data, size_t *bytes)) \
    X(int, stream_drop, (pa_stream *)) \
    X(int, stream_disconnect, (pa_stream *)) \
    X(void, stream_unref, (pa_stream *)) \
    X(const char *, strerror, (int))
#define FIELD(result, name, args) result (*name) args;
#define NAME(result, name, args) "pa_" #name,
static struct { PULSE(FIELD) } pa;
static bool have_pulse;
static void open_pulse(void) {
    static const char *const names[] = {PULSE(NAME) NULL};
    void *library = dlopen("libpulse.so.0", RTLD_NOW | RTLD_LOCAL);
    have_pulse = library && symbols(library, names, &pa);
}

/* One connection for everything; a recording keeps its own alive when the server goes and a new one is made. */
typedef struct { pa_threaded_mainloop *loop; pa_context *context; int users; } Server;
static Server *server;                              /* under server_lock, like `users` */
static uint64_t tried;                              /* when the last attempt failed; 0: it did not */
static pthread_mutex_t server_lock = PTHREAD_MUTEX_INITIALIZER;

static void leave(Server *s) {
    pthread_mutex_lock(&server_lock);
    bool last = !--s->users;
    pthread_mutex_unlock(&server_lock);
    if (!last) return;
    pa.threaded_mainloop_lock(s->loop);
    pa.context_set_state_callback(s->context, NULL, NULL);
    pa.context_set_subscribe_callback(s->context, NULL, NULL);
    pa.context_disconnect(s->context);
    pa.context_unref(s->context);
    pa.threaded_mainloop_unlock(s->loop);
    pa.threaded_mainloop_stop(s->loop);
    pa.threaded_mainloop_free(s->loop);
    free(s);
}
/* Lets the loop work until `state` says something from `ready` on, or 5 s are over. The loop is locked. */
#define WAIT(s, state, ready) do { uint64_t end = uv_now_ns() + 5000000000ull; \
    while ((state) < (ready) && uv_now_ns() < end) pa.threaded_mainloop_unlock((s)->loop), usleep(1000), pa.threaded_mainloop_lock((s)->loop); } while (0)

static void on_event(pa_context *c, int event, uint32_t index, void *ctx) {
    (void)c, (void)index, (void)ctx;
    /* Sources that come or go, and changes of the server: its default. A volume is no news. */
    if ((event & 15) == 7 || ((event & 15) == 1 && (event & 0x30) != 0x10)) atomic_fetch_add(&generation, 1);
}
static void on_context(pa_context *c, void *ctx) {
    (void)ctx;
    if (pa.context_get_state(c) >= CONTEXT_FAILED) atomic_fetch_add(&generation, 1);
}

static bool connected(Server *s) {
    pa.context_set_state_callback(s->context, on_context, NULL);
    pa.context_set_subscribe_callback(s->context, on_event, NULL);
    if (pa.context_connect(s->context, NULL, 0, NULL) < 0 || pa.threaded_mainloop_start(s->loop) < 0) return false;
    pa.threaded_mainloop_lock(s->loop);
    WAIT(s, pa.context_get_state(s->context), CONTEXT_READY);
    bool ok = pa.context_get_state(s->context) == CONTEXT_READY;
    pa_operation *watch = ok ? pa.context_subscribe(s->context, WATCH_SOURCES | WATCH_SERVER, NULL, NULL) : NULL;
    if (watch) pa.operation_unref(watch);
    pa.threaded_mainloop_unlock(s->loop);
    return ok;
}
/* The connection, for the caller to leave(); NULL: there is no server. */
static Server *enter(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, open_pulse);
    if (!have_pulse) return NULL;
    Server *lost = NULL, *vain = NULL;
    pthread_mutex_lock(&server_lock);
    if (server) {
        pa.threaded_mainloop_lock(server->loop);
        bool good = pa.context_get_state(server->context) == CONTEXT_READY;
        pa.threaded_mainloop_unlock(server->loop);
        if (!good) lost = server, server = NULL;
    }
    if (!server && (!tried || uv_now_ns() - tried > 2000000000ull)) {
        Server *s = uv_alloc(sizeof *s);
        s->loop = pa.threaded_mainloop_new(), s->users = 1;
        s->context = pa.context_new(pa.threaded_mainloop_get_api(s->loop), "UltraVox");
        if (connected(s)) server = s, tried = 0;
        else vain = s, tried = uv_now_ns();
    }
    Server *s = server;
    if (s) s->users++;
    pthread_mutex_unlock(&server_lock);
    if (lost) leave(lost);
    if (vain) leave(vain);
    return s;
}

typedef struct { uv_input in; char source[256]; } Source;
typedef struct { Source *list; int32_t count; char preferred[256]; bool done; } Sources;
static void on_source(pa_context *c, const pa_source_info *info, int end, void *ctx) {
    (void)c;
    Sources *all = ctx;
    if (end) {
        all->done = end > 0;
        return;
    }
    if (info->monitor_of_sink != UINT32_MAX) return;        /* what a loudspeaker plays */
    all->list = uv_grow(all->list, (size_t)(all->count + 1) * sizeof *all->list);
    Source *s = &all->list[all->count++];
    /* The server converts to any rate and mixes to one channel, better than the recorder would. */
    s->in = (uv_input){.id = info->index, .channels = 1, .rates = 1, .rate = {{8000, 192000}}, .default_rate = info->sample_spec.rate, .default_channels = info->sample_spec.channels};
    strlcpy(s->in.name, info->description ? info->description : info->name, sizeof s->in.name);
    strlcpy(s->source, info->name, sizeof s->source);
}
static void on_server(pa_context *c, const pa_server_info *info, void *ctx) {
    (void)c;
    if (info && info->default_source_name) strlcpy(((Sources *)ctx)->preferred, info->default_source_name, 256);
}
static bool finish(Server *s, pa_operation *o) {
    if (!o) return false;
    WAIT(s, pa.operation_get_state(o), OPERATION_RUNNING + 1);
    bool done = pa.operation_get_state(o) == 1;
    if (!done) pa.operation_cancel(o);
    pa.operation_unref(o);
    return done;
}
/* The microphones of the server; free all->list. */
static bool sources(Server *s, Sources *all, uv_error *err) {
    *all = (Sources){0};
    pa.threaded_mainloop_lock(s->loop);
    bool ok = finish(s, pa.context_get_server_info(s->context, on_server, all)) && finish(s, pa.context_get_source_info_list(s->context, on_source, all)) && all->done;
    if (!ok) uv_fail(err, UV_ERR_DEVICE, "enumerate input devices: PulseAudio: %s", pa.strerror(pa.context_errno(s->context)));
    pa.threaded_mainloop_unlock(s->loop);
    for (int32_t i = 0; i < all->count; i++) all->list[i].in.is_default = !strcmp(all->list[i].source, all->preferred);
    return ok;
}

typedef struct { Server *server; pa_stream *stream; uv_sink *sink; } PulseStream;
static void on_read(pa_stream *stream, size_t bytes, void *ctx) {
    const void *data;
    PulseStream *p = ctx;
    while (!pa.stream_peek(stream, &data, &bytes) && bytes) {
        if (data) uv_sink_samples(p->sink, data, (uint32_t)(bytes / sizeof(float)));
        pa.stream_drop(stream);
    }
}
static void on_stream(pa_stream *stream, void *ctx) {
    if (pa.stream_get_state(stream) >= STREAM_FAILED) uv_sink_failed(((PulseStream *)ctx)->sink, GONE);
}
static void pulse_close(PulseStream *p) {
    if (p->stream) {
        pa.threaded_mainloop_lock(p->server->loop);
        pa.stream_set_state_callback(p->stream, NULL, NULL);
        pa.stream_set_read_callback(p->stream, NULL, NULL);
        pa.stream_disconnect(p->stream);
        pa.stream_unref(p->stream);
        pa.threaded_mainloop_unlock(p->server->loop);
    }
    leave(p->server);
    free(p);
}
static PulseStream *pulse_open(Server *s, const uv_input *in, uint32_t rate, uint32_t channels, uv_sink *sink, uv_error *err) {
    char source[256] = "";
    Sources all;
    PulseStream *p = uv_alloc(sizeof *p);
    p->server = s, p->sink = sink;
    bool ok = sources(s, &all, err);
    for (int32_t i = 0; i < all.count; i++)
        if (all.list[i].in.id == in->id) strlcpy(source, all.list[i].source, sizeof source);
    free(all.list);
    if (ok && !*source) ok = uv_fail(err, UV_ERR_STREAM, "build input stream: %s", GONE);
    if (ok) {
        pa_sample_spec spec = {FLOAT32LE, rate, (uint8_t)channels};
        pa_buffer_attr often = {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, rate / 50 * channels * (uint32_t)sizeof(float)};     /* 20 ms */
        pa.threaded_mainloop_lock(s->loop);
        ok = (p->stream = pa.stream_new(s->context, "UltraVox", &spec, NULL)) != NULL;
        if (ok) {
            pa.stream_set_read_callback(p->stream, on_read, p);
            /* The default microphone follows the system when it changes; a chosen one that goes ends the recording. */
            ok = !pa.stream_connect_record(p->stream, in->is_default ? NULL : source, &often, ADJUST_LATENCY | (in->is_default ? 0 : DONT_MOVE));
        }
        if (ok) {
            WAIT(s, pa.stream_get_state(p->stream), STREAM_READY);
            ok = pa.stream_get_state(p->stream) == STREAM_READY;
            pa.stream_set_state_callback(p->stream, on_stream, p);
        }
        if (!ok) uv_fail(err, UV_ERR_STREAM, "build input stream: PulseAudio: %s", pa.strerror(pa.context_errno(s->context)));
        pa.threaded_mainloop_unlock(s->loop);
    }
    if (ok) return p;
    pulse_close(p);
    return NULL;
}

/* ---- ALSA ---- */

typedef struct snd_pcm snd_pcm_t;
typedef struct snd_pcm_hw_params snd_pcm_hw_params_t;
enum { CAPTURE = 1, NONBLOCK = 1, INTERLEAVED = 3, S16 = 2, F32 = 14 };
#define ALSA(X) \
    X(int, device_name_hint, (int card, const char *kind, void ***hints)) \
    X(char *, device_name_get_hint, (const void *hint, const char *what)) \
    X(int, device_name_free_hint, (void **hints)) \
    X(int, lib_error_set_handler, (void (*)(const char *, int, const char *, int, const char *, ...))) \
    X(int, pcm_open, (snd_pcm_t **, const char *name, int direction, int mode)) \
    X(int, pcm_close, (snd_pcm_t *)) \
    X(int, pcm_hw_params_malloc, (snd_pcm_hw_params_t **)) \
    X(void, pcm_hw_params_free, (snd_pcm_hw_params_t *)) \
    X(int, pcm_hw_params_any, (snd_pcm_t *, snd_pcm_hw_params_t *)) \
    X(int, pcm_hw_params_set_access, (snd_pcm_t *, snd_pcm_hw_params_t *, int)) \
    X(int, pcm_hw_params_set_format, (snd_pcm_t *, snd_pcm_hw_params_t *, int)) \
    X(int, pcm_hw_params_set_channels, (snd_pcm_t *, snd_pcm_hw_params_t *, unsigned)) \
    X(int, pcm_hw_params_set_rate, (snd_pcm_t *, snd_pcm_hw_params_t *, unsigned, int)) \
    X(int, pcm_hw_params_set_buffer_time_near, (snd_pcm_t *, snd_pcm_hw_params_t *, unsigned *, int *)) \
    X(int, pcm_hw_params_set_period_time_near, (snd_pcm_t *, snd_pcm_hw_params_t *, unsigned *, int *)) \
    X(int, pcm_hw_params_get_channels_min, (const snd_pcm_hw_params_t *, unsigned *)) \
    X(int, pcm_hw_params_get_rate_min, (const snd_pcm_hw_params_t *, unsigned *, int *)) \
    X(int, pcm_hw_params_get_rate_max, (const snd_pcm_hw_params_t *, unsigned *, int *)) \
    X(int, pcm_hw_params, (snd_pcm_t *, snd_pcm_hw_params_t *)) \
    X(int, pcm_start, (snd_pcm_t *)) \
    X(int, pcm_wait, (snd_pcm_t *, int ms)) \
    X(long, pcm_readi, (snd_pcm_t *, void *, unsigned long)) \
    X(int, pcm_prepare, (snd_pcm_t *)) \
    X(const char *, strerror, (int))
#undef NAME
#define NAME(result, name, args) "snd_" #name,
static struct { ALSA(FIELD) } snd;
static bool have_alsa;
enum { ALSA_ID = UINT32_MAX };                      /* uv_input.id of a device that is opened by its ALSA name */

static void quiet(const char *file, int line, const char *function, int err, const char *format, ...) { (void)file, (void)line, (void)function, (void)err, (void)format; }
static void open_alsa(void) {
    static const char *const names[] = {ALSA(NAME) NULL};
    void *library = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
    have_alsa = library && symbols(library, names, &snd);
    if (have_alsa) snd.lib_error_set_handler(quiet);        /* asking for a device that is not there is no news for the terminal */
}
static bool alsa(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, open_alsa);
    return have_alsa;
}

/* Opens it and fills `params` with what it can do. */
static int alsa_begin(const char *name, snd_pcm_t **pcm, snd_pcm_hw_params_t **params, bool *is_float) {
    int rc = snd.pcm_open(pcm, name, CAPTURE, NONBLOCK);
    if (rc < 0) return rc;
    if ((rc = snd.pcm_hw_params_malloc(params)) >= 0) {
        *is_float = true;
        if ((rc = snd.pcm_hw_params_any(*pcm, *params)) >= 0 && (rc = snd.pcm_hw_params_set_access(*pcm, *params, INTERLEAVED)) >= 0 && (rc = snd.pcm_hw_params_set_format(*pcm, *params, F32)) < 0)
            *is_float = false, rc = snd.pcm_hw_params_set_format(*pcm, *params, S16);
        if (rc >= 0) return 0;
        snd.pcm_hw_params_free(*params);
    }
    snd.pcm_close(*pcm);
    return rc;
}
static bool alsa_describe(const char *name, uv_input *in) {
    snd_pcm_t *pcm;
    snd_pcm_hw_params_t *params;
    unsigned low = 0, high = 0, channels = 0;
    bool is_float;
    if (!alsa() || alsa_begin(name, &pcm, &params, &is_float)) return false;
    bool ok = !snd.pcm_hw_params_get_channels_min(params, &channels) && !snd.pcm_hw_params_get_rate_min(params, &low, NULL) && !snd.pcm_hw_params_get_rate_max(params, &high, NULL) && channels && high;
    snd.pcm_hw_params_free(params), snd.pcm_close(pcm);
    *in = (uv_input){.id = ALSA_ID, .channels = channels, .rates = 1, .rate = {{low, high}}, .default_rate = high < 48000 ? high : low > 48000 ? low : 48000, .default_channels = channels, .is_default = !strcmp(name, "default")};
    strlcpy(in->name, name, sizeof in->name);
    return ok;
}
static int32_t alsa_list(uv_input *out, int32_t cap) {
    void **hints;
    int32_t n = 0;
    if (!alsa() || snd.device_name_hint(-1, "pcm", &hints)) return 0;
    for (void **h = hints; *h; h++) {
        char *name = snd.device_name_get_hint(*h, "NAME"), *way = snd.device_name_get_hint(*h, "IOID");
        uv_input in;
        if (name && strcmp(name, "null") && (!way || strcmp(way, "Output")) && alsa_describe(name, &in)) {
            if (n < cap) out[n] = in;
            n++;
        }
        free(name), free(way);
    }
    snd.device_name_free_hint(hints);
    return n;
}

typedef struct { snd_pcm_t *pcm; uv_sink *sink; uint32_t channels, step; bool is_float; atomic_bool stop; pthread_t thread; } AlsaStream;
static void *alsa_run(void *ctx) {
    AlsaStream *a = ctx;
    size_t samples = (size_t)a->step * a->channels;
    float *out = uv_alloc(samples * sizeof(float));
    int16_t *in = uv_alloc(samples * sizeof(int16_t));
    while (!atomic_load(&a->stop)) {
        int rc = snd.pcm_wait(a->pcm, 100);
        long n = rc > 0 ? snd.pcm_readi(a->pcm, a->is_float ? (void *)out : (void *)in, a->step) : rc;
        if (n > 0) {
            for (size_t i = 0; !a->is_float && i < (size_t)n * a->channels; i++) out[i] = (float)in[i] / 32767.0f;
            uv_sink_samples(a->sink, out, (uint32_t)n * a->channels);
        } else if (n == -EPIPE) {                   /* it was not read in time */
            uv_sink_dropped(a->sink);
            if (snd.pcm_prepare(a->pcm) < 0 || snd.pcm_start(a->pcm) < 0) n = -EIO;
            else n = 0;
        }
        if (n < 0 && n != -EAGAIN && n != -EINTR) {
            uv_sink_failed(a->sink, n == -ENODEV || n == -EIO ? GONE : snd.strerror((int)n));
            break;
        }
    }
    free(out), free(in);
    return NULL;
}
static AlsaStream *alsa_open(const uv_input *in, uint32_t rate, uint32_t channels, uv_sink *sink, uv_error *err) {
    snd_pcm_hw_params_t *params;
    AlsaStream *a = uv_alloc(sizeof *a);
    unsigned buffer = 500000, period = 20000;
    const char *step = "open";
    int rc = alsa_begin(in->name, &a->pcm, &params, &a->is_float);
    if (!rc) {
#define STEP(name, call) if (rc >= 0) step = name, rc = snd.call
        STEP("set the channels", pcm_hw_params_set_channels(a->pcm, params, channels));
        STEP("set the sample rate", pcm_hw_params_set_rate(a->pcm, params, rate, 0));
        STEP("set the period", pcm_hw_params_set_period_time_near(a->pcm, params, &period, NULL));
        STEP("set the buffer", pcm_hw_params_set_buffer_time_near(a->pcm, params, &buffer, NULL));
        STEP("set the format", pcm_hw_params(a->pcm, params));
        STEP("start", pcm_start(a->pcm));
        snd.pcm_hw_params_free(params);
        a->sink = sink, a->channels = channels, a->step = rate / 50;
        if (rc >= 0) step = "start a thread", rc = -pthread_create(&a->thread, NULL, alsa_run, a);
        if (rc >= 0) return a;
        snd.pcm_close(a->pcm);
    }
    uv_fail(err, UV_ERR_STREAM, "build input stream: ALSA %s: %s: %s", in->name, step, snd.strerror(rc));
    free(a);
    return NULL;
}
static void alsa_close(AlsaStream *a) {
    atomic_store(&a->stop, true);
    pthread_join(a->thread, NULL);
    snd.pcm_close(a->pcm);
    free(a);
}

/* ---- Both ---- */

typedef struct { PulseStream *pulse; AlsaStream *alsa; } Stream;

static int32_t list(void *ctx, uv_input *out, int32_t cap, uv_error *err) {
    (void)ctx;
    Server *s = enter();
    if (!s) return alsa() ? alsa_list(out, cap) : (uv_fail(err, UV_ERR_DEVICE, "enumerate input devices: neither PulseAudio nor PipeWire runs, and ALSA (libasound.so.2) is not installed"), -1);
    Sources all;
    bool ok = sources(s, &all, err);
    for (int32_t i = 0; i < all.count && i < cap; i++) out[i] = all.list[i].in;
    free(all.list), leave(s);
    return ok ? all.count : -1;
}
static bool default_input(void *ctx, uv_input *out, uv_error *err) {
    (void)ctx;
    Server *s = enter();
    if (!s) return alsa_describe("default", out) || uv_fail(err, UV_ERR_DEVICE, "no default input device");
    Sources all;
    bool ok = sources(s, &all, err), found = false;
    for (int32_t i = 0; ok && i < all.count; i++)
        if (all.list[i].in.is_default) *out = all.list[i].in, found = true;
    free(all.list), leave(s);
    return ok && (found || uv_fail(err, UV_ERR_DEVICE, "no default input device"));
}
/* UltraVox 0.13 saved the names of ALSA. Those that mean "the usual one" go to the server, others are opened as they were. */
static bool find(void *ctx, const char *name, uv_input *out) {
    static const char *const usual[] = {"default", "sysdefault", "pulse", "pipewire"};
    for (size_t i = 0; i < sizeof usual / sizeof *usual; i++)
        if (!strcmp(name, usual[i])) return default_input(ctx, out, NULL);
    return alsa_describe(name, out);
}
static void *open_stream(void *ctx, const uv_input *in, uint32_t rate, uint32_t channels, uv_sink *sink, uv_error *err) {
    (void)ctx;
    Stream *made = uv_alloc(sizeof *made);
    if (in->id == ALSA_ID) made->alsa = alsa_open(in, rate, channels, sink, err);
    else {
        Server *s = enter();
        if (s) made->pulse = pulse_open(s, in, rate, channels, sink, err);
        else uv_fail(err, UV_ERR_STREAM, "build input stream: the connection to PulseAudio is lost");
    }
    if (made->alsa || made->pulse) return made;
    free(made);
    return NULL;
}
static void close_stream(void *stream) {
    Stream *s = stream;
    if (s->alsa) alsa_close(s->alsa);
    if (s->pulse) pulse_close(s->pulse);
    free(s);
}

uint64_t uv_devices_generation(void) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static char cards[4096];
    static bool read_once;
    Server *s = enter();                            /* from now on it tells */
    if (s) leave(s);
    else {                                          /* ALSA tells nobody, but its list of cards is a short text */
        char now[sizeof cards] = "";
        int fd = open("/proc/asound/cards", O_RDONLY | O_CLOEXEC);
        ssize_t n = fd >= 0 ? read(fd, now, sizeof now - 1) : 0;
        if (n >= 0) now[n] = 0;
        if (fd >= 0) close(fd);
        pthread_mutex_lock(&lock);
        if (read_once && strcmp(now, cards)) atomic_fetch_add(&generation, 1);
        memcpy(cards, now, sizeof cards), read_once = true;
        pthread_mutex_unlock(&lock);
    }
    return atomic_load(&generation);
}

const uv_source *uv_system_source(void) {
    static const uv_source source = {NULL, list, default_input, open_stream, close_stream, find};
    return &source;
}
