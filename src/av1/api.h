// SPDX-License-Identifier: BSD-2-Clause
// GVG Player: AV1 decoder, from dav1d 1.5.4 include/dav1d/dav1d.h (BSD 2-Clause, notice below).
/*
 * Copyright © 2018-2021, VideoLAN and dav1d authors
 * Copyright © 2018, Two Orioles, LLC
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice, this
 *    list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR
 * ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
 * ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#ifndef AV1_H
#define AV1_H


#include <stdarg.h>

#include "common_pub.h"
#include "picture_pub.h"
#include "data_pub.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Av1Context Av1Context;
typedef struct Av1Ref Av1Ref;

#define AV1_MAX_THREADS 256
#define AV1_MAX_FRAME_DELAY 256

typedef struct Av1Logger {
    void *cookie; ///< Custom data to pass to the callback.
    /**
     * Logger callback. May be NULL to disable logging.
     *
     * @param cookie Custom pointer passed to all calls.
     * @param format The vprintf compatible format string.
     * @param     ap List of arguments referenced by the format string.
     */
    void (*callback)(void *cookie, const char *format, va_list ap);
} Av1Logger;

enum Av1InloopFilterType {
    AV1_INLOOPFILTER_NONE        = 0,
    AV1_INLOOPFILTER_DEBLOCK     = 1 << 0,
    AV1_INLOOPFILTER_CDEF        = 1 << 1,
    AV1_INLOOPFILTER_RESTORATION = 1 << 2,
    AV1_INLOOPFILTER_ALL = AV1_INLOOPFILTER_DEBLOCK |
                             AV1_INLOOPFILTER_CDEF |
                             AV1_INLOOPFILTER_RESTORATION,
};

enum Av1DecodeFrameType {
    AV1_DECODEFRAMETYPE_ALL   = 0, ///< decode and return all frames
    AV1_DECODEFRAMETYPE_REFERENCE = 1,///< decode and return frames referenced by other frames only
    AV1_DECODEFRAMETYPE_INTRA = 2, ///< decode and return intra frames only (includes keyframes)
    AV1_DECODEFRAMETYPE_KEY   = 3, ///< decode and return keyframes only
};

/**
 * GVG Player: decoding on the GPU. With Av1Settings.gpu.frame set, the
 * decoder only parses: each frame's headers and tile data go to frame(),
 * each frame shown again (show_existing_frame) to show(), and the 8
 * reference slots keep the headers that decoding would have left in them;
 * av1_get_picture() then has no pictures to return. The hooks run inside
 * av1_send_data(). A negative return fails the frame, and the slots stay as
 * they were.
 */
struct Av1TileGroup {
    Av1Data data;   ///< the tile group's tile data (after its header)
    int start, end; ///< its first and last tiles, in raster order
};

typedef struct Av1GpuFrame {
    const Av1SequenceHeader *seq;
    const Av1FrameHeader *hdr;
    const Av1FrameHeader *ref[8];  ///< the reference slots' headers before this frame (NULL if empty)
    uint8_t gm_invalid[7];         ///< each reference's global motion fails the warp's shear check
    const struct Av1TileGroup *tg; ///< the frame's tile groups, in order
    int n_tg;
} Av1GpuFrame;

typedef struct Av1GpuHooks {
    void *cookie;
    int (*frame)(void *cookie, const Av1GpuFrame *f);
    int (*show)(void *cookie, int slot, const Av1FrameHeader *hdr); ///< the frame in a slot shown again
} Av1GpuHooks;

