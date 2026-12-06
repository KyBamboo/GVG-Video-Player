// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// compare.c - checks our decoders frame by frame. Video decoding is exactly
// specified, so any difference between two correct decoders is a bug.
//
//   gvg --compare FILE.mp4 [--ref mf] [--frames N] [--start SEC] [--keep-going]
//                          [--threads N] [--profile OUT.bin] [--bench] 2> report.txt
//
// By default our GPU path is the reference and our software decoder is
// tested. With --ref mf, Media Foundation is the reference and our GPU path
// (our parser, reference marking and DXVA parameters) is tested. --ref mf-sw keeps Media Foundation off the GPU.
// Against Media Foundation, 10-bit streams are asked of it as P010 and its decoders' post-filters are off.
//
// --bench only times the tested decoder (wall clock, no reference, no compare).
// --audio compares our audio decoders with Media Foundation's instead
// (--frames then counts seconds): floating-point decoders differ slightly,
// so it reports the signal-to-noise ratio of the difference. --ref-file
// gives Media Foundation another file with the same audio, such as a WebM
// track remuxed into Ogg, for codecs it only decodes in some containers.
// --track N takes the file's N'th audio track (both sides) instead of the first.
// --gpu-profiles lists the GPU's video decoder profiles and the surface
// formats each takes.
// --yuv OUT writes the frames of our decoder (on the GPU where it can) as raw
// I420 instead, each after three 32-bit words: width, height and bytes per
// sample (2 for 10-bit, with the value in the low bits). tests\vpx_vectors.py
// checks them against the MD5s of the libvpx test vectors. 4:2:2 and 4:4:4
// H.264, HEVC and AV1 are written as the software decoders have them (planar,
// chroma of full height, and in 4:4:4 of full width), the third word then
// having chroma_format_idc << 16 added (2 or 3); monochrome HEVC as its luma
// alone, with 4 << 16 added (H.264's comes as 4:2:0 with mid-gray chroma, as
// its reference decoder writes it).
// --ref-yuv OUT (with --ref mf or mf-sw) writes the reference's frames the same way, to look at.
// --software makes --yuv and --bench use our software decoder. --no-crop
// writes whole decoded pictures, not just their conformance windows.
// --16bit makes the software H.264 decoder keep 8-bit pictures in 16-bit
// samples too (written by --yuv as 2 bytes per sample), which tests its code
// for deeper pictures on the 8-bit conformance streams.
// --no-simd makes the AV1 decoder use its C functions in place of our SIMD
// (x86_*.c; symbol decoding keeps its SSE2), so --yuv or --bench can compare the two.
// --gpu-dry-run takes AV1's GPU path without a GPU (with --yuv): its
// parameters, tile tables and reference slots, all but the submission, each
// frame's slots and each shown picture checked against the software
// decoder's, whose pictures it writes ("av1: dry run:" lines report mismatches).
// --no-grain and --all-layers make the AV1 software decoder output pictures
// without their film grain and every spatial layer of a scalable stream, as
// dav1d's own tests check them (tests\dav1d_testdata.py).
// --profile samples where the decoding thread spends its time; it implies
// --threads 1, so that all decoding happens on the sampled thread.
//
// Built into the player rather than as a separate tool: security software
// on the development machine removes freshly built helper executables.
#include "rt.h"
#include "media.h"
#include "demux.h"
#include "silk.h"
#include "h264_sw.h"
#include "png.h"
#include "jpeg.h"
#include "gif.h"
#include "webp.h"
#include "heif.h"
#include "bmp.h"
#include "tiff.h"
#include "icc.h"
#include "image.h"
#include <d3d10.h>

void av1_set_cpu_flags_mask(unsigned mask); // av1/cpu.c: which of our SIMD the AV1 decoder may use
extern bool av1_gpu_dry_run;                 // media_av1.c: the GPU path without a GPU, checked by software decoding
extern bool av1_no_grain, av1_all_layers;    // media_av1.c: pictures as dav1d's tests check them
extern bool av1_yuv_planes;                  // media_av1.c: 4:2:2 and 4:4:4 pictures' own planes for --yuv
extern bool vc3_yuv_planes;                  // media_vc3.c: the same for VC-3
extern bool prores_yuv_planes;               // media_prores.c: and for ProRes

// gvg --compare-image FILE...: our PNG decoder against the Windows Imaging Component's, every sample of every
// pixel as 16-bit straight RGBA (ours at 8 bits widened by 257, as Windows widens them). Both refusing a file counts
// as agreeing.
static bool eq(const wchar_t *a, const wchar_t *b);
static int64_t parse_seconds(const wchar_t *s);

// A JPEG: ours against Windows', which may differ by the inverse DCT's rounding and the chroma upsampling (the
// standard fixes neither): the largest difference, how many samples are more than 1 off, and the PSNR.
static bool compare_generic(const wchar_t *name, const uint8_t *data, size_t size);

static bool compare_jpeg(const wchar_t *name, const uint8_t *data, size_t size)
{
    JpegImage ours;
    char err[160] = "", native[64] = "";
    uint16_t *ref = NULL;
    uint32_t w = 0, h = 0;
    bool ok_ours = jpeg_decode(data, size, &ours, err, sizeof(err));
    if (ok_ours && ours.cmyk) { // (CMYK: ours taken naively to RGB, against Windows' conversion)
        jpeg_free(&ours);
        return compare_generic(name, data, size);
    }
    bool ok_ref = image_decode_wic_rgba64(data, size, &ref, &w, &h, native, sizeof(native));
    bool good = true;
    if (!ok_ours || !ok_ref) {
        good = !ok_ours && !ok_ref;
        rt_log("image %ls: %s%s%s", name, ok_ours ? "Windows refuses it" : "ours refuses it (", ok_ours ? "" : err,
               ok_ours ? "" : ok_ref ? "); Windows decodes it" : "); so does Windows");
    } else if (ours.width != w || ours.height != h) {
        good = false;
        rt_log("image %ls: sizes differ: ours %ux%u, Windows %ux%u", name, ours.width, ours.height, w, h);
    } else {
        size_t n = (size_t)w * h, off1 = 0;
        int worst = 0;
        double se = 0;
        for (size_t k = 0; k < n; k++)
            for (int c = 0; c < 3; c++) {
                int o = ours.pixels[4 * k + c], r = (ref[4 * k + c] + 128) / 257, d = o > r ? o - r : r - o;
                worst = RT_MAX(worst, d);
                off1 += d > 1;
                se += (double)d * d;
            }
        double mse = se / (double)(n * 3);
        rt_log("image %ls: JPEG %ux%u%s, sampling %dx%d %dx%d %dx%d (Windows' %s): max difference %d, %zu of %zu samples "
               "more than 1 off, PSNR %.1f dB%s", name, w, h, ours.progressive ? " progressive" : "", ours.h[0], ours.v[0],
               ours.h[1], ours.v[1], ours.h[2], ours.v[2], native, worst, off1, n * 3,
               mse > 0 ? 10.0 * rt_log2(255.0 * 255.0 / mse) / rt_log2(10.0) : 99.0, ours.damaged ? ", damaged" : "");
    }
    jpeg_free(&ours);
    rt_free(ref);
    return good;
}

// A GIF: each frame on its own (Windows' decoder doesn't compose them), every sample exactly (but the colour of
// pixels both make fully transparent)
static bool compare_gif(const wchar_t *name, const uint8_t *data, size_t size)
{
    char err[160] = "", native[64] = "";
    Gif *g = gif_open(data, size, err, sizeof(err));
    uint16_t *ref = NULL;
    uint32_t w, h;
    int frames = 0;
    bool ok_ref = image_decode_wic_frame(data, size, 0, &ref, &w, &h, native, sizeof(native), &frames);
    rt_free(ref);
    if (!g || !ok_ref) {
        rt_log("image %ls: %s%s", name, g ? "Windows refuses it" : "ours refuses it: ", g ? "" : err);
        gif_close(g);
        return !g && !ok_ref;
    }
    bool good = gif_frames(g) == frames;
    int bad_frames = 0;
    for (int i = 0; i < frames && i < gif_frames(g); i++) {
        uint32_t x, y, fw, fh;
        uint8_t *ours = gif_frame_alone(g, i, &x, &y, &fw, &fh);
        if (!image_decode_wic_frame(data, size, i, &ref, &w, &h, native, sizeof(native), &frames) || !ours ||
            w != fw || h != fh) {
            if (!bad_frames++)
                rt_log("image %ls: frame %d: %s", name, i, !ours ? "ours failed" : !ref ? "Windows failed" : "sizes differ");
        } else {
            size_t differ = 0, first = 0;
            for (size_t k = 0; k < (size_t)w * h * 4; k++) {
                if (k % 4 != 3 && !ours[k | 3] && !ref[k | 3])
                    continue;
                if (ours[k] * 257u != ref[k] && !differ++)
                    first = k;
            }
            if (differ && !bad_frames++)
                rt_log("image %ls: frame %d: %zu samples differ, first at (%zu, %zu) %c: ours %u, Windows %u", name, i,
                       differ, first / 4 % w, first / 4 / w, "RGBA"[first % 4], ours[first], ref[first] / 257u);
        }
        rt_free(ours);
        rt_free(ref);
        ref = NULL;
    }
    good = good && !bad_frames;
    if (good)
        rt_log("image %ls: identical, GIF %ux%u, %d frames%s", name, gif_width(g), gif_height(g), frames,
               gif_damaged(g) ? ", damaged" : "");
    else if (gif_frames(g) != frames)
        rt_log("image %ls: ours has %d frames, Windows %d", name, gif_frames(g), frames);
    gif_close(g);
    return good;
}

// A WebP: each frame against Windows' (on its own, or composed where Windows gives the canvas): lossless ones
// exactly (but the colour of pixels both make fully transparent), lossy ones as the largest difference and how
// many samples are more than 1 off (YCbCr to RGB isn't exact), their alpha exactly (ALPH is lossless)
static bool compare_webp(const wchar_t *name, const uint8_t *data, size_t size)
{
    char err[160] = "", native[64] = "";
    WebP *w = webp_open(data, size, err, sizeof(err));
    uint16_t *ref = NULL;
    uint32_t rw, rh;
    int frames = 0;
    bool ok_ref = image_decode_wic_frame(data, size, 0, &ref, &rw, &rh, native, sizeof(native), &frames);
    rt_free(ref);
    ref = NULL;
    if (!w || !ok_ref) {
        rt_log("image %ls: %s%s", name, w ? "Windows refuses it" : "ours refuses it: ", w ? "" : err);
        webp_close(w);
        return !w && !ok_ref;
    }
    int n = webp_frames(w), bad = 0, worst = 0;
    size_t off1 = 0, samples = 0;
    bool any_lossy = false;
    size_t cpx = (size_t)webp_width(w) * webp_height(w) * 4;
    uint8_t *composed = rt_alloc(cpx);
    for (int i = 0; i < n && i < frames && !bad; i++) {
        int delay;
        const uint8_t *c = webp_next(w, &delay);
        if (c && composed)
            memcpy(composed, c, cpx);
        uint32_t x, y, fw, fh;
        uint8_t *alone = webp_frame_alone(w, i, &x, &y, &fw, &fh), *ours = alone;
        bool lossy_so_far = any_lossy || !webp_frame_lossless(w, i), on_canvas = false;
        if (!image_decode_wic_frame(data, size, i, &ref, &rw, &rh, native, sizeof(native), &frames) || !alone) {
            bad++;
            rt_log("image %ls: frame %d: %s", name, i, !alone ? "ours failed" : "Windows failed");
        } else {
            if (rw == webp_width(w) && rh == webp_height(w) && (rw != fw || rh != fh || n > 1))
                ours = composed, fw = rw, fh = rh, on_canvas = true; // Windows gives the canvas
            if (rw != fw || rh != fh) {
                bad++;
                rt_log("image %ls: frame %d: sizes differ: ours %ux%u, Windows %ux%u", name, i, fw, fh, rw, rh);
            } else {
                size_t differ = 0, first = 0, alpha_differ = 0;
                for (size_t k = 0; k < (size_t)rw * rh * 4; k++) {
                    int o = ours[k], r = (ref[k] + 128) / 257, d = o > r ? o - r : r - o;
                    if (k % 4 == 3) { // (blending partial alpha on the canvas: the RFC leaves its rounding open)
                        alpha_differ += d > (on_canvas ? 1 : 0);
                        continue;
                    }
                    if (!ours[k | 3] && !ref[k | 3])
                        continue;
                    if (d && !differ++)
                        first = k;
                    worst = RT_MAX(worst, d);
                    off1 += d > 1;
                    samples++;
                }
                // a lossless picture: every sample exactly; a lossy one: alpha exactly
                if (alpha_differ) {
                    bad++;
                    rt_log("image %ls: frame %d: %zu alpha values differ", name, i, alpha_differ);
                } else if (differ && (on_canvas ? !lossy_so_far && worst > 1 : webp_frame_lossless(w, i))) {
                    bad++;
                    rt_log("image %ls: frame %d: %zu samples differ, first at (%zu, %zu) %c: ours %u, Windows %u",
                           name, i, differ, first / 4 % rw, first / 4 / rw, "RGBA"[first % 4], ours[first],
                           (ref[first] + 128) / 257u);
                }
                any_lossy |= !webp_frame_lossless(w, i);
            }
        }
        rt_free(alone);
        rt_free(ref);
        ref = NULL;
    }
    if (n != frames) {
        bad++;
        rt_log("image %ls: ours has %d frames, Windows %d", name, n, frames);
    }
    if (!bad)
        rt_log("image %ls: %s, WebP %ux%u, %d frames%s; lossy samples: max difference %d, %zu of %zu more than 1 off%s",
               name, any_lossy ? "within range" : "identical", webp_width(w), webp_height(w), n,
               any_lossy ? " (lossy)" : "", worst, off1, samples, webp_damaged(w) ? ", damaged" : "");
    rt_free(composed);
    webp_close(w);
    return !bad;
}

