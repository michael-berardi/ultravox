/* The system's microphones, opened the way cpal 0.15.3 did: an AUHAL unit on one device, 32-bit float, interleaved. */
#include "uv_internal.h"
#import <AudioToolbox/AudioToolbox.h>
#import <CoreAudio/CoreAudio.h>
#import <Foundation/Foundation.h>
#include <os/lock.h>
#include <stdatomic.h>

static OSStatus get(AudioObjectID id, AudioObjectPropertySelector what, AudioObjectPropertyScope scope, void *out, UInt32 *size) {
    AudioObjectPropertyAddress at = {what, scope, kAudioObjectPropertyElementMain};
    return AudioObjectGetPropertyData(id, &at, 0, NULL, size, out);
}
/* A property of any length; free it. */
static void *get_all(AudioObjectID id, AudioObjectPropertySelector what, AudioObjectPropertyScope scope, UInt32 *size, OSStatus *status) {
    AudioObjectPropertyAddress at = {what, scope, kAudioObjectPropertyElementMain};
    void *data = NULL;
    if (!(*status = AudioObjectGetPropertyDataSize(id, &at, 0, NULL, size))) {
        data = uv_alloc(*size);
        if ((*status = AudioObjectGetPropertyData(id, &at, 0, NULL, size, data))) free(data), data = NULL;
    }
    return data;
}

/* False: not an input, or it cannot be read. */
static bool describe(AudioObjectID id, uv_input *in) {
    OSStatus status;
    UInt32 size, count;
    *in = (uv_input){.id = id};
    AudioBufferList *buffers = get_all(id, kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeInput, &size, &status);
    if (!buffers) return false;
    for (UInt32 i = 0; size >= sizeof(UInt32) && i < buffers->mNumberBuffers; i++) in->channels += buffers->mBuffers[i].mNumberChannels;
    free(buffers);
    if (!in->channels) return false;
    AudioValueRange *ranges = get_all(id, kAudioDevicePropertyAvailableNominalSampleRates, kAudioObjectPropertyScopeInput, &size, &status);
    if (!ranges) return false;
    count = size / sizeof *ranges;
    for (; in->rates < count && in->rates < UV_MAX_RATES; in->rates++) in->rate[in->rates].min = ranges[in->rates].mMinimum, in->rate[in->rates].max = ranges[in->rates].mMaximum;
    free(ranges);
    CFStringRef name = NULL;
    size = sizeof name;
    if (!in->rates || get(id, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, &name, &size) || !name) return false;
    bool named = CFStringGetCString(name, in->name, sizeof in->name, kCFStringEncodingUTF8);
    CFRelease(name);
    AudioStreamBasicDescription format = {0};
    size = sizeof format;
    if (!get(id, kAudioDevicePropertyStreamFormat, kAudioObjectPropertyScopeInput, &format, &size)) in->default_rate = (uint32_t)format.mSampleRate, in->default_channels = format.mChannelsPerFrame;
    return named;
}

static AudioObjectID default_id(void) {
    AudioObjectID id = kAudioObjectUnknown;
    UInt32 size = sizeof id;
    return get(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultInputDevice, kAudioObjectPropertyScopeGlobal, &id, &size) ? kAudioObjectUnknown : id;
}

static bool default_input(void *ctx, uv_input *out, uv_error *err) {
    (void)ctx;
    AudioObjectID id = default_id();
    if (id == kAudioObjectUnknown || !describe(id, out)) return uv_fail(err, UV_ERR_DEVICE, "no default input device");
    return out->is_default = true;
}

static int32_t list(void *ctx, uv_input *out, int32_t cap, uv_error *err) {
    (void)ctx;
    UInt32 size = 0;
    OSStatus status;
    AudioObjectID *ids = get_all(kAudioObjectSystemObject, kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, &size, &status);
    if (!ids) return uv_fail(err, UV_ERR_DEVICE, "enumerate input devices: system error %d", (int)status), -1;
    int32_t n = 0;
    uv_input in;
    for (UInt32 i = 0; i < size / sizeof *ids; i++)
        if (describe(ids[i], &in)) {
            if (n < cap) out[n] = in;
            n++;
        }
    free(ids);
    return n;
}

