# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Shared parts of the WMV probes: Windows' WMV encoders and decoder through build/wmvoracle.dll (wmvoracle.c)."""
import ctypes, os, struct, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
BUILD = os.path.join(os.path.dirname(os.path.dirname(HERE)), 'build')
_dll = None

def fourcc(s):
    return struct.unpack('<I', s.encode())[0]

def oracle():
    global _dll
    if _dll is None:
        path = os.environ.get('WMVORACLE_DLL', os.path.join(BUILD, 'wmvoracle.dll'))
        if not os.path.exists(path):
            sys.exit('no %s: build.bat builds it' % path)
        _dll = ctypes.CDLL(path)
        _dll.wv_decode.argtypes = [ctypes.c_uint32, ctypes.c_int, ctypes.c_int, ctypes.c_char_p, ctypes.c_int,
                                   ctypes.c_char_p, ctypes.POINTER(ctypes.c_int32), ctypes.c_int, ctypes.c_void_p,
                                   ctypes.c_size_t, ctypes.POINTER(ctypes.c_int64), ctypes.c_int,
                                   ctypes.POINTER(ctypes.c_int32)]
        _dll.wv_encode.argtypes = [ctypes.POINTER(ctypes.c_int32), ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p,
                                   ctypes.c_int, ctypes.c_void_p, ctypes.c_int, ctypes.POINTER(ctypes.c_int32),
                                   ctypes.POINTER(ctypes.c_int32), ctypes.POINTER(ctypes.c_int64), ctypes.c_int,
                                   ctypes.c_char_p, ctypes.POINTER(ctypes.c_int)]
    return _dll

def guid_bytes(text):
    """A GUID's in-memory bytes from its usual text."""
    p = text.strip('{}').split('-')
    return struct.pack('<IHH', int(p[0], 16), int(p[1], 16), int(p[2], 16)) + bytes.fromhex(p[3] + p[4])

def guid_text(b):
    a, c, d = struct.unpack('<IHH', b[:8])
    return '%08x-%04x-%04x-%s-%s' % (a, c, d, b[8:10].hex(), b[10:16].hex())

def prop(key, pid, value, vt=19):
    """An encoder property: pid >= 0 on its property store, pid -1 on its ICodecAPI. vt: 3 int, 19 uint, 11 bool."""
    return guid_bytes(key) + struct.pack('<iii', pid, vt, value)

def encode(tag, frames, w, h, kbps=1000, fps=(30, 1), props=()):
    """Windows' encoder on I420 frames (bytes, frame after frame): (access units, keys, times, private data)."""
    d = oracle()
    n = len(frames) // (w * h + 2 * ((w + 1) // 2) * ((h + 1) // 2))
    cfg = (ctypes.c_int32 * 6)(fourcc(tag), w, h, fps[0], fps[1], kbps)
    cap = max(len(frames) * 4, 1 << 20)
    out = ctypes.create_string_buffer(cap)
    maxu = n * 2 + 64
    sizes = (ctypes.c_int32 * maxu)()
    keys = (ctypes.c_int32 * maxu)()
    times = (ctypes.c_int64 * maxu)()
    priv = ctypes.create_string_buffer(1024)
    plen = ctypes.c_int(1024)
    blob = b''.join(props)
    r = d.wv_encode(cfg, blob, len(props), frames, n, out, cap, sizes, keys, times, maxu, priv, ctypes.byref(plen))
    if r < 0:
        raise RuntimeError('wv_encode: %d' % r)
    units, at = [], 0
    raw = out.raw
    for i in range(r):
        units.append(raw[at:at + sizes[i]])
        at += sizes[i]
    return units, list(keys[:r]), list(times[:r]), priv.raw[:plen.value]

