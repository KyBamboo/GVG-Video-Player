# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What the WMA Lossless probes share (tools/wmaprobe).

Windows' WMA decoder is the oracle (build/wmaoracle.dll, oracle.c), and Windows' WMA encoder, in its variable bit rate
mode at quality 100, makes real streams: lossless() finds its type for a format, encode() runs it, decode() decodes
packets with Windows' decoder. A lossless stream must decode back to its input, which makes every encoder stream a
test. GVG's own decoder (src/wmall.c) is reachable through build/wmalltest.dll (wmalltest.c) as ours(); the Python
model (wmall_model.py) is model().

For what the encoder never writes, streams are built field by field: Made is a made-up format (codec data to match),
Writer writes frames as the model reads them (frame() and its subframes' settings), pack() lays frames out in
packets as the encoder does, and compare() decodes the result with Windows, the model and ours.
"""
import ctypes, os
import numpy as np
import wmaprolib as w
import wmall_model as M

# ---------------------------------------------------------------------------
# Windows' encoder and decoder

class Type:
    """An output type the encoder offers (wo_qtypes: 40 int32)."""
    def __init__(self, r, quality, index, inp):
        self.tag, self.rate, self.channels, self.bits, avg, self.block_align, self.mask, size = r[:8]
        self.avg_bytes = avg
        self.bitrate = avg * 8
        self.codec_data = b''.join(int(x & 0xffffffff).to_bytes(4, 'little') for x in r[8:40])[:size]
        self.quality, self.index, self.inp = quality, index, inp
        d = self.codec_data
        self.flags = d[14] | d[15] << 8 if len(d) >= 16 else 0
        self.cmask = int.from_bytes(d[2:6], 'little') if len(d) >= 6 else 0

    def __repr__(self):
        return '%d Hz %d ch %d bit, %d-byte packets, options 0x%04x' % (self.rate, self.channels, self.bits,
                                                                       self.block_align, self.flags)

def qtypes(tag, rate, ch, bits, mask, quality):
    """The output types the encoder of `tag` offers for this PCM, at `quality` (-1: its plain mode)."""
    cap = 512
    rec = (ctypes.c_int32 * (40 * cap))()
    n = w.oracle().wo_qtypes(tag, rate, ch, bits, mask, quality, rec, cap)
    return [Type(rec[40 * i:40 * i + 40], quality, i, (rate, ch, bits, mask)) for i in range(max(0, min(n, cap)))]

MASKS = {1: 4, 2: 3, 6: 0x3f, 8: 0x63f}

def lossless(rate, ch, bits):
    """The encoder's WMA Lossless type for this PCM, or None."""
    for t in qtypes(0x163, rate, ch, bits, MASKS.get(ch, (1 << ch) - 1), 100):
        if t.tag == 0x163:
            return t
    return None

FORMATS = [(44100, 2, 16), (44100, 2, 24), (48000, 2, 24), (48000, 6, 24), (88200, 2, 24), (88200, 6, 24),
           (96000, 2, 24), (96000, 6, 24)]  # what the encoder offers

def encode(t, pcm):
    """pcm: (frames, channels) ints. Returns the packets as bytes, and each output sample's (time, input fed, size)."""
    rate, ch, bits, mask = t.inp
    pcm = np.ascontiguousarray(pcm, dtype=np.int16 if bits == 16 else np.int32)
    frames = pcm.shape[0]
    cap = frames * ch * 4 + (1 << 22)
    out = (ctypes.c_uint8 * cap)()
    scap = 1 << 16
    stamps = (ctypes.c_int64 * (2 * scap))()
    ns = ctypes.c_int()
    rec = (ctypes.c_int32 * 40)()
    n = w.oracle().wo_qencode(t.tag, rate, ch, bits, mask, t.quality, t.index, pcm.ctypes.data_as(ctypes.c_void_p),
                              frames, out, cap, stamps, scap, ctypes.byref(ns), rec)
    if n < 0:
        raise RuntimeError('the encoder failed (%d)' % n)
    st = [(stamps[2 * i], stamps[2 * i + 1] >> 32, stamps[2 * i + 1] & 0xffffffff) for i in range(ns.value)]
    return bytes(out[:n]), st

def decode(t, data):
    """Windows' decode of whole packets: integer samples (frames, channels)."""
    count = len(data) // t.block_align
    cap = (count * 65536 + 65536) * t.channels
    out = (ctypes.c_float * cap)()
    scap = 1 << 16
    st = (ctypes.c_int64 * (2 * scap))()
    ns = ctypes.c_int()
    n = w.oracle().wo_decode_ex(t.tag, t.codec_data, len(t.codec_data), t.rate, t.channels, t.bits,
                                t.cmask if t.channels > 2 else 0, t.avg_bytes, t.block_align, data, count, 1,
                                None, out, cap, st, scap, ctypes.byref(ns))
    if n < 0:
        raise RuntimeError('the decoder refused the stream (%d)' % n)
    y = np.frombuffer(out, dtype=np.float32, count=n).reshape(-1, t.channels).astype(np.float64)
    return np.round(y * (1 << (t.bits - 1))).astype(np.int64)

_ours = None
def ours(t, data, max_samples):
    """GVG's decode (build/wmalltest.dll): (integer samples, damaged frames)."""
    global _ours
    if _ours is None:
        _ours = ctypes.CDLL(os.path.join(w.BUILD, 'wmalltest.dll'))
    count = len(data) // t.block_align
    cap = (max_samples + 65536) * t.channels
    pcm = (ctypes.c_int32 * cap)()
    err = ctypes.create_string_buffer(128)
    dmg = ctypes.c_int()
    n = _ours.wlt_decode(t.rate, t.channels, t.bitrate, t.block_align, t.codec_data, len(t.codec_data), data, count,
                         pcm, cap, err, ctypes.byref(dmg))
    if n < 0:
        raise RuntimeError(err.value.decode())
    return np.frombuffer(pcm, dtype=np.int32, count=n * t.channels).reshape(-1, t.channels).astype(np.int64), \
        dmg.value

def model(t, data, log=None):
    d = M.Decoder(t.rate, t.channels, t.bits, t.codec_data, t.block_align, log=log)
    return d.decode(data)[0]

# ---------------------------------------------------------------------------
# Streams built field by field

class Made:
    """A format made up (codec data to match): any rate, channels, sample size and encode options."""
    def __init__(self, rate=44100, channels=2, bits=16, flags=0x1a1, block_align=13375, mask=None):
        self.tag = 0x163
        self.rate, self.channels, self.bits, self.block_align, self.flags = rate, channels, bits, block_align, flags
        self.avg_bytes = block_align * rate // 2048
        self.bitrate = self.avg_bytes * 8
        self.cmask = mask if mask is not None else MASKS.get(channels, (1 << channels) - 1)
        self.codec_data = bytes([bits, 0]) + self.cmask.to_bytes(4, 'little') + bytes(8) + \
            bytes([flags & 255, flags >> 8]) + bytes(2)

    def __repr__(self):
        return 'made-up %d Hz %d ch %d bit options 0x%04x' % (self.rate, self.channels, self.bits, self.flags)

# The settings Windows' encoder sends in every seekable subframe: a fixed filter of order 1 (61 / 64), mid/side, one
# LMS filter of order 16, scaling 12, in each channel, average scale 5, quantiser step 1.
ENCODER = dict(arith=0, ac=(1, 6, [61]), inter=1, mclms=None, send=0, lms=None, movave=5, quant=1)

def settings(nch, **kw):
    """A seekable subframe's settings: the encoder's, changed by kw. lms: per channel, [(order, scaling, coefficients
    sent as (count, bits, values) or None)]; mclms: dict(order=, scaling=, send=(bits, coefficients, cross) or None)."""
    p = dict(ENCODER)
    p['lms'] = [[(16, 12, None)] for _ in range(nch)]
    p.update(kw)
    return p

class Writer:
    """Writes frames as the model reads them, keeping the residue code's running sums."""
    def __init__(self, t):
        self.t = t
        self.d = M.Decoder(t.rate, t.channels, t.bits, t.codec_data, t.block_align)
        self.sums = [0] * t.channels
        self.p = None
        self.bits = []

    def put(self, v, n):
        if n:
            assert 0 <= v < (1 << n), (v, n)
            self.bits.append(format(v, '0%db' % n))

    def sput(self, v, n):
        assert -(1 << (n - 1)) <= v < (1 << (n - 1)), (v, n)
        self.put(v & ((1 << n) - 1), n)

    def tiles(self, lens, fixed=0):
        d = self.d
        if d.max_sub == 1:
            assert lens == [d.F]
            return
        self.put(fixed, 1)
        at = 0
        for n in lens:
            if not fixed and d.nch > 1 and at != d.F - d.min_sub:
                for c in range(d.nch):
                    self.put(1, 1)
            if at == d.F - d.min_sub:
                assert n == d.min_sub
            else:
                assert n % d.min_sub == 0
                self.put(n // d.min_sub - 1, M.log2(d.max_sub - 1) + 1)
            at += n

    def settings(self, p):
        nch = self.t.channels
        self.put(1, 1)
        self.put(p['arith'], 1)
        self.put(int(p['ac'] is not None), 1)
        self.put(p['inter'], 1)
        self.put(int(p['mclms'] is not None), 1)
        if p['ac'] is not None:
            order, scaling, coefs = p['ac']
            self.put(order - 1, 4)
            self.put(scaling, 4)
            for c in coefs:
                self.put(c - 1, scaling)
        if p['mclms'] is not None:
            m = p['mclms']
            self.put(m['order'] // 2 - 1, 4)
            self.put(m['scaling'], 4)
            self.put(int(m.get('send') is not None), 1)
            if m.get('send') is not None:
                nb, coefs, cross = m['send']
                self.put(nb - 2, M.ceil_log2(m['scaling'] + 1))
                for v in coefs + cross:
                    self.sput(v, nb)
        self.put(p['send'], 1)
        for c in range(nch):
            fs = p['lms'][c]
            self.put(len(fs) - 1, 3)
            for o, s, co in fs:
                self.put(o // 8 - 1, 7)
            for o, s, co in fs:
                self.put(s, 4)
            if p['send']:
                for o, s, co in fs:
                    count, nb, vals = co
                    self.put(count - 1, M.ceil_log2(o))
                    self.put(nb - 2, M.ceil_log2(s + 1))
                    for v in vals:
                        self.sput(v, nb)
        self.put(p['movave'], 3)
        self.put(p['quant'] - 1, 8)
        self.p = p
        self.sums = [0] * nch  # every channel's, as the decoder

    def residues(self, c, vals, seekable, ave, transient=(0, 0)):
        t, m = self.t, self.p['movave']
        self.put(transient[0], 1)
        if transient[0]:
            self.put(transient[1], M.log2(len(vals)))
        i = 0
        if seekable:
            self.put(ave, t.bits)
            self.sums[c] = ave << 6
            self.sput(vals[0], t.bits + (1 if self.p['inter'] else 0))
            i = 1
        for v in vals[i:]:
            r = 2 * v if v >= 0 else -2 * v - 1
            mean = (self.sums[c] + (1 << m)) >> (m + 1)
            rb = M.ceil_log2(mean) if mean > 1 else 0
            q, rem = r >> rb, r & ((1 << rb) - 1)
            if q < 32:
                self.put((1 << (q + 1)) - 2, q + 1)  # q ones, a zero
            else:
                extra = q - 32
                nb = max(1, extra.bit_length())
                self.put((1 << 33) - 2, 33)
                self.put(nb - 1, 5)
                self.put(extra, nb)
            self.put(rem, rb)
            self.sums[c] = r + self.sums[c] - (self.sums[c] >> m)

    def subframe(self, n, seek=None, raw=0, coded=None, lpc=None, shift=0, res=None, ave=None, transient=None):
        """res: per channel, the residues (or raw samples); lpc: (order, scaling, integer bits, per channel coefs)."""
        nch = self.t.channels
        if seek is not None:
            self.settings(seek)
        else:
            self.put(0, 1)
        self.put(raw, 1)
        coded = coded or [1] * nch
        if not raw:
            for c in range(nch):
                self.put(coded[c], 1)
            if self.d.lpc_bit:
                self.put(int(lpc is not None), 1)
                if lpc is not None:
                    order, scaling, intbits, coefs = lpc
                    self.put(order - 1, 5)
                    self.put(scaling, 4)
                    self.put(intbits - 1, 3)
                    for c in range(nch):
                        for v in coefs[c]:
                            self.sput(v, scaling + intbits)
        self.put(int(bool(shift)), 1)
        if shift:
            self.put(shift, 5)
        if raw:
            for c in range(nch):
                for v in res[c]:
                    self.sput(v, self.t.bits - shift)
        else:
            for c in range(nch):
                if coded[c]:
                    self.residues(c, res[c], seek is not None, ave[c] if ave else 0,
                                  transient[c] if transient else (0, 0))

    def frame(self, lens, subs, drc=0, skip=None, fixed=0):
        """subs: subframe() arguments for each subframe (n filled in). Returns the frame's bits, its last one left
        for pack()."""
        self.bits = []
        self.tiles(lens, fixed)
        if self.d.drc:
            self.put(drc, 8)
        if skip:
            nb = M.log2(2 * self.d.F)
            self.put(1, 1)
            for s in skip:
                self.put(int(s is not None), 1)
                if s is not None:
                    self.put(s, nb)
        else:
            self.put(0, 1)
        for n, kw in zip(lens, subs):
            self.subframe(n, **kw)
        return ''.join(self.bits)

def random_residues(rng, nch, n, scale=2, first=0):
    r = [list(map(int, rng.integers(-scale, scale + 1, n))) for _ in range(nch)]
    for c in range(nch):
        r[c][0] = first
    return r

def pack(t, frames, seekable=None):
    """Frames (their bits but the last) into packets as Windows' encoder lays them out: each frame followed at once
    by the next, its last bit set when the next begins in the packet it began in, each packet saying how many bits
    at its start finish a frame begun before (and the last packet, a count past its end)."""
    A = t.block_align
    L = M.log2(A) + 4
    P = A * 8 - 6 - L
    pos, stream, starts = 0, [], []
    for i, f in enumerate(frames):
        k = pos // P
        e = pos + len(f) + 1
        more = int(i < len(frames) - 1 and e < (k + 1) * P)
        stream.append(f + str(more))
        starts.append(pos)
        pos = e
    s = ''.join(stream)
    npk = (len(s) + P - 1) // P
    s += '0' * (npk * P - len(s))
    ends = [starts[i] + len(stream[i]) for i in range(len(frames))]
    out = bytearray()
    for k in range(npk):
        count = 0
        for i in range(len(frames)):
            if starts[i] < k * P < ends[i]:
                count = ends[i] - k * P
        if k == npk - 1 and not any(k * P <= st < (k + 1) * P for st in starts):
            count = (1 << L) - 1  # past the end: nothing begins here
        flag = int(any(seekable[i] for i in range(len(frames)) if k * P <= starts[i] < (k + 1) * P)) if seekable \
            else 0
        bits = format(k & 15, '04b') + str(flag) + '0' + format(min(count, (1 << L) - 1), '0%db' % L) + \
            s[k * P:(k + 1) * P]
        out += int(bits, 2).to_bytes(A, 'big')
    return bytes(out)

def compare(t, data):
    """Windows' decode against the model's and ours: (Windows, model, ours) as integer samples (None if one
    refuses)."""
    try:
        y = decode(t, data)
    except RuntimeError:
        y = None
    try:
        z = model(t, data)
    except (M.Unsupported, M.Damaged, EOFError):
        z = None
    try:
        c, dmg = ours(t, data, (len(y) if y is not None else 0) + 65536)
    except RuntimeError:
        c = None
    return y, z, c

def first_difference(a, b):
    """None if equal; else the first sample where they differ (or the shorter length)."""
    if a is None or b is None:
        return None if a is None and b is None else 0
    m = min(len(a), len(b))
    d = np.nonzero(np.any(a[:m] != b[:m], axis=1))[0]
    if len(d):
        return int(d[0])
    return None if len(a) == len(b) else m
