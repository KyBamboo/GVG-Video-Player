# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""MPEG-4 Part 2 probes: bit strings, hand-built headers and frames, and Windows' MPEG-4 decoder
(MFVideoFormat_MP4V) through build/wmvoracle.dll (tools/wmvprobe/wmvoracle.c, which takes any fourcc).

Everything about the format here is a hypothesis until Windows' decoder agrees with it."""
import os, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'wmvprobe'))
import wmvlib  # noqa: E402


class Bits:
    """Most significant bit first."""

    def __init__(self):
        self.bits = []

    def put(self, value, n):
        for i in range(n - 1, -1, -1):
            self.bits.append((value >> i) & 1)

    def code(self, s):
        """A code as a string of 0s and 1s (spaces allowed)."""
        for c in s:
            if c in '01':
                self.bits.append(int(c))

    def stuff(self):
        """next_start_code(): a 0, then 1s to the byte boundary."""
        self.bits.append(0)
        while len(self.bits) % 8:
            self.bits.append(1)

    def align_zero(self):
        while len(self.bits) % 8:
            self.bits.append(0)

    def startcode(self, value):
        """A start code 00 00 01 xx (byte aligned before it)."""
        assert len(self.bits) % 8 == 0
        self.put(0x000001, 24)
        self.put(value, 8)

    def bytes(self):
        b = self.bits + [0] * (-len(self.bits) % 8)
        return bytes(int(''.join(map(str, b[i:i + 8])), 2) for i in range(0, len(b), 8))

    def __len__(self):
        return len(self.bits)


def time_bits(resolution):
    n = 1
    while (1 << n) < resolution:
        n += 1
    return n


class Vol:
    """The layer's settings that the VOP syntax depends on."""

    def __init__(self, w=176, h=144, resolution=30, verid=1, quant_type=0, quarter=False, interlaced=False,
                 obmc_disable=True, resync_disable=True, data_partitioned=False, reversible=False, low_delay=None,
                 sprite=0, vot=1, intra_matrix=None, inter_matrix=None, fixed_rate=0, aspect=1, profile=0x03,
                 warp_points=1, warp_accuracy=3, brightness=False):
        self.__dict__.update(locals())
        del self.__dict__['self']


def vos_vo_vol(v, vos=True, vo=True):
    """Visual object sequence and visual object headers, then the video object and layer headers."""
    b = Bits()
    if vos:
        b.startcode(0xB0)
        b.put(v.profile, 8)  # profile_and_level_indication
        b.startcode(0xB5)  # visual object
        b.put(0, 1)  # is_visual_object_identifier
        b.put(1, 4)  # visual_object_type: video
        b.put(0, 1)  # video_signal_type
        b.stuff()
    if vo:
        b.startcode(0x00)  # video object 0
    b.startcode(0x20)  # video object layer 0
    b.put(0, 1)  # random_accessible_vol
    b.put(v.vot, 8)  # video_object_type_indication
    if v.verid != 1:
        b.put(1, 1)  # is_object_layer_identifier
        b.put(v.verid, 4)
        b.put(1, 3)  # priority
    else:
        b.put(0, 1)
    b.put(v.aspect, 4)
    if v.low_delay is not None:
        b.put(1, 1)  # vol_control_parameters
        b.put(1, 2)  # chroma_format 4:2:0
        b.put(1 if v.low_delay else 0, 1)
        b.put(0, 1)  # vbv_parameters
    else:
        b.put(0, 1)
    b.put(0, 2)  # shape: rectangular
    b.put(1, 1)
    b.put(v.resolution, 16)
    b.put(1, 1)
    b.put(1 if v.fixed_rate else 0, 1)
    if v.fixed_rate:
        b.put(v.fixed_rate, time_bits(v.resolution))
    b.put(1, 1)
    b.put(v.w, 13)
    b.put(1, 1)
    b.put(v.h, 13)
    b.put(1, 1)
    b.put(1 if v.interlaced else 0, 1)
    b.put(1 if v.obmc_disable else 0, 1)
    b.put(v.sprite, 1 if v.verid == 1 else 2)
    if v.sprite == 2:  # GMC (a hypothesis: gmc_probe.py)
        b.put(v.warp_points, 6)
        b.put(v.warp_accuracy, 2)
        b.put(1 if v.brightness else 0, 1)
    b.put(0, 1)  # not_8_bit
    b.put(v.quant_type, 1)
    if v.quant_type:
        for m in (v.intra_matrix, v.inter_matrix):
            if m is None:
                b.put(0, 1)
            else:
                b.put(1, 1)
                for x in m:  # in zigzag order, all 64 (a 0 would end it early)
                    b.put(x, 8)
    if v.verid != 1:
        b.put(1 if v.quarter else 0, 1)
    b.put(1, 1)  # complexity_estimation_disable
    b.put(1 if v.resync_disable else 0, 1)
    b.put(1 if v.data_partitioned else 0, 1)
    if v.data_partitioned:
        b.put(1 if v.reversible else 0, 1)
    if v.verid != 1:
        b.put(0, 1)  # newpred_enable
        b.put(0, 1)  # reduced_resolution_vop_enable
    b.put(0, 1)  # scalability
    b.stuff()
    return b


