# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What the HE-AAC probes share (tools/aacprobe).

Windows' AAC decoder is the oracle (build/aacoracle.dll, from aacoracle.c): it decodes HE-AAC v1 and v2. The probes
build raw access units themselves: an AAC-LC core (long windows, codebook 11 throughout, one scale factor) from
quantised spectra or from a signal through a forward MDCT, with SBR data put in a fill element after each element,
and an AudioSpecificConfig signalling it explicitly or not. Bit strings are '0'/'1' characters.
"""
import ctypes, math, os, re, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
SRC = os.path.join(ROOT, 'src')
BUILD = os.path.join(ROOT, 'build')

RATES = [96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350]

# ---------------------------------------------------------------------------
# Bits

def ub(v, n):
    """v as n bits."""
    assert 0 <= v < (1 << n), (v, n)
    return format(v, '0%db' % n) if n else ''

def to_bytes(bits):
    bits += '0' * (-len(bits) % 8)
    return bytes(int(bits[i:i + 8], 2) for i in range(0, len(bits), 8))

# ---------------------------------------------------------------------------
# Tables of src/aac_tables.h and src/aac_sf.h

def _c_array(path, name):
    t = open(path, encoding='utf-8').read()
    m = re.search(r'\b%s\b[^=]*=\s*\{(.*?)\};' % re.escape(name), t, re.S)
    if not m:
        raise KeyError('%s not in %s' % (name, path))
    return [int(x, 0) for x in re.findall(r'0x[0-9a-fA-F]+|-?\d+', m.group(1))]

def _code(header, codes, bits):
    c, b = _c_array(os.path.join(SRC, header), codes), _c_array(os.path.join(SRC, header), bits)
    return [format(x, '0%db' % n) for x, n in zip(c, b)]

SF = _code('aac_sf.h', 'sf_code', 'sf_bits')        # index = difference + 60
CB11 = _code('aac_tables.h', 'codes11', 'bits11')   # index = 17 |y| + |z|
_SWB = {r: _c_array(os.path.join(SRC, 'aac_tables.h'), 'swb_offset_1024_%d' % r) for r in (96, 64, 48, 32, 24, 16, 8)}
_SWB_OF = [96, 96, 64, 48, 48, 32, 24, 24, 16, 16, 16, 8, 8]

def swb(sr_index):
    return _SWB[_SWB_OF[sr_index]]

# ---------------------------------------------------------------------------
# AudioSpecificConfig

def asc(core_rate, channels, sbr=False, ps=False, signal='explicit', downsampled=False):
    """signal: 'explicit' (object type 5, or 29 with ps), 'compat' (type 2 with the 0x2b7 sync extension after it),
    'none' (type 2 alone: implicit SBR). downsampled: the extension rate is the core's (downsampled SBR)."""
    i = RATES.index(core_rate)
    out_i = RATES.index(core_rate * 2) if sbr and core_rate * 2 in RATES and not downsampled else i
    cfg = channels if channels <= 6 else 7
    ga = '000'  # frameLengthFlag, dependsOnCoreCoder, extensionFlag
    if sbr and signal == 'explicit':
        b = ub(29 if ps else 5, 5) + ub(i, 4) + ub(cfg, 4) + ub(out_i, 4) + ub(2, 5) + ga
    else:
        b = ub(2, 5) + ub(i, 4) + ub(cfg, 4) + ga
        if sbr and signal == 'compat':
            b += ub(0x2b7, 11) + ub(5, 5) + '1' + ub(out_i, 4)
            if ps:
                b += ub(0x548, 11) + '1'
    return to_bytes(b)

# ---------------------------------------------------------------------------
# AAC-LC core