// A HEIF (HEIC, AVIF): ours against Windows', which may differ by the YCbCr conversion and chroma upsampling
// (neither standard fixes them): the size (after grids and transformations), the largest difference, how many
// samples are more than 1 off, the PSNR, and alpha on its own
static bool compare_heif(const wchar_t *name, const uint8_t *data, size_t size)
{
    HeifImage ours;
    char err[160] = "", native[64] = "";
    uint16_t *ref = NULL;
    uint32_t w = 0, h = 0;
    bool ok_ours = heif_decode(data, size, &ours, err, sizeof(err));
    bool ok_ref = image_decode_wic_rgba64(data, size, &ref, &w, &h, native, sizeof(native));
    bool good = true;
    if (ok_ours && !ok_ref) {
        good = false;
        rt_log("image %ls: Windows refuses it; ours %ux%u, %d-bit, %d tile%s%s", name, ours.width, ours.height,
               ours.bit_depth, ours.tiles, ours.tiles == 1 ? "" : "s", ours.alpha ? ", alpha" : "");
    } else if (!ok_ours || !ok_ref) {
        good = !ok_ours && !ok_ref;
        rt_log("image %ls: %s%s%s", name, ok_ours ? "Windows refuses it" : "ours refuses it (", ok_ours ? "" : err,
               ok_ours ? "" : ok_ref ? "); Windows decodes it" : "); so does Windows");
    } else if (ours.width != w || ours.height != h) {
        good = false;
        rt_log("image %ls: sizes differ: ours %ux%u, Windows %ux%u", name, ours.width, ours.height, w, h);
    } else {
        size_t n = (size_t)w * h, off1 = 0;
        int worst = 0, worst_alpha = 0;
        double se = 0;
        for (size_t k = 0; k < n; k++) {
            int oa = ours.pixels[4 * k + 3], ra = (ref[4 * k + 3] + 128) / 257;
            worst_alpha = RT_MAX(worst_alpha, oa > ra ? oa - ra : ra - oa);
            if (!oa && !ra)
                continue;
            for (int c = 0; c < 3; c++) {
                int o = ours.pixels[4 * k + c], r = (ref[4 * k + c] + 128) / 257, d = o > r ? o - r : r - o;
                worst = RT_MAX(worst, d);
                off1 += d > 1;
                se += (double)d * d;
            }
        }
        double mse = se / (double)(n * 3);
        rt_log("image %ls: HEIF %s %ux%u, %d-bit, %d tile%s%s (Windows' %s): max difference %d, %zu of %zu samples more "
               "than 1 off, PSNR %.1f dB, alpha max difference %d%s", name, ours.codec, w, h, ours.bit_depth, ours.tiles,
               ours.tiles == 1 ? "" : "s", ours.alpha ? ", alpha" : "", native, worst, off1, n * 3,
               mse > 0 ? 10.0 * rt_log2(255.0 * 255.0 / mse) / rt_log2(10.0) : 99.0, worst_alpha,
               ours.damaged ? ", damaged" : "");
    }
    heif_free(&ours);
    rt_free(ref);
    return good;
}

// gvg --anim-frames IN OUT (GIF, WebP, APNG, a HEIF image sequence; --gif-frames too): our composed frames: u32
// width, height, count, then each frame's delay (ms) and RGBA. A PNG that isn't animated (or whose animation is
// broken) gives its default image as one frame of delay 0.
int gif_frames_main(int argc, wchar_t **argv)
{
    if (argc < 4)
        return 2;
    size_t size;
    uint8_t *data = image_read_file(argv[2], (size_t)1 << 30, &size);
    char err[160] = "";
    bool webp = data && size >= 12 && !memcmp(data, "RIFF", 4), png = data && png_is(data, size);
    bool seq = data && !webp && !png && heif_shows_sequence(data, size);
    Gif *g = data && !webp && !png && !seq ? gif_open(data, size, err, sizeof(err)) : NULL;
    WebP *w = webp ? webp_open(data, size, err, sizeof(err)) : NULL;
    PngAnim *pa = png ? png_anim_open(data, size, err, sizeof(err)) : NULL;
    HeifSeq *sq = seq ? heif_seq_open(argv[2], err, sizeof(err)) : NULL;
    PngImage still = { 0 };
    uint8_t *still8 = NULL;
    if (png && !pa && png_decode(data, size, &still, err, sizeof(err))) { // the default image, at 8 bits
        size_t n = (size_t)still.width * still.height * 4;
        still8 = rt_alloc(n);
        for (size_t i = 0; still8 && i < n; i++)
            still8[i] = still.depth == 16 ? (uint8_t)((((const uint16_t *)still.pixels)[i] * 255u + 32767) / 65535)
                                          : ((const uint8_t *)still.pixels)[i];
    }
    if (!g && !w && !pa && !sq && !still8) {
        rt_log("anim-frames: %ls: %s", argv[2], data ? err : "can't read it");
        png_free(&still);
        rt_free(data);
        return 1;
    }
    uint32_t head[3];
    if (g)
        head[0] = gif_width(g), head[1] = gif_height(g), head[2] = (uint32_t)gif_frames(g);
    else if (w)
        head[0] = webp_width(w), head[1] = webp_height(w), head[2] = (uint32_t)webp_frames(w);
    else if (pa)
        head[0] = png_anim_width(pa), head[1] = png_anim_height(pa), head[2] = (uint32_t)png_anim_frames(pa);
    else if (sq)
        head[0] = heif_seq_width(sq), head[1] = heif_seq_height(sq), head[2] = (uint32_t)heif_seq_frames(sq);
    else
        head[0] = still.width, head[1] = still.height, head[2] = 1;
    HANDLE f = CreateFileW(argv[3], GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD put;
    bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, head, sizeof(head), &put, NULL);
    for (uint32_t i = 0; ok && i < head[2]; i++) {
        int delay = 0;
        const uint8_t *rgba = g ? gif_next(g, &delay) : w ? webp_next(w, &delay) : pa ? png_anim_next(pa, &delay)
                            : sq ? heif_seq_next(sq, &delay) : still8;
        size_t px = (size_t)head[0] * head[1] * 4;
        if (sq && rgba && (heif_seq_width(sq) != head[0] || heif_seq_height(sq) != head[1]))
            rgba = NULL; // (a frame of another size than the track's)
        uint32_t d = (uint32_t)delay;
        ok = rgba && WriteFile(f, &d, 4, &put, NULL) && WriteFile(f, rgba, (DWORD)px, &put, NULL);
    }
    if (f != INVALID_HANDLE_VALUE)
        CloseHandle(f);
    gif_close(g);
    webp_close(w);
    png_anim_close(pa);
    heif_seq_close(sq);
    png_free(&still);
    rt_free(still8);
    rt_free(data);
    return ok ? 0 : 1;
}

