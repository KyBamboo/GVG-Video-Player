// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// dv.c - DV video at 25, 50 and 100 Mb/s (see dv.h): DV, DVCPRO, DVCPRO50 from SMPTE 314M-2005 and DVCPRO HD from
// SMPTE 370M-2006 (both free from SMPTE since 2026), with what they leave to IEC 61834 found against Windows' DV
// decoder (tools/dvprobe, whose README has the evidence; Windows has no 50 or 100 Mb/s decoder):
//
// - A frame: DIF sequences of 150 blocks (a header, 2 subcode, 3 VAUX, then 9 times an audio block and 15 video
//   blocks). Video block n of sequence s is compressed macroblock CM i,j,k: k = n / 5, and by n % 5 superblock
//   column j = 2, 1, 3, 0, 4 and row i = s + 2, 6, 8, 0, 4 (mod the rows). The five blocks 5k..5k+4 are a video
//   segment, in that order.
// - 4:1:1 (525/60, and 625/50 when the header's application ID is 001, DVCPRO): superblocks of 4.5 columns of
//   32x8 macroblocks by 6 rows, the macroblocks in serpentine order (SMPTE 314M figure 26), the right edge three
//   16x16 macroblocks whose chroma blocks are 4 wide and 16 tall, folded into 8x8. 4:2:0 (625/50 DV, IEC 61834):
//   superblocks of 9 columns of 16x16 macroblocks by 3 rows, serpentine; its chroma interlaced (row r field r % 2's).
// - DVCPRO50 (the VS pack's signal type 00100): two DIF channels a frame, channel f's sequence s superblock rows
//   2i + f (314M table 18); 4:2:2, 16x8 macroblocks (Y0 Y1 Cr Cb, two areas E0 and E1 for overflow).
// - DVCPRO HD (370M; signal type 10100/10101 1080i, 11000 720p): four DIF channels (the header's FSC and FSP say
//   which), 10 or 12 sequences each; 1080/60i coded 1280x1080, 1080/50i 1440x1080, 720p 960x720, two 720p
//   pictures a frame (channels 0-1, 2-3). 4:2:2 macroblocks of 16x16 (Y0-Y3, Cr0 Cr1, Cb0 Cb1; 10-byte areas but
//   the Cb ones' 8), placed as 370M 4.1.3-4.1.5 has them (hd_place), 1080 lines' edges in units of their own;
//   370M's own quantiser steps and weights (figures 33-35). The weighting's scale isn't in 370M's text: C = coef *
//   W / 32 (DC twice the mean, as at 25 Mb/s), found from colour bars and the least blockiness on real pictures.
//   The macroblock's field flag (block 0's mode bit: the upper block of each pair the even lines, the lower the
//   odd) is as 370M says it but no real file here uses it.
// - A compressed macroblock: STA, QNO, then six areas (14, 14, 14, 14, 10, 10 bytes: Y0-Y3, Cr, Cb), each
//   starting with its block's DC (9 bits), DCT mode, class (2), then (run, amplitude) codes to EOB; what doesn't
//   fit goes on in the free space after the macroblock's finished blocks, then the segment's (5.6's passes 2 and
//   3). STA as Windows reads it (read_segment): any status but 0000 drops the segment's pass 3, x111 the
//   macroblock's pass 2; nothing is concealed.
// - Dequantisation by area, class and QNO (table 23), class 3 doubled; the weighted coefficient kept to 10 bits
//   two's complement as Windows does; the weighting undone and the inverse 8-8 or 2-4-8 transform done in doubles
//   (Windows' fixed-point one is within 2 of it), rounded, + 128, clipped.
#include "dv.h"

// ---------------------------------------------------------------------------
// Tables

// SMPTE 314M table 25: run, amplitude, code (as a string). Four codes are a digit short in the printed table,
// (7,1), (8,1), (1,16), (1,17): completed by its length column and table 24, as Windows reads them.
static const struct { uint8_t run, amp; const char *code; } vlc_codes[] = {
    { 0, 1, "00" }, { 0, 2, "010" }, { 1, 1, "0111" }, { 0, 3, "1000" }, { 0, 4, "1001" }, { 2, 1, "10100" },
    { 1, 2, "10101" }, { 0, 5, "10110" }, { 0, 6, "10111" }, { 3, 1, "110000" }, { 4, 1, "110001" },
    { 0, 7, "110010" }, { 0, 8, "110011" }, { 5, 1, "1101000" }, { 6, 1, "1101001" }, { 2, 2, "1101010" },
    { 1, 3, "1101011" }, { 1, 4, "1101100" }, { 0, 9, "1101101" }, { 0, 10, "1101110" }, { 0, 11, "1101111" },
    { 7, 1, "11100000" }, { 8, 1, "11100001" }, { 9, 1, "11100010" }, { 10, 1, "11100011" }, { 3, 2, "11100100" },
    { 4, 2, "11100101" }, { 2, 3, "11100110" }, { 1, 5, "11100111" }, { 1, 6, "11101000" }, { 1, 7, "11101001" },
    { 0, 12, "11101010" }, { 0, 13, "11101011" }, { 0, 14, "11101100" }, { 0, 15, "11101101" },
    { 0, 16, "11101110" }, { 0, 17, "11101111" }, { 11, 1, "111100000" }, { 12, 1, "111100001" },
    { 13, 1, "111100010" }, { 14, 1, "111100011" }, { 5, 2, "111100100" }, { 6, 2, "111100101" },
    { 3, 3, "111100110" }, { 4, 3, "111100111" }, { 2, 4, "111101000" }, { 2, 5, "111101001" },
    { 1, 8, "111101010" }, { 0, 18, "111101011" }, { 0, 19, "111101100" }, { 0, 20, "111101101" },
    { 0, 21, "111101110" }, { 0, 22, "111101111" }, { 5, 3, "1111100000" }, { 3, 4, "1111100001" },
    { 3, 5, "1111100010" }, { 2, 6, "1111100011" }, { 1, 9, "1111100100" }, { 1, 10, "1111100101" },
    { 1, 11, "1111100110" }, { 0, 0, "11111001110" }, { 1, 0, "11111001111" }, { 6, 3, "11111010000" },
    { 4, 4, "11111010001" }, { 3, 6, "11111010010" }, { 1, 12, "11111010011" }, { 1, 13, "11111010100" },
    { 1, 14, "11111010101" }, { 2, 0, "111110101100" }, { 3, 0, "111110101101" }, { 4, 0, "111110101110" },
    { 5, 0, "111110101111" }, { 7, 2, "111110110000" }, { 8, 2, "111110110001" }, { 9, 2, "111110110010" },
    { 10, 2, "111110110011" }, { 7, 3, "111110110100" }, { 8, 3, "111110110101" }, { 4, 5, "111110110110" },
    { 3, 7, "111110110111" }, { 2, 7, "111110111000" }, { 2, 8, "111110111001" }, { 2, 9, "111110111010" },
    { 2, 10, "111110111011" }, { 2, 11, "111110111100" }, { 1, 15, "111110111101" }, { 1, 16, "111110111110" },
    { 1, 17, "111110111111" },
};