typedef struct Av1Settings {
    int n_threads; ///< number of threads (0 = number of logical cores in host system, default 0)
    int max_frame_delay; ///< Set to 1 for low-latency decoding (0 = ceil(sqrt(n_threads)), default 0)
    int apply_grain; ///< whether to apply film grain on output frames (default 1)
    int operating_point; ///< select an operating point for scalable AV1 bitstreams (0 - 31, default 0)
    int all_layers; ///< output all spatial layers of a scalable AV1 biststream (default 1)
    unsigned frame_size_limit; ///< maximum frame size, in pixels (0 = unlimited, default 0)
    Av1PicAllocator allocator; ///< Picture allocator callback.
    Av1Logger logger; ///< Logger callback.
    int strict_std_compliance; ///< whether to abort decoding on standard compliance violations
                               ///< that don't affect actual bitstream decoding (e.g. inconsistent
                               ///< or invalid metadata, default 0)
    int output_invisible_frames; ///< output invisibly coded frames (in coding order) in addition
                                 ///< to all visible frames. Because of show-existing-frame, this
                                 ///< means some frames may appear twice (once when coded,
                                 ///< once when shown, default 0)
    enum Av1InloopFilterType inloop_filters; ///< postfilters to enable during decoding (default
                                               ///< AV1_INLOOPFILTER_ALL)
    enum Av1DecodeFrameType decode_frame_type; ///< frame types to decode (default
                                                 ///< AV1_DECODEFRAMETYPE_ALL)
    Av1GpuHooks gpu; ///< GVG Player: parse for GPU decoding (default none)
    uint8_t reserved[16]; ///< reserved for future use
} Av1Settings;

/**
 * Get library version.
 */

/**
 * Get library API version.
 *
 * @return A value in the format 0x00XXYYZZ, where XX is the major version,
 *         YY the minor version, and ZZ the patch version.
 * @see AV1_API_MAJOR, AV1_API_MINOR, AV1_API_PATCH
 */

/**
 * Initialize settings to default values.
 *
 * @param s Input settings context.
 */
AV1_API void av1_default_settings(Av1Settings *s);

/**
 * Allocate and open a decoder instance.
 *
 * @param c_out The decoder instance to open. *c_out will be set to the
 *              allocated context.
 * @param     s Input settings context.
 *
 * @note The context must be freed using av1_close() when decoding is
 *       finished.
 *
 * @return 0 on success, or < 0 (a negative AV1_ERR code) on error.
 */
AV1_API int av1_open(Av1Context **c_out, const Av1Settings *s);

/**
 * Parse a Sequence Header OBU from bitstream data.
 *
 * @param out Output Sequence Header.
 * @param buf The data to be parser.
 * @param sz  Size of the data.
 *
 * @return
 *                  0: Success, and out is filled with the parsed Sequence Header
 *                     OBU parameters.
 *  AV1_ERR(ENOENT): No Sequence Header OBUs were found in the buffer.
 *  Other negative AV1_ERR codes: Invalid data in the buffer, invalid passed-in
 *                                  arguments, and other errors during parsing.
 *
 * @note It is safe to feed this function data containing other OBUs than a
 *       Sequence Header, as they will simply be ignored. If there is more than
 *       one Sequence Header OBU present, only the last will be returned.
 */
AV1_API int av1_parse_sequence_header(Av1SequenceHeader *out,
                                          const uint8_t *buf, const size_t sz);

/**
 * Feed bitstream data to the decoder, in the form of one or multiple AV1
 * Open Bitstream Units (OBUs).
 *
 * @param   c Input decoder instance.
 * @param  in Input bitstream data. On success, ownership of the reference is
 *            passed to the library.
 *
 * @return
 *         0: Success, and the data was consumed.
 *  AV1_ERR(EAGAIN): The data can't be consumed. av1_get_picture() should
 *                     be called to get one or more frames before the function
 *                     can consume new data.
 *  Other negative AV1_ERR codes: Error during decoding or because of invalid
 *                                  passed-in arguments. The reference remains
 *                                  owned by the caller.
 */
AV1_API int av1_send_data(Av1Context *c, Av1Data *in);

/**
 * Return a decoded picture.
 *
 * @param   c Input decoder instance.
 * @param out Output frame. The caller assumes ownership of the returned
 *            reference.
 *
 * @return
 *         0: Success, and a frame is returned.
 *  AV1_ERR(EAGAIN): Not enough data to output a frame. av1_send_data()
 *                     should be called with new input.
 *  Other negative AV1_ERR codes: Error during decoding or because of invalid
 *                                  passed-in arguments.
 *
 * @note To drain buffered frames from the decoder (i.e. on end of stream),
 *       call this function until it returns AV1_ERR(EAGAIN).
 *
 * @code{.c}
 *  Av1Data data = { 0 };
 *  Av1Picture p = { 0 };
 *  int res;
 *
 *  read_data(&data);
 *  do {
 *      res = av1_send_data(c, &data);
 *      // Keep going even if the function can't consume the current data
 *         packet. It eventually will after one or more frames have been
 *         returned in this loop.
 *      if (res < 0 && res != AV1_ERR(EAGAIN))
 *          free_and_abort();
 *      res = av1_get_picture(c, &p);
 *      if (res < 0) {
 *          if (res != AV1_ERR(EAGAIN))
 *              free_and_abort();
 *      } else
 *          output_and_unref_picture(&p);
 *  // Stay in the loop as long as there's data to consume.
 *  } while (data.sz || read_data(&data) == SUCCESS);
 *
 *  // Handle EOS by draining all buffered frames.
 *  do {
 *      res = av1_get_picture(c, &p);
 *      if (res < 0) {
 *          if (res != AV1_ERR(EAGAIN))
 *              free_and_abort();
 *      } else
 *          output_and_unref_picture(&p);
 *  } while (res == 0);
 * @endcode
 */