// gvg --seq-yuv IN OUT [--alpha]: a HEIF image sequence's frames as decoded, one after another (each as
// heif_seq_next_planes lays it out), the colour track's or with --alpha the alpha track's
int seq_yuv_main(int argc, wchar_t **argv)
{
    if (argc < 4)
        return 2;
    bool alpha = argc > 4 && eq(argv[4], L"--alpha");
    char err[160] = "";
    HeifSeq *sq = heif_seq_open(argv[2], err, sizeof(err));
    if (!sq || (alpha && !heif_seq_alpha(sq))) {
        rt_log("seq-yuv: %ls: %s", argv[2], sq ? "no alpha track" : err);
        heif_seq_close(sq);
        return 1;
    }
    HANDLE f = CreateFileW(argv[3], GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    bool ok = f != INVALID_HANDLE_VALUE;
    uint8_t *planes;
    size_t len;
    int delay, n = 0;
    while (ok && heif_seq_next_planes(sq, alpha, &planes, &len, &delay)) {
        DWORD put = 0;
        ok = WriteFile(f, planes, (DWORD)len, &put, NULL) && put == len;
        rt_free(planes);
        n++;
    }
    if (f != INVALID_HANDLE_VALUE)
        CloseHandle(f);
    rt_log("seq-yuv: %d frames, %s %d, plays %d, limit %d", n, heif_seq_codec(sq), heif_seq_frames(sq),
           heif_seq_plays(sq), heif_seq_limit(sq));
    heif_seq_close(sq);
    return ok && n ? 0 : 1;
}

static bool compare_page(const wchar_t *name, const uint8_t *data, size_t size, int page);

// Ours as decoded (BMP, ICO, TIFF) against Windows' decoder: the largest difference at 8 bits (16-bit pictures at
// 16), colours of pixels both make fully transparent not compared; a TIFF's later pages too, each against Windows'
// frame of its IFD (logged as "image NAME (page N): ...", the outcome the first page's)
static bool compare_generic(const wchar_t *name, const uint8_t *data, size_t size)
{
    bool good = compare_page(name, data, size, 0);
    for (int page = 1; tiff_is(data, size) && tiff_page_ifd(data, size, page) >= 0; page++)
        compare_page(name, data, size, page);
    return good;
}

static bool compare_page(const wchar_t *name, const uint8_t *data, size_t size, int page)
{
    uint8_t *ours = NULL;
    uint16_t *ref = NULL;
    uint32_t w = 0, h = 0, rw = 0, rh = 0;
    int depth = 8, frames = 0, ifd = tiff_is(data, size) ? tiff_page_ifd(data, size, page) : 0;
    char err[160] = "", native[64] = "", format[64] = "", pg[24] = "";
    if (page)
        rt_snprintf(pg, sizeof(pg), " (page %d)", page + 1);
    bool ok_ours = image_decode_ours(data, size, page, 0, &ours, &w, &h, &depth, format, sizeof(format), err, sizeof(err));
    bool ok_ref = image_decode_wic_frame(data, size, RT_MAX(ifd, 0), &ref, &rw, &rh, native, sizeof(native), &frames);
    if (ok_ours && ok_ref && ico_is(data, size) && (rw != w || rh != h)) {
        // an icon: ours shows its largest image, Windows' first frame is the first entry; its frame of our size
        uint16_t *px;
        uint32_t fw, fh;
        char nat[64];
        image_decode_wic_frame(data, size, 0, &px, &fw, &fh, nat, sizeof(nat), &frames);
        rt_free(px);
        uint64_t best = UINT64_MAX;
        for (int i = 1; i < frames; i++) { // (several of that size: the one nearest ours)
            if (!image_decode_wic_frame(data, size, i, &px, &fw, &fh, nat, sizeof(nat), &frames) || fw != w || fh != h) {
                rt_free(px);
                continue;
            }
            uint64_t sum = 0;
            for (size_t k = 0; k < (size_t)w * h * 4; k++) {
                int o = depth == 16 ? ((const uint16_t *)ours)[k] : ours[k] * 257;
                sum += (uint64_t)(o > px[k] ? o - px[k] : px[k] - o);
            }
            if (sum < best) {
                best = sum;
                rt_free(ref);
                ref = px, rw = fw, rh = fh;
                rt_snprintf(native, sizeof(native), "%s, frame %d", nat, i);
            } else {
                rt_free(px);
            }
        }
    }
    bool good = true;
    if (!ok_ours || !ok_ref) {
        good = ok_ours == ok_ref;
        rt_log("image %ls%s: %s%s%s", name, pg, ok_ours ? "Windows refuses it" : "ours refuses it (", ok_ours ? "" : err,
               ok_ours ? "" : ok_ref ? "); Windows decodes it" : "); so does Windows");
    } else if (w != rw || h != rh) {
        good = false;
        rt_log("image %ls%s: sizes differ: ours %ux%u, Windows %ux%u", name, pg, w, h, rw, rh);
    } else {
        size_t n = (size_t)w * h * 4, differ = 0;
        unsigned worst = 0;
        for (size_t k = 0; k < n; k++) {
            unsigned o = depth == 16 ? ((const uint16_t *)ours)[k] : ours[k] * 257u, r = ref[k];
            size_t a = k | 3;
            unsigned oa = depth == 16 ? ((const uint16_t *)ours)[a] : ours[a];
            if (k % 4 != 3 && !ref[a] && !oa)
                continue;
            unsigned d = o > r ? o - r : r - o;
            d = depth == 16 ? d : (d + 128) / 257;
            if (d) {
                differ++;
                worst = RT_MAX(worst, d);
            }
        }
        good = !differ;
        if (differ)
            rt_log("image %ls%s: max difference %u%s in %zu of %zu samples, %ux%u, %s (Windows' %s)", name, pg, worst,
                   depth == 16 ? " (16-bit)" : "", differ, n, w, h, format, native);
        else
            rt_log("image %ls%s: identical, %ux%u, %s (Windows' %s)", name, pg, w, h, format, native);
    }
    rt_free(ours);
    rt_free(ref);
    return good;
}

// gvg --decode IN OUT [--colour | --cmyk | --wide HEADROOM | --viewer] [--page N] [--display-profile FILE]: our
// decoder's still picture (image_decode_ours's modes; page N of one with pages, 1 the first): u32 width, height,
// depth, then RGBA (or CMYK's ink); depth -16 (wide colour, where the picture is that): RGBA of half floats,
// colour_convert_wide's. --viewer: as the picture viewer loads it (Windows' decoders where we have none), 8-bit
int decode_main(int argc, wchar_t **argv)
{
    if (argc < 4)
        return 2;
    int mode = 0, page = 0;
    for (int i = 4; i < argc; i++) {
        if (eq(argv[i], L"--page") && i + 1 < argc)
            page = (int)(parse_seconds(argv[i + 1]) / HNS_PER_SEC) - 1;
        if (eq(argv[i], L"--colour"))
            mode = 1;
        if (eq(argv[i], L"--cmyk"))
            mode = 2;
        if (eq(argv[i], L"--wide") && i + 1 < argc) {
            mode = 3;
            colour_force_wide(1, (float)parse_seconds(argv[i + 1]) / (float)HNS_PER_SEC);
        }
        if (eq(argv[i], L"--cosited"))
            heif_chroma_cosited = true;
        if (eq(argv[i], L"--display-profile") && i + 1 < argc) {
            size_t n;
            uint8_t *icc = image_read_file(argv[i + 1], 1 << 22, &n);
            char why[96] = "";
            if (!icc || !colour_set_display(icc, n, why, sizeof(why)))
                rt_log("decode: the display profile won't do (%s)", icc ? why : "can't read it");
            rt_free(icc);
        }
    }
    size_t size;
    uint8_t *data = NULL, *px = NULL;
    uint32_t w = 0, h = 0;
    int depth = 8;
    char err[160] = "", format[64] = "";
    bool viewer = false;
    for (int i = 4; i < argc; i++)
        viewer |= eq(argv[i], L"--viewer");
    if (viewer) { // as the picture viewer loads it: ours where we have a decoder, else Windows'; straight RGBA
        Image im;
        const char *decoder = "";
        CoInitializeEx(NULL, COINIT_MULTITHREADED); // (Windows' decoders are COM objects)
        if (!image_load_file(argv[2], 1u << 16, page, &im, format, sizeof(format), &decoder, err, sizeof(err), NULL)
            || !im.pixels || !(px = rt_alloc((size_t)im.width * im.height * 4))) {
            rt_log("decode: %ls: %s", argv[2], err[0] ? err : "no 8-bit pixels");
            image_free(&im);
            return 1;
        }
        w = im.width, h = im.height;
        for (size_t i = 0; i < (size_t)w * h; i++) {
            uint32_t p = im.pixels[i], a = p >> 24;
            uint32_t b = p & 255, g = (p >> 8) & 255, r = (p >> 16) & 255;
            if (a && a < 255)
                r = (r * 255 + a / 2) / a, g = (g * 255 + a / 2) / a, b = (b * 255 + a / 2) / a;
            px[4 * i] = (uint8_t)r, px[4 * i + 1] = (uint8_t)g, px[4 * i + 2] = (uint8_t)b, px[4 * i + 3] = (uint8_t)a;
        }
        rt_log("decode: decoded by %s", decoder);
        image_free(&im);
    } else if (!(data = image_read_file(argv[2], (size_t)1 << 30, &size))
               || !image_decode_ours(data, size, page, mode, &px, &w, &h, &depth, format, sizeof(format), err,
                                     sizeof(err))) {
        rt_log("decode: %ls: %s", argv[2], data ? err : "can't read it");
        rt_free(data);
        return 1;
    }
    HANDLE f = CreateFileW(argv[3], GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    uint32_t head[3] = { w, h, (uint32_t)depth };
    size_t n = (size_t)w * h * 4 * (size_t)((depth < 0 ? -depth : depth) / 8);
    DWORD put = 0;
    bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, head, sizeof(head), &put, NULL)
           && WriteFile(f, px, (DWORD)n, &put, NULL) && put == n;
    if (f != INVALID_HANDLE_VALUE)
        CloseHandle(f);
    rt_log("decode: %s, %ux%u, %d-bit", format, w, h, depth);
    rt_free(px);
    rt_free(data);
    return ok ? 0 : 1;
}

// gvg --icc PROFILE IN OUT: IN u32 count, then count x the profile's channels float32 (0..1); OUT u32 channels, then
// count x 3 float32 PCS (D50 XYZ) and count x 3 float32 sRGB (0..1)
int icc_main(int argc, wchar_t **argv)
{
    if (argc < 5)
        return 2;
    size_t pn, in_n;
    uint8_t *icc = image_read_file(argv[2], 1 << 24, &pn), *in = image_read_file(argv[3], 1 << 28, &in_n);
    if (!icc || !in || in_n < 4) {
        rt_free(icc), rt_free(in);
        return 1;
    }
    uint32_t count;
    memcpy(&count, in, 4);
    float *xyz = rt_alloc((size_t)count * 12 + 4), *rgb = rt_alloc((size_t)count * 12 + 4);
    int channels = 0;
    bool ok = xyz && rgb && icc_eval(icc, pn, (const float *)(in + 4), (int)count, xyz, rgb, &channels);
    if (ok) {
        HANDLE f = CreateFileW(argv[4], GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        uint32_t ch = (uint32_t)channels;
        DWORD put;
        ok = f != INVALID_HANDLE_VALUE && WriteFile(f, &ch, 4, &put, NULL) && WriteFile(f, xyz, count * 12, &put, NULL)
          && WriteFile(f, rgb, count * 12, &put, NULL);
        if (f != INVALID_HANDLE_VALUE)
            CloseHandle(f);
    } else {
        rt_log("icc: %ls: a profile we can't use", argv[2]);
    }
    rt_free(xyz), rt_free(rgb), rt_free(icc), rt_free(in);
    return ok ? 0 : 1;
}

int compare_image_main(int argc, wchar_t **argv)
{
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    int bad = 0, files = 0;
    for (int i = 2; i < argc; i++) {
        if (eq(argv[i], L"--box"))
            jpeg_smooth_upsampling = false;
        if (eq(argv[i], L"--cosited"))
            heif_chroma_cosited = true;
    }
    for (int i = 2; i < argc; i++, files++) {
        if (eq(argv[i], L"--box") || eq(argv[i], L"--cosited")) {
            files--;
            continue;
        }
        size_t size;
        uint8_t *data = image_read_file(argv[i], (size_t)1 << 30, &size);
        const wchar_t *name = rt_path_filename(argv[i]);
        if (!data) {
            rt_log("image %ls: can't read it", name);
            bad++;
            continue;
        }
        if (jpeg_is(data, size)) {
            bad += !compare_jpeg(name, data, size);
            rt_free(data);
            continue;
        }
        if (size >= 6 && !memcmp(data, "GIF8", 4)) {
            bad += !compare_gif(name, data, size);
            rt_free(data);
            continue;
        }
        if (size >= 12 && !memcmp(data, "RIFF", 4) && !memcmp(data + 8, "WEBP", 4)) {
            bad += !compare_webp(name, data, size);
            rt_free(data);
            continue;
        }
        if (heif_is(data, size)) {
            bad += !compare_heif(name, data, size);
            rt_free(data);
            continue;
        }
        if (bmp_is(data, size) || ico_is(data, size) || tiff_is(data, size)) {
            bad += !compare_generic(name, data, size);
            rt_free(data);
            continue;
        }
        PngImage ours;
        char err[160] = "", native[64] = "";
        uint16_t *ref = NULL;
        uint32_t w = 0, h = 0;
        bool ok_ours = png_decode(data, size, &ours, err, sizeof(err));
        bool ok_ref = image_decode_wic_rgba64(data, size, &ref, &w, &h, native, sizeof(native));
        if (!ok_ours || !ok_ref) {
            if (ok_ours != ok_ref)
                bad++;
            rt_log("image %ls: %s%s%s", name, ok_ours ? "Windows refuses it" : "ours refuses it (",
                   ok_ours ? "" : err, ok_ours ? "" : ok_ref ? "); Windows decodes it" : "); so does Windows");
        } else if (ours.width != w || ours.height != h) {
            bad++;
            rt_log("image %ls: sizes differ: ours %ux%u, Windows %ux%u", name, ours.width, ours.height, w, h);
        } else {
            size_t n = (size_t)w * h * 4, differ = 0, first = 0;
            unsigned fo = 0, fr = 0;
            const uint16_t *o16 = ours.pixels;
            const uint8_t *o8 = ours.pixels;
            for (size_t k = 0; k < n; k++) {
                unsigned o = ours.depth == 16 ? o16[k] : o8[k] * 257u;
                // the colour of a pixel both make fully transparent is no matter (Windows' is black for grey
                // pictures with a transparent level, which it turns into palette pictures)
                size_t alpha = k | 3;
                if (k % 4 != 3 && !ref[alpha] && !(ours.depth == 16 ? o16[alpha] : o8[alpha]))
                    continue;
                if (o != ref[k] && !differ++)
                    first = k, fo = o, fr = ref[k];
            }
            if (differ) {
                bad++;
                rt_log("image %ls: %zu of %zu samples differ (%s, Windows' %s); first at (%zu, %zu) %c: ours %u, "
                       "Windows %u", name, differ, n, ours.damaged ? "damaged" : "intact", native, first / 4 % w,
                       first / 4 / w, "RGBA"[first % 4], fo, fr);
            } else {
                rt_log("image %ls: identical, %ux%u, %d-bit type %d%s (Windows' %s)%s", name, w, h, ours.bit_depth,
                       ours.color_type, ours.interlaced ? " interlaced" : "", native, ours.damaged ? ", damaged" : "");
            }
        }
        png_free(&ours);
        rt_free(ref);
        rt_free(data);
    }
    rt_log("%d of %d pictures differ", bad, files);
    CoUninitialize();
    return bad ? 1 : 0;
}

// gvg --heif-yuv IN OUT: the HEIF's primary picture as decoded (heif_primary_planes' layout); for a WebP, its first
// frame's VP8 planes (webp_frame_yuv's)
int heif_yuv_main(int argc, wchar_t **argv)
{
    if (argc < 4)
        return 2;
    size_t size, len;
    uint8_t *data = image_read_file(argv[2], (size_t)1 << 30, &size), *yuv = NULL;
    char err[160] = "";
    bool got = false;
    if (data && size >= 12 && !memcmp(data, "RIFF", 4)) {
        WebP *w = webp_open(data, size, err, sizeof(err));
        got = w && webp_frame_yuv(w, 0, &yuv, &len);
        if (w && !got)
            rt_strcpy(err, sizeof(err), "not a lossy frame");
        webp_close(w);
    } else if (data) {
        got = heif_primary_planes(data, size, &yuv, &len, err, sizeof(err));
    }
    if (!got) {
        rt_log("heif-yuv: %ls: %s", argv[2], data ? err : "can't read it");
        rt_free(data);
        return 1;
    }
    HANDLE f = CreateFileW(argv[3], GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD put = 0;
    bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, yuv, (DWORD)len, &put, NULL) && put == len;
    if (f != INVALID_HANDLE_VALUE)
        CloseHandle(f);
    rt_free(yuv);
    rt_free(data);
    return ok ? 0 : 1;
}

// gvg --jpeg-coefs IN.jpg OUT.coef: the quantized coefficients our JPEG decoder's entropy decoding gives
// (jpeg_coefficients' layout), to compare with what a test encoder wrote
int jpeg_coefs_main(int argc, wchar_t **argv)
{
    if (argc < 4) {
        rt_log("usage: gvg --jpeg-coefs IN.jpg OUT.coef");
        return 2;
    }
    size_t size, len;
    uint8_t *data = image_read_file(argv[2], (size_t)1 << 30, &size), *coefs;
    char err[160] = "";
    if (!data || !jpeg_coefficients(data, size, &coefs, &len, err, sizeof(err))) {
        rt_log("jpeg-coefs: %ls: %s", argv[2], data ? err : "can't read it");
        rt_free(data);
        return 1;
    }
    HANDLE f = CreateFileW(argv[3], GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD put = 0;
    bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, coefs, (DWORD)len, &put, NULL) && put == len;
    if (f != INVALID_HANDLE_VALUE)
        CloseHandle(f);
    rt_free(coefs);
    rt_free(data);
    return ok ? 0 : 1;
}

static int64_t parse_seconds(const wchar_t *s)
{
    int64_t whole = 0, frac = 0, scale = HNS_PER_SEC;
    while (*s >= L'0' && *s <= L'9')
        whole = whole * 10 + (*s++ - L'0');
    if (*s == L'.')
        for (s++; *s >= L'0' && *s <= L'9' && scale > 1; s++)
            frac += (*s - L'0') * (scale /= 10);
    return whole * HNS_PER_SEC + frac;
}

static bool eq(const wchar_t *a, const wchar_t *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

// Compare one plane; report the first difference and count differing blocks.
// Sample (x, y) of a plane of bytes (bps 1) or 16-bit words (bps 2, P010).
static int sample_at(const uint8_t *p, int pitch, int x, int y, int bps)
{
    const uint8_t *s = p + (size_t)y * pitch + (size_t)x * bps;
    return bps == 1 ? s[0] : s[0] | s[1] << 8;
}

// 10 log10(x) without a math library: log2 through the exponent, then a series.
static double ten_log10(double x)
{
    if (x <= 0)
        return -999;
    int e2 = 0;
    while (x >= 2) {
        x /= 2;
        e2++;
    }
    while (x < 1) {
        x *= 2;
        e2--;
    }
    double y = (x - 1) / (x + 1), y2 = y * y, ln = 0, term = y;
    for (int k = 1; k < 60; k += 2) {
        ln += term / k;
        term *= y2;
    }
    return 10 * (e2 * 0.30102999566398120 + 2 * ln / 2.30258509299404568);
}

// PSNR of plane b against a (99 if identical), and the largest difference:
// for decoders whose output may differ within a tolerance (MPEG-2's IDCT).
static double plane_psnr(const uint8_t *a, int apitch, const uint8_t *b, int bpitch, int w, int h, int bps,
                         int *max_diff)
{
    double sum = 0, peak = bps == 1 ? 255.0 : 65535.0;
    int worst = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int d = sample_at(a, apitch, x, y, bps) - sample_at(b, bpitch, x, y, bps);
            if (d < 0)
                d = -d;
            if (d > worst)
                worst = d;
            sum += (double)d * d;
        }
    *max_diff = worst;
    if (!sum)
        return 99;
    return ten_log10(peak * peak * w * h / sum);
}

static int compare_plane(const char *name, const uint8_t *a, int apitch, const uint8_t *b, int bpitch, int w, int h,
                         int block, int bps)
{
    int first_x = -1, first_y = -1, bad_blocks = 0, bw = (w + block - 1) / block, bh = (h + block - 1) / block;
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++) {
            bool bad = false;
            for (int y = by * block; y < RT_MIN((by + 1) * block, h) && !bad; y++)
                for (int x = bx * block; x < RT_MIN((bx + 1) * block, w); x++)
                    if (sample_at(a, apitch, x, y, bps) != sample_at(b, bpitch, x, y, bps)) {
                        bad = true;
                        if (first_x < 0 || y < first_y || (y == first_y && x < first_x)) {
                            first_x = x;
                            first_y = y;
                        }
                        break;
                    }
            bad_blocks += bad;
        }
    }
    if (bad_blocks) {
        rt_log("    %s: %d of %d blocks differ; first at (%d, %d): ref %u test %u", name, bad_blocks, bw * bh, first_x,
               first_y, sample_at(a, apitch, first_x, first_y, bps), sample_at(b, bpitch, first_x, first_y, bps));
        // ref - test around the first difference, on the 8x8 grid ('.' = equal)
        int x0 = RT_MAX(0, (first_x & ~7) - 8), y0 = RT_MAX(0, (first_y & ~7) - 8);
        for (int y = y0; y < RT_MIN(y0 + 24, h); y++) {
            char line[200];
            int n = rt_snprintf(line, sizeof(line), "      %4d:", y);
            for (int x = x0; x < RT_MIN(x0 + 24, w) && n < 190; x++) {
                int diff = sample_at(a, apitch, x, y, bps) - sample_at(b, bpitch, x, y, bps);
                if ((x & 7) == 0)
                    line[n++] = ' ';
                if (!diff)
                    n += rt_snprintf(line + n, sizeof(line) - (size_t)n, "  .");
                else
                    n += rt_snprintf(line + n, sizeof(line) - (size_t)n, "%3d", RT_CLAMP(diff, -99, 99));
            }
            rt_log("%s", line);
        }
    }
    return bad_blocks;
}