#define EOB_RUN 255

// By the next 16 bits: the code's length (with its sign), run (EOB_RUN for EOB) and signed amplitude; length 0 for
// no code (it can't happen: the codes are complete but for 16 bits of 1s... which is (0, 255) with its sign).
typedef struct Vlc {
    uint8_t len, run;
    int16_t level;
} Vlc;

static Vlc vlc[1 << 16];

// SMPTE 314M figure 27: scan place -> raster (8 v + h), 8-8 and 2-4-8; figure 28's area of each raster place
static uint8_t scan_raster[2][64], area[2][64];
static const uint8_t scan88[8][8] = {
    { 1, 2, 6, 7, 15, 16, 28, 29 }, { 3, 5, 8, 14, 17, 27, 30, 43 }, { 4, 9, 13, 18, 26, 31, 42, 44 },
    { 10, 12, 19, 25, 32, 41, 45, 54 }, { 11, 20, 24, 33, 40, 46, 53, 55 }, { 21, 23, 34, 39, 47, 52, 56, 61 },
    { 22, 35, 38, 48, 51, 57, 60, 62 }, { 36, 37, 49, 50, 58, 59, 63, 64 } };
static const uint8_t scan248[8][8] = {
    { 1, 3, 7, 19, 21, 35, 37, 51 }, { 5, 9, 17, 23, 33, 39, 49, 53 }, { 11, 15, 25, 31, 41, 47, 55, 61 },
    { 13, 27, 29, 43, 45, 57, 59, 63 }, { 2, 4, 8, 20, 22, 36, 38, 52 }, { 6, 10, 18, 24, 34, 40, 50, 54 },
    { 12, 16, 26, 32, 42, 48, 56, 62 }, { 14, 28, 30, 44, 46, 58, 60, 64 } };
static const uint8_t area88[8][8] = {
    { 0, 0, 0, 1, 1, 1, 2, 2 }, { 0, 0, 1, 1, 1, 2, 2, 2 }, { 0, 1, 1, 1, 2, 2, 2, 3 }, { 1, 1, 1, 2, 2, 2, 3, 3 },
    { 1, 1, 2, 2, 2, 3, 3, 3 }, { 1, 2, 2, 2, 3, 3, 3, 3 }, { 2, 2, 2, 3, 3, 3, 3, 3 }, { 2, 2, 3, 3, 3, 3, 3, 3 } };
static const uint8_t area248[8][8] = {
    { 0, 0, 1, 1, 1, 2, 2, 3 }, { 0, 1, 1, 2, 2, 2, 3, 3 }, { 1, 1, 2, 2, 2, 3, 3, 3 }, { 1, 2, 2, 2, 3, 3, 3, 3 },
    { 0, 0, 1, 1, 2, 2, 2, 3 }, { 0, 1, 1, 2, 2, 2, 3, 3 }, { 1, 1, 2, 2, 2, 3, 3, 3 }, { 1, 2, 2, 3, 3, 3, 3, 3 } };

// table 23: the step (as a shift) of each row by area; a class c's QNO q is on row row0[c] - q
static const uint8_t step_rows[22][4] = {
    { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 0, 0, 0, 0 },
    { 0, 0, 0, 1 }, { 0, 0, 1, 1 }, { 0, 0, 1, 1 }, { 0, 1, 1, 2 }, { 0, 1, 1, 2 }, { 1, 1, 2, 2 }, { 1, 1, 2, 2 },
    { 1, 2, 2, 3 }, { 1, 2, 2, 3 }, { 2, 2, 3, 3 }, { 2, 2, 3, 3 }, { 2, 3, 3, 4 }, { 2, 3, 3, 4 }, { 3, 3, 4, 4 },
    { 3, 3, 4, 4 } };
static const uint8_t row0[4] = { 15, 18, 21, 20 };
// [qno][class][raster place]: the step (with class 3 doubled) as a shift, 8-8 and 2-4-8
static uint8_t shift[16][4][64];
static uint8_t shift248[16][4][64];

// The inverse transform with the weighting undone, per dimension (idct_fit.py): horizontal A[x][h]; vertical, 8-8
// the same, 2-4-8 B[y][v] over field sums (v < 4) and differences (v >= 4). The DC is doubled first.
static double mat_h[8][8], mat_v[2][8][8];

// DVCPRO HD (SMPTE 370M). Figures 33-35: the weights (raster, 8 v + h), [1080 lines, 720][luma, chroma] (1080/60i's
// and 1080/50i's are the same)
static const uint16_t weight_hd[2][2][64] = {
    { { 128, 16, 17, 18, 18, 19, 42, 44, 16, 17, 18, 18, 19, 38, 43, 45, 17, 18, 19, 19, 40, 41, 45, 48,
        18, 18, 19, 40, 41, 42, 46, 49, 18, 19, 40, 41, 42, 43, 48, 101, 19, 38, 41, 42, 43, 44, 98, 104,
        42, 43, 45, 46, 48, 98, 109, 116, 44, 45, 48, 49, 101, 104, 116, 123 },
      { 128, 16, 17, 25, 26, 26, 42, 44, 16, 17, 25, 25, 26, 38, 43, 91, 17, 25, 26, 27, 40, 41, 91, 96,
        25, 25, 27, 40, 41, 84, 93, 197, 26, 26, 40, 41, 84, 86, 191, 203, 26, 38, 41, 84, 86, 177, 197, 209,
        42, 43, 91, 93, 191, 197, 219, 232, 44, 91, 96, 197, 203, 209, 232, 246 } },
    { { 128, 16, 17, 18, 18, 19, 42, 44, 16, 17, 18, 18, 19, 38, 43, 68, 17, 18, 19, 19, 40, 41, 68, 96,
        18, 18, 19, 40, 41, 63, 92, 98, 18, 19, 40, 41, 63, 86, 96, 202, 19, 38, 41, 63, 86, 88, 196, 208,
        42, 43, 68, 92, 96, 196, 218, 232, 44, 68, 96, 98, 202, 208, 232, 246 },
      { 128, 24, 26, 36, 36, 38, 84, 88, 24, 26, 36, 36, 38, 76, 86, 182, 26, 36, 38, 38, 80, 82, 182, 192,
        36, 36, 38, 80, 82, 168, 186, 394, 36, 38, 80, 82, 168, 192, 382, 406, 38, 76, 82, 168, 172, 354, 394, 418,
        84, 86, 182, 186, 382, 394, 438, 464, 88, 182, 192, 394, 406, 418, 464, 492 } } };