AV1_API int av1_get_picture(Av1Context *c, Av1Picture *out);

/**
 * Apply film grain to a previously decoded picture. If the picture contains no
 * film grain metadata, then this function merely returns a new reference.
 *
 * @param   c Input decoder instance.
 * @param out Output frame. The caller assumes ownership of the returned
 *            reference.
 * @param  in Input frame. No ownership is transferred.
 *
 * @return
 *         0: Success, and a frame is returned.
 *  Other negative AV1_ERR codes: Error due to lack of memory or because of
 *                                  invalid passed-in arguments.
 *
 * @note If `Av1Settings.apply_grain` is true, film grain was already applied
 *       by `av1_get_picture`, and so calling this function leads to double
 *       application of film grain. Users should only call this when needed.
 */
AV1_API int av1_apply_grain(Av1Context *c, Av1Picture *out,
                                const Av1Picture *in);

/**
 * Close a decoder instance and free all associated memory.
 *
 * @param c_out The decoder instance to close. *c_out will be set to NULL.
 */
AV1_API void av1_close(Av1Context **c_out);

/**
 * Flush all delayed frames in decoder and clear internal decoder state,
 * to be used when seeking.
 *
 * @param c Input decoder instance.
 *
 * @note Decoding will start only after a valid sequence header OBU is
 *       delivered to av1_send_data().
 *
 */
AV1_API void av1_flush(Av1Context *c);

enum Av1EventFlags {
    /**
     * The last returned picture contains a reference to a new Sequence Header,
     * either because it's the start of a new coded sequence, or the decoder was
     * flushed before it was generated.
     */
    AV1_EVENT_FLAG_NEW_SEQUENCE =       1 << 0,
    /**
     * The last returned picture contains a reference to a Sequence Header with
     * new operating parameters information for the current coded sequence.
     */
    AV1_EVENT_FLAG_NEW_OP_PARAMS_INFO = 1 << 1,
};

/**
 * Fetch a combination of AV1_EVENT_FLAG_* event flags generated by the decoding
 * process.
 *
 * @param c Input decoder instance.
 * @param flags Where to write the flags.
 *
 * @return 0 on success, or < 0 (a negative AV1_ERR code) on error.
 *
 * @note Calling this function will clear all the event flags currently stored in
 *       the decoder.
 *
 */
AV1_API int av1_get_event_flags(Av1Context *c, enum Av1EventFlags *flags);

/**
 * Retrieve the user-provided metadata associated with the input data packet
 * for the last decoding error reported to the user, i.e. a negative return
 * value (not EAGAIN) from av1_send_data() or av1_get_picture().
 *
 * @param   c Input decoder instance.
 * @param out Output Av1DataProps. On success, the caller assumes ownership of
 *            the returned reference.
 *
 * @return 0 on success, or < 0 (a negative AV1_ERR code) on error.
 */
AV1_API int av1_get_decode_error_data_props(Av1Context *c, Av1DataProps *out);

/**
 * Get the decoder delay, which is the number of internally buffered frames, not
 * including reference frames.
 * This value is guaranteed to be >= 1 and <= max_frame_delay.
 *
 * @param s Input settings context.
 *
 * @return Decoder frame delay on success, or < 0 (a negative AV1_ERR code) on
 *         error.
 *
 * @note The returned delay is valid only for a Av1Context initialized with the
 *       provided Av1Settings.
 */
AV1_API int av1_get_frame_delay(const Av1Settings *s);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* AV1_H */