// Sampling profiler: while the tested decoder runs, another thread samples
// the instruction pointer of the decoding thread. Offsets from the image
// base are written to a file; build/gvg.map turns them into functions.
#define MAX_SAMPLES (1 << 20)
static HANDLE prof_target;
static volatile LONG prof_active, prof_stop;
static uint32_t *prof_samples;
static volatile LONG prof_count;

static DWORD WINAPI sampler_main(void *arg)
{
    uintptr_t base = (uintptr_t)GetModuleHandleW(NULL);
    LARGE_INTEGER freq, now, next;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&next);
    while (!prof_stop) {
        next.QuadPart += freq.QuadPart / 4000; // 4 kHz
        do
            QueryPerformanceCounter(&now);
        while (now.QuadPart < next.QuadPart);
        if (!prof_active || prof_count >= MAX_SAMPLES)
            continue;
        if (SuspendThread(prof_target) == (DWORD)-1)
            continue;
        CONTEXT ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(prof_target, &ctx) && prof_active)
            prof_samples[prof_count++] = (uint32_t)(ctx.Rip - base);
        ResumeThread(prof_target);
    }
    (void)arg;
    return 0;
}

// Stop the sampler and write its samples.
static void finish_profile(HANDLE sampler, const wchar_t *out)
{
    if (!sampler)
        return;
    prof_stop = 1;
    WaitForSingleObject(sampler, INFINITE);
    CloseHandle(sampler);
    CloseHandle(prof_target);
    HANDLE file = CreateFileW(out, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD written;
        WriteFile(file, prof_samples, (DWORD)(prof_count * sizeof(uint32_t)), &written, NULL);
        CloseHandle(file);
    }
    rt_log("profile: %ld samples written", (long)prof_count);
    rt_free(prof_samples);
}

// Our native decoders: whichever recognises the file.
static MediaStatus open_ours(const wchar_t *path, ID3D11Device *dev, bool hw, VideoSource **out, char *err,
                             size_t errcap)
{
    MediaStatus st = hevc_open_video(path, dev, hw, out, err, errcap);
    if (st == MEDIA_UNSUPPORTED && !err[0])
        st = h264_open_video(path, dev, hw, out, err, errcap);
    if (st == MEDIA_UNSUPPORTED && !err[0])
        st = vp9_open_video(path, dev, hw, out, err, errcap);
    if (st == MEDIA_UNSUPPORTED && !err[0])
        st = vp8_open_video(path, dev, hw, out, err, errcap);
    if (st == MEDIA_UNSUPPORTED && !err[0])
        st = av1_open_video(path, dev, hw, out, err, errcap);
    if (st == MEDIA_UNSUPPORTED && !err[0])
        st = mpeg2_open_video(path, dev, hw, out, err, errcap);
    if (st == MEDIA_UNSUPPORTED && !err[0]) {
        vc1_native_interlace = true; // (ours as it is, even where the player would leave a stream to Media Foundation)
        st = vc1_open_video(path, dev, hw, out, err, errcap);
    }
    if (st == MEDIA_UNSUPPORTED && !err[0])
        st = wmv8_open_video(path, dev, hw, out, err, errcap);
    if (st == MEDIA_UNSUPPORTED && !err[0])
        st = h263_open_video(path, dev, hw, out, err, errcap);
    if (st == MEDIA_UNSUPPORTED && !err[0])
        st = mpeg4_open_video(path, dev, hw, out, err, errcap);
    if (st == MEDIA_UNSUPPORTED && !err[0])
        st = mjpeg_open_video(path, dev, hw, out, err, errcap);
    if (st == MEDIA_UNSUPPORTED && !err[0])
        st = theora_open_video(path, dev, hw, out, err, errcap);
    if (st == MEDIA_UNSUPPORTED && !err[0])
        st = dv_open_video(path, dev, hw, out, err, errcap);
    if (st == MEDIA_UNSUPPORTED && !err[0])
        st = vc3_open_video(path, dev, hw, out, err, errcap);
    if (st == MEDIA_UNSUPPORTED && !err[0])
        st = prores_open_video(path, dev, hw, out, err, errcap);
    if (st != MEDIA_OK && !err[0]) { // no decoder took it: what our demuxers make of it, as the player says
        Demux *d;
        char why[160];
        if (demux_open(&d, path, DEMUX_VIDEO, why, sizeof(why))) {
            char name[48];
            demux_codec_label(&demux_track(d)->list[demux_track(d)->index], name, sizeof(name));
            rt_snprintf(err, errcap, "%s video isn't one GVG decodes", name);
            demux_close(d);
        } else {
            rt_strcpy(err, errcap, why);
        }
    }
    return st;
}

