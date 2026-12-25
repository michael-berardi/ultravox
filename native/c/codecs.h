/* The decoders of Linux and Windows, one packet at a time; codecs.c puts them behind uv_codec. Each writes interleaved floats and
 * returns their frames, or -1 for a damaged packet. */
#ifndef UV_CODECS_H
#define UV_CODECS_H
#include "bits.h"
#include "uv_internal.h"

typedef struct Aac Aac;
/* `config` is an AudioSpecificConfig. NULL: not AAC-LC, and `why` says what. */
UV_HIDDEN Aac *aac_open(const uint8_t *config, size_t size, const char **why);
UV_HIDDEN void aac_format(const Aac *a, uint32_t *rate, uint32_t *channels);     /* channels: 0 until the first packet where the file does not say */
enum { AAC_FRAME = 1024, AAC_CHANNELS = 8 };
UV_HIDDEN int aac_decode(Aac *a, const uint8_t *data, size_t size, float *out, const char **why);
UV_HIDDEN void aac_close(Aac *a);

typedef struct Alac Alac;
UV_HIDDEN Alac *alac_open(const uint8_t *config, size_t size);
UV_HIDDEN void alac_format(const Alac *a, uint32_t *rate, uint32_t *channels, uint32_t *longest);
UV_HIDDEN int alac_decode(Alac *a, const uint8_t *data, size_t size, float *out);
UV_HIDDEN void alac_close(Alac *a);

typedef struct Flac Flac;
UV_HIDDEN Flac *flac_open(const uint8_t info[34]);
UV_HIDDEN void flac_format(const Flac *f, uint32_t *rate, uint32_t *channels, uint32_t *longest);
/* One frame; *used is its size, which a FLAC file does not say anywhere else. */
UV_HIDDEN int flac_decode(Flac *f, const uint8_t *data, size_t size, float *out, size_t *used);
UV_HIDDEN void flac_close(Flac *f);

typedef struct Mp3 Mp3;
UV_HIDDEN Mp3 *mp3_open(void);
/* The first frame in `data`; *used is where it ends. 0 frames: there was none, or it needs one that is not there. */
enum { MP3_FRAME = 1152 };
UV_HIDDEN int mp3_decode(Mp3 *m, const uint8_t *data, size_t size, float *out, size_t *used, uint32_t *rate, uint32_t *channels);
UV_HIDDEN void mp3_close(Mp3 *m);

typedef struct Opus Opus;
UV_HIDDEN Opus *opus_open(uint32_t rate, uint32_t channels);
UV_HIDDEN int opus_packet(Opus *o, const uint8_t *data, size_t size, float *out, int room);
UV_HIDDEN void opus_close(Opus *o);
#endif