// Table 26: the quantisation step of each QNO at class 0, each class doubling it (QNO 0, not in the table, as 1)
static const uint8_t step_hd[16] = { 1, 1, 2, 3, 4, 5, 6, 7, 8, 16, 18, 20, 22, 24, 28, 52 };
// 4.2's inverse transform, [x][u]: C(u) cos((2x + 1) u pi / 16), C(0) = 0.5 / sqrt 2, else 0.5
static double basis_hd[8][8];

static BOOL CALLBACK init_tables(PINIT_ONCE once, void *param, void **ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    for (size_t i = 0; i < RT_COUNTOF(vlc_codes); i++) {
        const char *c = vlc_codes[i].code;
        int n = 0;
        uint32_t bits = 0;
        for (; c[n]; n++)
            bits = bits << 1 | (uint32_t)(c[n] - '0');
        for (int s = 0; s < (vlc_codes[i].amp ? 2 : 1); s++) {
            uint32_t b = vlc_codes[i].amp ? bits << 1 | (uint32_t)s : bits;
            int len = n + (vlc_codes[i].amp ? 1 : 0);
            for (uint32_t k = 0; k < (1u << (16 - len)); k++) {
                Vlc *v = &vlc[b << (16 - len) | k];
                v->len = (uint8_t)len;
                v->run = vlc_codes[i].run;
                v->level = (int16_t)(s ? -vlc_codes[i].amp : vlc_codes[i].amp);
            }
        }
    }
    for (uint32_t r = 6; r < 62; r++) // (R, 0): 1111110 and R in 6 bits
        for (uint32_t k = 0; k < 8; k++)
            vlc[(0x7Eu << 6 | r) << 3 | k] = (Vlc){ 13, (uint8_t)r, 0 };
    for (uint32_t a = 23; a < 256; a++) // (0, A): 1111111, A in 8 bits, the sign
        for (uint32_t s = 0; s < 2; s++)
            vlc[(0x7Fu << 8 | a) << 1 | s] = (Vlc){ 16, 0, (int16_t)(s ? -(int)a : (int)a) };
    for (uint32_t k = 0; k < (1u << 12); k++) // EOB: 0110
        vlc[0x6u << 12 | k] = (Vlc){ 4, EOB_RUN, 0 };
    for (int v = 0; v < 8; v++)
        for (int h = 0; h < 8; h++) {
            scan_raster[0][scan88[v][h] - 1] = (uint8_t)(8 * v + h);
            scan_raster[1][scan248[v][h] - 1] = (uint8_t)(8 * v + h);
            area[0][8 * v + h] = area88[v][h];
            area[1][8 * v + h] = area248[v][h];
        }
    for (int q = 0; q < 16; q++)
        for (int c = 0; c < 4; c++)
            for (int r = 0; r < 64; r++) {
                shift[q][c][r] = (uint8_t)(step_rows[row0[c] - q][area[0][r]] + (c == 3));
                shift248[q][c][r] = (uint8_t)(step_rows[row0[c] - q][area[1][r]] + (c == 3));
            }
    // w(k) of 5.2.2, CSm = cos(m pi / 16)
    double cs[8], w[8];
    for (int m = 0; m < 8; m++)
        cs[m] = rt_cos(m * RT_PI / 16);
    w[0] = 1;
    w[1] = cs[4] / (4 * cs[7] * cs[2]);
    w[2] = cs[4] / (2 * cs[6]);
    w[3] = 1 / (2 * cs[5]);
    w[4] = 7.0 / 8;
    w[5] = cs[4] / cs[3];
    w[6] = cs[4] / cs[2];
    w[7] = cs[4] / cs[1];
    for (int x = 0; x < 8; x++)
        for (int h = 0; h < 8; h++)
            mat_h[x][h] = h ? rt_cos(h * (2 * x + 1) * RT_PI / 16) / (rt_sqrt(2) * w[h]) : 0.5;
    for (int y = 0; y < 8; y++)
        for (int v = 0; v < 8; v++)
            mat_v[0][y][v] = mat_h[y][v];
    for (int y = 0; y < 8; y++) {
        int z = y >> 1;
        for (int u = 0; u < 4; u++) {
            double c = u ? rt_cos(u * (2 * z + 1) * RT_PI / 8) / (rt_sqrt(2) * w[2 * u]) : 0.5;
            mat_v[1][y][u] = c;
            mat_v[1][y][u + 4] = (y & 1) ? -c : c;
        }
    }
    for (int x = 0; x < 8; x++)
        for (int u = 0; u < 8; u++)
            basis_hd[x][u] = (u ? 0.5 : 0.5 / rt_sqrt(2)) * rt_cos((2 * x + 1) * u * RT_PI / 16);
    return TRUE;
}

static INIT_ONCE tables_once = INIT_ONCE_STATIC_INIT;

// ---------------------------------------------------------------------------
// Frames