// A decoded frame's visible NV12 planes in system memory.
typedef struct Planes {
    const uint8_t *y, *uv;
    int ypitch, uvpitch;
    int w, h;
    int bps; // bytes per sample: 2 for P010
} Planes;

typedef struct Side {
    const char *name;
    VideoSource *src;
    ID3D11Texture2D *staging;
    bool mapped;
} Side;

static bool map_frame(ID3D11Device *dev, ID3D11DeviceContext *ctx, Side *side, const VideoFrame *f, Planes *p)
{
    const VideoFormat *fmt = &f->format;
    p->w = (int)fmt->crop_w;
    p->h = (int)fmt->crop_h;
    p->bps = fmt->pixfmt == PIXFMT_P010 ? 2 : 1;
    if (!f->texture) {
        p->y = f->plane[0] + (size_t)fmt->crop_y * f->pitch[0] + (size_t)fmt->crop_x * p->bps;
        // (an odd crop_x, as Theora's picture regions can have: the chroma pair it falls in)
        p->uv = f->plane[1] + (size_t)(fmt->crop_y / 2) * f->pitch[1] + (size_t)(fmt->crop_x / 2 * 2) * p->bps;
        p->ypitch = f->pitch[0];
        p->uvpitch = f->pitch[1];
        return true;
    }
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D_GetDesc(f->texture, &td);
    if (side->staging) {
        D3D11_TEXTURE2D_DESC sd;
        ID3D11Texture2D_GetDesc(side->staging, &sd);
        if (sd.Width != td.Width || sd.Height != td.Height || sd.Format != td.Format)
            SAFE_RELEASE(side->staging);
    }
    if (!side->staging) {
        td.ArraySize = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        td.MiscFlags = 0;
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &side->staging))) {
            rt_log("cannot create staging texture");
            return false;
        }
    }
    D3D11_BOX box = { 0, 0, 0, fmt->width, fmt->height, 1 };
    ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)side->staging, 0, 0, 0, 0,
                                              (ID3D11Resource *)f->texture, f->subresource, &box);
    D3D11_MAPPED_SUBRESOURCE map;
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)side->staging, 0, D3D11_MAP_READ, 0, &map))) {
        rt_log("cannot map staging texture");
        return false;
    }
    side->mapped = true;
    const uint8_t *base = map.pData;
    p->ypitch = p->uvpitch = (int)map.RowPitch;
    p->y = base + (size_t)fmt->crop_y * map.RowPitch + (size_t)fmt->crop_x * p->bps;
    p->uv = base + (size_t)map.RowPitch * td.Height + (size_t)(fmt->crop_y / 2) * map.RowPitch +
            (size_t)(fmt->crop_x / 2 * 2) * p->bps;
    return true;
}

static void unmap_frame(ID3D11DeviceContext *ctx, Side *side)
{
    if (side->mapped)
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)side->staging, 0);
    side->mapped = false;
}

// Speed of the tested decoder alone: frames per second of wall-clock time.
static int bench(VideoSource *src, int frames)
{
    int decoded = 0;
    int64_t t0 = rt_now_hns();
    for (; decoded < frames; decoded++) {
        VideoFrame f;
        if (src->vt->read(src, &f) != MEDIA_OK)
            break;
        src->vt->release(src, &f);
    }
    int64_t t = rt_now_hns() - t0;
    rt_log("%d frames decoded in %.2f s: %.1f fps", decoded, (double)t / HNS_PER_SEC,
           t ? decoded * (double)HNS_PER_SEC / (double)t : 0.0);
    return 0;
}

// Our decoder's frames as raw I420 (see --yuv above); with no_crop whole, not
// cut to the conformance window (as decoded picture hashes cover them).
static int dump_yuv(ID3D11Device *dev, ID3D11DeviceContext *ctx, Side *side, int frames, const wchar_t *path, bool no_crop)
{
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        rt_log("cannot create %ls", path);
        return 2;
    }
    uint8_t *buf = NULL;
    size_t cap = 0;
    int n = 0;
    for (; n < frames; n++) {
        VideoFrame f;
        if (side->src->vt->read(side->src, &f) != MEDIA_OK)
            break;
        if (!n) // (what tests of the pixels' shape and the window's size look for)
            rt_log("yuv: first picture %ux%u, pixel aspect %u:%u, display %ux%u",
                   f.format.crop_w ? f.format.crop_w : f.format.width, f.format.crop_h ? f.format.crop_h : f.format.height,
                   f.format.par_num, f.format.par_den, side->src->display_width, side->src->display_height);
        if (no_crop) {
            f.format.crop_x = f.format.crop_y = 0;
            f.format.crop_w = f.format.width;
            f.format.crop_h = f.format.height;
        }
        if (f.full[0]) { // the decoder's own 4:2:2 or 4:4:4 planes, or 4:0:0's luma
            bool c444 = f.full_chroma == 3, mono = f.full_chroma == 0;
            int w = (int)f.format.crop_w, h = (int)f.format.crop_h, bps = f.full_bps, cw = c444 ? w : (w + 1) / 2;
            size_t size = 12 + ((size_t)w * h + (mono ? 0 : 2 * (size_t)cw * h)) * bps;
            if (size > cap) {
                rt_free(buf);
                cap = size;
                if (!(buf = rt_alloc(cap))) {
                    side->src->vt->release(side->src, &f);
                    break;
                }
            }
            uint32_t head[3] = { (uint32_t)w, (uint32_t)h, (uint32_t)bps | (uint32_t)(mono ? 4 : f.full_chroma) << 16 };
            memcpy(buf, head, 12);
            uint8_t *o = buf + 12;
            for (int c = 0; c < (mono ? 1 : 3); c++) {
                int pw = c ? cw : w, x0 = c && !c444 ? (int)f.format.crop_x / 2 : (int)f.format.crop_x;
                for (int y = 0; y < h; y++) {
                    memcpy(o, f.full[c] + (size_t)(f.format.crop_y + y) * f.full_pitch[c] + (size_t)x0 * bps, (size_t)pw * bps);
                    o += (size_t)pw * bps;
                }
            }
            DWORD written;
            WriteFile(file, buf, (DWORD)size, &written, NULL);
            side->src->vt->release(side->src, &f);
            continue;
        }
        Planes p;
        if (!map_frame(dev, ctx, side, &f, &p)) {
            side->src->vt->release(side->src, &f);
            break;
        }
        int bps = f.format.pixfmt == PIXFMT_P010 ? 2 : 1, cw = (p.w + 1) / 2, ch = (p.h + 1) / 2;
        // P010 keeps the samples in the top bits: back to their own depths
        int ys = 16 - (f.format.depth[0] ? f.format.depth[0] : 10), cs = 16 - (f.format.depth[1] ? f.format.depth[1] : 10);
        size_t size = 12 + ((size_t)p.w * p.h + 2 * (size_t)cw * ch) * bps;
        if (size > cap) {
            rt_free(buf);
            cap = size;
            if (!(buf = rt_alloc(cap))) {
                unmap_frame(ctx, side);
                side->src->vt->release(side->src, &f);
                break;
            }
        }
        uint32_t head[3] = { (uint32_t)p.w, (uint32_t)p.h, (uint32_t)bps };
        memcpy(buf, head, 12);
        uint8_t *o = buf + 12;
        for (int y = 0; y < p.h; y++) {
            const uint8_t *row = p.y + (size_t)y * p.ypitch;
            if (bps == 1) {
                memcpy(o, row, (size_t)p.w);
                o += p.w;
            } else {
                for (int x = 0; x < p.w; x++) {
                    uint16_t v = (uint16_t)((row[2 * x] | row[2 * x + 1] << 8) >> ys);
                    *o++ = (uint8_t)v;
                    *o++ = (uint8_t)(v >> 8);
                }
            }
        }
        for (int plane = 0; plane < 2; plane++) {
            for (int y = 0; y < ch; y++) {
                const uint8_t *row = p.uv + (size_t)y * p.uvpitch;
                for (int x = 0; x < cw; x++) {
                    if (bps == 1) {
                        *o++ = row[2 * x + plane];
                    } else {
                        const uint8_t *s = row + 4 * x + 2 * plane;
                        uint16_t v = (uint16_t)((s[0] | s[1] << 8) >> cs);
                        *o++ = (uint8_t)v;
                        *o++ = (uint8_t)(v >> 8);
                    }
                }
            }
        }
        DWORD written;
        WriteFile(file, buf, (DWORD)size, &written, NULL);
        unmap_frame(ctx, side);
        side->src->vt->release(side->src, &f);
    }
    rt_free(buf);
    CloseHandle(file);
    rt_log("%d frames written", n);
    return 0;
}

typedef struct Options {
    const wchar_t *path, *profile_out, *dump, *list, *ref_path, *yuv, *ref_yuv;
    int frames;
    int64_t start;
    int track; // --track N: the N'th audio track (0-based here; -1 the default one)
    bool keep_going, bench, ref_mf, audio, software, no_crop;
    bool container_crop; // --container-crop: the container's crop too, as the player shows it
    bool ref_mf_sw; // --ref mf-sw: Media Foundation without the GPU
} Options;

// All decoded audio of a source, from the first chunk's time.
typedef struct Pcm {
    float *data; // interleaved
    size_t frames, cap;
    int channels, rate;
    int64_t first_pts;
    int64_t decode_time;
} Pcm;

static bool read_pcm(AudioSource *src, Pcm *p, int64_t seconds)
{
    const WAVEFORMATEX *w = src->format;
    int tag = w->wFormatTag, bytes = w->nChannels ? w->nBlockAlign / w->nChannels : 0; // one sample's container
    if (tag == WAVE_FORMAT_EXTENSIBLE && w->cbSize >= 22)
        tag = (int)((const WAVEFORMATEXTENSIBLE *)w)->SubFormat.Data1; // WAVE_FORMAT_PCM or _IEEE_FLOAT
    bool is_float = tag == WAVE_FORMAT_IEEE_FLOAT && bytes == 4;
    if (!is_float && !(tag == WAVE_FORMAT_PCM && bytes >= 1 && bytes <= 4)) {
        rt_log("%s: output is neither float nor integer PCM", src->backend);
        return false;
    }
    p->channels = w->nChannels;
    p->rate = (int)w->nSamplesPerSec;
    size_t want = (size_t)(seconds * p->rate);
    bool first = true;
    while (p->frames < want) {
        AudioChunk c;
        int64_t t0 = rt_now_hns();
        MediaStatus st = src->vt->read(src, &c);
        p->decode_time += rt_now_hns() - t0;
        if (st != MEDIA_OK)
            break;
        if (first) {
            p->first_pts = c.pts;
            first = false;
        }
        size_t n = c.size / ((size_t)bytes * (size_t)p->channels);
        if (p->frames + n > p->cap) {
            p->cap = (p->frames + n) * 2;
            p->data = rt_realloc(p->data, p->cap * (size_t)p->channels * sizeof(float));
        }
        float *dst = p->data + p->frames * (size_t)p->channels;
        if (is_float) {
            memcpy(dst, c.data, n * (size_t)p->channels * sizeof(float));
        } else { // integer PCM, MSB-aligned in its container (8-bit is unsigned)
            const uint8_t *q = c.data;
            for (size_t i = 0; i < n * (size_t)p->channels; i++, q += bytes) {
                int32_t v = 0;
                for (int k = 0; k < bytes; k++)
                    v |= (int32_t)((uint32_t)q[k] << (8 * (k + 4 - bytes)));
                if (bytes == 1)
                    v = (int32_t)((uint32_t)v ^ 0x80000000u);
                dst[i] = (float)((double)v / 2147483648.0);
            }
        }
        p->frames += n;
        src->vt->release(src, &c);
    }
    return true;
}

