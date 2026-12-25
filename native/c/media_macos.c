/* AudioToolbox: the codecs for packets, and every file that decode.c does not read itself. */
#include "uv_internal.h"
#include <AudioToolbox/AudioToolbox.h>
#include <sys/stat.h>

/* ---- System codecs, one packet at a time ---- */

struct uv_codec {
    AudioConverterRef converter;
    uint32_t channels;
    const void *packet;
    uint32_t size;
    AudioStreamPacketDescription description;
    float *samples;
    size_t cap;
};
enum { NO_MORE = 'none' };

uv_codec *uv_codec_open(uint32_t format, uint32_t rate, uint32_t channels, uint32_t frames_per_packet, const void *cookie, size_t cookie_size, uv_error *err) {
    AudioStreamBasicDescription in = {.mSampleRate = rate, .mFormatID = format, .mFramesPerPacket = frames_per_packet, .mChannelsPerFrame = channels};
    AudioStreamBasicDescription out = {.mSampleRate = rate, .mFormatID = kAudioFormatLinearPCM, .mFormatFlags = kAudioFormatFlagsNativeFloatPacked, .mBytesPerPacket = 4 * channels, .mFramesPerPacket = 1, .mBytesPerFrame = 4 * channels, .mChannelsPerFrame = channels, .mBitsPerChannel = 32};
    uint8_t box[256];
    if (format == kAudioFormatMPEG4AAC && cookie_size && cookie_size < 64) {   /* the decoder wants an ES descriptor around the AudioSpecificConfig */
        uint8_t n = (uint8_t)cookie_size, head[] = {3, (uint8_t)(n + 23), 0, 0, 0, 4, (uint8_t)(n + 15), 0x40, 0x15, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5, n}, tail[] = {6, 1, 2};
        memcpy(box, head, sizeof head);
        memcpy(box + sizeof head, cookie, n);
        memcpy(box + sizeof head + n, tail, 3);
        cookie = box, cookie_size = sizeof head + n + 3;
        UInt32 size = sizeof in;
        AudioFormatGetProperty(kAudioFormatProperty_FormatInfo, (UInt32)cookie_size, cookie, &size, &in);
        in.mSampleRate = rate, in.mChannelsPerFrame = channels;
    } else if (format == kAudioFormatFLAC && cookie_size == 34) {              /* and here the 'dfLa' box */
        static const uint8_t head[] = {0, 0, 0, 50, 'd', 'f', 'L', 'a', 0, 0, 0, 0, 0x80, 0, 0, 34};
        memcpy(box, head, sizeof head);
        memcpy(box + sizeof head, cookie, 34);
        uint32_t bits = ((((const uint8_t *)cookie)[12] & 1u) << 4 | ((const uint8_t *)cookie)[13] >> 4) + 1;
        in.mFormatFlags = bits <= 16 ? 1 : bits <= 20 ? 2 : bits <= 24 ? 3 : 4;
        cookie = box, cookie_size = 50;
    }
    uv_codec *c = uv_alloc(sizeof *c);
    OSStatus status = AudioConverterNew(&in, &out, &c->converter);
    if (status == noErr && cookie_size) status = AudioConverterSetProperty(c->converter, kAudioConverterDecompressionMagicCookie, (UInt32)cookie_size, cookie);
    /* Nothing is dropped here: the callers know what the container says about priming. */
    AudioConverterPrimeInfo none = {0, 0};
    if (status == noErr) AudioConverterSetProperty(c->converter, kAudioConverterPrimeInfo, sizeof none, &none);
    if (status != noErr) {
        uv_codec_close(c);
        uv_fail(err, UV_ERR_FORMAT, "no decoder for this audio codec: system error %d", (int)status);
        return NULL;
    }
    c->channels = channels;
    return c;
}

void uv_codec_format(const uv_codec *c, uint32_t *rate, uint32_t *channels) { (void)c, (void)rate, (void)channels; }

void uv_codec_close(uv_codec *c) {
    if (!c) return;
    if (c->converter) AudioConverterDispose(c->converter);
    free(c->samples);
    free(c);
}

static OSStatus feed(AudioConverterRef converter, UInt32 *packets, AudioBufferList *data, AudioStreamPacketDescription **descriptions, void *ctx) {
    (void)converter;
    uv_codec *c = ctx;
    if (!c->packet) return *packets = 0, NO_MORE;
    *packets = 1;
    data->mNumberBuffers = 1;
    data->mBuffers[0] = (AudioBuffer){c->channels, c->size, (void *)(uintptr_t)c->packet};
    if (descriptions) *descriptions = &c->description;
    c->packet = NULL;
    return noErr;
}

