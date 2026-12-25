/* MP3 with the unchanged frame decoder of dr_mp3 (see vendor/UPSTREAM.txt), which is minimp3's. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wextra"
#ifdef __clang__
#pragma clang diagnostic ignored "-Weverything"
#endif
#define DR_MP3_IMPLEMENTATION
#define DR_MP3_FLOAT_OUTPUT
#define DR_MP3_NO_STDIO
#define DRMP3_API static __attribute__((unused))
#include "../vendor/dr_mp3/dr_mp3.h"
#pragma GCC diagnostic pop
#include "codecs.h"

struct Mp3 { drmp3dec decoder; };
Mp3 *mp3_open(void) {
    Mp3 *m = uv_alloc(sizeof *m);
    drmp3dec_init(&m->decoder);
    return m;
}
int mp3_decode(Mp3 *m, const uint8_t *data, size_t size, float *out, size_t *used, uint32_t *rate, uint32_t *channels) {
    drmp3dec_frame_info info = {0};
    int n = drmp3dec_decode_frame(&m->decoder, data, size < INT32_MAX ? (int)size : INT32_MAX, out, &info);
    *used = info.frame_bytes > 0 ? (size_t)info.frame_bytes : 0;
    if (!n && info.layer) {         /* a frame that needs data from one before the start of the file: its time still passes */
        n = info.sample_rate >= 32000 ? MP3_FRAME : MP3_FRAME / 2;
        memset(out, 0, (size_t)n * (size_t)info.channels * sizeof *out);
    }
    if (n > 0) *rate = (uint32_t)info.sample_rate, *channels = (uint32_t)info.channels;
    return n;
}
void mp3_close(Mp3 *m) { free(m); }
