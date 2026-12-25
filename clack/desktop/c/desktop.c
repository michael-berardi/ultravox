/* Between the Clack package and Bezel's C calls (platform/bezel_platform.h in
 * Bezel). A package compiles on its own, so what it uses is declared here.
 * Clack lends text arguments and owns text results. */
#include "clack_rt.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <objc/message.h>
#include <objc/runtime.h>
#elif defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif

/* In the app Bezel defines these and the weak ones give way. Without Bezel, in
 * `clack test`, they are a shell that writes down what it is asked. */
#define FAKE __attribute__((weak))
static char said[4096];
static void say(const char *format, ...) {
    va_list args;
    va_start(args, format);
    size_t n = strlen(said);
    vsnprintf(said + n, sizeof said - n, format, args);
    va_end(args);
}
ClackString desktop_said(void) { return clack_str_from_cstr(said); }
FAKE void *bezel_alloc(size_t n) { return malloc(n); }
FAKE void bezel_free(void *p) { free(p); }
FAKE char *bezel_ipc_error(const char *why) {
    char *out = malloc(strlen(why) + 2);
    out[0] = 1;
    strcpy(out + 1, why);
    return out;
}
typedef char *(*Handler)(const char *, const char *, void *);
FAKE void bezel_set_ipc_handler(Handler h, void *ctx) { (void)h; (void)ctx; }
FAKE uint64_t bezel_ipc_defer(void) { return 1; }
FAKE int bezel_ipc_resolve(uint64_t t, const char *json) { say("resolve %llu %s\n", (unsigned long long)t, json); return 0; }
FAKE int bezel_ipc_reject(uint64_t t, const char *why) { say("reject %llu %s\n", (unsigned long long)t, why); return 0; }
FAKE const char *bezel_ipc_window(void) { return "main"; }
FAKE int bezel_emit_event(const char *n, const char *json) { say("emit %s %s\n", n, json); return strcmp(n, "bad") ? 0 : -1; }
FAKE int bezel_emit_event_to(const char *w, const char *n, const char *json) { say("emit_to %s %s %s\n", w, n, json); return 0; }
FAKE char *bezel_window_call(const char *label, const char *op, const char *args) {
    if (strcmp(label, "main") && strncmp(label, "display-", 8)) return bezel_ipc_error("no such window");
    say("window %s %s %s\n", label, op, args);
    if (strcmp(op, "state")) return NULL;
    return strdup("{\"x\":10,\"y\":20.5,\"width\":800,\"height\":600,\"outerWidth\":800,\"outerHeight\":628,"
                  "\"scaleFactor\":2,\"visible\":true,\"focused\":false,\"minimized\":false,\"maximized\":false}");
}
FAKE int bezel_menu_add(const char *m, const char *id, const char *t, const char *key) { say("menu %s %s %s %s\n", m, id, t, key ? key : "-"); return 0; }
FAKE char *bezel_dialog_open(const char *options) { say("dialog %s\n", options); return strdup("\"/tmp/a\""); }
FAKE int bezel_open_url(const char *url) { say("open %s\n", url); return strncmp(url, "https:", 6) ? -1 : 0; }
FAKE int bezel_clipboard_set(const char *text) { say("copy %s\n", text); return 0; }
FAKE int bezel_tray_update(const char *json) { say("tray %s\n", json ? json : "-"); return 0; }
FAKE void bezel_quit(int code) { say("quit %d\n", code); }
FAKE int64_t bezel_bridge_mode(void) { return 1; }
FAKE ClackString bezel_info(void) { return clack_str_from_cstr("{\"name\":\"Test\",\"version\":\"1.2.3\"}"); }

/* '!' cannot start JSON: a reply that starts with it is an error. */
static ClackString taken(char *reply) {
    ClackString out = clack_str_new();
    bool bad = reply && (*reply == 1 || *reply == 2);
    if (bad) clack_str_push_char(&out, '!');
    clack_str_push_cstr(&out, reply ? reply + bad : "null");
    bezel_free(reply);
    return out;
}

int64_t desktop_emit(ClackString name, ClackString json) { return bezel_emit_event(name.data, json.data); }
int64_t desktop_emit_to(ClackString label, ClackString name, ClackString json) { return bezel_emit_event_to(label.data, name.data, json.data); }
ClackString desktop_window(ClackString label, ClackString op, ClackString args) { return taken(bezel_window_call(label.data, op.data, args.data)); }
int64_t desktop_menu_add(ClackString menu, ClackString id, ClackString title, ClackString key) {
    return bezel_menu_add(menu.data, id.data, title.data, key.len ? key.data : NULL);
}
ClackString desktop_dialog(ClackString options) { return taken(bezel_dialog_open(options.data)); }
int64_t desktop_open_url(ClackString url) { return bezel_open_url(url.data); }
int64_t desktop_copy(ClackString text) { return bezel_clipboard_set(text.data); }
int64_t desktop_tray(ClackString json) { return bezel_tray_update(json.len ? json.data : NULL); }
int64_t desktop_defer(void) { return (int64_t)bezel_ipc_defer(); }
int64_t desktop_resolve(int64_t t, ClackString json) { return bezel_ipc_resolve((uint64_t)t, json.data); }
int64_t desktop_reject(int64_t t, ClackString why) { return bezel_ipc_reject((uint64_t)t, why.data); }
int64_t desktop_mode(void) { return bezel_bridge_mode(); }
ClackString desktop_info(void) { return bezel_info(); }
void desktop_quit(int64_t code) { bezel_quit((int)code); }
/* The bundle's Resources folder, or without a bundle the program's own. Bezel puts it in resources beside the program on
 * Windows, and in ../share/resources in an AppImage. */