// Raw interleaved float32 to PREFIX + suffix, for offline analysis.
static void dump_pcm(const wchar_t *prefix, const wchar_t *suffix, const Pcm *pcm)
{
    wchar_t name[MAX_PATH];
    int n = 0;
    for (const wchar_t *p = prefix; *p && n < MAX_PATH - 16; p++)
        name[n++] = *p;
    for (const wchar_t *p = suffix; *p; p++)
        name[n++] = *p;
    name[n] = 0;
    HANDLE f = CreateFileW(name, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD wrote;
    if (f != INVALID_HANDLE_VALUE) {
        WriteFile(f, pcm->data, (DWORD)(pcm->frames * (size_t)pcm->channels * sizeof(float)), &wrote, NULL);
        CloseHandle(f);
    }
}

static int compare_audio(const Options *o)
{
    char err[200] = "";
    AudioSource *ours = NULL, *ref = NULL;
    silk_conceal_like_1_3 = true; // as Windows' Opus decoder does
    if (media_open_native_audio(o->path, o->track, &ours, err, sizeof(err)) != MEDIA_OK) {
        rt_log("our audio decoders can't decode this file %s", err);
        return 2;
    }
    if (mf_open_audio(o->ref_path ? o->ref_path : o->path, o->ref_path ? -1 : o->track, &ref, err, sizeof(err)) !=
        MEDIA_OK) {
        rt_log("Media Foundation audio unavailable: %s", err);
        if (o->dump) { // ours alone, for checks against a known original
            Pcm b = { 0 };
            if (o->start > 0)
                ours->vt->seek(ours, o->start);
            if (read_pcm(ours, &b, o->frames)) {
                dump_pcm(o->dump, L".ours.f32", &b);
                rt_log("ours only: %zu samples dumped", b.frames);
            }
            rt_free(b.data);
        }
        ours->vt->close(ours);
        return 2;
    }
    // After a seek ours is checked against Media Foundation's decode from the
    // start: MF restarts without the previous frame's overlap, so its first
    // frame after a seek fades in, while ours decodes a frame of pre-roll.
    if (o->start > 0)
        ours->vt->seek(ours, o->start);
    Pcm a = { 0 }, b = { 0 };
    int64_t seconds = o->frames, ref_seconds = seconds + (o->start + HNS_PER_SEC - 1) / HNS_PER_SEC + 1;
    HANDLE sampler = NULL;
    if (o->profile_out) { // sample our decoder while it reads
        prof_samples = rt_alloc(MAX_SAMPLES * sizeof(uint32_t));
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &prof_target, 0, FALSE,
                        DUPLICATE_SAME_ACCESS);
        sampler = CreateThread(NULL, 0, sampler_main, NULL, 0, NULL);
    }
    bool ref_ok = read_pcm(ref, &a, ref_seconds);
    prof_active = 1;
    bool ours_ok = read_pcm(ours, &b, seconds);
    prof_active = 0;
    if (sampler)
        finish_profile(sampler, o->profile_out);
    if (ref_ok && ours_ok && a.channels == b.channels && a.rate != b.rate) {
        // Media Foundation can take the rate from the container (type-1 DV AVI's DVINFO) and then change it with
        // the stream's: the samples are still comparable
        rt_log("the rates differ (ours %d Hz, Media Foundation %d Hz): the samples compared as they are", b.rate, a.rate);
        a.rate = b.rate;
    }
    if (!ref_ok || !ours_ok || a.channels != b.channels || a.rate != b.rate) {
        rt_log("the decoders disagree on the format");
        if (o->dump && b.frames)
            dump_pcm(o->dump, L".ours.f32", &b);
        return 2;
    }
    int ch = a.channels;
    if (o->dump) {
        dump_pcm(o->dump, L".ours.f32", &b);
        dump_pcm(o->dump, L".ref.f32", &a);
    }
    // Align by timestamps, then refine within a frame by matching the samples
    // where ours first has some signal (tracks can open with silence). Start
    // past the first Opus packet (up to 120 ms), which Media Foundation
    // decodes out of step with the rest (shifted by some dozens of samples).
    // Program streams have no agreed time base (ours counts from the earliest
    // timestamp), so offsets near 0, where both start on the same frame, are
    // tried too. Offsets go outward from each centre, and one further out
    // must match clearly better (half the error): a signal that repeats
    // frame by frame matches a frame away about as well.
    int64_t base = rt_muldiv64(b.first_pts - a.first_pts, a.rate, HNS_PER_SEC);
    int64_t best = base;
    double best_err = -1;
    size_t from = b.frames > 32768 ? 16384 : b.frames > 16384 ? 4096 : 0, need = RT_MIN(4096, b.frames / 2);
    while (from < b.frames && b.data[from * ch] < 1e-3f && b.data[from * ch] > -1e-3f)
        from++;
    if (from + 8192 > b.frames)
        from = b.frames > 16384 ? 4096 : 0;
    for (int64_t k = 0; k < 2 * 4097; k++) {
        int64_t d = (k % 4097 + 1) / 2, off = (k < 4097 ? base : 0) + (k % 2 ? d : -d);
        if (k >= 4097 && off >= base - 2048 && off <= base + 2048)
            continue;
        double e = 0;
        size_t n = 0;
        for (size_t i = from; i < from + 8192 && i < b.frames; i++) {
            int64_t j = (int64_t)i + off;
            if (j < 0 || j >= (int64_t)a.frames)
                continue;
            double d = (double)a.data[j * ch] - b.data[i * ch];
            e += d * d;
            n++;
        }
        if (n > need && (best_err < 0 || e < 0.5 * best_err)) {
            best_err = e;
            best = off;
        }
    }
    rt_log("ours starts %lld samples after Media Foundation by timestamp; best match at %lld", (long long)base,
           (long long)best);
    if (!b.frames) {
        rt_log("ours gave no samples");
        rt_free(a.data);
        ours->vt->close(ours);
        ref->vt->close(ref);
        return 1;
    }
    // Media Foundation's first Opus packet is out of step (see above): leave it out.
    size_t skip = !memcmp(ours->codec, "Opus", 5) && b.frames > 5760 ? 5760 : 0;
    if (skip)
        rt_log("the first %zu samples (120 ms) are left out", skip);
    size_t compared = 0;
    for (int c = 0; c < ch; c++) {
        double sig = 0, noise = 0, max_diff = 0;
        size_t worst = skip, off16 = 0;
        compared = 0;
        for (size_t i = skip; i < b.frames; i++) {
            int64_t j = (int64_t)i + best;
            if (j < 0 || j >= (int64_t)a.frames)
                continue;
            double x = a.data[j * ch + c], y = b.data[i * ch + c], d = x - y;
            sig += x * x;
            noise += d * d;
            // Against a 16-bit reference (Media Foundation's MP3 decoder):
            // ours clipped like it, then more than 2 LSB off.
            double yc = y > 1 ? 1 : y < -1 ? -1 : y, dc = x - yc;
            if (dc > 2.0 / 32768 || dc < -2.0 / 32768)
                off16++;
            if (d < 0)
                d = -d;
            if (d > max_diff) {
                max_diff = d;
                worst = i;
            }
            compared++;
        }
        // 10 log10(sig / noise) without a math library: log2 through the exponent and a series
        double ratio = noise > 0 ? sig / noise : 0;
        double db = 999;
        if (ratio > 0) {
            int e2 = 0;
            while (ratio >= 2) {
                ratio /= 2;
                e2++;
            }
            while (ratio < 1) {
                ratio *= 2;
                e2--;
            }
            double y = (ratio - 1) / (ratio + 1), y2 = y * y, ln = 0, term = y;
            for (int k = 1; k < 60; k += 2) {
                ln += term / k;
                term *= y2;
            }
            ln *= 2;
            db = 10 * (e2 * 0.30102999566398120 + ln / 2.30258509299404568);
        } else if (noise > 0) {
            db = -999;
        }
        int64_t wj = (int64_t)worst + best;
        float wa = wj >= 0 && wj < (int64_t)a.frames ? a.data[wj * ch + c] : 0;
        rt_log("channel %d: %zu samples, max difference %.8f (sample %zu: %.6f vs %.6f), SNR %.1f dB, "
               "%zu more than 2/32768 off after clipping", c, compared, max_diff, worst, b.data[worst * ch + c], wa,
               db, off16);
    }
    rt_log("audio: %zu vs %zu samples compared; our decoder %.0fx real time, Media Foundation %.0fx", b.frames,
           a.frames, b.decode_time ? (double)b.frames / b.rate * HNS_PER_SEC / (double)b.decode_time : 0.0,
           a.decode_time ? (double)a.frames / a.rate * HNS_PER_SEC / (double)a.decode_time : 0.0);
    rt_free(a.data);
    rt_free(b.data);
    ours->vt->close(ours);
    ref->vt->close(ref);
    return 0;
}