def mdct(frame):
    """Forward MDCT of 2048 samples (sine window), in the scale src/aac.c's IMDCT inverts (16-bit full scale)."""
    N = 2048
    n = np.arange(N)
    w = np.sin(np.pi / N * (n + 0.5))
    if not hasattr(mdct, 'basis'):
        k = np.arange(N // 2)
        mdct.basis = np.cos(2 * np.pi / N * (n[None, :] + (N / 2 + 1) / 2) * (k[:, None] + 0.5))
    return 2 * (mdct.basis @ (w * frame))

def quantise(spec, shift=None):
    """Spectrum to (quantised values, shift) at scale factor 100 + 4 shift (the dequantiser's |q|^(4/3) 2^shift);
    by default the smallest shift that keeps every value within the escape code's 8191."""
    if shift is None:
        top = np.abs(spec).max()
        shift = max(0, int(math.ceil(math.log2(top / 8191 ** (4 / 3))))) if top > 0 else 0
    a = np.abs(spec) / 2.0 ** shift
    return (np.sign(spec) * np.floor(a ** 0.75 + 0.4054)).astype(int), shift

def spectra(x, shift=None):
    """A signal (samples at the core rate, 16-bit scale) to (quantised spectrum, shift) per 1024-sample frame. The
    first frame holds the signal's first 1024 samples in its second half, as a decoder's first output frame is its
    overlap."""
    x = np.concatenate([np.zeros(1024), np.asarray(x, dtype=float), np.zeros(2048)])
    frames = (len(x) - 1024) // 1024
    return [quantise(mdct(x[f * 1024:f * 1024 + 2048]), shift) for f in range(frames)]

def _esc(v):
    if v < 16:
        return ''
    n = int(math.floor(math.log2(v))) - 4
    return '1' * n + '0' + ub(v - (1 << (n + 4)), n + 4)

def ics(q, sr_index, shift=0):
    """individual_channel_stream() of one long-window frame of quantised values q (1024), codebook 11 up to the last
    band with something in it, every band at scale factor 100 + 4 shift."""
    off = swb(sr_index)
    nb = len(off) - 1
    q = np.asarray(q, dtype=int)
    used = [b for b in range(nb) if np.any(q[off[b]:off[b + 1]])]
    max_sfb = used[-1] + 1 if used else 0
    gain = 100 + 4 * shift
    s = ub(gain, 8) + '0' + '00' + '0' + ub(max_sfb, 6) + '0'
    if max_sfb:
        s += ub(11, 4)
        n = max_sfb
        while n >= 31:
            s += ub(31, 5)
            n -= 31
        s += ub(n, 5)
        s += SF[60] * max_sfb  # every band at the global gain
    s += '000'  # no pulse data, TNS or gain control
    for k in range(0, off[max_sfb], 2):
        a, b = int(q[k]), int(q[k + 1])
        s += CB11[min(abs(a), 16) * 17 + min(abs(b), 16)]
        s += ('1' if a < 0 else '0') if a else ''
        s += ('1' if b < 0 else '0') if b else ''
        s += _esc(abs(a)) + _esc(abs(b))
    return s

def fill(payload_bits, ext_type=13, pad='0'):
    """fill_element() carrying an extension_payload of ext_type (13: SBR data, 14: with CRC) and the payload, padded
    to whole bytes with pad bits (the probes pad with 1s: a misread that runs into them then shows)."""
    body = ub(ext_type, 4) + payload_bits
    count = (len(body) + 7) // 8
    body += pad * (count * 8 - len(body))
    if count >= 15:
        assert count - 14 < 256, count
        return ub(6, 3) + ub(15, 4) + ub(count - 14, 8) + body
    return ub(6, 3) + ub(count, 4) + body

def access_unit(channels, sr_index, sbr=None, pad='0'):
    """raw_data_block() of one SCE (one channel) or CPE (two, separate windows), each channel a (quantised spectrum,
    shift) pair, then a fill element with the SBR payload bits when given (padded with pad bits), then END."""
    if len(channels) == 1:
        s = ub(0, 3) + ub(0, 4) + ics(channels[0][0], sr_index, channels[0][1])
    else:
        s = ub(1, 3) + ub(0, 4) + '0' + ics(channels[0][0], sr_index, channels[0][1]) +             ics(channels[1][0], sr_index, channels[1][1])
    if sbr is not None:
        s += fill(sbr, pad=pad)
    return to_bytes(s + ub(7, 3))

# ---------------------------------------------------------------------------
# The oracle

_dll = None

def _oracle():
    global _dll
    if _dll is None:
        path = os.environ.get('AACORACLE_DLL', os.path.join(BUILD, 'aacoracle.dll'))  # (a copy: then builds go on)
        if not os.path.exists(path):
            sys.exit('no %s: build.bat builds it' % path)
        _dll = ctypes.CDLL(path)
        _dll.ao_decode.restype = ctypes.c_int
        _dll.ao_decode.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                   ctypes.c_char_p, ctypes.POINTER(ctypes.c_int), ctypes.c_int,
                                   ctypes.POINTER(ctypes.c_float), ctypes.c_int,
                                   ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int)]
        _dll.ao_types.restype = ctypes.c_int
        _dll.ao_types.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                  ctypes.POINTER(ctypes.c_int32), ctypes.c_int]
    return _dll

def mf_types(config, rate, channels, profile=0xfe):
    """The output types Windows' decoder offers: [(float?, bits, rate, channels)]."""
    rec = (ctypes.c_int32 * 256)()
    n = _oracle().ao_types(config, len(config), rate, channels, profile, rec, 64)
    if n < 0:
        raise RuntimeError('the AAC decoder refused the stream (%d)' % n)
    return [tuple(rec[4 * i:4 * i + 4]) for i in range(min(n, 64))]