def decode(tag, w, h, priv, units):
    """Windows' decoder on access units: (frames as a list of (y, u, v) arrays, times, failures, (w, h))."""
    d = oracle()
    data = b''.join(units)
    sizes = (ctypes.c_int32 * max(len(units), 1))(*[len(u) for u in units])
    fsize = w * h + 2 * ((w + 1) // 2) * ((h + 1) // 2)
    maxf = len(units) + 16
    cap = fsize * maxf
    out = np.zeros(cap, dtype=np.uint8)
    times = (ctypes.c_int64 * maxf)()
    info = (ctypes.c_int32 * 3)()
    r = d.wv_decode(fourcc(tag), w, h, priv, len(priv), data, sizes, len(units),
                    out.ctypes.data_as(ctypes.c_void_p), cap, times, maxf, info)
    if r < 0:
        raise RuntimeError('wv_decode: %d' % r)
    W, H = info[0], info[1]
    cw, ch = (W + 1) // 2, (H + 1) // 2
    size = W * H + 2 * cw * ch
    frames = []
    for i in range(r):
        f = out[i * size:(i + 1) * size]
        frames.append((f[:W * H].reshape(H, W), f[W * H:W * H + cw * ch].reshape(ch, cw),
                       f[W * H + cw * ch:].reshape(ch, cw)))
    return frames, list(times[:r]), info[2], (W, H)

# The interlace probes' extras (interlace_survey.md). Media type and sample attributes:
MF_MT_INTERLACE_MODE = 'e2724bb8-e676-4806-b4b2-a8d6efb44ccd'
MF_SAMPLE_INTERLACED = 'b1d5830a-deb8-40e3-90fa-389943716461'
MF_SAMPLE_BOTTOM_FIRST = '941ce0a3-6ae3-4dda-9a08-a64298340617'
MF_SAMPLE_REPEAT_FIRST = '304d257c-7493-4fbd-b149-9228de8d9a99'
MF_SAMPLE_SINGLE_FIELD = '9d85f816-658b-455a-bde0-9fa7e15ab8f9'
# MFVideoInterlaceMode
PROGRESSIVE, UPPER_FIRST, LOWER_FIRST, SINGLE_UPPER, SINGLE_LOWER, MIXED = 2, 3, 4, 5, 6, 7
ENC_IN, ENC_OUT, DEC_IN, ENC_SAMPLE, DEC_SAMPLE = range(5)

def set_attrs(which, attrs=()):
    """Extra attributes from now on on a media type or sample: which ENC_IN, ENC_OUT, DEC_IN, ENC_SAMPLE or DEC_SAMPLE;
    attrs (GUID text, value) for UINT32, or (GUID text, value, 1) for UINT64. Empty clears."""
    blob = b''.join(guid_bytes(a[0]) + struct.pack('<iiQ', a[2] if len(a) > 2 else 0, 0, a[1]) for a in attrs)
    if oracle().wv_set_attrs(which, blob, len(attrs)) < 0:
        raise RuntimeError('wv_set_attrs')

def clear_attrs():
    for k in range(5):
        set_attrs(k)
    oracle().wv_set_option(0, 0)
    bag_props(())

def set_vih2(on):
    """The encoder's partial output type (from which its private data comes) as a VIDEOINFOHEADER2, which carries the
    interlace flags, rather than a VIDEOINFOHEADER."""
    oracle().wv_set_option(0, 1 if on else 0)

def flags(which):
    """The flags on the samples out of the last encode (0) or decode (1): a list of (Interlaced, BottomFieldFirst,
    RepeatFirstField, SingleField), -1 where absent; and the decoder output type's MF_MT_INTERLACE_MODE (-1 none)."""
    cap = 4096
    out = (ctypes.c_int32 * (4 * cap))()
    info = (ctypes.c_int32 * 1)()
    n = oracle().wv_flags(which, out, cap, info)
    return [tuple(out[4 * i:4 * i + 4]) for i in range(min(n, cap))], info[0]

_bag_keep = None

def bag_props(props):
    """IPropertyBag writes on every later encoder: (name, value, vt) with vt 3 int, 19 uint, 11 bool."""
    global _bag_keep
    names = ctypes.create_unicode_buffer(''.join(p[0] + '\0' for p in props) + '\0') if props else None
    vals = (ctypes.c_int32 * max(2 * len(props), 1))(*[x for p in props for x in (p[2], p[1])])
    _bag_keep = (names, vals)
    oracle().wv_bag_props(names, vals, len(props))

def bag_read(tag, name, enc=True):
    """(hr, vt, value) of a named property through IPropertyBag, or None without one."""
    out = (ctypes.c_int32 * 3)()
    r = oracle().wv_bag_read(fourcc(tag), 1 if enc else 0, ctypes.c_wchar_p(name), out)
    return None if r < 0 else (out[0] & 0xffffffff, out[1], out[2])

def interfaces(tag, iids, enc=True):
    """Whether the encoder (or decoder) answers to each interface ID (GUID text)."""
    flags_ = (ctypes.c_int32 * len(iids))()
    oracle().wv_interfaces(fourcc(tag), 1 if enc else 0, b''.join(guid_bytes(g) for g in iids), len(iids), flags_)
    return list(flags_)

def get_props(tag, keys, enc=True):
    """(hr, vt, value) of each property store key ((GUID text, pid)) of the encoder (or decoder)."""
    out = (ctypes.c_int32 * (3 * len(keys)))()
    blob = b''.join(guid_bytes(k) + struct.pack('<I', p) for k, p in keys)
    if oracle().wv_get_props(fourcc(tag), 1 if enc else 0, blob, len(keys), out) < 0:
        raise RuntimeError('wv_get_props')
    return [(out[3 * i] & 0xffffffff, out[3 * i + 1], out[3 * i + 2]) for i in range(len(keys))]

def list_props(tag, enc=True):
    """The property store keys of the encoder (or decoder): a list of (GUID text, pid)."""
    buf = ctypes.create_string_buffer(20 * 512)
    d = oracle()
    n = (d.wv_list_props if enc else d.wv_list_props_dec)(fourcc(tag), buf, 512)
    return [(guid_text(buf.raw[20 * i:20 * i + 16]), struct.unpack('<I', buf.raw[20 * i + 16:20 * i + 20])[0])
            for i in range(max(n, 0))]

def ramp(w, h, n=1, seed=1):
    """n test frames in I420: moving gradients and blocks, with detail."""
    rng = np.random.default_rng(seed)
    cw, ch = (w + 1) // 2, (h + 1) // 2
    out = bytearray()
    yy, xx = np.mgrid[0:h, 0:w]
    cy, cx = np.mgrid[0:ch, 0:cw]
    tex = rng.integers(-12, 13, (h, w))
    for t in range(n):
        y = 90 + 60 * np.sin((xx + 3 * t) / 17.0) + 40 * np.cos((yy - 2 * t) / 11.0) + tex
        bx, by = (t * 5) % max(w - 32, 1), (t * 3) % max(h - 24, 1)
        y[by:by + 24, bx:bx + 32] = 220 - (xx[by:by + 24, bx:bx + 32] % 7) * 9
        u = 128 + 40 * np.sin((cx + t) / 9.0)
        v = 128 + 40 * np.cos((cy - t) / 13.0)
        out += np.clip(y, 0, 255).astype(np.uint8).tobytes()
        out += np.clip(u, 0, 255).astype(np.uint8).tobytes()
        out += np.clip(v, 0, 255).astype(np.uint8).tobytes()
    return bytes(out)
