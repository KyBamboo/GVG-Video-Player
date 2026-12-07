// SPDX-License-Identifier: BSD-3-Clause
// Ported from libvpx's VP9 decoder, under libvpx's licence: see NOTICE.
// vp9_recon.c - VP9 reconstruction: inverse transforms, intra prediction
// and motion compensated (inter) prediction, ported from libvpx
// (vpx_dsp/inv_txfm.c, intrapred.c, vpx_convolve.c, vp9/common/
// vp9_reconintra.c, vp9_reconinter.c and the inter prediction of
// vp9_decodeframe.c), for each bit depth (vp9_recon_tmpl.h).
//
// libvpx's quirks are kept as they shape the output: intra edges extend from
// the last pixel of the whole 8x8 blocks (not the picture), a block's left
// edge counts as unavailable at a tile's left edge, above-right pixels are
// used only by 4x4 transforms inside their block, and motion compensation
// extends a reference past its edges only when the block reaches them.
#include "vp9_int.h"
#ifdef __SSE2__
#include <emmintrin.h>
#include <tmmintrin.h>
#endif

#define BD 8
#include "vp9_recon_tmpl.h"
#undef BD
#define BD 10
#include "vp9_recon_tmpl.h"
#undef BD
#define BD 12
#include "vp9_recon_tmpl.h"
#undef BD

void vp9_predict_intra(Vp9Tile *t, int plane, int tx_size, int mode, int col, int row, uint8_t *dst, int stride)
{
    switch (t->d->bit_depth) {
    case 8:
        predict_intra_8(t, plane, tx_size, mode, col, row, dst, stride);
        break;
    case 10:
        predict_intra_10(t, plane, tx_size, mode, col, row, dst, stride);
        break;
    default:
        predict_intra_12(t, plane, tx_size, mode, col, row, dst, stride);
    }
}

// libvpx's vp9_idct*_add / vp9_iht*_add: the coefficients in t->dqcoeff,
// added to the prediction at dst (stride in bytes).
void vp9_inverse_transform(Vp9Tile *t, int plane, int tx_type, int tx_size, uint8_t *dst, int stride, int eob)
{
    (void)plane;
    switch (t->d->bit_depth) {
    case 8:
        inverse_transform_8(t, tx_type, tx_size, dst, stride, eob);
        break;
    case 10:
        inverse_transform_10(t, tx_type, tx_size, dst, stride, eob);
        break;
    default:
        inverse_transform_12(t, tx_type, tx_size, dst, stride, eob);
    }
}

void vp9_predict_inter(Vp9Tile *t, int mi_row, int mi_col)
{
    switch (t->d->bit_depth) {
    case 8:
        predict_inter_8(t, mi_row, mi_col);
        break;
    case 10:
        predict_inter_10(t, mi_row, mi_col);
        break;
    default:
        predict_inter_12(t, mi_row, mi_col);
    }
}
