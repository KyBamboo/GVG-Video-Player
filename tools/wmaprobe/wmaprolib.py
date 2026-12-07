# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What the WMA Pro probes share (tools/wmaprobe).

Windows' WMA decoder is the oracle (build/wmaoracle.dll, oracle.c), and for
WMA Pro Windows' WMA encoder makes real streams to check against: types()
lists what it offers, encode() runs it, decode() decodes packets with the
decoder (its high-resolution output on, so that every channel count and rate
comes out as float). GVG's own decoder (src/wmapro.c) is reachable through
build/wmaprotest.dll (wmaprotest.c) as ours().

Streams are built as Windows' encoder lays them out: frames (bit strings
that start with their length field and end with the 'another frame begins
in this packet' bit) run on from packet to packet, each packet saying how
many bits at its start finish the frame begun before (packets()). A probe
builds frames from fields with the helpers below, puts a silent frame before
them and two after, and reads Windows' output back: whether the frame parsed
(Windows drops one that doesn't end exactly where its length says), and the
coefficients of a block (a forward MDCT inverts the decoder's transform
exactly).

The codes come from src/wmapro_tables.h, as wmapro_codes.py measured them.
"""
import ctypes, math, os, re
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
SRC = os.path.join(ROOT, 'src')
BUILD = os.path.join(ROOT, 'build')

_oracle = None
def oracle():
    global _oracle
    if _oracle is None:
        _oracle = ctypes.CDLL(os.path.join(BUILD, 'wmaoracle.dll'))
    return _oracle

# ---------------------------------------------------------------------------
# Windows' encoder and decoder

class Type:
    """One of the encoder's output types (wo_types)."""
    def __init__(self, tag, index, r):
        self.tag, self.index = tag, index
        self.rate, self.channels, self.bits, avg, self.block_align, self.mask, n = r[:7]
        self.avg_bytes = avg
        self.bitrate = avg * 8
        self.codec_data = b''.join(int(x & 0xffffffff).to_bytes(4, 'little') for x in r[7:16])[:n]
        d = self.codec_data
        self.flags = d[14] | d[15] << 8 if len(d) >= 16 else 0
        self.adv = d[16] | d[17] << 8 if len(d) >= 18 else 0  # WMA 10 Pro's low bit rate options
        self.cmask = int.from_bytes(d[2:6], 'little') if len(d) >= 6 else 0

    def __repr__(self):
        return 'type %d: %d Hz %d ch %d bit %d bit/s align %d options 0x%04x%s' % (
            self.index, self.rate, self.channels, self.bits, self.bitrate, self.block_align, self.flags,
            ' low bit rate 0x%04x' % self.adv if self.adv else '')

def types(tag=0x162):
    cap = 4096
    rec = (ctypes.c_int32 * (16 * cap))()
    n = oracle().wo_types(tag, rec, cap)
    return [Type(tag, i, rec[16 * i:16 * i + 16]) for i in range(max(0, min(n, cap)))]

def find(rate, channels, bits, bitrate, lbr=False):
    """The type nearest a bit rate (standard ones, or low bit rate ones)."""
    best = None
    for t in types():
        if (t.rate, t.channels, t.bits) == (rate, channels, bits) and bool(t.adv) == lbr:
            if best is None or abs(t.bitrate - bitrate) < abs(best.bitrate - bitrate):
                best = t
    return best

class Made:
    """A type made up for a rate, channel count and encode options the encoder doesn't offer (codec data to match)."""
    def __init__(self, rate, channels, flags=0xe0, bits=16, block_align=8192, mask=None):
        self.tag, self.index = 0x162, -1
        self.rate, self.channels, self.bits, self.block_align, self.flags, self.adv = rate, channels, bits, \
            block_align, flags, 0
        self.bitrate = block_align * 8 * rate // 4096
        self.avg_bytes = self.bitrate // 8
        self.cmask = mask if mask is not None else {1: 4, 2: 3, 5: 0x37, 6: 0x3f, 8: 0x63f}.get(channels,
                                                                                         (1 << channels) - 1)
        self.codec_data = bytes([bits, 0]) + self.cmask.to_bytes(4, 'little') + bytes(8) + \
            bytes([flags & 255, flags >> 8]) + bytes(2)

    def __repr__(self):
        return 'made-up %d Hz %d ch options 0x%04x' % (self.rate, self.channels, self.flags)

def encode(t, pcm):
    """pcm: (frames, channels) ints, 16- or 24-bit values. Returns the packets."""
    pcm = np.ascontiguousarray(pcm, dtype=np.int16 if t.bits == 16 else np.int32)
    frames = pcm.shape[0]
    cap = int(frames / t.rate * t.avg_bytes * 2) + 64 * t.block_align
    out = (ctypes.c_uint8 * cap)()
    scap = 1 << 16
    stamps = (ctypes.c_int64 * (2 * scap))()
    ns = ctypes.c_int()
    n = oracle().wo_encode(t.tag, t.index, pcm.ctypes.data_as(ctypes.c_void_p), frames, out, cap, stamps, scap,
                           ctypes.byref(ns))
    if n < 0:
        raise RuntimeError('the encoder failed (%d)' % n)
    data = bytes(out[:n])
    return [data[i:i + t.block_align] for i in range(0, len(data), t.block_align)]

def decode(t, packets):
    """Windows' decode of the packets: float samples (frames, channels)."""
    data = b''.join(packets)
    cap = (int(len(data) * 8 / max(t.bitrate, 1) * t.rate * 2) + 16 * 8192) * t.channels
    out = (ctypes.c_float * cap)()
    scap = 1 << 16
    st = (ctypes.c_int64 * (2 * scap))()
    ns = ctypes.c_int()
    n = oracle().wo_decode_ex(t.tag, t.codec_data, len(t.codec_data), t.rate, t.channels, t.bits,
                              t.cmask if t.channels > 2 else 0, t.avg_bytes, t.block_align, data, len(packets), 1,
                              None, out, cap, st, scap, ctypes.byref(ns))
    if n < 0:
        raise RuntimeError('the decoder refused the stream (%d)' % n)
    return np.frombuffer(out, dtype=np.float32, count=n).reshape(-1, t.channels).astype(np.float64)

_ours = None
def ours(t, packets):
    """GVG's decode (build/wmaprotest.dll): (samples, damaged frames)."""
    global _ours
    if _ours is None:
        _ours = ctypes.CDLL(os.path.join(BUILD, 'wmaprotest.dll'))
    data = b''.join(packets)
    cap = (int(len(data) * 8 / max(t.bitrate, 1) * t.rate * 2) + 16 * 8192) * t.channels
    pcm = (ctypes.c_float * cap)()
    err = ctypes.create_string_buffer(128)
    dmg = ctypes.c_int()
    n = _ours.wpt_decode(t.rate, t.channels, t.bitrate, t.block_align, t.codec_data, len(t.codec_data), data,
                         len(packets), pcm, cap, err, ctypes.byref(dmg))
    if n < 0:
        raise RuntimeError(err.value.decode())
    return np.frombuffer(pcm, dtype=np.float32, count=n * t.channels).reshape(-1, t.channels).astype(np.float64), \
        dmg.value

def read_file(path, rate, channels, seconds):
    """A file's audio as 16-bit PCM through Media Foundation (real material to encode)."""
    cap = int(rate * seconds)
    buf = (ctypes.c_int16 * (cap * channels))()
    n = oracle().wo_read_file(path, rate, channels, buf, cap)
    if n < 0:
        return None
    return np.frombuffer(buf, dtype=np.int16, count=n * channels).reshape(-1, channels).astype(np.int32)

def signal(rate, channels, seconds, bits=16, seed=1):
    """A test signal: gliding tones, noise bursts, clicks (for short blocks), different in every channel."""
    rng = np.random.default_rng(seed)
    n = int(rate * seconds)
    t = np.arange(n) / rate
    out = np.zeros((n, channels))
    for c in range(channels):
        f0 = 110 * (1 + c * 0.37)
        x = 0.2 * np.sin(2 * np.pi * (f0 * t + 30 * t * t / seconds))
        x += 0.1 * np.sin(2 * np.pi * (f0 * 3.01) * t) * (0.5 + 0.5 * np.sin(2 * np.pi * 0.5 * t))
        x += 0.05 * rng.standard_normal(n) * (np.sin(2 * np.pi * (0.7 + 0.1 * c) * t) > 0.6)
        for k in range(int(seconds * 3)):
            at = int(rng.integers(0, n - 200))
            x[at:at + 200] += 0.5 * np.exp(-np.arange(200) / 30) * rng.choice([-1, 1])
        out[:, c] = x
    if channels >= 2:
        out[:, 1] = 0.7 * out[:, 0] + 0.3 * out[:, 1]  # correlated, as real stereo
    full = 32767 if bits == 16 else 8388607
    return np.clip(np.round(out * full * 0.8), -full - 1, full).astype(np.int32)

def snr(ref, y):
    """Per channel, over the common length."""
    m = min(len(ref), len(y))
    return [10 * math.log10(max(np.sum(ref[:m, c] ** 2), 1e-30) / max(np.sum((ref[:m, c] - y[:m, c]) ** 2), 1e-300))
            for c in range(ref.shape[1])]

# ---------------------------------------------------------------------------
# Frames and packets

def frame_len_field(t):
    return t.block_align.bit_length() - 1 + 4

def bits_of(b):
    return ''.join(format(x, '08b') for x in b)

def frames(t, pk):
    """The frames of a stream (bit strings from their length fields): [(packet they begin in, bits)]"""
    L = frame_len_field(t)
    out, partial = [], None
    for i, k in enumerate(pk):
        b = bits_of(k)
        prev = int(b[6:6 + L], 2)
        at = 6 + L
        if partial is not None and len(partial[1]) < L and not prev:
            partial = None  # (a tail too short for a length that nothing finishes: padding)
        if partial is not None:  # the frame begun before: its declared length says how much more
            need = int(partial[1][:L], 2) - len(partial[1]) if len(partial[1]) >= L else prev
            if len(partial[1]) >= L and int(partial[1][:L], 2) == t.block_align * 8 and prev > need:
                need = prev  # the field says a whole packet or more: the packet's count goes on to the frame's end
            if need > len(b) - at:
                partial = (partial[0], partial[1] + b[at:])
                continue
            out.append((partial[0], partial[1] + b[at:at + need]))
            partial = None
        at += prev
        while at < len(b):
            if at + L > len(b):  # a frame whose length field goes on into the next packet (as src/wmapro.c reads it)
                partial = (i, b[at:])
                break
            n = int(b[at:at + L], 2)
            if n == 0:
                break
            if at + n > len(b):
                partial = (i, b[at:])
                break
            out.append((i, b[at:at + n]))
            at += n
            if b[at - 1] == '0':
                break
    return out

def to_bytes(bits, size):
    bits = bits + '0' * (-len(bits) % 8)
    b = bytes(int(bits[i:i + 8], 2) for i in range(0, len(bits), 8))
    return b[:size].ljust(size, b'\0')

def frame(t, body):
    """A frame from its body (the bits after the length field, up to the last bit, which packets() sets)."""
    L = frame_len_field(t)
    n = L + len(body) + 1
    if n >= 1 << L:
        raise ValueError('frame too long')
    return format(n, '0%db' % L) + body + '1'

def packets(t, frames, seq0=0, tail=4):
    """The frames laid out in packets as Windows' encoder lays them out, then `tail` packets of padding."""
    L = frame_len_field(t)
    room = t.block_align * 8 - 6 - L
    starts, acc = [], 0
    for f in frames:
        starts.append(acc)
        acc += len(f)
    fixed = []
    for i, f in enumerate(frames):
        nxt = starts[i + 1] // room if i + 1 < len(frames) else None
        fixed.append(f[:-1] + ('1' if nxt == starts[i] // room else '0'))
    stream = ''.join(fixed)
    out, seq, pos = [], seq0, 0
    while pos < len(stream) + tail * room:
        owed = 0
        for a, f in zip(starts, fixed):
            if a < pos < a + len(f):
                owed = a + len(f) - pos
        out.append(to_bytes(format(seq % 16, '04b') + '10' + format(min(owed, room), '0%db' % L) +
                            stream[pos:pos + room], t.block_align))
        pos += room
        seq += 1
    return out

# ---------------------------------------------------------------------------
# Codes (from src/wmapro_tables.h)

def _array(name):
    src = open(os.path.join(SRC, 'wmapro_tables.h')).read()
    m = re.search(r'%s\[\d+\] = \{(.*?)\n\};' % re.escape(name), src, re.S)
    if not m:
        raise KeyError(name)
    return m.group(1)

def _rows(name):
    return [tuple(int(x, 0) for x in r.split(',')) for r in re.findall(r'\{ ([^{}]*) \}', _array(name))]

class Code:
    def __init__(self, rows, kind):
        self.words = {}
        for r in rows:
            bits = format(r[0], '0%db' % r[1])
            self.words[bits] = r[2:]
        self.kind = kind
        self.by_value = {v: k for k, v in self.words.items()}

_codes = {}
def code(name):
    """'coef0', 'coef1', 'sfrl' (rows: run, level; level 0 run 1: end, run 0: escape), 'sf' (delta), 'vec4', 'vec2',
    'vec1' (packed values, 0xffff: escape)"""
    if name not in _codes:
        _codes[name] = Code(_rows('wmapro_' + name), name)
    return _codes[name]

def default_matrix(n):
    v = [int(x) for x in re.findall(r'-?\d+', _array('wmapro_default%d' % n))]
    return np.array(v, dtype=float).reshape(n, n) / 256

# ---------------------------------------------------------------------------
# Building frames (coefficient code 0, flat scale factors unless given)

def large(v):
    return '0' + format(v, '08b') if v < 256 else '10' + format(v, '016b') if v < 65536 else \
        '110' + format(v, '024b') if v < 1 << 24 else '111' + format(v, '031b')

def coefs(bins_levels, n, table=0):
    """The coefficient section of a channel: the table bit, run/level words for [(bin, level)...] (the escape where
    no word fits), the end of block unless the last coefficient fills the block. A word's sign bit: 0 positive."""
    c = code('coef%d' % table)
    esc = c.by_value[(0, 0)]
    eob = c.by_value[(1, 0)]
    out, at = str(table), 0
    for b, lv in bins_levels:
        run, level = b - at, abs(lv)
        w = c.by_value.get((run, level))
        if w is not None:
            out += w + ('1' if lv < 0 else '0')
        else:
            r = '0' if run == 0 else '10' + format(run - 1, '02b') if run <= 4 else \
                '110' + format(run - 4, '0%db' % (n - 1).bit_length())
            out += esc + large(level) + r + ('1' if lv < 0 else '0')
        at = b + 1
    return out + (eob if at < n else '')

def dpcm(deltas, step=1):
    """A channel's scale factors (first subframe of a frame): the step, then a delta per band."""
    c = code('sf')
    return format(step - 1, '02b') + ''.join(c.by_value[(d,)] for d in deltas)

def num_vec_bits(n):
    return ((n + 3) // 4).bit_length()

CRITICAL = [100, 200, 300, 400, 510, 630, 770, 920, 1080, 1270, 1480, 1720, 2000, 2320, 2700, 3150, 3700, 4400,
            5300, 6400, 7700, 9500, 12000, 15500, 20675, 28575, 41375, 63875]

def band_offsets(n, rate):
    """Band edges of an n-coefficient block, as src/wmapro.c has them."""
    off = [0]
    for f in CRITICAL:
        o = (n * 2 * f // rate + 2) & ~3
        if o > off[-1]:
            off.append(o)
        if o >= n:
            break
    off[-1] = n
    return off

def frame_len(rate, flags=0xe0):
    fb = 9 if rate <= 16000 else 10 if rate <= 22050 else 11 if rate <= 48000 else 12 if rate <= 96000 else 13
    return 1 << (fb + {0: 0, 2: 1, 4: -1, 6: -2}[flags & 6])

def tile_code(sizes, F, max_sub=16):
    """Every channel with the same subframes; each one's length (0 for the frame; else 1 and 2 bits of
    log2(F / n) - 1, with up to 16 subframes), none for the last when only the shortest fits."""
    lmax = int(math.log2(max_sub))
    if max_sub == 1:  # one length only: no tile bits
        return ''
    s, at = '1', 0
    for n in sizes:
        if at != F - F // max_sub:
            shift = int(round(math.log2(F // n)))
            if max_sub in (4, 16):
                s += '0' if shift == 0 else '1' + format(shift - 1, '0%db' % (lmax.bit_length() - 1))
            else:
                s += format(shift, '0%db' % lmax.bit_length())
        at += n
    return s

def stereo_subframe(n, rate, transmit=(1, 0), co=((), ()), quant=0, sf=None, ms=False):
    """A stereo subframe: no extended header, mid/side or not over every band, no vector-coded coefficients, the
    quantiser step 90 + quant, flat scale factors (or `sf` bits per channel), coefficients [(bin, level)] each"""
    nb = len(band_offsets(n, rate)) - 1
    s = '000' + ('01' if ms else '10') + ''.join(str(x) for x in transmit)
    if any(transmit):
        s += '1' + '0' * num_vec_bits(n) * 2 + format(quant & 63, '06b') + '000' + '00'
        s += ''.join(sf if sf is not None else (dpcm([0] * nb),) * 2)
        for c in range(2):
            if transmit[c]:
                s += coefs(list(co[c]), n)
    return s

def stereo_frame(subs, sizes=None, F=2048, pre='0', skip='0'):
    """A frame's body: tiles (one frame-long subframe unless sizes), post-processing bits, DRC gain, skip bits."""
    return tile_code(sizes or [F], F) + pre + '00000000' + skip + ''.join(subs) + '1'

SILENT = stereo_frame([stereo_subframe(2048, 44100, transmit=(0, 0))])

T44 = None
def t44():
    """44.1 kHz stereo at 128 kbit/s: the type the probes build frames for"""
    global T44
    if T44 is None:
        T44 = find(44100, 2, 16, 128000)
    return T44

def decode_frames(bodies, t=None, before=1, after=2):
    """Windows' decode of frame bodies, with silent frames before and after."""
    t = t or t44()
    fs = [frame(t, SILENT)] * before + [frame(t, b) for b in bodies] + [frame(t, SILENT)] * after
    return decode(t, packets(t, fs, tail=1))

_silent_len = {}
def parses(body, t=None):
    """Whether Windows decodes the frame (a frame that doesn't end where its length says is dropped)."""
    t = t or t44()
    key = id(t)
    if key not in _silent_len:
        _silent_len[key] = len(decode_frames([SILENT], t))
    return len(decode_frames([body], t)) == _silent_len[key]

_bases = {}
def coefs_at(y, start, n, ch=0, win=None):
    """The n coefficients of the block whose 2n windowed samples start at output sample `start`."""
    if n not in _bases:
        t = np.arange(2 * n)
        k = np.arange(n)
        _bases[n] = np.cos(np.pi / n * np.outer(k + 0.5, t + 0.5 + n / 2))
    w = np.sin(np.pi * (np.arange(2 * n) + 0.5) / (2 * n)) if win is None else win
    x = y[start:start + 2 * n, ch].astype(np.float64)
    if len(x) < 2 * n:
        x = np.concatenate([x, np.zeros(2 * n - len(x))])
    return _bases[n] @ (x * w) / (n / 2)

def block(y, offset, n, ch=0, F=2048):
    """The coefficients of the test frame's subframe at `offset` (the frame after decode_frames' silent one)."""
    return coefs_at(y, F // 2 + offset - n // 2, n, ch)

UNIT = 10 ** (90 / 20) / 1024 / 32768  # a level-1 coefficient at step 90 in a 2048-bin block, 16 bits

def strings(maxlen, minlen=1):
    import itertools
    for n in range(minlen, maxlen + 1):
        for bits in itertools.product('01', repeat=n):
            yield ''.join(bits)

def results_dir(args):
    out = args[args.index('--out') + 1] if '--out' in args else os.path.join(BUILD, 'wmaprobe')
    os.makedirs(out, exist_ok=True)
    return out
