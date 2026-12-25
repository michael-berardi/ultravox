/* c/microphone_macos.m against a pretend CoreAudio with two devices, so that no real device is opened. */
#import <AudioToolbox/AudioToolbox.h>
#import <CoreAudio/CoreAudio.h>
#import <Foundation/Foundation.h>
#include "../c/uv_internal.h"
#include "check.h"

static struct Pretend {
    Float64 rate[2];
    UInt32 alive, frames, max_frames, max_slice;
    AudioObjectID preferred, device;
    int units, starts, stops, disposed, listeners, watching, fail_step, step;
    bool stuck, initialized;
    AURenderCallbackStruct input;
    AudioStreamBasicDescription format;
    UInt32 in, out;
    AudioObjectPropertyListenerBlock alive_block, system_block;
    dispatch_queue_t queue;
} P;
static const AudioValueRange RATES[2][3] = {{{44100, 44100}, {48000, 48000}, {96000, 96000}}, {{8000, 8000}, {16000, 16000}, {0, 0}}};

/* Devices: 10 "Built-in" 48 kHz stereo in two buffers, 11 "Headset" mono, 12 a loudspeaker, 13 one that fails. */
static OSStatus p_size(AudioObjectID id, const AudioObjectPropertyAddress *a, UInt32 n, const void *q, UInt32 *size) {
    (void)n, (void)q;
    if (id == kAudioObjectSystemObject) return *size = 16, 0;
    if (id == 13) return kAudioHardwareBadDeviceError;
    int d = id == 11;
    *size = a->mSelector == kAudioDevicePropertyAvailableNominalSampleRates ? (d ? 2 : 3) * (UInt32)sizeof(AudioValueRange) : (UInt32)(offsetof(AudioBufferList, mBuffers) + (id == 10 ? 2 : d) * sizeof(AudioBuffer));
    return 0;
}
static OSStatus p_get(AudioObjectID id, const AudioObjectPropertyAddress *a, UInt32 n, const void *q, UInt32 *size, void *out) {
    (void)n, (void)q, (void)size;
    int d = id == 11;
    switch (a->mSelector) {
        case kAudioHardwarePropertyDevices: memcpy(out, (AudioObjectID[]){12, 13, 10, 11}, 16); return 0;
        case kAudioHardwarePropertyDefaultInputDevice: *(AudioObjectID *)out = P.preferred; return 0;
        case kAudioDevicePropertyStreamConfiguration: {
            AudioBufferList *list = out;
            list->mNumberBuffers = id == 10 ? 2 : (UInt32)d;
            for (UInt32 i = 0; i < list->mNumberBuffers; i++) list->mBuffers[i] = (AudioBuffer){1, 0, NULL};
            return 0;
        }
        case kAudioDevicePropertyAvailableNominalSampleRates: memcpy(out, RATES[d], (d ? 2 : 3) * sizeof(AudioValueRange)); return 0;
        case kAudioObjectPropertyName: *(CFStringRef *)out = CFStringCreateCopy(NULL, d ? CFSTR("Headset \u00e9") : CFSTR("Built-in")); return 0;
        case kAudioDevicePropertyStreamFormat: *(AudioStreamBasicDescription *)out = (AudioStreamBasicDescription){.mSampleRate = P.rate[d], .mChannelsPerFrame = d ? 1 : 2}; return 0;
        case kAudioDevicePropertyNominalSampleRate: *(Float64 *)out = P.rate[d]; return 0;
        case kAudioDevicePropertyDeviceIsAlive: *(UInt32 *)out = P.alive; return 0;
        case kAudioDevicePropertyBufferFrameSizeRange:
            if (!P.max_frames) return kAudioHardwareUnknownPropertyError;
            *(AudioValueRange *)out = (AudioValueRange){14, P.max_frames};
            return 0;
    }
    return kAudioHardwareUnknownPropertyError;
}
static OSStatus p_set(AudioObjectID id, const AudioObjectPropertyAddress *a, UInt32 n, const void *q, UInt32 size, const void *data) {
    (void)a, (void)n, (void)q, (void)size;
    if (!P.stuck) P.rate[id == 11] = *(const Float64 *)data;
    return 0;
}
static OSStatus p_listen(AudioObjectID id, const AudioObjectPropertyAddress *a, dispatch_queue_t queue, AudioObjectPropertyListenerBlock block) {
    (void)a;
    if (id == kAudioObjectSystemObject) return P.listeners++, P.system_block = block, 0;
    P.watching++, P.alive_block = block, P.queue = queue;
    return 0;
}
static OSStatus p_unlisten(AudioObjectID id, const AudioObjectPropertyAddress *a, dispatch_queue_t queue, AudioObjectPropertyListenerBlock block) {
    (void)a;
    CHECK(id == P.device && queue == P.queue && block == P.alive_block);
    return P.watching--, 0;
}
#define FAILS (++P.step == P.fail_step ? -10875 : 0)
static OSStatus p_new(AudioComponent c, AudioUnit *unit) { (void)c; if (FAILS) return -10875; P.units++; *unit = (AudioUnit)&P; return 0; }
static OSStatus p_unit_set(AudioUnit u, AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement element, const void *data, UInt32 size) {
    CHECK(u == (AudioUnit)&P);
    if (FAILS) return -10875;
    if (id == kAudioOutputUnitProperty_EnableIO) scope == kAudioUnitScope_Input && element == 1 ? (P.in = *(const UInt32 *)data) : (P.out = *(const UInt32 *)data);
    else if (id == kAudioOutputUnitProperty_CurrentDevice) P.device = *(const AudioObjectID *)data;
    else if (id == kAudioUnitProperty_StreamFormat) { CHECK(scope == kAudioUnitScope_Output && element == 1 && size == sizeof P.format); P.format = *(const AudioStreamBasicDescription *)data; }
    else if (id == kAudioUnitProperty_MaximumFramesPerSlice) { CHECK(!P.initialized && scope == kAudioUnitScope_Global && element == 0 && size == sizeof P.max_slice); P.max_slice = *(const UInt32 *)data; }
    else if (id == kAudioOutputUnitProperty_SetInputCallback) P.input = *(const AURenderCallbackStruct *)data;
    else CHECK(false, "property %u", (unsigned)id);
    return 0;
}
static OSStatus p_unit_get(AudioUnit u, AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement element, void *data, UInt32 *size) {
    (void)u, (void)scope, (void)element, (void)size;
    CHECK(id == kAudioDevicePropertyBufferFrameSize);
    return *(UInt32 *)data = 512, FAILS;
}
static OSStatus p_render(AudioUnit u, AudioUnitRenderActionFlags *f, const AudioTimeStamp *t, UInt32 bus, UInt32 frames, AudioBufferList *data) {
    (void)u, (void)f, (void)t;
    if (frames > P.max_slice) return kAudioUnitErr_TooManyFramesToProcess;
    CHECK(bus == 1 && data->mNumberBuffers == 1 && data->mBuffers[0].mDataByteSize == frames * 4 * P.format.mChannelsPerFrame);
    float *x = data->mBuffers[0].mData;
    for (UInt32 i = 0; i < frames * P.format.mChannelsPerFrame; i++) x[i] = .25f;
    return 0;
}
static OSStatus p_init(AudioUnit u) {
    (void)u;
    if (FAILS) return -10875;
    CHECK(P.max_slice >= 4096);
    P.initialized = true;
    return 0;
}
static OSStatus p_start(AudioUnit u) { (void)u; if (FAILS) return -10875; P.starts++; return 0; }
static OSStatus p_stop(AudioUnit u) { (void)u; P.stops++; return 0; }
static OSStatus p_uninit(AudioUnit u) { (void)u; return 0; }
static OSStatus p_dispose(AudioUnit u) { (void)u; P.disposed++; return 0; }

