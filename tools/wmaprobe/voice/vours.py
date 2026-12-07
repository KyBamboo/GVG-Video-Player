# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""GVG's decoder (build/wmavoicetest.dll, src/wmavoice.c built with WMAVOICE_PROBES) on the same packets as Windows'."""
import ctypes, os
import numpy as np

_dll = None

def dll():
    global _dll
    if _dll is None:
        _dll = ctypes.CDLL(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', 'build',
                                        'wmavoicetest.dll'))
        _dll.wvt_table.restype = ctypes.c_double
        _dll.wvt_table.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_double]
    return _dll

def ours(t, data):
    """Our decode of whole packets: 16-bit samples as floats, and the count of damaged superframes."""
    count = len(data) // t.block_align
    cap = count * 32768 + 4096
    pcm = (ctypes.c_int16 * cap)()
    err = ctypes.create_string_buffer(128)
    dmg = ctypes.c_int()
    cd = bytes(t.codec_data)
    n = dll().wvt_decode(t.rate, t.bitrate, t.block_align, cd, len(cd), bytes(data), count, pcm, cap, err,
                         ctypes.byref(dmg))
    if n < 0:
        raise RuntimeError(err.value.decode())
    return np.frombuffer(pcm, dtype=np.int16, count=n).astype(np.float64), dmg.value

def ours_f(t, data):
    """Unrounded float output (times 32768), for finite differences."""
    count = len(data) // t.block_align
    cap = count * 32768 + 4096
    pcm = (ctypes.c_float * cap)()
    err = ctypes.create_string_buffer(128)
    cd = bytes(t.codec_data)
    n = dll().wvt_decode_f(t.rate, t.bitrate, t.block_align, cd, len(cd), bytes(data), count, pcm, cap, err)
    if n < 0:
        raise RuntimeError(err.value.decode())
    return np.frombuffer(pcm, dtype=np.float32, count=n).astype(np.float64)

def raw(on):
    """1: our decoder outputs its synthesis, before the postfilter (the readouts compare that)."""
    dll().wvt_raw(ctypes.c_int(int(on)))

# the measured tables the probes can change (wmavoice_probe_table)
SEQ, GAIN_SILENCE, GAIN_HARD, FCB_CB, ACB_GAIN, IPOL2, IPOL1, WIENER_CURVE, WIENER_MODE = range(9)

def table(which, i, value):
    """Sets entry i of a measured table in our decoder; returns the old value."""
    return dll().wvt_table(which, i, value)

def get_table(which):
    n = int(dll().wvt_table(which, -1, 0))
    out = []
    for i in range(n):
        v = dll().wvt_table(which, i, 0)
        dll().wvt_table(which, i, v)
        out.append(v)
    return np.array(out)

def superframes():
    """Per superframe of the last decode: start bit, end bit, the three frame types."""
    buf = (ctypes.c_int * 16384)()
    n = dll().wvt_superframes(buf, 16384)
    return np.frombuffer(buf, dtype=np.int32, count=n).reshape(-1, 5)

def frame_types():
    return superframes()[:, 2:5].reshape(-1)

def units():
    """Per postfilter unit of the last decode: smoothed, pitch, LPC[16], gain ratio, gain."""
    buf = (ctypes.c_float * 65536)()
    n = dll().wvt_units(buf, 65536)
    return np.frombuffer(buf, dtype=np.float32, count=n).reshape(-1, 20)

def compare(t, data, label=''):
    import vlib as V
    w = V.decode(t, data)
    o, dmg = ours(t, data)
    n = min(len(w), len(o))
    d = w[:n] - o[:n]
    sig = np.sqrt((w[:n] ** 2).mean()) + 1e-9
    print('%-28s Windows %d samples, ours %d (damaged %d): max |diff| %.0f, rms diff %.2f of %.1f, SNR %.1f dB' % (
        label, len(w), len(o), dmg, np.abs(d).max() if n else 0, np.sqrt((d ** 2).mean()) if n else 0, sig,
        snr(w, o)))
    return w, o

def snr(w, o):
    n = min(len(w), len(o))
    e = ((w[:n] - o[:n]) ** 2).sum()
    return 10 * np.log10((w[:n] ** 2).sum() / max(e, 1e-9))