const float *uv_codec_decode(uv_codec *c, const void *packet, size_t size, uint32_t packet_frames, size_t *frames, uv_error *err) {
    *frames = 0;
    if (size > UINT32_MAX) return uv_fail(err, UV_ERR_FORMAT, "audio decode failed: packet too large"), NULL;
    c->packet = packet, c->size = (uint32_t)size;
    c->description = (AudioStreamPacketDescription){0, packet_frames, (UInt32)size};
    for (;;) {
        if ((*frames + UV_ROOM) * c->channels > c->cap) c->samples = uv_grow(c->samples, (c->cap = (*frames + UV_ROOM) * c->channels) * sizeof(float));
        UInt32 got = UV_ROOM;
        AudioBufferList list = {1, {{c->channels, UV_ROOM * 4 * c->channels, c->samples + *frames * c->channels}}};
        OSStatus status = AudioConverterFillComplexBuffer(c->converter, feed, c, &got, &list, NULL);
        *frames += got;
        if (status == NO_MORE || (status == noErr && got < UV_ROOM)) return c->samples;
        if (status != noErr) return uv_fail(err, UV_ERR_FORMAT, "audio decode failed: system error %d", (int)status), NULL;
    }
}

/* ---- AudioToolbox ---- */

typedef struct { int fd; int64_t size; int error; } Input;
static OSStatus input_read(void *ctx, SInt64 at, UInt32 wanted, void *out, UInt32 *got) {
    Input *in = ctx;
    ssize_t n = pread(in->fd, out, wanted, at);
    if (n < 0) return in->error = errno, *got = 0, kAudioFileUnspecifiedError;
    *got = (UInt32)n;
    return noErr;
}
static SInt64 input_size(void *ctx) { return ((Input *)ctx)->size; }

/* The type comes from the content, never from the file name. */
static AudioFileTypeID sniff(int fd) {
    uint8_t h[16] = {0};
    if (pread(fd, h, 16, 0) < 4) return 0;
    if (!memcmp(h, "FORM", 4)) return !memcmp(h + 8, "AIFC", 4) ? kAudioFileAIFCType : kAudioFileAIFFType;
    if (!memcmp(h, "caff", 4)) return kAudioFileCAFType;
    if (!memcmp(h, "fLaC", 4)) return kAudioFileFLACType;
    if (!memcmp(h + 4, "ftyp", 4)) return kAudioFileMPEG4Type;
    if (!memcmp(h, "ID3", 3)) {   /* the tag may stand before MP3, AAC or FLAC */
        uint8_t t[10] = {0}, n[4] = {0};
        pread(fd, t, 10, 0);
        pread(fd, n, 4, 10 + ((int64_t)(t[6] & 127) << 21 | (t[7] & 127) << 14 | (t[8] & 127) << 7 | (t[9] & 127)));
        return !memcmp(n, "fLaC", 4) ? kAudioFileFLACType : n[0] == 0xff && (n[1] & 0xf6) == 0xf0 ? kAudioFileAAC_ADTSType : kAudioFileMP3Type;
    }
    if (h[0] == 0xff && (h[1] & 0xf6) == 0xf0) return kAudioFileAAC_ADTSType;
    if (h[0] == 0xff && (h[1] & 0xe0) == 0xe0) return kAudioFileMP3Type;
    return 0;
}

/* A QuickTime movie. */
static bool is_movie(int fd) {
    uint8_t h[12];
    if (pread(fd, h, 12, 0) != 12) return false;
    if (!memcmp(h + 4, "ftyp", 4)) return !memcmp(h + 8, "qt  ", 4);
    static const char atoms[][5] = {"moov", "mdat", "wide", "free", "skip", "pnot"};
    for (size_t i = 0; i < sizeof atoms / sizeof *atoms; i++)
        if (!memcmp(h + 4, atoms[i], 4)) return true;
    return false;
}

