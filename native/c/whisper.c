/* The multilingual model on Linux and Windows: whisper.cpp from ../libwhisper (build.sh makes libwhisper.a). */
#include "uv_internal.h"
#include "../../libwhisper/whisper.cpp/include/whisper.h"

/* What whisper.cpp says when something fails, for the error text. One run at a time writes and reads it. */
static char said[400];
static pthread_mutex_t running = PTHREAD_MUTEX_INITIALIZER;
static void hear(enum ggml_log_level level, const char *text, void *ctx) {
    (void)ctx;
    if (level != GGML_LOG_LEVEL_ERROR) return;
    strlcpy(said, text, sizeof said);
    said[strcspn(said, "\r\n")] = 0;
}

typedef struct { int fd; int64_t at; bool end; } File;
static size_t file_read(void *ctx, void *out, size_t n) {
    File *f = ctx;
    size_t done = 0;
    while (done < n) {
        ssize_t got = uv_pread(f->fd, (char *)out + done, n - done, f->at);
        if (got <= 0) {
            f->end = true;
            memset((char *)out + done, 0, n - done);        /* whisper.cpp does not look at the count for every value */
            break;
        }
        done += (size_t)got, f->at += got;
    }
    return done;
}
static bool file_end(void *ctx) {
    File *f = ctx;
    char next;
    return f->end || uv_pread(f->fd, &next, 1, f->at) <= 0;
}
static void file_close(void *ctx) { (void)ctx; }

static bool stop(void *id) { return uv_is_cancelled(id, false); }

static struct whisper_context *load(const char *model, uv_error *err) {
    uv_stat st;
    if (uv_stat_path(model, true, &st) || !st.file) return uv_fail(err, UV_ERR_WHISPER, "Whisper model is not downloaded: %s", model), NULL;
    File f = {.fd = uv_open(model, O_RDONLY | O_CLOEXEC, 0)};
    if (f.fd < 0) return uv_fail(err, UV_ERR_WHISPER, "failed to load Whisper model: %s: %s", model, strerror(errno)), NULL;
    struct whisper_model_loader from = {&f, file_read, file_end, file_close};
    struct whisper_context_params params = whisper_context_default_params();
    params.use_gpu = false;
    struct whisper_context *w = whisper_init_with_params(&from, params);
    close(f.fd);
    if (!w) uv_fail(err, UV_ERR_WHISPER, "failed to load Whisper model: %s: %s", model, *said ? said : "it is damaged");
    return w;
}

static char *transcribe(const char *model, const char *path, const uv_whisper_options *o, const char *id, uv_error *err) {
    static const char cancelled[] = "transcription cancelled";
    size_t count, length = 0;
    uv_error why = {0};
    if (stop((void *)id)) return uv_fail(err, UV_ERR_CANCELLED, cancelled), NULL;
    float *audio = uv_read_audio(path, &count, &why);
    if (!audio) return uv_fail(err, UV_ERR_WHISPER, "%s", why.text + strlen("Phonon-2 audio: ")), NULL;
    *said = 0;
    whisper_log_set(hear, NULL);
    struct whisper_context *w = load(model, err);
    if (!w) return free(audio), NULL;

    struct whisper_full_params p = whisper_full_default_params(o->beam_search ? WHISPER_SAMPLING_BEAM_SEARCH : WHISPER_SAMPLING_GREEDY);
    p.greedy.best_of = 1;
    p.beam_search.beam_size = o->beam_size > 1 ? o->beam_size : 1;
    bool fast;
    int32_t cores = uv_cores(&fast);
    p.n_threads = cores > 8 ? 8 : cores > 0 ? cores : 4;
    p.translate = o->translate, p.suppress_blank = o->suppress_blank, p.no_timestamps = !o->timestamps;
    p.temperature = o->temperature, p.no_speech_thold = o->no_speech_threshold;
    p.print_progress = p.print_realtime = p.print_timestamps = p.print_special = false;
    p.language = o->language && *o->language ? o->language : "auto";    /* `detect_language` would only name the language and stop */
    if (o->prompt && *o->prompt) p.initial_prompt = o->prompt;
    p.abort_callback = stop, p.abort_callback_user_data = (void *)id;

    char *text = NULL;
    if (strcmp(p.language, "auto") && whisper_lang_id(p.language) < 0) uv_fail(err, UV_ERR_WHISPER, "Whisper does not know the language \"%s\"", p.language);
    else {
        int rc = count > INT32_MAX ? -1 : whisper_full(w, p, audio, (int)count);
        if (stop((void *)id)) uv_fail(err, UV_ERR_CANCELLED, cancelled);
        else if (rc) uv_fail(err, UV_ERR_WHISPER, "Whisper transcription failed: %s", *said ? said : count > INT32_MAX ? "the recording is too long" : "no cause was given");
        else {
            text = uv_alloc(1);
            for (int i = 0, n = whisper_full_n_segments(w); i < n; i++) {
                const char *part = whisper_full_get_segment_text(w, i);
                size_t size = strlen(part);
                text = uv_grow(text, length + size + 1);
                memcpy(text + length, part, size + 1), length += size;
            }
        }
    }
    whisper_free(w), free(audio);
    if (!text) return NULL;
    while (length && strchr(" \t\r\n", text[length - 1])) text[--length] = 0;
    size_t lead = strspn(text, " \t\r\n");
    memmove(text, text + lead, length - lead + 1);
    if (*text) return text;
    free(text);
    char *cause = uv_explain_empty(path);
    uv_fail(err, UV_ERR_WHISPER, "transcription returned empty text: %s", cause);
    free(cause);
    return NULL;
}

char *uv_whisper_transcribe(const char *model, const char *path, const uv_whisper_options *options, const char *id, uv_error *err) {
    pthread_mutex_lock(&running);
    char *text = transcribe(model, path, options, id, err);
    pthread_mutex_unlock(&running);
    uv_is_cancelled(id, true);
    return text;
}