ClackString desktop_resources(void) {
    char path[4096] = "";
#ifdef __APPLE__
    CFURLRef url = CFBundleCopyResourcesDirectoryURL(CFBundleGetMainBundle());
    if (url && !CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof path)) *path = 0;
    if (url) CFRelease(url);
#elif defined(_WIN32)
    wchar_t wide[2048];
    DWORD n = GetModuleFileNameW(NULL, wide, 2000);
    while (n && wide[n - 1] != L'\\') n--;
    if (n && n < 2000) {
        wcscpy(wide + n, L"resources");
        if (GetFileAttributesW(wide) == INVALID_FILE_ATTRIBUTES) wide[n - 1] = 0;
        if (!WideCharToMultiByte(CP_UTF8, 0, wide, -1, path, sizeof path, NULL, NULL)) *path = 0;
    }
#else
    ssize_t n = readlink("/proc/self/exe", path, sizeof path - 32);
    while (n > 0 && path[n - 1] != '/') n--;
    if (n > 0) {
        strcpy(path + n, "../share/resources");
        if (access(path, R_OK)) path[n > 1 ? n - 1 : 1] = 0;
    } else *path = 0;
#endif
    return clack_str_from_cstr(path);
}

/* The bundle id, and nothing for a program outside of a bundle. Elsewhere than on macOS Bezel writes it into the app. */
ClackString desktop_identifier(void) {
    char id[256] = "";
#ifdef __APPLE__
    CFStringRef of = CFBundleGetIdentifier(CFBundleGetMainBundle());
    if (of && !CFStringGetCString(of, id, sizeof id, kCFStringEncodingUTF8)) *id = 0;
#else
    static const char key[] = "\"identifier\":\"";
    ClackString info = bezel_info();
    const char *at = info.len ? strstr(info.data, key) : NULL;
    if (at) {
        at += sizeof key - 1;
        size_t n = strcspn(at, "\"\\");
        if (n < sizeof id) memcpy(id, at, n), id[n] = 0;
    }
    clack_str_drop(&info);
#endif
    return clack_str_from_cstr(id);
}

/* Bounces the Dock icon once. Bezel has no call for it. */
#ifdef __APPLE__
static void bounce(void *kind) {
    id app = ((id(*)(Class, SEL))objc_msgSend)(objc_getClass("NSApplication"), sel_registerName("sharedApplication"));
    ((long (*)(id, SEL, unsigned long))objc_msgSend)(app, sel_registerName("requestUserAttention:"), (unsigned long)kind);
}
#endif
void desktop_attention(int64_t critical) {
#ifdef __APPLE__
    if (!bezel_bridge_mode()) dispatch_async_f(dispatch_get_main_queue(), (void *)(uintptr_t)(critical ? 0 : 10), bounce);
#else
    (void)critical;
#endif
}

/* Bezel passes an app only commands named native.*, each granted by name. The
 * page keeps the names it has, so the app takes the handler's place: its
 * dispatcher (tools/commands.py) refuses what it does not know. A mirror keeps
 * Bezel's own handler, which denies them all. */
FAKE ClackString desktop_app_command(ClackString window, ClackString command, ClackString payload) {
    (void)window; (void)command; (void)payload;
    return clack_str_from_cstr("!the app has no commands");
}
static char *on_command(const char *command, const char *payload, void *ctx) {
    (void)ctx;
    ClackString w = clack_str_from_cstr(bezel_ipc_window()), c = clack_str_from_cstr(command), p = clack_str_from_cstr(payload);
    ClackString text = desktop_app_command(w, c, p);
    clack_str_drop(&w);
    clack_str_drop(&c);
    clack_str_drop(&p);
    char *out;
    if (text.len && *text.data == '!') {
        out = bezel_ipc_error(text.data + 1);
    } else {
        out = bezel_alloc(text.len + 1);
        if (out) memcpy(out, text.data, text.len + 1);
    }
    clack_str_drop(&text);
    return out;
}
void desktop_listen(void) {
    if (bezel_bridge_mode() != 2) bezel_set_ipc_handler(on_command, NULL);
}

/* What the app keeps for its whole life (AppHandle::manage). The compiler has
 * no OnceLock yet: a value moves in as a list of one, whose memory stays here. */
#define SLOTS 9 /* 0 is the package's own */
static void *slots[SLOTS];
bool desktop_kept(int64_t n) { return n >= 0 && n < SLOTS && slots[n]; }
#define SLOT(n) \
    void desktop_put_##n(ClackVec *v) { if (!slots[n]) { slots[n] = v->data; memset(v, 0, sizeof *v); } } \
    void *desktop_get_##n(void) { return slots[n]; }
SLOT(0) SLOT(1) SLOT(2) SLOT(3) SLOT(4) SLOT(5) SLOT(6) SLOT(7) SLOT(8)