bool dv_frame_info(const uint8_t *data, size_t size, DvInfo *info)
{
    memset(info, 0, sizeof(*info));
    if (size < 80 || (data[0] >> 5) != 0 || (data[1] >> 4) != 0 || data[2] != 0) // the first header block
        return false;
    info->pal = data[3] >> 7;
    size_t need = info->pal ? DV_FRAME_625 : DV_FRAME_525;
    if (size < need)
        return false;
    int apt = data[4] & 7;
    info->c411 = !info->pal || apt == 1;
    info->channels = 1;
    info->frame_size = need;
    info->width = 720;
    info->height = info->pal ? 576 : 480;
    info->pictures = 1;
    info->interlaced = true;
    // the VAUX source pack (header 60h) and source control pack (61h) wherever they are in the VAUX blocks (packs
    // 39-40 or 0-1 by sequence): the first of each
    bool vs = false, vsc = false;
    int vsc_pc3 = -1;
    for (int s = 0; s < 2; s++)
        for (int b = 0; b < 3; b++) {
            const uint8_t *d = data + ((size_t)s * 150 + 3 + b) * 80;
            if ((d[0] >> 5) != 2)
                continue;
            for (int p = 0; p < 15; p++) {
                const uint8_t *pk = d + 3 + 5 * p;
                if (pk[0] == 0x60 && !vs) {
                    vs = true;
                    // STYPE: 0: 25 Mb/s; 00100b: 4:2:2 at 50 Mb/s; SMPTE 370M table 14: 10100b, 10101b (1080
                    // lines, 1035 of them active: taken as 1080), 1080i; 11000b, 720p
                    int stype = pk[3] & 0x1F;
                    int ch = stype == 4 ? 2 : stype == 0x14 || stype == 0x15 || stype == 0x18 ? 4 : stype ? 0 : 1;
                    if (!ch || size < ch * need)
                        return false;
                    for (int c = 1; c < ch; c++) { // each channel's header block, its FSC (and at 100 Mb/s FSP)
                        const uint8_t *hb = data + c * need;
                        if ((hb[0] >> 5) != 0 || (hb[1] >> 4) != 0 || hb[2] != 0 || ((hb[1] >> 3) & 1) != (c & 1) ||
                            (ch == 4 && ((hb[1] >> 2) & 1) != !(c >> 1)))
                            return false;
                    }
                    info->channels = ch;
                    if (ch > 1) {
                        info->c422 = true;
                        info->c411 = false;
                    }
                    if (ch == 4) {
                        info->hd = stype == 0x18 ? 720 : 1080;
                        info->width = info->hd == 720 ? 960 : info->pal ? 1440 : 1280;
                        info->height = info->hd;
                        info->pictures = info->hd == 720 ? 2 : 1;
                    }
                } else if (pk[0] == 0x61 && !vsc) {
                    vsc = true;
                    // 16:9 pictures squeezed into the frame: DVCPRO's (SMPTE 314M table 14) 001, or 010 (as
                    // DVCPRO HD's); consumer DV's by its broadcast system (BCSYS, PC3's low bits): type 0's (IEC
                    // 61880) 010, type 1's (ETSI EN 300 294, whose aspect codes ITU-R BT.1119 table 2 gives) 111,
                    // "16:9 full format (anamorphic)", its others 4:3 frames (letterboxes, 14:9 in a 4:3 frame)
                    int disp = pk[2] & 7, bcsys = pk[3] & 3;
                    info->wide = apt == 1 ? disp == 1 || disp == 2 : bcsys == 1 ? disp == 7 : disp == 2;
                    info->top_first = (pk[3] & 0xC0) == 0x80; // FF 1, FS 0: field 2 then field 1
                    info->interlaced = (pk[3] >> 4) & 1;
                    vsc_pc3 = pk[3];
                }
            }
        }
    if (info->hd) { // SMPTE 370M: always 16:9; VSC FS 1 (or none): field 1, the top, first
        info->wide = true;
        info->top_first = vsc_pc3 < 0 || ((vsc_pc3 >> 6) & 1);
        info->interlaced = info->hd == 1080;
    }
    info->chroma_w = info->c411 ? 180 : info->width / 2;
    info->chroma_h = info->c411 || info->c422 ? info->height : info->height / 2;
    return true;
}

// Bits from a buffer, MSB first: 16 from `pos`, zeros past `end`.
static inline uint32_t peek16(const uint8_t *buf, int pos, int end)
{
    uint32_t v = 0;
    int byte = pos >> 3;
    for (int i = 0; i < 3; i++) {
        int at = byte + i;
        v = v << 8 | (at < ((end + 7) >> 3) ? buf[at] : 0);
    }
    v = (v << (pos & 7)) >> 8 & 0xFFFF;
    if (end - pos < 16) // clear what lies past the end
        v &= end > pos ? ~0u << (16 - (end - pos)) & 0xFFFF : 0;
    return v;
}

// Bits appended one range at a time (the pools of passes 2 and 3).
typedef struct Pool {
    uint8_t buf[5 * 77 + 8];
    int bits;
} Pool;

static void pool_add(Pool *p, const uint8_t *src, int from, int to)
{
    for (int i = from; i < to; i++) {
        int bit = (src[i >> 3] >> (7 - (i & 7))) & 1;
        if (!(p->bits & 7))
            p->buf[p->bits >> 3] = 0;
        p->buf[p->bits >> 3] |= (uint8_t)(bit << (7 - (p->bits & 7)));
        p->bits++;
    }
}

typedef struct Block {
    int16_t coef[64]; // weighted, raster
    int pos;          // the next scan place
    bool done;
    int mode, cls, qno;
    int step;         // DVCPRO HD: the quantisation step (QNO's, by class); 0 at 25 and 50 Mb/s
    bool field;       // DVCPRO HD: the macroblock's 8-8 field mode (its first block's DCT mode bit)
    int free_from;    // pass 1: where its area's free space starts (after its EOB)
    Pool pend;        // a code begun at the end of what was read so far
} Block;

// Codes from buf[at, end) into b until EOB, or until the bits left hold no whole code; returns where it stopped.
static int read_codes(Block *b, const uint8_t *buf, int at, int end)
{
    const uint8_t *sh = b->mode ? shift248[b->qno][b->cls] : shift[b->qno][b->cls];
    const uint8_t *scan = scan_raster[b->mode];
    while (at < end) {
        const Vlc *v = &vlc[peek16(buf, at, end)];
        if (!v->len || v->len > end - at)
            break;
        at += v->len;
        if (v->run == EOB_RUN) {
            b->done = true;
            break;
        }
        b->pos += v->run;
        if (b->pos > 63) { // (more than the block holds: taken as its end)
            b->done = true;
            break;
        }
        if (v->level && b->step) { // SMPTE 370M 4.3.2: a weighted AC coefficient is a sign and 11 bits
            int c = v->level * b->step;
            b->coef[scan[b->pos]] = (int16_t)RT_CLAMP(c, -2047, 2047);
        } else if (v->level) {
            int r = scan[b->pos];
            int c = v->level * (1 << sh[r]);
            b->coef[r] = (int16_t)(((c + 512) & 1023) - 512); // (10 bits, two's complement, as Windows keeps it)
        }
        b->pos++;
    }
    return at;
}