/* AudioToolbox opens movies only by a name that ends in .mov, so one with another name gets a link that does. */
static OSStatus open_movie(const char *path, AudioFileID *file) {
    char dir[PATH_MAX] = "", real[PATH_MAX], link[PATH_MAX + 8];
    size_t n = strlen(path);
    if (n < 4 || strcasecmp(path + n - 4, ".mov")) {
        if (!realpath(path, real) || !confstr(_CS_DARWIN_USER_TEMP_DIR, dir, sizeof dir) || strlcat(dir, "ultravox-XXXXXX", sizeof dir) >= sizeof dir || !mkdtemp(dir)) return kAudioFileUnspecifiedError;
        snprintf(link, sizeof link, "%s/a.mov", dir);
        path = symlink(real, link) ? NULL : link;
    }
    OSStatus status = kAudioFileUnspecifiedError;
    CFURLRef url = path ? CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false) : NULL;
    if (url) {
        status = AudioFileOpenURL(url, kAudioFileReadPermission, 0, file);
        CFRelease(url);
    }
    if (*dir) unlink(link), rmdir(dir);
    return status;
}

bool uv_file_decode(const char *path, int fd, uv_out *out, uv_error *err) {
    struct stat st;
    if (fstat(fd, &st)) return uv_fail_errno(err, errno);
    Input input = {fd, st.st_size, 0};
    AudioFileID file = NULL;
    ExtAudioFileRef reader = NULL;
    AudioFileTypeID type = sniff(fd);
    OSStatus status = is_movie(fd) ? open_movie(path, &file) : AudioFileOpenWithCallbacks(&input, input_read, NULL, input_size, NULL, type, &file);
    if (status != noErr && type) status = AudioFileOpenWithCallbacks(&input, input_read, NULL, input_size, NULL, 0, &file);
    if (status == noErr) status = ExtAudioFileWrapAudioFileID(file, false, &reader);
    if (status != noErr) {
        if (file) AudioFileClose(file);
        return uv_fail(err, UV_ERR_FORMAT, "unsupported or unreadable media file, or it has no audio track (system error %d)", (int)status);
    }
    AudioStreamBasicDescription in = {0};
    UInt32 size = sizeof in;
    status = ExtAudioFileGetProperty(reader, kExtAudioFileProperty_FileDataFormat, &size, &in);
    uint32_t channels = in.mChannelsPerFrame;
    bool ok = status == noErr ? uv_out_format(out, (uint32_t)in.mSampleRate, channels, err) : uv_fail(err, UV_ERR_FORMAT, "audio track is missing codec parameters");
    if (ok) {
        AudioStreamBasicDescription pcm = {.mSampleRate = in.mSampleRate, .mFormatID = kAudioFormatLinearPCM, .mFormatFlags = kAudioFormatFlagsNativeFloatPacked, .mBytesPerPacket = 4 * channels, .mFramesPerPacket = 1, .mBytesPerFrame = 4 * channels, .mChannelsPerFrame = channels, .mBitsPerChannel = 32};
        status = ExtAudioFileSetProperty(reader, kExtAudioFileProperty_ClientDataFormat, sizeof pcm, &pcm);
        if (status != noErr) ok = uv_fail(err, UV_ERR_FORMAT, "no decoder for this audio codec: system error %d", (int)status);
    }
    int64_t skip = 0, left = INT64_MAX;
    int64_t priming, valid;
    AudioFilePacketTableInfo known = {0};
    size = sizeof known;
    if (in.mFormatID == kAudioFormatMPEGLayer3 && uv_mp3_trim(fd, &priming, &valid) && (AudioFileGetProperty(file, kAudioFilePropertyPacketTableInfo, &size, &known) != noErr || !known.mPrimingFrames))
        skip = priming, left = valid;
    float *samples = ok ? uv_alloc((size_t)UV_ROOM * channels * sizeof(float)) : NULL;
    while (ok && left > 0) {
        UInt32 frames = UV_ROOM;
        AudioBufferList list = {1, {{channels, UV_ROOM * 4 * channels, samples}}};
        status = ExtAudioFileRead(reader, &frames, &list);
        if (status != noErr || input.error) ok = uv_fail(err, UV_ERR_FORMAT, "could not read media: system error %d", (int)status);
        else if (!frames) break;
        else {
            int64_t from = skip < frames ? skip : frames, count = frames - from < left ? frames - from : left;
            skip -= from, left -= count;
            ok = !count || uv_out_push(out, samples + from * channels, (size_t)count, err);
        }
    }
    free(samples);
    ExtAudioFileDispose(reader);
    AudioFileClose(file);
    return ok;
}
