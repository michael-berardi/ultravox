/* The Swift library's C interface (swift/UltraVoxMacOSBridge) with Clack's strings. What it reports by callback, from threads
 * of its own, waits here in a list until uvb_next takes it: no foreign thread runs Clack code. */
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char *data; size_t len, cap; } Text;                 /* &str and String of clack_rt.h */

extern char *ultravox_macos_bridge_version(void);
extern void ultravox_macos_bridge_free_string(char *s);
extern int64_t ultravox_macos_bridge_begin_latency_activity(const char *reason);
extern char *ultravox_macos_bridge_main_bundle_identity(void);
extern char *ultravox_macos_bridge_frontmost_application_bundle_id(void);
extern int32_t ultravox_macos_bridge_start_meeting_capture(const char *path, int32_t microphone, char **error);
extern int32_t ultravox_macos_bridge_stop_meeting_capture(char **path, char **error);
extern void ultravox_macos_bridge_set_meeting_capture_failure_callback(void (*callback)(const char *));
extern int32_t ultravox_macos_bridge_paste_text(const char *text);
extern int32_t ultravox_macos_bridge_start_modifier_hotkey(const char *modifier);
extern int32_t ultravox_macos_bridge_start_key_combination_hotkey(const char *combo, int32_t hold);
extern void ultravox_macos_bridge_set_key_combination_callback(void (*callback)(int32_t, const char *));
extern int32_t ultravox_macos_bridge_start_meeting_hotkey(const char *combo);
extern void ultravox_macos_bridge_set_meeting_hotkey_callback(void (*callback)(int32_t, const char *));
extern int32_t ultravox_macos_bridge_set_indicator_state(const char *state);
extern int32_t ultravox_macos_bridge_tts_clone_voice(const char *reference, const char *output, char **error);
extern int32_t ultravox_macos_bridge_tts_synthesize(const char *text, const char *embeddings, const char *builtin, const char *language, int32_t int8, const char *output, char **error);
extern int32_t ultravox_macos_bridge_tts_prepare_models(const char *language, int32_t int8, char **error);

static void *memory(size_t n) {
    void *p = calloc(1, n ? n : 1);
    if (!p) abort();
    return p;
}
static void set(Text *out, const char *text) {
    size_t n = text ? strlen(text) : 0;
    if (out->cap) free(out->data);
    *out = (Text){"", 0, 0};
    if (n) *out = (Text){memcpy(memory(n + 1), text, n), n, n};
}
/* NULL if there is a zero byte in it: C would see only the part before. */
static char *c_text(Text t) {
    if (t.len && memchr(t.data, 0, t.len)) return NULL;
    char *s = memory(t.len + 1);
    if (t.len) memcpy(s, t.data, t.len);
    return s;
}
/* Takes a text of the library and frees it. */
static void take(Text *out, char *text) {
    set(out, text);
    if (text) ultravox_macos_bridge_free_string(text);
}
static int32_t with(int32_t (*call)(const char *), Text t) {
    char *s = c_text(t);
    int32_t rc = s ? call(s) : -1;
    free(s);
    return rc;
}

void uvb_version(Text *out) { take(out, ultravox_macos_bridge_version()); }
void uvb_main_bundle_identity(Text *out) { take(out, ultravox_macos_bridge_main_bundle_identity()); }
bool uvb_frontmost(Text *out) {
    char *id = ultravox_macos_bridge_frontmost_application_bundle_id();
    take(out, id);
    return id;
}
int64_t uvb_begin_latency_activity(Text reason) {
    char *s = c_text(reason);
    int64_t token = ultravox_macos_bridge_begin_latency_activity(s ? s : "");
    free(s);
    return token;
}
int32_t uvb_paste_text(Text t) { return with(ultravox_macos_bridge_paste_text, t); }
int32_t uvb_start_modifier_hotkey(Text t) { return with(ultravox_macos_bridge_start_modifier_hotkey, t); }
int32_t uvb_start_meeting_hotkey(Text t) { return with(ultravox_macos_bridge_start_meeting_hotkey, t); }
int32_t uvb_set_indicator_state(Text t) { return with(ultravox_macos_bridge_set_indicator_state, t); }
int32_t uvb_start_key_combination_hotkey(Text combo, int32_t hold) {
    char *s = c_text(combo);
    int32_t rc = s ? ultravox_macos_bridge_start_key_combination_hotkey(s, hold) : -1;
    free(s);
    return rc;
}

