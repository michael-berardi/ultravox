/* Opus decoding with the unchanged decoder of libopus 1.6.1 (see vendor/UPSTREAM.txt). Only the files a decoder needs are here. */
#if defined __clang__
#pragma clang diagnostic ignored "-Weverything"
#else
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wattributes"
#endif
#define OPUS_BUILD
#define OPUS_EXPORT
#define VAR_ARRAYS
#define HAVE_LRINT 1
#define HAVE_LRINTF 1
#define DISABLE_DEBUG_FLOAT
#include "vendor.h"
#pragma GCC visibility push(hidden)
#include "../vendor/opus/celt/celt_decoder.c"   /* first: it declares its functions static */
#include "../vendor/opus/celt/bands.c"
#include "../vendor/opus/celt/celt.c"
#include "../vendor/opus/celt/cwrs.c"
#include "../vendor/opus/celt/entcode.c"
#include "../vendor/opus/celt/entdec.c"
#include "../vendor/opus/celt/entenc.c"
#include "../vendor/opus/celt/kiss_fft.c"
#include "../vendor/opus/celt/laplace.c"
#include "../vendor/opus/celt/mathops.c"
#include "../vendor/opus/celt/mdct.c"
#include "../vendor/opus/celt/modes.c"
#include "../vendor/opus/celt/pitch.c"
#include "../vendor/opus/celt/celt_lpc.c"
#include "../vendor/opus/celt/quant_bands.c"
#include "../vendor/opus/celt/rate.c"
#include "../vendor/opus/celt/vq.c"
#include "../vendor/opus/silk/CNG.c"
#include "../vendor/opus/silk/code_signs.c"
#include "../vendor/opus/silk/init_decoder.c"
#include "../vendor/opus/silk/decode_core.c"
#include "../vendor/opus/silk/decode_frame.c"
#include "../vendor/opus/silk/decode_parameters.c"
#include "../vendor/opus/silk/decode_indices.c"
#include "../vendor/opus/silk/decode_pulses.c"
#include "../vendor/opus/silk/decoder_set_fs.c"
#include "../vendor/opus/silk/dec_API.c"
#include "../vendor/opus/silk/gain_quant.c"
#include "../vendor/opus/silk/NLSF_decode.c"
#include "../vendor/opus/silk/PLC.c"
#include "../vendor/opus/silk/shell_coder.c"
#include "../vendor/opus/silk/tables_gain.c"
#include "../vendor/opus/silk/tables_LTP.c"
#include "../vendor/opus/silk/tables_NLSF_CB_NB_MB.c"
#include "../vendor/opus/silk/tables_NLSF_CB_WB.c"
#include "../vendor/opus/silk/tables_other.c"
#include "../vendor/opus/silk/tables_pitch_lag.c"
#include "../vendor/opus/silk/tables_pulses_per_block.c"
#include "../vendor/opus/silk/NLSF_unpack.c"
#include "../vendor/opus/silk/stereo_MS_to_LR.c"
#include "../vendor/opus/silk/bwexpander_32.c"
#include "../vendor/opus/silk/bwexpander.c"
#include "../vendor/opus/silk/decode_pitch.c"
#include "../vendor/opus/silk/lin2log.c"
#include "../vendor/opus/silk/log2lin.c"
#include "../vendor/opus/silk/LPC_analysis_filter.c"
#include "../vendor/opus/silk/LPC_inv_pred_gain.c"
#include "../vendor/opus/silk/table_LSF_cos.c"
#undef QA
#include "../vendor/opus/silk/NLSF2A.c"
#include "../vendor/opus/silk/NLSF_stabilize.c"
#include "../vendor/opus/silk/NLSF_VQ_weights_laroia.c"
#include "../vendor/opus/silk/pitch_est_tables.c"
#include "../vendor/opus/silk/resampler.c"
#include "../vendor/opus/silk/resampler_down2_3.c"
#include "../vendor/opus/silk/resampler_down2.c"
#include "../vendor/opus/silk/resampler_private_AR2.c"
#include "../vendor/opus/silk/resampler_private_down_FIR.c"
#include "../vendor/opus/silk/resampler_private_IIR_FIR.c"
#include "../vendor/opus/silk/resampler_private_up2_HQ.c"
#include "../vendor/opus/silk/resampler_rom.c"
#include "../vendor/opus/silk/sort.c"
#include "../vendor/opus/silk/sum_sqr_shift.c"
#include "../vendor/opus/silk/stereo_decode_pred.c"
#include "../vendor/opus/silk/LPC_fit.c"
#include "../vendor/opus/src/opus.c"
#include "../vendor/opus/src/opus_decoder.c"
#include "../vendor/opus/src/extensions.c"
#pragma GCC visibility pop

#include "codecs.h"

struct Opus { OpusDecoder *decoder; };
Opus *opus_open(uint32_t rate, uint32_t channels) {
    int why;
    OpusDecoder *d = opus_decoder_create((opus_int32)rate, (int)channels, &why);
    if (!d) return NULL;
    Opus *o = uv_alloc(sizeof *o);
    o->decoder = d;
    return o;
}
int opus_packet(Opus *o, const uint8_t *data, size_t size, float *out, int room) { return size > INT32_MAX ? -1 : opus_decode_float(o->decoder, data, (opus_int32)size, out, room, 0); }
void opus_close(Opus *o) {
    if (o) opus_decoder_destroy(o->decoder);
    free(o);
}