uint64_t uv_devices_generation(void) {
    static _Atomic uint64_t generation = 1;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        AudioObjectPropertySelector watched[2] = {kAudioHardwarePropertyDevices, kAudioHardwarePropertyDefaultInputDevice};
        for (int i = 0; i < 2; i++) {
            AudioObjectPropertyAddress at = {watched[i], kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
            AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &at, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^(UInt32 n, const AudioObjectPropertyAddress *what) {
                (void)n, (void)what;
                atomic_fetch_add(&generation, 1);
            });
        }
    });
    return atomic_load(&generation);
}

/* ---- A running stream ---- */

static const AudioObjectPropertyAddress ALIVE = {kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};

@interface UVStream : NSObject {
@public
    AudioUnit unit;
    AudioObjectID device;
    uv_sink *sink;
    uint32_t channels, capacity;                /* frames that fit into `buffer` */
    float *buffer;
    os_unfair_lock lock;                        /* the listener may still run while the stream closes */
    bool closed;
    dispatch_queue_t queue;
    AudioObjectPropertyListenerBlock listener;
}
@end
@implementation UVStream
@end

static OSStatus on_input(void *ctx, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *time, UInt32 bus, UInt32 frames, AudioBufferList *unused) {
    (void)unused;
    UVStream *s = (__bridge UVStream *)ctx;
    if (frames > s->capacity) {
        uv_sink_dropped(s->sink);
        return kAudioUnitErr_TooManyFramesToProcess;
    }
    AudioBufferList data = {1, {{s->channels, frames * s->channels * (UInt32)sizeof(float), s->buffer}}};
    OSStatus status = AudioUnitRender(s->unit, flags, time, bus, frames, &data);
    if (!status) uv_sink_samples(s->sink, s->buffer, data.mBuffers[0].mDataByteSize / sizeof(float));
    return status;
}

static void close_stream(void *stream) {
    UVStream *s = CFBridgingRelease(stream);
    if (s->listener) AudioObjectRemovePropertyListenerBlock(s->device, &ALIVE, s->queue, s->listener);
    os_unfair_lock_lock(&s->lock);
    s->closed = true;
    os_unfair_lock_unlock(&s->lock);
    s->listener = nil;                          /* it holds the stream */
    if (s->unit) {
        AudioOutputUnitStop(s->unit);           /* returns after the last callback */
        AudioUnitUninitialize(s->unit);
        AudioComponentInstanceDispose(s->unit);
    }
    free(s->buffer);
}