// Carry a block on from a pool's bits at *at: its pending bits first. On returning, *at is past what it used.
static void continue_block(Block *b, const Pool *pool, int *at)
{
    Pool t;
    t.bits = 0;
    pool_add(&t, b->pend.buf, 0, b->pend.bits);
    int start = t.bits;
    pool_add(&t, pool->buf, *at, pool->bits);
    int stop = read_codes(b, t.buf, 0, t.bits);
    if (b->done) {
        *at += stop - start;
        b->pend.bits = 0;
    } else { // all of the pool taken: what is left of it starts a code
        *at = pool->bits;
        Pool p;
        p.bits = 0;
        pool_add(&p, t.buf, stop, t.bits);
        b->pend = p;
    }
}

static void idct_put(const Block *b, uint8_t *dst, ptrdiff_t stride, bool tall)
{
    double t[8][8], out[8][8];
    double f[64];
    bool dc_only = true;
    for (int i = 0; i < 64; i++) {
        f[i] = b->coef[i];
        dc_only &= !i || !b->coef[i];
    }
    if (dc_only) {
        int v = 128 + ((b->coef[0] + 1) >> 1); // (DC / 2, halves up)
        v = RT_CLAMP(v, 0, 255);
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++)
                out[y][x] = v;
    } else {
        f[0] *= 2;
        for (int v = 0; v < 8; v++)
            for (int x = 0; x < 8; x++) {
                double s = 0;
                for (int h = 0; h < 8; h++)
                    s += mat_h[x][h] * f[8 * v + h];
                t[v][x] = s;
            }
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++) {
                double s = 0;
                for (int v = 0; v < 8; v++)
                    s += mat_v[b->mode][y][v] * t[v][x];
                int p = (int)(s + 128.5 + 1e-9 + 4096.0) - 4096; // floor(s + 128.5)
                out[y][x] = RT_CLAMP(p, 0, 255);
            }
    }
    if (tall) { // 4:1:1's right edge: 4 wide, 16 tall, the block's right half the lower 8 lines
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 4; x++)
                dst[y * stride + x] = (uint8_t)out[y & 7][x + 4 * (y >> 3)];
        return;
    }
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++)
            dst[y * stride + x] = (uint8_t)out[y][x];
}

static const uint8_t row_of_q[5] = { 2, 6, 8, 0, 4 }, col_of_q[5] = { 2, 1, 3, 0, 4 };

// A compressed macroblock's layout (SMPTE 314M figures 29, 30; 370M figure 37): each block's area (its first bit,
// after STA and QNO's byte, and length), and the free space in the order passes 2 and 3 fill it: each block's area
// after its EOB, and 4:2:2's additional areas E0 and E1 (after X0 and X1, 16 bits each: 12 reserved, an EOB) after
// Y0's and Y1's. DVCPRO HD's: eight blocks, Y0-Y3, Cr0, Cr1 of 10 bytes, Cb0, Cb1 of 8.
typedef struct Layout {
    int blocks;
    int start[8], bits[8];
    int extra_start[2], extra_bits[2]; // after blocks 0 and 1 (4:2:2), else none
} Layout;
static const Layout layout411 = { 6, { 8, 120, 232, 344, 456, 536 }, { 112, 112, 112, 112, 80, 80 }, { 0, 0 }, { 0, 0 } };
static const Layout layout422 = { 4, { 8, 232, 456, 536 }, { 112, 112, 80, 80 }, { 136, 360 }, { 96, 96 } };
static const Layout layout_hd = { 8, { 8, 88, 168, 248, 328, 408, 488, 552 }, { 80, 80, 80, 80, 80, 80, 64, 64 },
                                  { 0, 0 }, { 0, 0 } };

// A video segment's five compressed macroblocks read into their blocks (SMPTE 314M 5.6, 370M 4.6): pass 1, each
// block's own area; pass 2, the free space its macroblock's finished blocks leave; pass 3, what the macroblocks
// leave. Returns whether any block didn't reach its EOB. STA (each macroblock's first four bits, 314M table 26) as
// Windows' DV decoder takes it, worked out from damaged tapes and statuses set by hand: any status but 0000 (no
// error, nothing concealed) and the segment has no pass 3, its data not known to run on from one macroblock to the
// next; x111 (an error in the macroblock) and the macroblock has no pass 2 either. Nothing is concealed: whatever
// the bits say is shown.
static bool read_segment(const uint8_t *const cm[5], const Layout *lay, bool hd, Block blk[5][8])
{
    Pool mbpool[5], seg;
    seg.bits = 0;
    int nb = lay->blocks;
    bool whole = true; // every macroblock's status 0000: pass 3
    for (int q = 0; q < 5; q++)
        whole &= (cm[q][0] >> 4) == 0;
    for (int q = 0; q < 5; q++) {
        int qno = cm[q][0] & 15;
        for (int l = 0; l < nb; l++) { // pass 1: each block's own area
            Block *b = &blk[q][l];
            memset(b->coef, 0, sizeof(b->coef));
            b->pend.bits = 0;
            int a = lay->start[l], e = a + lay->bits[l];
            uint32_t head = peek16(cm[q], a, e) >> 4; // DC (9), mode, class (2)
            int dc = (int)(head >> 3);
            b->coef[0] = (int16_t)((dc ^ 0x100) - 0x100);
            b->cls = head & 3;
            b->qno = qno;
            if (hd) { // one mode for the macroblock, its first block's (the others' bit reserved); zigzag order
                b->mode = 0;
                b->field = l ? blk[q][0].field : (head >> 2) & 1;
                b->step = step_hd[qno] << b->cls;
            } else {
                b->mode = (head >> 2) & 1;
                b->step = 0;
            }
            b->pos = 1;
            b->done = false;
            int stop = read_codes(b, cm[q], a + 12, e);
            b->free_from = stop;
            if (!b->done)
                pool_add(&b->pend, cm[q], stop, e);
        }
    }
    for (int q = 0; q < 5; q++) { // pass 2: the macroblock's free space
        Pool *p = &mbpool[q];
        p->bits = 0;
        for (int l = 0; l < nb; l++) {
            if (blk[q][l].done)
                pool_add(p, cm[q], blk[q][l].free_from, lay->start[l] + lay->bits[l]);
            if (l < 2 && lay->extra_bits[l])
                pool_add(p, cm[q], lay->extra_start[l], lay->extra_start[l] + lay->extra_bits[l]);
        }
        int at = 0;
        if (((cm[q][0] >> 4) & 7) != 7)
            for (int l = 0; l < nb; l++)
                if (!blk[q][l].done)
                    continue_block(&blk[q][l], p, &at);
        if (whole)
            pool_add(&seg, p->buf, at, p->bits);
    }
    int at = 0; // pass 3: the segment's free space
    bool bad = false;
    for (int q = 0; q < 5; q++)
        for (int l = 0; l < nb; l++)
            if (!blk[q][l].done)
                continue_block(&blk[q][l], &seg, &at);
    for (int q = 0; q < 5; q++)
        for (int l = 0; l < nb; l++)
            bad |= !blk[q][l].done;
    return bad;
}

