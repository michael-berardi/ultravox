/* Microphones on Windows: WASAPI in shared mode. The system converts to the wanted rate; channels are mixed here. */
#define COBJMACROS
#define INITGUID
#include "uv_internal.h"
#include <stdatomic.h>
#include <windows.h>
#include <initguid.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>

void uv_system_text(uint32_t code, char *out, size_t size);

static const uint8_t float_format[16] = {3, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71};
static _Atomic uint64_t generation = 1;

static bool failed(uv_error *err, int kind, const char *step, HRESULT hr) {
    char text[512];
    if (hr == AUDCLNT_E_DEVICE_INVALIDATED) strlcpy(text, "The requested device is no longer available. For example, it has been unplugged.", sizeof text);
    else if (hr == E_ACCESSDENIED) strlcpy(text, "Windows does not let this app use the microphone (Settings, Privacy & security, Microphone)", sizeof text);
    else if (hr == AUDCLNT_E_DEVICE_IN_USE) strlcpy(text, "another program uses this microphone alone", sizeof text);
    else uv_system_text((uint32_t)hr, text, sizeof text);
    return uv_fail(err, kind, "%s: %s", step, text);
}

/* COM for the time of a call, on whatever thread it comes from. */
static bool com_begin(void) { return SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED)); }
static void com_end(bool begun) { if (begun) CoUninitialize(); }
static HRESULT devices(IMMDeviceEnumerator **all) { return CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator, (void **)all); }

static uint32_t id_of(IMMDevice *device) {              /* a checksum of the name Windows gives it */
    wchar_t *text = NULL;
    uint32_t hash = 2166136261u;
    if (FAILED(IMMDevice_GetId(device, &text))) return 0;
    for (const wchar_t *p = text; *p; p++) hash = (hash ^ (uint32_t)*p) * 16777619u;
    CoTaskMemFree(text);
    return hash;
}
static bool describe(IMMDevice *device, uv_input *in) {
    IPropertyStore *store = NULL;
    IAudioClient *client = NULL;
    WAVEFORMATEX *format = NULL;
    PROPVARIANT name;
    PropVariantInit(&name);
    *in = (uv_input){.id = id_of(device)};
    if (SUCCEEDED(IMMDevice_OpenPropertyStore(device, STGM_READ, &store))) {
        if (SUCCEEDED(IPropertyStore_GetValue(store, &PKEY_Device_FriendlyName, &name)) && name.vt == VT_LPWSTR) {
            wchar_t *w = name.pwszVal;
            int n;
            /* A name that is too long loses its end, not all of it. */
            while (!(n = WideCharToMultiByte(CP_UTF8, 0, w, -1, in->name, sizeof in->name, NULL, NULL)) && wcslen(w) > 60) w[wcslen(w) - 1] = 0;
            if (!n) *in->name = 0;
        }
        PropVariantClear(&name);
        IPropertyStore_Release(store);
    }
    if (*in->name && SUCCEEDED(IMMDevice_Activate(device, &IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&client))) {
        if (SUCCEEDED(IAudioClient_GetMixFormat(client, &format))) {
            in->default_rate = format->nSamplesPerSec, in->default_channels = format->nChannels;
            in->channels = in->rates = 1, in->rate[0].min = 8000, in->rate[0].max = 192000;     /* see open_stream */
            CoTaskMemFree(format);
        }
        IAudioClient_Release(client);
    }
    return in->channels != 0;
}

static bool default_input(void *ctx, uv_input *out, uv_error *err) {
    (void)ctx;
    bool com = com_begin(), ok = false;
    IMMDeviceEnumerator *all = NULL;
    IMMDevice *device = NULL;
    if (SUCCEEDED(devices(&all))) {
        if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(all, eCapture, eConsole, &device))) {
            ok = describe(device, out);
            IMMDevice_Release(device);
        }
        IMMDeviceEnumerator_Release(all);
    }
    com_end(com);
    return ok ? out->is_default = true : uv_fail(err, UV_ERR_DEVICE, "no default input device");
}