/* Switches the device to `rate` if it runs at another one, and waits for that. */
static bool set_rate(const uv_input *in, uint32_t rate, uv_error *err) {
    Float64 now = 0, wanted = rate;
    UInt32 size = sizeof now;
    AudioObjectPropertyAddress at = {kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    OSStatus status = AudioObjectGetPropertyData(in->id, &at, 0, NULL, &size, &now);
    if (!status && (uint32_t)now == rate) return true;
    if (!status) status = AudioObjectSetPropertyData(in->id, &at, 0, NULL, sizeof wanted, &wanted);
    for (int i = 0; !status && i < 200; i++) {
        size = sizeof now;
        status = AudioObjectGetPropertyData(in->id, &at, 0, NULL, &size, &now);
        if (!status && (uint32_t)now == rate) return true;
        usleep(5000);
    }
    return status ? uv_fail(err, UV_ERR_STREAM, "build input stream: set the sample rate: system error %d", (int)status)
                  : uv_fail(err, UV_ERR_STREAM, "build input stream: timeout waiting for sample rate update for device");
}

static void *open_stream(void *ctx, const uv_input *in, uint32_t rate, uint32_t channels, uv_sink *sink, uv_error *err) {
    (void)ctx;
    if (!set_rate(in, rate, err)) return NULL;
    AudioComponentDescription wanted = {kAudioUnitType_Output, kAudioUnitSubType_HALOutput, kAudioUnitManufacturer_Apple, 0, 0};
    AudioComponent component = AudioComponentFindNext(NULL, &wanted);
    UVStream *s = [UVStream new];
    s->device = in->id, s->sink = sink, s->channels = channels, s->lock = OS_UNFAIR_LOCK_INIT;
    UInt32 on = 1, off = 0, frames = 0, size = sizeof frames;
    AudioStreamBasicDescription format = {
        .mSampleRate = rate, .mFormatID = kAudioFormatLinearPCM, .mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked,
        .mBytesPerPacket = 4 * channels, .mFramesPerPacket = 1, .mBytesPerFrame = 4 * channels, .mChannelsPerFrame = channels, .mBitsPerChannel = 32,
    };
    AURenderCallbackStruct input = {on_input, (__bridge void *)s};
    const char *step = "find the audio unit";
    OSStatus status = component ? 0 : kAudioUnitErr_NoConnection;
#define STEP(name, call) if (!status) step = name, status = call
    STEP("create the audio unit", AudioComponentInstanceNew(component, &s->unit));
    STEP("enable input", AudioUnitSetProperty(s->unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1, &on, sizeof on));
    STEP("disable output", AudioUnitSetProperty(s->unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0, &off, sizeof off));
    STEP("choose the device", AudioUnitSetProperty(s->unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &in->id, sizeof in->id));
    STEP("set the format", AudioUnitSetProperty(s->unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 1, &format, sizeof format));
    STEP("read the buffer size", AudioUnitGetProperty(s->unit, kAudioDevicePropertyBufferFrameSize, kAudioUnitScope_Global, 0, &frames, &size));
    if (!status) {
        AudioValueRange range = {0, 0};
        UInt32 rsize = sizeof range, limit = 4096;
        if (!get(in->id, kAudioDevicePropertyBufferFrameSizeRange, kAudioObjectPropertyScopeInput, &range, &rsize) ||
            (rsize = sizeof range, !get(in->id, kAudioDevicePropertyBufferFrameSizeRange, kAudioObjectPropertyScopeGlobal, &range, &rsize))) {
            if (range.mMaximum > (Float64)limit) limit = range.mMaximum > 65536.0 ? 65536u : (UInt32)range.mMaximum;
        }
        if (frames > limit) limit = frames;
        s->capacity = limit;
    }
    STEP("set the maximum frames", AudioUnitSetProperty(s->unit, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &s->capacity, sizeof s->capacity));
    if (!status) s->buffer = uv_alloc((size_t)s->capacity * channels * sizeof(float));
    STEP("set the callback", AudioUnitSetProperty(s->unit, kAudioOutputUnitProperty_SetInputCallback, kAudioUnitScope_Global, 0, &input, sizeof input));
    /* As before, only a device the user chose ends the recording when it disappears; with the system default, audio just stops. */
    if (!status && !in->is_default) {
        s->queue = dispatch_queue_create("ultravox.device", DISPATCH_QUEUE_SERIAL);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Warc-retain-cycles"          /* close_stream ends the cycle */
        s->listener = ^(UInt32 n, const AudioObjectPropertyAddress *what) {
            (void)n, (void)what;
            UInt32 alive = 0, bytes = sizeof alive;
            if (!AudioObjectGetPropertyData(s->device, &ALIVE, 0, NULL, &bytes, &alive) && alive) return;
            os_unfair_lock_lock(&s->lock);
            if (!s->closed) uv_sink_failed(s->sink, "The requested device is no longer available. For example, it has been unplugged.");
            os_unfair_lock_unlock(&s->lock);
        };
#pragma clang diagnostic pop
        step = "watch the device", status = AudioObjectAddPropertyListenerBlock(s->device, &ALIVE, s->queue, s->listener);
    }
    STEP("prepare", AudioUnitInitialize(s->unit));
    STEP("start", AudioOutputUnitStart(s->unit));
    void *stream = (void *)CFBridgingRetain(s);
    if (!status) return stream;
    close_stream(stream);
    uv_fail(err, UV_ERR_STREAM, "build input stream: %s: system error %d", step, (int)status);
    return NULL;
}

const uv_source *uv_system_source(void) {
    static const uv_source source = {NULL, list, default_input, open_stream, close_stream, NULL};
    return &source;
}