int32_t uvb_start_meeting_capture(Text path, int32_t microphone, Text *error) {
    char *file = c_text(path), *why = NULL;
    int32_t rc = 0;
    if (file) rc = ultravox_macos_bridge_start_meeting_capture(file, microphone, &why), take(error, why);
    else set(error, "meeting recording path contains an invalid null byte");
    free(file);
    return rc;
}
int32_t uvb_stop_meeting_capture(Text *path, Text *error) {
    char *file = NULL, *why = NULL;
    int32_t rc = ultravox_macos_bridge_stop_meeting_capture(&file, &why);
    take(path, file), take(error, why);
    return rc;
}

/* The caller has checked that no text has a zero byte. An empty `embeddings` or `builtin` is none. */
int32_t uvb_tts_clone(Text reference, Text output, Text *error) {
    char *from = c_text(reference), *to = c_text(output), *why = NULL;
    int32_t rc = ultravox_macos_bridge_tts_clone_voice(from, to, &why);
    take(error, why), free(from), free(to);
    return rc;
}
int32_t uvb_tts_synthesize(Text text, Text embeddings, Text builtin, Text language, int32_t int8, Text output, Text *error) {
    char *words = c_text(text), *voice = c_text(embeddings), *name = c_text(builtin), *lang = c_text(language), *to = c_text(output), *why = NULL;
    int32_t rc = ultravox_macos_bridge_tts_synthesize(words, voice && *voice ? voice : NULL, name && *name ? name : NULL, lang, int8, to, &why);
    take(error, why), free(words), free(voice), free(name), free(lang), free(to);
    return rc;
}
int32_t uvb_tts_prepare(Text language, int32_t int8, Text *error) {
    char *lang = c_text(language), *why = NULL;
    int32_t rc = ultravox_macos_bridge_tts_prepare_models(lang, int8, &why);
    take(error, why), free(lang);
    return rc;
}

/* ---- What the library reports ---- */

enum { KEY = 1, MEETING_KEY = 2, CAPTURE_FAILED = 3 };
typedef struct Report { struct Report *next; int64_t kind; int32_t event; char *text; } Report;
static Report *first, **last = &first;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t some = PTHREAD_COND_INITIALIZER;

static void report(int64_t kind, int32_t event, const char *text) {
    Report *r = memory(sizeof *r);
    *r = (Report){.kind = kind, .event = event, .text = strdup(text ? text : "")};
    if (!r->text) abort();
    pthread_mutex_lock(&lock);
    *last = r, last = &r->next;
    pthread_cond_signal(&some);
    pthread_mutex_unlock(&lock);
}
static void key(int32_t event, const char *combo) { report(KEY, event, combo); }
static void meeting_key(int32_t event, const char *combo) { report(MEETING_KEY, event, combo); }
static void capture_failed(const char *why) { report(CAPTURE_FAILED, 0, why); }

void uvb_listen(int64_t kind) {
    if (kind == KEY) ultravox_macos_bridge_set_key_combination_callback(key);
    if (kind == MEETING_KEY) ultravox_macos_bridge_set_meeting_hotkey_callback(meeting_key);
    if (kind == CAPTURE_FAILED) ultravox_macos_bridge_set_meeting_capture_failure_callback(capture_failed);
}
/* Waits for the next report and gives its kind. */
int64_t uvb_next(int32_t *event, Text *text) {
    pthread_mutex_lock(&lock);
    while (!first) pthread_cond_wait(&some, &lock);
    Report *r = first;
    if (!(first = r->next)) last = &first;
    pthread_mutex_unlock(&lock);
    int64_t kind = r->kind;
    *event = r->event;
    set(text, r->text);
    free(r->text), free(r);
    return kind;
}
/* For the tests: as if the library had called. */
void uvb_pretend(int64_t kind, int32_t event, Text text) {
    char *s = c_text(text);
    report(kind, event, s), free(s);
}