/* Every active microphone; with `wanted`, the device with that id, for the caller to release. */
static int32_t each(uv_input *out, int32_t cap, uint32_t wanted, IMMDevice **found, HRESULT *hr) {
    IMMDeviceEnumerator *all = NULL;
    IMMDeviceCollection *list = NULL;
    UINT count = 0;
    int32_t n = 0;
    if (SUCCEEDED(*hr = devices(&all)) && SUCCEEDED(*hr = IMMDeviceEnumerator_EnumAudioEndpoints(all, eCapture, DEVICE_STATE_ACTIVE, &list))) *hr = IMMDeviceCollection_GetCount(list, &count);
    for (UINT i = 0; i < count; i++) {
        IMMDevice *device;
        uv_input in;
        if (FAILED(IMMDeviceCollection_Item(list, i, &device))) continue;
        if (found) {
            if (!*found && id_of(device) == wanted) *found = device, IMMDevice_AddRef(device);
        } else if (describe(device, &in)) {
            if (n < cap) out[n] = in;
            n++;
        }
        IMMDevice_Release(device);
    }
    if (list) IMMDeviceCollection_Release(list);
    if (all) IMMDeviceEnumerator_Release(all);
    return n;
}
static int32_t list(void *ctx, uv_input *out, int32_t cap, uv_error *err) {
    (void)ctx;
    HRESULT hr;
    bool com = com_begin();
    int32_t n = each(out, cap, 0, NULL, &hr);
    com_end(com);
    return FAILED(hr) ? failed(err, UV_ERR_DEVICE, "enumerate input devices", hr), -1 : n;
}

/* ---- Devices that come and go ---- */

static HRESULT STDMETHODCALLTYPE query(IMMNotificationClient *self, REFIID id, void **out) {
    bool known = IsEqualIID(id, &IID_IUnknown) || IsEqualIID(id, &IID_IMMNotificationClient);
    *out = known ? self : NULL;
    return known ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE hold(IMMNotificationClient *self) { return (void)self, 1; }        /* it is never freed */
static HRESULT news(void) { return atomic_fetch_add(&generation, 1), S_OK; }
static HRESULT STDMETHODCALLTYPE state_changed(IMMNotificationClient *self, LPCWSTR id, DWORD state) { return (void)self, (void)id, (void)state, news(); }
static HRESULT STDMETHODCALLTYPE added(IMMNotificationClient *self, LPCWSTR id) { return (void)self, (void)id, news(); }
static HRESULT STDMETHODCALLTYPE default_changed(IMMNotificationClient *self, EDataFlow flow, ERole role, LPCWSTR id) { return (void)self, (void)id, flow == eCapture && role == eConsole ? news() : S_OK; }
static HRESULT STDMETHODCALLTYPE property_changed(IMMNotificationClient *self, LPCWSTR id, const PROPERTYKEY key) { return (void)self, (void)id, (void)key, S_OK; }

static void *watch(void *unused) {
    static IMMNotificationClientVtbl calls = {query, hold, hold, state_changed, added, added, default_changed, property_changed};
    static IMMNotificationClient client = {&calls};
    IMMDeviceEnumerator *all;
    if (com_begin() && SUCCEEDED(devices(&all)) && SUCCEEDED(IMMDeviceEnumerator_RegisterEndpointNotificationCallback(all, &client)))
        for (;;) Sleep(INFINITE);                       /* the registration lives as long as this thread's COM */
    return unused;
}
static void start_watching(void) { uv_thread(watch, NULL); }
uint64_t uv_devices_generation(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, start_watching);
    return atomic_load(&generation);
}

/* ---- A running stream: one thread opens it, reads it and closes it ---- */

typedef struct {
    uv_input in;
    uint32_t rate, channels, device_channels;
    uv_sink *sink;
    uv_error err;
    HANDLE ready, stop, data;
    bool ok;
    float *mixed;
    size_t cap;
    pthread_t thread;
} Stream;