def vop_header(v, kind, time, quant, fcode_f=1, fcode_b=1, rounding=0, dc_thr=0, coded=True, b=None, trajectory='',
               top_first=0, alt_scan=0):
    """kind: 'I', 'P', 'B' or 'S'. time in units of the VOL's resolution (whole seconds as modulo_time_base)."""
    b = Bits() if b is None else b
    b.startcode(0xB6)
    b.put('IPBS'.index(kind), 2)
    for _ in range(time // v.resolution):
        b.put(1, 1)
    b.put(0, 1)
    b.put(1, 1)
    b.put(time % v.resolution, time_bits(v.resolution))
    b.put(1, 1)
    b.put(1 if coded else 0, 1)
    if not coded:
        b.stuff()
        return b
    if kind == 'P' or kind == 'S':
        b.put(rounding, 1)
    b.put(dc_thr, 3)
    if v.interlaced:
        b.put(top_first, 1)  # top_field_first
        b.put(alt_scan, 1)  # alternate_vertical_scan_flag
    if kind == 'S':
        b.code(trajectory)  # the warping points' codes (and any brightness change), as given
    b.put(quant, 5)
    if kind != 'I':
        b.put(fcode_f, 3)
    if kind == 'B':
        b.put(fcode_b, 3)
    return b


DC_MARKER = '1101011' + '000000000001'  # data partitioning: after an I packet's first part
MOTION_MARKER = '11111' + '000000000001'  # after a P packet's first part


class Parts:
    """Data partitioning (a hypothesis: dp_check.py): a video packet's macroblocks write into three parts, which
    go out as the first, the marker, the second and the third."""

    def __init__(self, marker):
        self.marker = marker
        self.p = [Bits(), Bits(), Bits()]

    def flush(self, b):
        b.bits += self.p[0].bits
        b.code(self.marker)
        b.bits += self.p[1].bits + self.p[2].bits
        self.p = [Bits(), Bits(), Bits()]


def resync_length(kind, fcode_f=1, fcode_b=1):
    """The resync marker's length (measured: video_check.py): I 17, P 16 + f_code, B 16 + the larger f_code (Windows has
    no minimum of 18 for B, which with both f_codes 1 would be one bit more)."""
    return 17 if kind == 'I' else 16 + fcode_f if kind == 'P' else 16 + max(fcode_f, fcode_b)


def video_packet(b, v, kind, mbi, mb_count, quant, fcode_f=1, fcode_b=1, hec=False, time=0, delta=0, dc_thr=0):
    """A video packet's start before macroblock mbi: stuffing to the byte, the resync marker (its length + delta),
    macroblock_number, quant_scale, header_extension_code (and with it the VOP's time, type, intra_dc_vlc_thr 0 and
    f_codes)."""
    b.stuff()
    b.put(1, resync_length(kind, fcode_f, fcode_b) + delta)
    bits = 1
    while (1 << bits) < mb_count:
        bits += 1
    b.put(mbi, bits)
    b.put(quant, 5)
    b.put(1 if hec else 0, 1)
    if hec:
        for _ in range(time // v.resolution):
            b.put(1, 1)
        b.put(0, 1)
        b.put(1, 1)
        b.put(time % v.resolution, time_bits(v.resolution))
        b.put(1, 1)
        b.put('IPBS'.index(kind), 2)
        b.put(dc_thr, 3)
        if kind != 'I':
            b.put(fcode_f, 3)
        if kind == 'B':
            b.put(fcode_b, 3)


_ours = None


def ours(units, config=b''):
    """GVG's decoder (build/mp4vtest.dll): (frames as (y, u, v) arrays, damaged count, size), or raises with the
    reason the stream was refused."""
    global _ours
    import ctypes
    if _ours is None:
        _ours = ctypes.CDLL(os.path.join(wmvlib.BUILD, 'mp4vtest.dll'))
        _ours.mt_decode.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p, ctypes.POINTER(ctypes.c_int32),
                                    ctypes.c_int, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_int32)]
    data = b''.join(units)
    sizes = (ctypes.c_int32 * max(len(units), 1))(*[len(u) for u in units])
    cap = 64 << 20
    out = np.zeros(cap, dtype=np.uint8)
    info = (ctypes.c_int32 * 3)()
    r = _ours.mt_decode(config, len(config), data, sizes, len(units), out.ctypes.data_as(ctypes.c_void_p), cap, info)
    if r < 0:
        raise RuntimeError('refused: %s' % bytes(out[:120]).split(b'\0')[0].decode())
    W, H = info[1], info[2]
    cw, ch = (W + 1) // 2, (H + 1) // 2
    size = W * H + 2 * cw * ch
    frames = []
    for i in range(r):
        f = out[i * size:(i + 1) * size]
        frames.append((f[:W * H].reshape(H, W), f[W * H:W * H + cw * ch].reshape(ch, cw), f[W * H + cw * ch:].reshape(ch, cw)))
    return frames, info[0], (W, H)


_props = None


def decode(units, w, h, priv=b'', post=False):
    """Windows' decoder: (frames as (y, u, v) arrays, times, failures, size). Its deblocking and deringing
    post-filter is off (CODECAPI_AVDecDisableVideoPostProcessing) unless post."""
    global _props
    import ctypes
    d = wmvlib.oracle()
    if not post:
        if _props is None:
            _props = ctypes.create_string_buffer(wmvlib.prop('f8749193-667a-4f2c-a9e8-5d4af924f08f', -1, 1, vt=19))
        d.wv_decode_props(_props, 1)
    else:
        d.wv_decode_props(None, 0)
    return wmvlib.decode('MP4V', w, h, priv, units)