// A macroblock's place: luma (x, y), whether it is a 16x16 one in a 4:1:1 frame (the right edge). 4:2:2's are 16x8,
// superblocks of 9 columns by 3 rows (figure 25), 20 or 24 superblock rows.
static void mb_place(const DvInfo *in, int i, int j, int k, int *x, int *y, bool *square)
{
    if (in->c422) {
        int c = k / 3, r = k % 3;
        if (c & 1)
            r = 2 - r;
        *x = 16 * (9 * j + c);
        *y = 8 * (3 * i + r);
        *square = false;
        return;
    }
    if (!in->c411) {
        int c = k / 3, r = k % 3;
        if (c & 1)
            r = 2 - r;
        *x = 16 * (9 * j + c);
        *y = 16 * (3 * i + r);
        *square = true;
        return;
    }
    int y0 = 48 * i;
    *square = false;
    if (j == 4 && k >= 24) {
        *x = 704;
        *y = y0 + 16 * (k - 24);
        *square = true;
    } else if (!(j & 1)) {
        int c = k / 6, r = k % 6;
        if (c & 1)
            r = 5 - r;
        *x = 32 * ((j == 0 ? 0 : j == 2 ? 9 : 18) + c);
        *y = y0 + 8 * r;
    } else if (k < 3) {
        *x = 32 * (j == 1 ? 4 : 13);
        *y = y0 + 8 * (3 + k);
    } else {
        int c = (k - 3) / 6, r = (k - 3) % 6;
        if (!(c & 1))
            r = 5 - r;
        *x = 32 * ((j == 1 ? 5 : 14) + c);
        *y = y0 + 8 * r;
    }
}

// ---------------------------------------------------------------------------
// DVCPRO HD (SMPTE 370M)

// A macroblock's place (its luma's top left) in the picture, from its divided block h (the DIF channel), superblock
// row i and column j and order k in it (4.1.3-4.1.5); bottom: one of 1080i's last row, 32x8 (four luma blocks in a
// row, two of each chroma).
//   1080/60i: a divided block is 45 x 30 macroblocks, superblocks of 9 x 3 in raster order, 10 rows of 5; its
//   rows are every other one of the rearranged frame's (H 2m + (h >> 1)), its nine-wide pieces every other one (2n +
//   (h & 1)). The rearranged frame (figure 20) is 90 x 60: the picture's rows 4-63 on the left, then on the right, 10
//   wide, rows 0-3 in eight pieces (A0-A7), rows 64-66 in eight (A8-A15) and the 40 bottom macroblocks 4 x 10 (B16).
//   1080/50i: the picture's rows 1-66 (the main unit) the same way, 45 x 33 a divided block; the edge unit, row 0
//   then the 45 bottom macroblocks, is superblock row 11 of channel 0, 27 to a superblock in a line.
//   720p: a divided block is 30 x 45 of one picture (h >> 1), its superblocks 27 macroblocks of a six-wide column in
//   raster order, 10 down a column; the column every other six-wide piece of the picture (2n + (h & 1)).
static void hd_place(const DvInfo *in, int h, int i, int j, int k, int *x, int *y, bool *bottom)
{
    *bottom = false;
    if (in->hd == 720) {
        int e = 27 * i + k;
        *x = 16 * (6 * (2 * j + (h & 1)) + e % 6);
        *y = 16 * (e / 6);
        return;
    }
    if (in->pal && i == 11) {
        int e = 27 * j + k;
        *bottom = e >= 90;
        *x = *bottom ? 32 * (e - 90) : 16 * e;
        *y = *bottom ? 1072 : 0;
        return;
    }
    int rx = 9 * (2 * j + (h & 1)) + k % 9, ry = 2 * (3 * i + k / 9) + (h >> 1);
    if (in->pal) {
        *x = 16 * rx;
        *y = 16 * (ry + 1);
    } else if (rx < 80) {
        *x = 16 * rx;
        *y = 16 * (ry + 4);
    } else if (ry < 32) {
        *x = 16 * (10 * (ry / 4) + rx - 80);
        *y = 16 * (ry % 4);
    } else if (ry < 56) {
        *x = 16 * (10 * ((ry - 32) / 3) + rx - 80);
        *y = 16 * (64 + (ry - 32) % 3);
    } else {
        *bottom = true;
        *x = 32 * (10 * (ry - 56) + rx - 80);
        *y = 1072;
    }
}

// 4.2: a block's weighted coefficients times its weight / 32 (the DC's weight, 128, makes it twice the mean, as at 25
// Mb/s: 9 bits hold black's -224; / 16 gives real files twice their contrast), the inverse 8x8 transform in
// doubles, rounded, + 128, clipped; to every `stride` bytes (twice the picture's in field mode).
static void idct_hd(const Block *b, const uint16_t *w, uint8_t *dst, ptrdiff_t stride)
{
    double f[64], t[8][8];
    bool rows[8] = { false };
    for (int i = 0; i < 64; i++) {
        f[i] = b->coef[i] ? b->coef[i] * w[i] / 32.0 : 0;
        rows[i >> 3] |= b->coef[i] != 0;
    }
    for (int v = 0; v < 8; v++)
        for (int x = 0; x < 8; x++) {
            double s = 0;
            if (rows[v])
                for (int u = 0; u < 8; u++)
                    s += basis_hd[x][u] * f[8 * v + u];
            t[v][x] = s;
        }
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            double s = 0;
            for (int v = 0; v < 8; v++)
                s += basis_hd[y][v] * t[v][x];
            int p = (int)(s + 128.5 + 4096.0) - 4096; // floor(s + 128.5)
            dst[y * stride + x] = (uint8_t)RT_CLAMP(p, 0, 255);
        }
}