// --audio for every path (UTF-8, one per line) in a list file, in one
// process: batch runs over whole music libraries.
static int compare_audio_list(const Options *o)
{
    HANDLE f = CreateFileW(o->list, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    LARGE_INTEGER size;
    if (f == INVALID_HANDLE_VALUE || !GetFileSizeEx(f, &size) || size.QuadPart > (1 << 26)) {
        rt_log("cannot read %ls", o->list);
        return 2;
    }
    char *text = rt_alloc((size_t)size.QuadPart + 1);
    DWORD got = 0;
    ReadFile(f, text, (DWORD)size.QuadPart, &got, NULL);
    CloseHandle(f);
    text[got] = 0;
    int n = 0;
    for (char *line = text; *line;) {
        char *end = line;
        while (*end && *end != '\n')
            end++;
        char *next = *end ? end + 1 : end;
        while (end > line && (end[-1] == '\r' || end[-1] == ' '))
            end--;
        *end = 0;
        if (*line) {
            wchar_t path[MAX_PATH * 2];
            Options one = *o;
            rt_utf8_to_wide(line, path, (int)RT_COUNTOF(path));
            one.path = path;
            one.list = NULL;
            rt_log("=== file %d", ++n);
            compare_audio(&one);
        }
        line = next;
    }
    rt_free(text);
    rt_log("=== done, %d files", n);
    return 0;
}

static int run(const Options *o)
{
    HANDLE sampler = NULL;
    if (o->profile_out) {
        prof_samples = rt_alloc(MAX_SAMPLES * sizeof(uint32_t));
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &prof_target, 0, FALSE,
                        DUPLICATE_SAME_ACCESS);
        sampler = CreateThread(NULL, 0, sampler_main, NULL, 0, NULL);
    }
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    D3D_FEATURE_LEVEL fl;
    HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, NULL, 0,
                                   D3D11_SDK_VERSION, &dev, &fl, &ctx);
    if (FAILED(hr)) {
        rt_log("no D3D11 device: 0x%08lx", (unsigned long)hr);
        return 2;
    }
    ID3D10Multithread *mt = NULL;
    if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_ID3D10Multithread, (void **)&mt))) {
        ID3D10Multithread_SetMultithreadProtected(mt, TRUE);
        ID3D10Multithread_Release(mt);
    }

    char err[200] = "";
    Side ref = { "reference", NULL, NULL, false }, test = { "test", NULL, NULL, false };
    MediaStatus st;
    if ((o->ref_mf || o->yuv) && !o->software) { // Media Foundation vs our GPU path
        st = open_ours(o->path, dev, true, &test.src, err, sizeof(err)); // the GPU path where there is one
    } else { // our GPU path vs our software decoder
        st = open_ours(o->path, NULL, false, &test.src, err, sizeof(err));
    }
    if (st == MEDIA_OK && o->container_crop)
        media_container_crop(o->path, &test.src);
    if (st != MEDIA_OK) {
        rt_log("decoder to test unavailable: %s", err);
        return 2;
    }
    rt_log("test: %s", test.src->backend);
    if (o->start > 0)
        test.src->vt->seek(test.src, o->start);
    if (o->yuv) {
        int rc = dump_yuv(dev, ctx, &test, o->frames, o->yuv, o->no_crop);
        SAFE_RELEASE(test.staging);
        test.src->vt->close(test.src);
        return rc;
    }
    if (o->bench) {
        prof_active = 1;
        int rc = bench(test.src, o->frames);
        prof_active = 0;
        test.src->vt->close(test.src);
        finish_profile(sampler, o->profile_out);
        return rc;
    }
    // Against Media Foundation, the tested decoder's first frame first: Media Foundation is asked for P010 when it
    // is 10-bit (it gives NV12 otherwise), and its decoders' own post-filters are turned off.
    int64_t test_time = 0;
    VideoFrame first;
    MediaStatus first_st = MEDIA_OK;
    if (o->ref_mf) {
        int64_t t0 = rt_now_hns();
        prof_active = 1;
        first_st = test.src->vt->read(test.src, &first);
        prof_active = 0;
        test_time += rt_now_hns() - t0;
        mf_video_p010 = first_st == MEDIA_OK && first.format.pixfmt == PIXFMT_P010;
        mf_video_no_postprocess = true;
    }
    err[0] = 0;
    st = o->ref_mf ? mf_open_video(o->path, o->ref_mf_sw ? NULL : dev, !o->ref_mf_sw, &ref.src, err, sizeof(err))
                   : open_ours(o->path, dev, true, &ref.src, err, sizeof(err));
    if (st != MEDIA_OK || (!o->ref_mf && !ref.src->hardware)) {
        rt_log("reference decoder unavailable: %s", err);
        return 2;
    }
    rt_log("reference: %s", ref.src->backend);
    if (o->start > 0)
        ref.src->vt->seek(ref.src, o->start);
    if (o->ref_yuv) { // the reference's frames instead, as --yuv writes ours
        if (o->ref_mf && first_st == MEDIA_OK)
            test.src->vt->release(test.src, &first);
        int rc = dump_yuv(dev, ctx, &ref, o->frames, o->ref_yuv, o->no_crop);
        unmap_frame(ctx, &ref);
        SAFE_RELEASE(ref.staging);
        ref.src->vt->close(ref.src);
        test.src->vt->close(test.src);
        return rc;
    }

    int total_bad = 0, compared = 0, worst_diff = 0;
    double lowest_psnr = 99;
    for (int i = 0; i < o->frames; i++) {
        VideoFrame a, b;
        if (ref.src->vt->read(ref.src, &a) != MEDIA_OK) {
            if (i == 0 && o->ref_mf && first_st == MEDIA_OK)
                test.src->vt->release(test.src, &first);
            break;
        }
        if (i == 0 && o->ref_mf) {
            st = first_st;
            b = first;
        } else {
            int64_t t0 = rt_now_hns();
            prof_active = 1;
            st = test.src->vt->read(test.src, &b);
            prof_active = 0;
            test_time += rt_now_hns() - t0;
        }
        if (st != MEDIA_OK) {
            rt_log("frame %d: the tested decoder stopped (%d)", i, (int)st);
            ref.src->vt->release(ref.src, &a);
            total_bad++;
            break;
        }
        // After a seek, a decoder may leave out the frames between the key
        // frame and the target: skip the reference's up to the same one.
        int skipped = 0;
        bool ref_ended = false;
        while (i == 0 && o->start > 0 && a.pts + a.duration / 2 < b.pts && skipped < 1000) {
            ref.src->vt->release(ref.src, &a);
            if (ref.src->vt->read(ref.src, &a) != MEDIA_OK) {
                ref_ended = true;
                break;
            }
            skipped++;
        }
        if (ref_ended) {
            test.src->vt->release(test.src, &b);
            break;
        }
        if (skipped)
            rt_log("skipped the reference's first %d frames, before the tested decoder's first", skipped);
        Planes pa, pb;
        int bad = 0;
        if (map_frame(dev, ctx, &ref, &a, &pa) && map_frame(dev, ctx, &test, &b, &pb)) {
            if (pa.w != pb.w || pa.h != pb.h)
                rt_log("frame %d: visible sizes differ (%dx%d vs %dx%d)", i, pa.w, pa.h, pb.w, pb.h);
            int w = RT_MIN(pa.w, pb.w), h = RT_MIN(pa.h, pb.h);
            if (a.pts != b.pts)
                rt_log("frame %d: pts differ (ref %lld, test %lld)", i, (long long)a.pts, (long long)b.pts);
            if (pa.bps != pb.bps)
                rt_log("frame %d: sample sizes differ (%d vs %d bytes)", i, pa.bps, pb.bps);
            bad = compare_plane("Y ", pa.y, pa.ypitch, pb.y, pb.ypitch, w, h, 16, pb.bps);
            bad += compare_plane("UV", pa.uv, pa.uvpitch, pb.uv, pb.uvpitch, w, h / 2, 16, pb.bps);
            if (bad) {
                int dy, duv;
                double py = plane_psnr(pa.y, pa.ypitch, pb.y, pb.ypitch, w, h, pb.bps, &dy);
                double puv = plane_psnr(pa.uv, pa.uvpitch, pb.uv, pb.uvpitch, w, h / 2, pb.bps, &duv);
                rt_log("    PSNR Y %.1f dB (max difference %d), UV %.1f dB (max %d)", py, dy, puv, duv);
                lowest_psnr = RT_MIN(lowest_psnr, RT_MIN(py, puv));
                worst_diff = RT_MAX(worst_diff, RT_MAX(dy, duv));
            }
        } else {
            bad = 1;
        }
        unmap_frame(ctx, &ref);
        unmap_frame(ctx, &test);
        compared++;
        rt_log("frame %3d pts %8.3f: %s", i, (double)a.pts / HNS_PER_SEC, bad ? "MISMATCH" : "identical");
        ref.src->vt->release(ref.src, &a);
        test.src->vt->release(test.src, &b);
        if (bad) {
            total_bad++;
            if (!o->keep_going)
                break;
        }
    }
    rt_log("%d frames compared, %d differ; tested decoder %.1f fps", compared, total_bad,
           test_time ? compared * (double)HNS_PER_SEC / (double)test_time : 0.0);
    if (total_bad)
        rt_log("lowest PSNR %.1f dB, largest difference %d", lowest_psnr, worst_diff);
    finish_profile(sampler, o->profile_out);
    SAFE_RELEASE(ref.staging);
    SAFE_RELEASE(test.staging);
    ref.src->vt->close(ref.src);
    test.src->vt->close(test.src);
    SAFE_RELEASE(ctx);
    SAFE_RELEASE(dev);
    return total_bad ? 1 : 0;
}

// The GPU's video decoding profiles (D3D11_DECODER_PROFILE_*), by name where we know them.
static int list_gpu_profiles(void)
{
    static const struct {
        GUID id;
        const char *name;
    } known[] = {
        { { 0x1b81be68, 0xa0c7, 0x11d3, { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 } }, "H.264" },
        { { 0x5b11d51b, 0x2f4c, 0x4452, { 0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0 } }, "HEVC Main" },
        { { 0x107af0e0, 0xef1a, 0x4d19, { 0xab, 0xa8, 0x67, 0xa1, 0x63, 0x07, 0x3d, 0x13 } }, "HEVC Main 10" },
        { { 0x90b899ea, 0x3a62, 0x4705, { 0x88, 0xb3, 0x8d, 0xf0, 0x4b, 0x27, 0x44, 0xe7 } }, "VP8" },
        { { 0x463707f8, 0xa1d0, 0x4585, { 0x87, 0x6d, 0x83, 0xaa, 0x6d, 0x60, 0xb8, 0x9e } }, "VP9 profile 0" },
        { { 0xa4c749ef, 0x6ecf, 0x48aa, { 0x84, 0x48, 0x50, 0xa7, 0xa1, 0x16, 0x5f, 0xf7 } }, "VP9 profile 2 (10-bit)" },
        { { 0xb8be4ccb, 0xcf53, 0x46ba, { 0x8d, 0x59, 0xd6, 0xb8, 0xa6, 0xda, 0x5d, 0x2a } }, "AV1 profile 0" },
        { { 0xee27417f, 0x5e28, 0x4e65, { 0xbe, 0xea, 0x1d, 0x26, 0xb5, 0x08, 0xad, 0xc9 } }, "MPEG-2" },
        { { 0x1b81beA4, 0xa0c7, 0x11d3, { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 } }, "VC-1" },
    };
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    ID3D11VideoDevice *vdev = NULL;
    D3D_FEATURE_LEVEL fl;
    if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, NULL, 0,
                                 D3D11_SDK_VERSION, &dev, &fl, &ctx))
        || FAILED(ID3D11Device_QueryInterface(dev, &IID_ID3D11VideoDevice, (void **)&vdev))) {
        rt_log("no D3D11 video device");
        SAFE_RELEASE(ctx);
        SAFE_RELEASE(dev);
        return 2;
    }
    UINT count = ID3D11VideoDevice_GetVideoDecoderProfileCount(vdev);
    for (UINT i = 0; i < count; i++) {
        GUID g;
        if (FAILED(ID3D11VideoDevice_GetVideoDecoderProfile(vdev, i, &g)))
            continue;
        const char *name = "";
        for (size_t k = 0; k < RT_COUNTOF(known); k++)
            if (IsEqualGUID(&g, &known[k].id))
                name = known[k].name;
        BOOL nv12 = FALSE, p010 = FALSE;
        ID3D11VideoDevice_CheckVideoDecoderFormat(vdev, &g, DXGI_FORMAT_NV12, &nv12);
        ID3D11VideoDevice_CheckVideoDecoderFormat(vdev, &g, DXGI_FORMAT_P010, &p010);
        rt_log("%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x %-24s%s%s", (unsigned long)g.Data1, g.Data2, g.Data3,
               g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7], name,
               nv12 ? " NV12" : "", p010 ? " P010" : "");
    }
    SAFE_RELEASE(vdev);
    SAFE_RELEASE(ctx);
    SAFE_RELEASE(dev);
    return 0;
}

