/* UltraVox native layer: microphone capture, media decoding and the speech engines.
 * Plain C, for macOS 14+ on Apple silicon, and Linux and Windows on x86-64. Strings are UTF-8. Every call may come from any thread unless noted.
 * A call that fails returns NULL, false or -1 and fills `err` (which may be NULL). */
#ifndef UV_NATIVE_H
#define UV_NATIVE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    UV_OK = 0,
    UV_ERR_SILENT = 2,        /* nothing but silence was captured */
    UV_ERR_DEVICE = 4,
    UV_ERR_STARTUP = 5,
    UV_ERR_STREAM = 6,
    UV_ERR_ALREADY_RECORDING = 7,
    UV_ERR_NOT_RECORDING = 8,
    UV_ERR_FORMAT = 9,        /* unreadable, damaged or unsupported media */
    UV_ERR_IO = 10,
    UV_ERR_UNSUPPORTED = 20,  /* speech engine errors from here on */
    UV_ERR_MODEL = 21,
    UV_ERR_NATIVE = 22,
    UV_ERR_AUDIO = 23,
    UV_ERR_DOWNLOAD = 24,
    UV_ERR_CANCELLED = 25,
    UV_ERR_WHISPER = 26       /* all errors of uv_whisper_transcribe but UV_ERR_CANCELLED */
};
typedef struct uv_error { int32_t code; char text[2048]; } uv_error;

/* Frees text returned by this library. */
void uv_free(void *p);

/* ---- Media decoding ---- */

/* Decodes any supported audio or video file into a new 16 kHz mono PCM16 WAV and returns its length in ms.
 * `dest` must not exist; it is created with mode 0600 and removed again on failure. `source` is only read. */
int64_t uv_decode_to_wav(const char *source, const char *dest, uv_error *err);

/* The path of an engine-ready WAV for `source`: `source` itself when it already is one, else a private temporary file.
 * Pass the result to uv_release_audio, which deletes the temporary file (never the source) and frees the path. */
char *uv_prepare_audio(const char *source, uv_error *err);
void uv_release_audio(char *prepared, const char *source);

/* ---- Microphone ---- */

typedef struct uv_device { char id[264]; char name[256]; bool is_default; } uv_device;  /* id is "cpal:" + name, as saved in settings.toml */

/* Input devices. Reads properties only: no recording and no permission prompt. Returns the count (it may exceed `cap`) or -1. */
int32_t uv_devices(uv_device *out, int32_t cap, uv_error *err);
/* Grows whenever a device appears or disappears or the default input changes. */
uint64_t uv_devices_generation(void);

typedef struct uv_recorder uv_recorder;
typedef struct uv_recording { uint64_t start_time_ms; uint64_t duration_ms; } uv_recording;

uv_recorder *uv_recorder_new(void);
/* Records to a new-or-replaced mono 32-bit float WAV at `path`. `device` is an id or a name; NULL or "" is the default input.
 * Returns when audio is running, or fails after 10 s. The caller checks microphone permission first. */
bool uv_recorder_start(uv_recorder *r, const char *path, const char *device, uint32_t rate, uint16_t channels, uint64_t *start_time_ms, uv_error *err);
/* Ends the recording. Audio captured before a device disappeared is kept and is not an error. */
bool uv_recorder_stop(uv_recorder *r, uv_recording *out, uv_error *err);
/* False as soon as the recording ended by itself (a chosen device disappeared); uv_recorder_stop then still returns it. */
bool uv_recorder_is_recording(uv_recorder *r);
/* 0..1 from the newest chunk; 0 when not recording. Lock-free. */
float uv_recorder_level(uv_recorder *r);
/* Asks a running recording to end and returns without waiting. */
void uv_recorder_free(uv_recorder *r);

/* ---- Where the audio comes from. Tests use their own; uv_recorder_new uses uv_system_source(). ---- */

#define UV_MAX_RATES 32
typedef struct uv_input {
    uint32_t id;
    char name[256];
    bool is_default;
    uint32_t channels;                                    /* 0: not an input */
    uint32_t rates;
    struct { double min, max; } rate[UV_MAX_RATES];
    uint32_t default_rate, default_channels;
} uv_input;
typedef struct uv_sink uv_sink;
void uv_sink_samples(uv_sink *s, const float *interleaved, uint32_t count);   /* realtime safe, one thread at a time */
void uv_sink_failed(uv_sink *s, const char *why);                             /* the stream is over */
typedef struct uv_source {
    void *ctx;
    int32_t (*list)(void *ctx, uv_input *out, int32_t cap, uv_error *err);
    bool (*default_input)(void *ctx, uv_input *out, uv_error *err);
    void *(*open)(void *ctx, const uv_input *in, uint32_t rate, uint32_t channels, uv_sink *sink, uv_error *err);
    void (*close)(void *stream);                          /* no uv_sink call may follow its return */
    bool (*find)(void *ctx, const char *name, uv_input *out);   /* a device that `list` does not show; may be NULL */
} uv_source;
const uv_source *uv_system_source(void);
uv_recorder *uv_recorder_new_with(const uv_source *source);

/* ---- Speech engine ---- */

/* Folder of the two Phonon-2 libraries for builds outside an app bundle; their SHA-256 is checked. An app uses its own
 * Contents/Frameworks first. */
void uv_speech_library_dir(const char *dir);
bool uv_speech_installed(const char *models_dir);
/* Loads the engine now, so the first dictation does not wait for it. */
bool uv_speech_prepare(const char *models_dir, uv_error *err);
/* Transcribes a media file; free the text with uv_free. One transcription runs at a time, others wait.
 * `recording_id` (may be NULL) is the name for uv_speech_cancel. */
char *uv_transcribe(const char *models_dir, const char *path, const char *recording_id, uv_error *err);
/* Stops a running or coming transcription of this id at its next window. */
void uv_speech_cancel(const char *recording_id);
/* Why a file gave no text, in plain words; free with uv_free. */
char *uv_explain_empty(const char *path);
#ifndef __APPLE__
/* The multilingual model, whisper.cpp on the processor: a ggml model file and any media file; free the text with uv_free. The model
 * is loaded for this run only. One runs at a time. `recording_id` as above; a cancelled run ends within a moment. */
typedef struct uv_whisper_options {
    const char *language;             /* "de"; NULL, "" or "auto": the model finds out */
    const char *prompt;               /* words it should expect, or NULL */
    bool translate;                   /* to English */
    bool suppress_blank, timestamps, beam_search;
    float temperature, no_speech_threshold;
    int32_t beam_size;
} uv_whisper_options;
char *uv_whisper_transcribe(const char *model, const char *path, const uv_whisper_options *options, const char *recording_id, uv_error *err);
#endif
/* Frees the engine; the next transcription loads it again. About half of the memory goes back at once, the system reclaims
 * the rest when it needs it. */
void uv_speech_unload(void);

/* Unpacks a .tar.zst of flat files into the existing folder `dir`, each with mode 0600. Only regular files with one of `names`
 * (the last is NULL) may be in it; anything else is an error. Files that were unpacked before an error stay in `dir`. */
bool uv_unpack(const char *archive, const char *dir, const char *const *names, uv_error *err);

#ifdef __cplusplus
}
#endif
#endif