// A DVCPRO HD frame (its picture, 720p). The five compressed macroblocks of a video segment are DIF blocks 5g..5g+4
// of a sequence (3.7.2.1): for 1080/50i, sequence p's segment g is superblock row i = (27p + g) % 11 of the divided
// block's, k = (27p + g) / 11 (sequence 11: channel 0's edge unit, the others' unused); otherwise of N = 27p + g,
// s = N / 135, t = N % 135 % 5, k = N % 135 / 5, i = 4h + s + 2t (720/50p's sequences 10 and 11 unused); the five
// rows i + 2, 6, 8, 0, 4 (mod the rows) in columns 2, 1, 3, 0, 4, as at 25 Mb/s.
static int decode_hd(const DvInfo *in, const uint8_t *data, uint8_t *yp, ptrdiff_t ystride, uint8_t *cbp,
                     uint8_t *crp, ptrdiff_t cstride)
{
    bool p1080 = in->hd == 1080, e50 = p1080 && in->pal; // e50: 1080/50i, 11 superblock rows and the edge unit
    const uint16_t *wy = weight_hd[!p1080][0], *wc = weight_hd[!p1080][1];
    int h0 = p1080 ? 0 : 2 * (in->picture & 1), h1 = p1080 ? 4 : h0 + 2, bad = 0;
    for (int h = h0; h < h1; h++)
        for (int p = 0; p < (in->pal ? 12 : 10); p++) {
            if (p >= 10 && !(e50 && p == 10) && !(e50 && p == 11 && h == 0))
                break;
            for (int g = 0; g < 27; g++) {
                Block blk[5][8];
                const uint8_t *cm[5];
                for (int q = 0; q < 5; q++) {
                    int n = 5 * g + q;
                    cm[q] = data + h * in->frame_size + ((size_t)p * 150 + 6 + (n / 15) * 16 + 1 + n % 15) * 80 + 3;
                }
                bad += read_segment(cm, &layout_hd, true, blk);
                for (int q = 0; q < 5; q++) {
                    int i, j, k, x, y, N = 27 * p + g;
                    if (e50 && p == 11) {
                        i = 11, j = q, k = g;
                    } else if (e50) {
                        i = (4 * h + N % 11 + row_of_q[q]) % 11, j = col_of_q[q], k = N / 11;
                    } else {
                        int s = N / 135, r = N % 135;
                        i = (4 * h + s + 2 * (r % 5) + row_of_q[q]) % 10, j = col_of_q[q], k = r / 5;
                    }
                    bool bottom;
                    hd_place(in, h, i, j, k, &x, &y, &bottom);
                    bool field = blk[q][0].field && !bottom && p1080;
                    for (int l = 0; l < 8; l++) {
                        const uint16_t *w = l < 4 ? wy : wc;
                        uint8_t *plane = l < 4 ? yp : l < 6 ? crp : cbp;
                        ptrdiff_t st = l < 4 ? ystride : cstride;
                        int cx = l < 4 ? x : x / 2;
                        if (bottom) { // all in a row: luma 0-3, then each chroma's two
                            idct_hd(&blk[q][l], w, plane + y * st + cx + 8 * (l < 4 ? l : l & 1), st);
                            continue;
                        }
                        // 16x16: luma 0 1 over 2 3; each chroma's two (8 wide) one over the other; in field mode the
                        // upper of a pair holds field 1's lines (the even ones), the lower field 2's (figure 32)
                        int bx = cx + (l < 4 ? 8 * (l & 1) : 0), lower = l < 4 ? l >> 1 : l & 1;
                        if (field)
                            idct_hd(&blk[q][l], w, plane + (y + lower) * st + bx, 2 * st);
                        else
                            idct_hd(&blk[q][l], w, plane + (y + 8 * lower) * st + bx, st);
                    }
                }
            }
        }
    return bad;
}

int dv_decode_video(const uint8_t *data, size_t size, uint8_t *yp, ptrdiff_t ystride, uint8_t *cbp, uint8_t *crp,
                    ptrdiff_t cstride)
{
    DvInfo in;
    if (!dv_frame_info(data, size, &in))
        return -1;
    return dv_decode_video_as(&in, data, size, yp, ystride, cbp, crp, cstride);
}

int dv_decode_video_as(const DvInfo *as, const uint8_t *data, size_t size, uint8_t *yp, ptrdiff_t ystride, uint8_t *cbp,
                       uint8_t *crp, ptrdiff_t cstride)
{
    InitOnceExecuteOnce(&tables_once, init_tables, NULL, NULL);
    DvInfo in = *as;
    if (size < (size_t)in.channels * in.frame_size)
        return -1;
    if (in.hd)
        return decode_hd(&in, data, yp, ystride, cbp, crp, cstride);
    const Layout *lay = in.c422 ? &layout422 : &layout411;
    int seqs = in.pal ? 12 : 10, bad = 0, nb = lay->blocks;
    for (int f = 0; f < in.channels; f++)
    for (int s = 0; s < seqs; s++)
        for (int k = 0; k < 27; k++) {
            Block blk[5][8];
            const uint8_t *cm[5];
            for (int q = 0; q < 5; q++) {
                int n = 5 * k + q;
                cm[q] = data + f * in.frame_size + ((size_t)s * 150 + 6 + (n / 15) * 16 + 1 + n % 15) * 80 + 3;
            }
            bad += read_segment(cm, lay, false, blk);
            for (int q = 0; q < 5; q++) {
                // 50 Mb/s: channel f's sequence s holds superblock rows 2i + f (table 18)
                int i = (s + row_of_q[q]) % seqs, j = col_of_q[q], x, y;
                bool square;
                mb_place(&in, in.c422 ? 2 * i + f : i, j, k, &x, &y, &square);
                for (int l = 0; l < nb; l++) {
                    Block *b = &blk[q][l];
                    if (in.c422) { // Y0, Y1 side by side, then Cr and Cb, 8x8 at half the width
                        if (l < 2)
                            idct_put(b, yp + y * ystride + x + 8 * l, ystride, false);
                        else
                            idct_put(b, (l == 2 ? crp : cbp) + y * cstride + x / 2, cstride, false);
                    } else if (l < 4) {
                        int bx = square ? x + 8 * (l & 1) : x + 8 * l, by = square ? y + 8 * (l >> 1) : y;
                        idct_put(b, yp + by * ystride + bx, ystride, false);
                    } else {
                        uint8_t *c = l == 4 ? crp : cbp;
                        if (!in.c411)
                            idct_put(b, c + (y / 2) * cstride + x / 2, cstride, false);
                        else
                            idct_put(b, c + y * cstride + x / 4, cstride, square);
                    }
                }
            }
        }
    return bad;
}

