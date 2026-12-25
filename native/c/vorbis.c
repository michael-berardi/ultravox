/* Vorbis decoding with the unchanged decoder of libvorbis 1.3.7 (see vendor/UPSTREAM.txt). Only the files a decoder needs are
 * here; the encoder functions they mention are the stubs below. A decoder calls only the empty ones, to clear encoder state
 * it never had. */
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wcomment"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#include "vendor.h"
#pragma GCC visibility push(hidden)
#include "../vendor/libogg/src/bitwise.c"
#undef BUFFER_INCREMENT
#define bitreverse bitreverse_shared   /* codebook.c has its own */
#include "../vendor/libvorbis/lib/sharedbook.c"
#undef bitreverse
#include "../vendor/libvorbis/lib/codebook.c"
#include "../vendor/libvorbis/lib/window.c"
#include "../vendor/libvorbis/lib/lookup.c"
#include "../vendor/libvorbis/lib/lsp.c"
#include "../vendor/libvorbis/lib/mdct.c"
#include "../vendor/libvorbis/lib/floor0.c"
#include "../vendor/libvorbis/lib/floor1.c"
#include "../vendor/libvorbis/lib/res0.c"
#include "../vendor/libvorbis/lib/mapping0.c"
#include "../vendor/libvorbis/lib/registry.c"
#include "../vendor/libvorbis/lib/info.c"
#include "../vendor/libvorbis/lib/block.c"
#include "../vendor/libvorbis/lib/synthesis.c"
#pragma GCC visibility pop

#include "uv_internal.h"

#pragma GCC diagnostic ignored "-Wunused-parameter"
#define UNUSED(result, name, args) result name args { abort(); }
void vorbis_bitrate_clear(bitrate_manager_state *bs) {}
void drft_clear(drft_lookup *l) {}
UNUSED(void, _ve_envelope_init, (envelope_lookup *e, vorbis_info *vi))
UNUSED(void, _ve_envelope_clear, (envelope_lookup *e))
UNUSED(long, _ve_envelope_search, (vorbis_dsp_state *v))
UNUSED(void, _ve_envelope_shift, (envelope_lookup *e, long shift))
UNUSED(int, _ve_envelope_mark, (vorbis_dsp_state *v))
UNUSED(void, _vi_psy_free, (vorbis_info_psy *i))
UNUSED(float, _vp_ampmax_decay, (float amp, vorbis_dsp_state *vd))
UNUSED(void, _vp_couple_quantize_normalize, (int blobno, vorbis_info_psy_global *g, vorbis_look_psy *p, vorbis_info_mapping0 *vi, float **mdct, int **iwork, int *nonzero, int sliding_lowpass, int ch))
UNUSED(void, _vp_global_free, (vorbis_look_psy_global *look))
UNUSED(vorbis_look_psy_global *, _vp_global_look, (vorbis_info *vi))
UNUSED(void, _vp_noisemask, (vorbis_look_psy *p, float *logmdct, float *logmask))
UNUSED(void, _vp_offset_and_mix, (vorbis_look_psy *p, float *noise, float *tone, int offset_select, float *logmask, float *mdct, float *logmdct))
UNUSED(void, _vp_psy_clear, (vorbis_look_psy *p))
UNUSED(void, _vp_psy_init, (vorbis_look_psy *p, vorbis_info_psy *vi, vorbis_info_psy_global *gi, int n, long rate))
UNUSED(void, _vp_tonemask, (vorbis_look_psy *p, float *logfft, float *logmask, float global_specmax, float local_specmax))
UNUSED(void, drft_init, (drft_lookup *l, int n))
UNUSED(void, drft_forward, (drft_lookup *l, float *data))
UNUSED(void, vorbis_bitrate_init, (vorbis_info *vi, bitrate_manager_state *bs))
UNUSED(int, vorbis_bitrate_managed, (vorbis_block *vb))
UNUSED(float, vorbis_lpc_from_data, (float *data, float *lpc, int n, int m))
UNUSED(void, vorbis_lpc_predict, (float *coeff, float *prime, int m, float *data, long n))

struct uv_vorbis {
    vorbis_info info;
    vorbis_comment comment;
    vorbis_dsp_state dsp;
    vorbis_block block;
    int headers;
    int64_t packets;
    float *samples;
    size_t cap;
};

uv_vorbis *uv_vorbis_open(void) {
    uv_vorbis *v = uv_alloc(sizeof *v);
    vorbis_info_init(&v->info);
    vorbis_comment_init(&v->comment);
    return v;
}

void uv_vorbis_close(uv_vorbis *v) {
    if (!v) return;
    if (v->headers == 3) {
        vorbis_block_clear(&v->block);
        vorbis_dsp_clear(&v->dsp);
    }
    vorbis_comment_clear(&v->comment);
    vorbis_info_clear(&v->info);
    free(v->samples);
    free(v);
}

bool uv_vorbis_header(uv_vorbis *v, const void *packet, size_t size, uv_error *err) {
    ogg_packet p = {(unsigned char *)packet, (long)size, v->packets == 0, 0, 0, v->packets};
    if (v->headers == 3 || vorbis_synthesis_headerin(&v->info, &v->comment, &p)) return uv_fail(err, UV_ERR_FORMAT, "damaged Vorbis header");
    v->packets++;
    if (++v->headers < 3) return true;
    if (vorbis_synthesis_init(&v->dsp, &v->info)) {
        v->headers = 0;
        return uv_fail(err, UV_ERR_FORMAT, "damaged Vorbis header");
    }
    vorbis_block_init(&v->dsp, &v->block);
    return true;
}

void uv_vorbis_format(uv_vorbis *v, uint32_t *rate, uint32_t *channels) {
    *rate = v->info.rate > 0 ? (uint32_t)v->info.rate : 0;
    *channels = (uint32_t)v->info.channels;
}

const float *uv_vorbis_decode(uv_vorbis *v, const void *packet, size_t size, int64_t granule, bool last, size_t *frames, uv_error *err) {
    ogg_packet p = {(unsigned char *)packet, (long)size, 0, last, granule, v->packets++};
    int channels = v->info.channels;
    *frames = 0;
    if (vorbis_synthesis(&v->block, &p) || vorbis_synthesis_blockin(&v->dsp, &v->block)) {
        uv_fail(err, UV_ERR_FORMAT, "audio decode failed: damaged Vorbis packet");
        return NULL;
    }
    float **pcm;
    size_t n = (size_t)vorbis_synthesis_pcmout(&v->dsp, &pcm);
    if ((n + 1) * (size_t)channels > v->cap) v->samples = uv_grow(v->samples, (v->cap = (n + 1) * (size_t)channels) * sizeof(float));
    for (int c = 0; c < channels && n; c++)
        for (size_t i = 0; i < n; i++) v->samples[i * (size_t)channels + (size_t)c] = pcm[c][i];
    vorbis_synthesis_read(&v->dsp, (int)n);
    *frames = n;
    return v->samples;
}