static void deliver(Stream *s, const float *in, uint32_t frames, bool silent) {
    size_t samples = (size_t)frames * s->channels;
    if (samples > s->cap) s->mixed = uv_grow(s->mixed, (s->cap = samples * 2) * sizeof(float));
    if (silent) memset(s->mixed, 0, samples * sizeof(float));
    else if (s->channels == s->device_channels) memcpy(s->mixed, in, samples * sizeof(float));
    else
        for (uint32_t i = 0; i < frames; i++) {
            float sum = 0;
            for (uint32_t c = 0; c < s->device_channels; c++) sum += *in++;
            for (uint32_t c = 0; c < s->channels; c++) s->mixed[i * s->channels + c] = sum / (float)s->device_channels;
        }
    uv_sink_samples(s->sink, s->mixed, (uint32_t)samples);
}
static HRESULT read_all(Stream *s, IAudioCaptureClient *capture) {
    UINT32 next = 0, frames;
    HRESULT hr;
    while (SUCCEEDED(hr = IAudioCaptureClient_GetNextPacketSize(capture, &next)) && next) {
        BYTE *data;
        DWORD flags;
        if (FAILED(hr = IAudioCaptureClient_GetBuffer(capture, &data, &frames, &flags, NULL, NULL))) return hr;
        if (frames) deliver(s, (const float *)(const void *)data, frames, flags & AUDCLNT_BUFFERFLAGS_SILENT);
        if (FAILED(hr = IAudioCaptureClient_ReleaseBuffer(capture, frames))) return hr;
    }
    return hr;
}
static void *run(void *ctx) {
    Stream *s = ctx;
    IMMDevice *device = NULL;
    IAudioClient *client = NULL;
    IAudioCaptureClient *capture = NULL;
    HRESULT hr;
    bool com = com_begin();
    const char *step = "find the device";
    each(NULL, 0, s->in.id, &device, &hr);
    if (SUCCEEDED(hr) && !device) hr = AUDCLNT_E_DEVICE_INVALIDATED;
#define STEP(name, call) if (SUCCEEDED(hr)) step = name, hr = call
    STEP("open the device", IMMDevice_Activate(device, &IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&client));
    s->device_channels = s->in.default_channels;
    WAVEFORMATEXTENSIBLE format = {
        .Format = {.wFormatTag = WAVE_FORMAT_EXTENSIBLE, .nChannels = (WORD)s->device_channels, .nSamplesPerSec = s->rate, .nAvgBytesPerSec = s->rate * 4 * s->device_channels, .nBlockAlign = (WORD)(4 * s->device_channels), .wBitsPerSample = 32, .cbSize = 22},
        .Samples = {.wValidBitsPerSample = 32}, .dwChannelMask = s->device_channels == 1 ? 4 : s->device_channels == 2 ? 3 : 0,
    };
    memcpy(&format.SubFormat, float_format, sizeof float_format);
    STEP("set the format", IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 5000000 /* 500 ms */, 0, &format.Format, NULL));
    STEP("set the event", IAudioClient_SetEventHandle(client, s->data));
    STEP("read the device", IAudioClient_GetService(client, &IID_IAudioCaptureClient, (void **)&capture));
    STEP("start", IAudioClient_Start(client));
    s->ok = SUCCEEDED(hr);
    if (!s->ok) {
        char text[64];
        snprintf(text, sizeof text, "build input stream: %s", step);
        failed(&s->err, UV_ERR_STREAM, text, hr);
    }
    SetEvent(s->ready);                                 /* on failure open_stream frees `s` once this thread has ended */
    if (SUCCEEDED(hr)) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        HANDLE both[2] = {s->stop, s->data};
        while (SUCCEEDED(hr) && WaitForMultipleObjects(2, both, FALSE, 200) != WAIT_OBJECT_0) hr = read_all(s, capture);     /* a lost device sends no event, but answers with an error */
        if (FAILED(hr)) {
            uv_error why = {0};
            failed(&why, UV_ERR_NATIVE, "", hr);
            uv_sink_failed(s->sink, strstr(why.text, ": : ") ? strstr(why.text, ": : ") + 4 : why.text);
        }
        IAudioClient_Stop(client);
    }
    if (capture) IAudioCaptureClient_Release(capture);
    if (client) IAudioClient_Release(client);
    if (device) IMMDevice_Release(device);
    com_end(com);
    return NULL;
}

static void close_stream(void *stream) {
    Stream *s = stream;
    SetEvent(s->stop);
    if (s->thread) pthread_join(s->thread, NULL);
    CloseHandle(s->ready), CloseHandle(s->stop), CloseHandle(s->data);
    free(s->mixed), free(s);
}
static void *open_stream(void *ctx, const uv_input *in, uint32_t rate, uint32_t channels, uv_sink *sink, uv_error *err) {
    (void)ctx;
    Stream *s = uv_alloc(sizeof *s);
    s->in = *in, s->rate = rate, s->channels = channels, s->sink = sink;
    s->ready = CreateEventW(NULL, TRUE, FALSE, NULL), s->stop = CreateEventW(NULL, TRUE, FALSE, NULL), s->data = CreateEventW(NULL, FALSE, FALSE, NULL);
    int rc = pthread_create(&s->thread, NULL, run, s);
    if (rc) s->thread = 0, uv_fail(err, UV_ERR_STREAM, "build input stream: start a thread: %s", strerror(rc));
    else {
        WaitForSingleObject(s->ready, INFINITE);
        if (s->ok) return s;
        if (err) *err = s->err;
    }
    close_stream(s);
    return NULL;
}

const uv_source *uv_system_source(void) {
    static const uv_source source = {NULL, list, default_input, open_stream, close_stream, NULL};
    return &source;
}