#define AudioObjectGetPropertyDataSize p_size
#define AudioObjectGetPropertyData p_get
#define AudioObjectSetPropertyData p_set
#define AudioObjectAddPropertyListenerBlock p_listen
#define AudioObjectRemovePropertyListenerBlock p_unlisten
#define AudioComponentInstanceNew p_new
#define AudioComponentInstanceDispose p_dispose
#define AudioUnitSetProperty p_unit_set
#define AudioUnitGetProperty p_unit_get
#define AudioUnitRender p_render
#define AudioUnitInitialize p_init
#define AudioUnitUninitialize p_uninit
#define AudioOutputUnitStart p_start
#define AudioOutputUnitStop p_stop
#include "../c/microphone_macos.m"

static char path[64];
static void reset(void) {
    P = (struct Pretend){.rate = {48000, 16000}, .alive = 1, .max_frames = 8192, .preferred = 10};
}
static void deliver(UInt32 frames, int times) {
    AudioUnitRenderActionFlags flags = 0;
    AudioTimeStamp time = {0};
    while (times--) CHECK(!P.input.inputProc(P.input.inputProcRefCon, &flags, &time, 1, frames, NULL));
}
static void lists_inputs_only(void) {
    reset();
    uv_device d[4];
    uv_error err;
    CHECK(uv_devices(d, 4, &err) == 2 && !strcmp(d[0].id, "cpal:Built-in") && d[0].is_default && !strcmp(d[1].name, "Headset é") && !d[1].is_default && !P.units);
    P.preferred = 11;
    CHECK(uv_devices(d, 4, &err) == 2 && !d[0].is_default && d[1].is_default);
}
static void generation_grows(void) {
    reset();
    uint64_t before = uv_devices_generation();
    CHECK(P.listeners == 2 && uv_devices_generation() == before);
    P.system_block(1, &ALIVE);
    CHECK(uv_devices_generation() == before + 1 && P.listeners == 2);
}
static void default_device_records(void) {
    reset();
    uv_error err = {0};
    uv_recording rec;
    uv_recorder *r = uv_recorder_new();
    CHECK(uv_recorder_start(r, path, NULL, 16000, 1, NULL, &err), "%s", err.text);
    CHECK(P.device == 10 && P.in == 1 && P.out == 0 && !P.watching && P.starts == 1);
    CHECK(P.format.mSampleRate == 48000 && P.format.mChannelsPerFrame == 2 && P.format.mBytesPerFrame == 8 && P.format.mBitsPerChannel == 32 && P.rate[0] == 48000);
    CHECK(P.initialized && P.max_slice == 8192);
    deliver(512, 100), deliver(8192, 1);        /* up to the device's largest frame count, without reallocating */
    CHECK(uv_recorder_level(r) > .8f);
    CHECK(uv_recorder_stop(r, &rec, &err) && rec.duration_ms == (512 * 100 + 8192) / 48, "%s", err.text);
    CHECK(P.stops == 1 && P.disposed == 1 && P.units == 1);
    uv_recorder_free(r);
}
static void chosen_device_is_watched(void) {
    reset();
    P.rate[1] = 8000;                           /* it can do 16 kHz, so it is switched to that */
    uv_error err = {0};
    uv_recording rec;
    uv_recorder *r = uv_recorder_new();
    CHECK(uv_recorder_start(r, path, "cpal:Headset é", 16000, 1, NULL, &err), "%s", err.text);
    CHECK(P.device == 11 && P.rate[1] == 16000 && P.format.mSampleRate == 16000 && P.format.mChannelsPerFrame == 1 && P.watching == 1);
    deliver(160, 50);
    AudioObjectPropertyListenerBlock block = P.alive_block;
    dispatch_sync(P.queue, ^{ block(1, &ALIVE); });       /* still alive */
    CHECK(uv_recorder_is_recording(r));
    P.alive = 0;
    dispatch_sync(P.queue, ^{ block(1, &ALIVE); });
    for (int i = 0; i < 2000 && uv_recorder_is_recording(r); i++) usleep(1000);
    CHECK(!uv_recorder_is_recording(r) && !P.watching && P.disposed == 1);
    block(1, &ALIVE);                             /* a late call finds a closed stream */
    CHECK(uv_recorder_stop(r, &rec, &err) && rec.duration_ms == 500, "%s", err.text);
    uv_recorder_free(r);
    P.alive_block = nil;
}
static void oversized_callback_drops_without_growing(void) {
    reset();
    P.max_frames = 0;                           /* device without a range falls back to 4096 */
    uv_error err = {0};
    uv_recording rec;
    uv_recorder *r = uv_recorder_new();
    CHECK(uv_recorder_start(r, path, NULL, 16000, 1, NULL, &err), "%s", err.text);
    CHECK(P.initialized && P.max_slice == 4096);
    UVStream *s = (__bridge UVStream *)P.input.inputProcRefCon;
    float *initial_buffer = s->buffer;
    deliver(512, 20);
    AudioUnitRenderActionFlags flags = 0;
    AudioTimeStamp time = {0};
    CHECK(P.input.inputProc(P.input.inputProcRefCon, &flags, &time, 1, 8192, NULL) == kAudioUnitErr_TooManyFramesToProcess);
    CHECK(s->buffer == initial_buffer && s->capacity == 4096);
    CHECK(!uv_recorder_stop(r, &rec, &err) && err.code == UV_ERR_FORMAT);
    SAYS(err, "dropped 1 chunks");
    uv_recorder_free(r);
}
static void every_failing_step_cleans_up(void) {
    uv_error err;
    for (int step = 1; step <= 10; step++) {
        reset();
        P.fail_step = step;
        uv_recorder *r = uv_recorder_new();
        CHECK(!uv_recorder_start(r, path, "Headset é", 16000, 1, NULL, &err) && err.code == UV_ERR_STREAM, "step %d", step);
        SAYS(err, "audio stream error: build input stream: ");
        CHECK(P.units == P.disposed && !P.watching && P.step == step, "step %d: %d units, %d gone", step, P.units, P.disposed);
        uv_recorder_free(r);
    }
    reset();
    P.stuck = true, P.rate[1] = 8000;
    uv_recorder *r = uv_recorder_new();
    CHECK(!uv_recorder_start(r, path, "Headset é", 16000, 1, NULL, &err) && !P.units);
    SAYS(err, "timeout waiting for sample rate update");
    P.preferred = 0;
    CHECK(!uv_recorder_start(r, path, NULL, 16000, 1, NULL, &err));
    SAYS(err, "audio device error: no default input device");
    uv_recorder_free(r);
}
int main(void) {
    @autoreleasepool {
        strcpy(path, "/tmp/uv-coreaudio-XXXXXX"), mkdtemp(path), strcat(path, "/r.wav");
        TEST(lists_inputs_only); TEST(generation_grows); TEST(default_device_records); TEST(chosen_device_is_watched); TEST(oversized_callback_drops_without_growing); TEST(every_failing_step_cleans_up);
        unlink(path), *strrchr(path, '/') = 0, rmdir(path);
    }
    return report("microphone");
}