// --packets OUT: every packet our demuxer hands out, video then audio, one line
// each (index, size, time, key, FNV-1a of the bytes), for checking containers.
static int dump_packets(const wchar_t *path, const wchar_t *out)
{
    HANDLE f = CreateFileW(out, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return 2;
    char line[256];
    DWORD wrote;
    for (int kind = 0; kind < 2; kind++) {
        Demux *d = NULL;
        char err[200] = "";
        int n;
        if (!demux_open(&d, path, kind ? DEMUX_AUDIO : DEMUX_VIDEO, err, sizeof(err))) {
            n = rt_snprintf(line, sizeof(line), "%s none: %s\n", kind ? "audio" : "video", err);
            WriteFile(f, line, (DWORD)n, &wrote, NULL);
            continue;
        }
        const DemuxTrack *t = demux_track(d);
        uint64_t h = 0xcbf29ce484222325ull;
        for (uint32_t i = 0; i < t->config_size; i++)
            h = (h ^ t->config[i]) * 0x100000001b3ull;
        n = rt_snprintf(line, sizeof(line), "%s %s codec %08x duration %lld packets %u config %016llx\n", kind ? "audio" : "video",
                        demux_container(d), t->codec, (long long)t->duration, t->packet_count, (unsigned long long)h);
        WriteFile(f, line, (DWORD)n, &wrote, NULL);
        for (int i = 0; i < t->count; i++) { // the file's tracks of the kind
            const DemuxTrackInfo *e = &t->list[i];
            n = rt_snprintf(line, sizeof(line), "  %s%d: %08x %s%s%s, %d channels, %u Hz\n", i == t->index ? "*" : "", i + 1,
                            e->codec, e->codec_name, e->name[0] ? " - " : "", e->name, e->channels, e->sample_rate);
            WriteFile(f, line, (DWORD)n, &wrote, NULL);
        }
        DemuxPacket p;
        for (uint32_t i = 0; demux_read(d, &p); i++) {
            h = 0xcbf29ce484222325ull;
            for (uint32_t k = 0; k < p.size; k++)
                h = (h ^ p.data[k]) * 0x100000001b3ull;
            n = rt_snprintf(line, sizeof(line), "%c %u %u %lld %d %016llx\n", kind ? 'a' : 'v', i, p.size, (long long)p.pts,
                            p.sync ? 1 : 0, (unsigned long long)h);
            WriteFile(f, line, (DWORD)n, &wrote, NULL);
        }
        demux_close(d);
    }
    CloseHandle(f);
    return 0;
}

// argv[1] is "--compare".
int compare_main(int argc, wchar_t **argv)
{
    media_deinterlace = false; // the decoders' own pictures
    for (int i = 2; i < argc; i++)
        if (eq(argv[i], L"--gpu-profiles"))
            return list_gpu_profiles();
    for (int i = 2; i + 2 < argc; i++)
        if (eq(argv[i], L"--packets"))
            return dump_packets(argv[i + 2], argv[i + 1]);
    Options o = { NULL, NULL, NULL, NULL, NULL, NULL, NULL, 30, 0, -1, false, false, false, false, false, false, false, false };
    for (int i = 2; i < argc; i++) {
        if (eq(argv[i], L"--profile") && i + 1 < argc)
            o.profile_out = argv[++i];
        else if (eq(argv[i], L"--threads") && i + 1 < argc)
            media_decode_threads = (int)(parse_seconds(argv[++i]) / HNS_PER_SEC);
        else if (eq(argv[i], L"--frames") && i + 1 < argc)
            o.frames = (int)(parse_seconds(argv[++i]) / HNS_PER_SEC);
        else if (eq(argv[i], L"--start") && i + 1 < argc)
            o.start = parse_seconds(argv[++i]);
        else if (eq(argv[i], L"--track") && i + 1 < argc)
            o.track = (int)(parse_seconds(argv[++i]) / HNS_PER_SEC) - 1;
        else if (eq(argv[i], L"--ref") && i + 1 < argc) {
            i++;
            o.ref_mf = eq(argv[i], L"mf") || eq(argv[i], L"mf-sw");
            o.ref_mf_sw = eq(argv[i], L"mf-sw");
        }
        else if (eq(argv[i], L"--keep-going"))
            o.keep_going = true;
        else if (eq(argv[i], L"--bench"))
            o.bench = true;
        else if (eq(argv[i], L"--yuv") && i + 1 < argc) {
            o.yuv = argv[++i];
            av1_yuv_planes = true;
            vc3_yuv_planes = true;
            prores_yuv_planes = true;
        }
        else if (eq(argv[i], L"--ref-yuv") && i + 1 < argc)
            o.ref_yuv = argv[++i];
        else if (eq(argv[i], L"--audio"))
            o.audio = true;
        else if (eq(argv[i], L"--software"))
            o.software = true;
        else if (eq(argv[i], L"--no-crop"))
            o.no_crop = true;
        else if (eq(argv[i], L"--container-crop"))
            o.container_crop = true;
        else if (eq(argv[i], L"--16bit"))
            h264_sw_force_16bit = true;
        else if (eq(argv[i], L"--no-simd"))
            av1_set_cpu_flags_mask(0);
        else if (eq(argv[i], L"--gpu-dry-run"))
            av1_gpu_dry_run = true;
        else if (eq(argv[i], L"--no-grain"))
            av1_no_grain = true;
        else if (eq(argv[i], L"--all-layers"))
            av1_all_layers = true;
        else if (eq(argv[i], L"--dump") && i + 1 < argc)
            o.dump = argv[++i];
        else if (eq(argv[i], L"--list") && i + 1 < argc)
            o.list = argv[++i];
        else if (eq(argv[i], L"--ref-file") && i + 1 < argc)
            o.ref_path = argv[++i];
        else
            o.path = argv[i];
    }
    if (!o.path && !o.list) {
        rt_log("usage: gvg --compare FILE.mp4 [--ref mf|mf-sw] [--frames N] [--start SEC] [--keep-going] [--threads N] "
               "[--profile OUT.bin] [--bench] [--yuv OUT [--software] [--no-crop | --container-crop]] [--ref-yuv OUT] [--16bit] [--no-simd] [--gpu-dry-run] [--no-grain] [--all-layers] "
               "[--audio [--track N] [--dump PREFIX] [--ref-file FILE]] | "
               "--audio --list PATHS.txt | --packets OUT.txt FILE");
        return 2;
    }
    if (o.profile_out)
        media_decode_threads = 1;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    bool mf = media_startup();
    int rc = o.list ? compare_audio_list(&o) : o.audio ? compare_audio(&o) : run(&o);
    if (mf)
        media_shutdown();
    CoUninitialize();
    return rc;
}

// gvg --dds-gpu IN OUT: a DDS's first surface (block-compressed, or one of the float formats) as Direct3D 11's
// software rasterizer (WARP) reads it, for checking our decoder: u32 width, height, then float32 RGBA. sRGB formats
// are read as their UNORM ones (raw values); SNORM ones come as [-1, 1].
#include <d3d11.h>
#include <d3dcompiler.h>
int dds_gpu_main(int argc, wchar_t **argv)
{
    if (argc < 4)
        return 2;
    size_t size;
    uint8_t *d = image_read_file(argv[2], (size_t)1 << 30, &size);
    if (!d || size < 128 || memcmp(d, "DDS ", 4)) {
        rt_free(d);
        return 1;
    }
    uint32_t h, w, fmt = 0;
    memcpy(&h, d + 12, 4);
    memcpy(&w, d + 16, 4);
    size_t pos = 128;
    if (!memcmp(d + 84, "DX10", 4)) {
        memcpy(&fmt, d + 128, 4);
        pos = 148;
    } else {
        static const struct { const char cc[5]; uint32_t f; } cc[] = {
            { "DXT1", 71 }, { "DXT2", 74 }, { "DXT3", 74 }, { "DXT4", 77 }, { "DXT5", 77 }, { "BC4U", 80 },
            { "ATI1", 80 }, { "BC4S", 81 }, { "BC5U", 83 }, { "ATI2", 83 }, { "BC5S", 84 },
        };
        for (size_t i = 0; i < ARRAY_COUNT(cc); i++)
            if (!memcmp(d + 84, cc[i].cc, 4))
                fmt = cc[i].f;
        uint32_t code;
        memcpy(&code, d + 84, 4);
        if (code == 113)
            fmt = 10; // (the numeric D3DFMT codes for the float formats)
        else if (code == 116)
            fmt = 2;
    }
    switch (fmt) { // sRGB and typeless as UNORM
    case 72: case 70: fmt = 71; break;
    case 75: case 73: fmt = 74; break;
    case 78: case 76: fmt = 77; break;
    case 79: fmt = 80; break;
    case 82: fmt = 83; break;
    case 94: fmt = 95; break;
    case 99: case 97: fmt = 98; break;
    }
    UINT pitch, bpp = 0;
    bool block = (fmt >= 71 && fmt <= 84) || (fmt >= 95 && fmt <= 98);
    if (block)
        pitch = ((w + 3) / 4) * (fmt == 71 || fmt == 80 || fmt == 81 ? 8 : 16);
    else {
        bpp = fmt == 2 ? 16 : fmt == 10 ? 8 : fmt == 26 || fmt == 67 ? 4 : fmt == 54 ? 2 : 0;
        if (!bpp) {
            rt_log("dds-gpu: format %u isn't one this check takes", fmt);
            rt_free(d);
            return 1;
        }
        pitch = w * bpp;
    }
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    ID3D11Texture2D *tex = NULL, *rt = NULL, *stage = NULL;
    ID3D11ShaderResourceView *srv = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    ID3DBlob *vsb = NULL, *psb = NULL;
    int rc = 1;
    static const char src[] =
        "Texture2D t : register(t0);\n"
        "float4 vs(uint i : SV_VertexID) : SV_Position { float2 p = float2((i << 1) & 2, i & 2);"
        " return float4(p * float2(2, -2) + float2(-1, 1), 0, 1); }\n"
        "float4 ps(float4 p : SV_Position) : SV_Target { return t.Load(int3(p.xy, 0)); }\n";
    D3D11_TEXTURE2D_DESC td = { w, h, 1, 1, (DXGI_FORMAT)fmt, { 1, 0 }, D3D11_USAGE_IMMUTABLE,
                                D3D11_BIND_SHADER_RESOURCE, 0, 0 };
    D3D11_SUBRESOURCE_DATA init = { d + pos, pitch, 0 };
    D3D11_TEXTURE2D_DESC rd = { w, h, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, { 1, 0 }, D3D11_USAGE_DEFAULT,
                                D3D11_BIND_RENDER_TARGET, 0, 0 };
    D3D11_TEXTURE2D_DESC sd = rd;
    sd.Usage = D3D11_USAGE_STAGING, sd.BindFlags = 0, sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    size_t need = block ? (size_t)pitch * ((h + 3) / 4) : (size_t)pitch * h;
    if (pos + need > size) {
        rt_log("dds-gpu: the file is cut short");
        goto done;
    }
    if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &dev, NULL, &ctx))
        || FAILED(ID3D11Device_CreateTexture2D(dev, &td, &init, &tex))
        || FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)tex, NULL, &srv))
        || FAILED(ID3D11Device_CreateTexture2D(dev, &rd, NULL, &rt))
        || FAILED(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)rt, NULL, &rtv))
        || FAILED(ID3D11Device_CreateTexture2D(dev, &sd, NULL, &stage))
        || FAILED(D3DCompile(src, sizeof(src) - 1, "dds", NULL, NULL, "vs", "vs_4_0", 0, 0, &vsb, NULL))
        || FAILED(D3DCompile(src, sizeof(src) - 1, "dds", NULL, NULL, "ps", "ps_4_0", 0, 0, &psb, NULL))
        || FAILED(ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb),
                                                  NULL, &vs))
        || FAILED(ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb),
                                                 NULL, &ps))) {
        rt_log("dds-gpu: Direct3D won't take it (format %u, %ux%u)", fmt, w, h);
        goto done;
    }
    D3D11_VIEWPORT vp = { 0, 0, (float)w, (float)h, 0, 1 };
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &srv);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)stage, (ID3D11Resource *)rt);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)stage, 0, D3D11_MAP_READ, 0, &m))) {
        HANDLE f = CreateFileW(argv[3], GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        DWORD put;
        uint32_t head[2] = { w, h };
        bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, head, 8, &put, NULL);
        for (uint32_t y = 0; ok && y < h; y++)
            ok = WriteFile(f, (const uint8_t *)m.pData + (size_t)y * m.RowPitch, w * 16, &put, NULL) && put == w * 16;
        if (f != INVALID_HANDLE_VALUE)
            CloseHandle(f);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)stage, 0);
        rc = ok ? 0 : 1;
    }
done:
    SAFE_RELEASE(vsb);
    SAFE_RELEASE(psb);
    SAFE_RELEASE(vs);
    SAFE_RELEASE(ps);
    SAFE_RELEASE(srv);
    SAFE_RELEASE(rtv);
    SAFE_RELEASE(tex);
    SAFE_RELEASE(rt);
    SAFE_RELEASE(stage);
    SAFE_RELEASE(ctx);
    SAFE_RELEASE(dev);
    rt_free(d);
    return rc;
}