// ---------------------------------------------------------------------------
// Sound

// The fewest samples a frame holds, by rate (48, 44.1, 32 kHz) and system; the AS pack's AF_SIZE adds to it (SMPTE
// 314M has 48 kHz's: 1600 and 1602 are AF_SIZE 20 and 22 on 1580, 1920 is 24 on 1896; the rest as real files have
// them, 44.1 kHz's 1471 and 32 kHz's 1067 and 1280 being 19, 14 and 16 on these).
static const int min_samples[3][2] = { { 1580, 1896 }, { 1452, 1742 }, { 1053, 1264 } };

// The first AAUX source pack (header 50h) in sequences from..to-1, whatever audio block it's in (3 or 0 by
// sequence, SMPTE 314M table 15); its PC0..PC4, or NULL. The blocks' IDs aren't looked at, as for video.
static const uint8_t *find_as(const uint8_t *data, int from, int to)
{
    for (int s = from; s < to; s++)
        for (int a = 0; a < 9; a++) {
            const uint8_t *pk = data + ((size_t)s * 150 + 6 + (size_t)a * 16) * 80 + 3;
            if (pk[0] == 0x50)
                return pk;
        }
    return NULL;
}

bool dv_audio_info(const uint8_t *data, size_t size, int pal, int dif, DvAudioInfo *info)
{
    memset(info, 0, sizeof(*info));
    if (pal < 0) {
        if (size < 80 || (data[0] >> 5) != 0 || (data[1] >> 4) != 0 || data[2] != 0)
            return false;
        pal = data[3] >> 7;
    }
    size_t chan = pal ? DV_FRAME_625 : DV_FRAME_525;
    if (dif < 0 || dif > 3 || size < (size_t)(dif + 1) * chan)
        return false;
    data += dif * chan;
    int half = pal ? 6 : 5; // an audio block: the first or second half of the (DIF channel's) sequences
    const uint8_t *as = find_as(data, 0, half);
    int stype = as ? as[3] & 0x1F : 0;
    // 25 Mb/s: the first block's pack, its AUDIO MODE ignored, as Windows does; DVCPRO50's and DVCPRO HD's (STYPE 4 or
    // 8 blocks), the first of the two that has sound (AUDIO MODE 1111b: none)
    if (as ? stype == 2 || stype == 3 : dif > 0) {
        if (!as || (as[2] & 15) == 15) {
            const uint8_t *as2 = find_as(data, half, 2 * half);
            as = as2 && (as2[2] & 15) != 15 ? as2 : NULL;
        }
        if (!as)
            return false;
        stype = as[3] & 0x1F;
    }
    if (!as)
        return false;
    int af_size = as[1] & 0x3F, smp = (as[4] >> 3) & 7, qu = as[4] & 7;
    if (smp > 2 || qu > 1 || (qu == 1 && smp != 2)) // 20-bit (QU 2) and the rest aren't consumer DV's
        return false;
    info->pal = pal;
    info->rate = smp == 0 ? 48000 : smp == 1 ? 44100 : 32000;
    info->bits12 = qu == 1;
    info->channels = 2;
    info->dif = dif;
    info->blocks = stype == 3 ? 8 : stype == 2 ? 4 : 2;
    info->samples = min_samples[smp][pal] + af_size;
    int cap = (info->bits12 ? 24 : 36) * 9 * half; // 3 or 2 bytes a sample (pair), 72 bytes a block
    if (info->samples > cap)
        info->samples = cap;
    return true;
}

// 12-bit nonlinear to 16-bit linear: codes up to 511 as they are, then each 256 codes a step twice the size of the
// last; negative codes the one's complement of the positive ones'.
static int expand12(int y)
{
    if (y < 0)
        return ~expand12(~y);
    int seg = y >> 8;
    return seg < 2 ? y : ((y & 255) + 256) << (seg - 1);
}

int dv_decode_audio(const uint8_t *data, size_t size, const DvAudioInfo *info, float *out, float hold[2])
{
    int half = info->pal ? 6 : 5, n = info->samples;
    size_t chan = info->pal ? DV_FRAME_625 : DV_FRAME_525;
    if (info->dif < 0 || info->dif > 3 || size < (size_t)(info->dif + 1) * chan || n <= 0)
        return 0;
    data += info->dif * chan; // (DVCPRO50, DVCPRO HD: the pair's DIF channel)
    // sample (pair) i: DIF sequence (i/3 + 2(i%3)) mod half, audio block 3(i%3) + (i mod 9half)/3half, its bytes
    // from 8 + 2 (or 3) * (i / 9half) (SMPTE 314M 4.6.2.2)
    const float scale = 1.0f / 32768, bad = 2; // (an invalid sample, for now)
    for (int i = 0; i < n; i++) {
        int s = (i / 3 + 2 * (i % 3)) % half, a = 3 * (i % 3) + (i % (9 * half)) / (3 * half), k = i / (9 * half);
        if (info->bits12) {
            const uint8_t *p = data + ((size_t)s * 150 + 6 + (size_t)a * 16) * 80 + 8 + 3 * k;
            int l = p[0] << 4 | p[2] >> 4, r = p[1] << 4 | (p[2] & 15);
            l = l >= 2048 ? l - 4096 : l;
            r = r >= 2048 ? r - 4096 : r;
            out[2 * i] = l == -2048 ? bad : (float)expand12(l) * scale; // (-2048, 800h: the error code)
            out[2 * i + 1] = r == -2048 ? bad : (float)expand12(r) * scale;
        } else {
            for (int c = 0; c < 2; c++) {
                const uint8_t *p = data + ((size_t)(s + c * half) * 150 + 6 + (size_t)a * 16) * 80 + 8 + 2 * k;
                int v = (int16_t)(p[0] << 8 | p[1]);
                out[2 * i + c] = v == -32768 ? bad : (float)v * scale;
            }
        }
    }
    // Invalid samples: the last good one before in the frame, or before any, the first good one (Windows takes the
    // next sample for one at the start; a longer run it fills with a value not from the stream); a channel with none
    // good, the last good one of the frames before
    for (int c = 0; c < 2; c++) {
        int first = 0;
        while (first < n && out[2 * first + c] == bad)
            first++;
        float v = first < n ? out[2 * first + c] : hold[c];
        for (int i = 0; i < n; i++) {
            if (out[2 * i + c] == bad)
                out[2 * i + c] = v;
            else
                v = out[2 * i + c];
        }
        hold[c] = v;
    }
    return n;
}