def mf_decode(config, rate, channels, units, profile=0xfe, out_rate=None, out_channels=None):
    """Windows' output for the access units: (float PCM (samples, channels), its rate). The output type is the
    first float one offered (at out_rate and out_channels, when given)."""
    types = mf_types(config, rate, channels, profile)
    pick = [i for i, t in enumerate(types) if t[0] and (out_rate is None or t[2] == out_rate) and
            (out_channels is None or t[3] == out_channels)]
    if not pick:
        raise RuntimeError('no such output type: %s' % types)
    data = b''.join(units)
    sizes = (ctypes.c_int * len(units))(*[len(u) for u in units])
    cap = (len(units) + 8) * 2048 * 2 * 8
    out = (ctypes.c_float * cap)()
    orate, och = ctypes.c_int(), ctypes.c_int()
    r = _oracle().ao_decode(config, len(config), rate, channels, profile, pick[0], data, sizes, len(units), out, cap,
                            ctypes.byref(orate), ctypes.byref(och))
    if r < 0:
        raise RuntimeError('the AAC decoder refused the stream (%d)' % r)
    return np.frombuffer(out, dtype=np.float32, count=r).reshape(-1, och.value).copy(), orate.value

# ---------------------------------------------------------------------------
# GVG's decoder (build/aactest.dll, from aactest.c)

_ours = None

def ours(config, units):
    """GVG's output for the access units: (float PCM (samples, channels), rate, damaged access units)."""
    global _ours
    if _ours is None:
        _ours = ctypes.CDLL(os.environ.get('AACTEST_DLL', os.path.join(BUILD, 'aactest.dll')))
        _ours.at_decode.restype = ctypes.c_int
        _ours.at_decode.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p, ctypes.POINTER(ctypes.c_int),
                                    ctypes.c_int, ctypes.POINTER(ctypes.c_float), ctypes.c_int,
                                    ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int),
                                    ctypes.POINTER(ctypes.c_int)]
        # The probes compare with Windows: its 4 + E_curr (GVG keeps to the standard's 1, as ISO's decoder does)
        _ours.at_knobs.argtypes = [ctypes.c_double, ctypes.c_double, ctypes.c_double]
        _ours.at_knobs(4.0, 1e5, 4e-12)
    data = b''.join(units)
    sizes = (ctypes.c_int * len(units))(*[len(u) for u in units])
    cap = len(units) * 2048 * 8
    out = (ctypes.c_float * cap)()
    orate, och, dmg = ctypes.c_int(), ctypes.c_int(), ctypes.c_int()
    r = _ours.at_decode(config, len(config), data, sizes, len(units), out, cap, ctypes.byref(orate),
                        ctypes.byref(och), ctypes.byref(dmg))
    if r < 0:
        raise RuntimeError('GVG refused the config')
    return np.frombuffer(out, dtype=np.float32, count=r).reshape(-1, och.value).copy(), orate.value, dmg.value

def knobs(one=4.0, cap=1e5, eps=4e-12):
    """Set src/sbr.c's probe knobs (build/aactest.dll is built with SBR_PROBES)."""
    ours(b'\x12\x10', [])  # loads the DLL
    _ours.at_knobs.argtypes = [ctypes.c_double, ctypes.c_double, ctypes.c_double]
    _ours.at_knobs(one, cap, eps)

def set_code(table, lav, codes):
    """Give src/sbr.c's code table `table` (index as in sbrtables.CODES) these codewords: {bit string: value}."""
    ours(b'\x12\x10', [])
    n = 2 * lav + 1
    code = (ctypes.c_uint32 * n)()
    bits = (ctypes.c_uint8 * n)()
    for c, v in codes.items():
        code[v + lav] = int(c, 2)
        bits[v + lav] = len(c)
    _ours.at_code.argtypes = [ctypes.c_int, ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint8)]
    _ours.at_code(table, code, bits)

def set_ps_code(table, lo, codes):
    """Give src/ps.c's code table `table` (index as in pstables.CODES, smallest value lo) these codewords."""
    ours(b'\x12\x10', [])
    n = {-14: 29, -30: 61, -7: 15}[lo]
    code = (ctypes.c_uint32 * n)()
    bits = (ctypes.c_uint8 * n)()
    for c, v in codes.items():
        code[v - lo] = int(c, 2)
        bits[v - lo] = len(c)
    _ours.at_ps_code.argtypes = [ctypes.c_int, ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint8)]
    _ours.at_ps_code(table, code, bits)
