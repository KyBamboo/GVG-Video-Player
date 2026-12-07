# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What the WMA probes share (tools/wmaprobe).

Windows' WMA decoder is the oracle (build/wmaoracle.dll, from oracle.c). The
probes build WMA 2 superframes (or WMA 1 frames, one to a packet) bit by bit,
decode them with it, and read the coefficients of the blocks they coded back
out of its float output with a forward MDCT, which inverts the decoder's
transform exactly. Nothing else of the decoder is looked at.

A stream is a list of blocks (dicts):
  size     the block is frame_len >> size samples
  coded    a flag per channel (default none: a silent block)
  ms       mid/side (stereo)
  gain     default 60
  noise    noise coding's band flags and levels, as a bit string
  exps     exponents per band (AAC's scale factor code; WMA 1 sends the first
           in 5 plain bits), or None to reuse
  expbits  raw exponent bits instead (LSP); expbits2 for channel 1
  coef     channel 0's coefficient bits; coef2 channel 1's (WMA 1 starts them
           at a byte of the frame)
  raw      the exponents-present bit is in expbits already
build() puts a silent frame-long block first, then the blocks (they must
fill whole frames), then silent blocks, all in one superframe, and a
superframe of silence after it; without superframes, a packet per frame.
Bit strings are '0'/'1' characters.

Format() also states the rules src/wma.c follows (which code table, whether
noise coding is on, the high bands), so that probes can test them.
"""
import ctypes, math, os, re, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
SRC = os.path.join(ROOT, 'src')
BUILD = os.path.join(ROOT, 'build')

# ---------------------------------------------------------------------------
# Options and results

def opt(args, name, default):
    """--name VALUE from args, converted like default."""
    if name in args:
        v = args[args.index(name) + 1]
        return type(default)(int(v, 0)) if isinstance(default, int) else type(default)(v)
    return default

def results_dir(args):
    d = opt(args, '--out', os.path.join(BUILD, 'wmaprobe'))
    os.makedirs(d, exist_ok=True)
    return d

# ---------------------------------------------------------------------------
# The oracle

_dll = None

def _oracle():
    global _dll
    if _dll is None:
        path = os.path.join(BUILD, 'wmaoracle.dll')
        if not os.path.exists(path):
            sys.exit('no %s: build.bat builds it' % path)
        _dll = ctypes.CDLL(path)
        _dll.wo_decode.restype = ctypes.c_int
        _dll.wo_decode.argtypes = [ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                   ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_int,
                                   ctypes.POINTER(ctypes.c_int64), ctypes.POINTER(ctypes.c_float), ctypes.c_int,
                                   ctypes.POINTER(ctypes.c_int64), ctypes.c_int, ctypes.POINTER(ctypes.c_int)]
    return _dll

def decode(fmt, superframes, per=1, times=None, stamps=False):
    """Windows' output for the superframes: float PCM (samples, channels). `per` superframes go in as one input
    sample, the k-th stamped times[k] (100 ns). stamps: also return each output sample's (time, length)."""
    a = fmt.block_align
    data = b''.join(bytes(s).ljust(a, b'\0')[:a] for s in superframes)
    n = len(superframes)
    cap = (n + 4) * 16 * fmt.frame_len * fmt.channels
    out = (ctypes.c_float * cap)()
    st = (ctypes.c_int64 * 8192)()
    nst = ctypes.c_int()
    tin = (ctypes.c_int64 * len(times))(*times) if times is not None else None
    r = _oracle().wo_decode(fmt.tag, fmt.extra, len(fmt.extra), fmt.rate, fmt.channels, fmt.bitrate // 8, a, data, n, per,
                            tin, out, cap, st, 4096, ctypes.byref(nst))
    if r < 0:
        raise RuntimeError('the WMA decoder refused the stream (%d)' % r)
    pcm = np.frombuffer(out, dtype=np.float32, count=r).reshape(-1, fmt.channels).copy()
    if stamps:
        return pcm, [(st[2 * i], st[2 * i + 1]) for i in range(nst.value)]
    return pcm

# ---------------------------------------------------------------------------
# Tables already in src (the probes test against them, or build streams with them)

def _c_array(path, name):
    t = open(path, encoding='utf-8').read()
    m = re.search(r'\b%s\b[^=]*=\s*\{(.*?)\};' % re.escape(name), t, re.S)
    if not m:
        raise KeyError('%s not in %s' % (name, path))
    return m.group(1)

def _sf_code():
    body = lambda n: [int(x) for x in re.findall(r'-?\d+', _c_array(os.path.join(SRC, 'aac_sf.h'), n))]
    code, bits = body('sf_code'), body('sf_bits')
    return [format(c, '0%db' % b) for c, b in zip(code, bits)]

SF = _sf_code()  # AAC's scale factor code: index = difference + 60

class Codes:
    """One of the run/level codes of src/wma_tables.h ('a0'...'c1'): bits for (run, level), eob, escape."""
    def __init__(self, name):
        self.name = name
        self.rl = {}
        for code, ln, run, level in re.findall(r'\{ 0x([0-9a-f]+), (\d+), (\d+), (\d+) \}',
                                                _c_array(os.path.join(SRC, 'wma_tables.h'), 'wma_code_' + name)):
            bits = format(int(code, 16), '0%db' % int(ln))
            run, level = int(run), int(level)
            if level:
                self.rl[(run, level)] = bits
            elif run == 1:
                self.eob = bits
            else:
                self.esc = bits

    def coef(self, run, level, negative=False):
        return self.rl[(run, level)] + ('1' if negative else '0')

    def escape(self, fmt, gain, level, run, negative=False):
        return self.esc + format(level, '0%db' % gain_bits(gain)) + format(run, '0%db' % fmt.frame_bits) + \
            ('1' if negative else '0')

def hgain_code():
    """The noise level differences' code from src/wma_tables.h: difference -> bits."""
    e = re.findall(r'\{ 0x([0-9a-f]+), (\d+) \}', _c_array(os.path.join(SRC, 'wma_tables.h'), 'wma_hgain'))
    return {d - 18: format(int(c, 16), '0%db' % int(n)) for d, (c, n) in enumerate(e)}

def lsp_book():
    """The LSP tables of src/wma_tables.h: (bits per field, [values per field])."""
    t = os.path.join(SRC, 'wma_tables.h')
    bits = [int(x) for x in re.findall(r'\d+', _c_array(t, 'wma_lsp_bits'))]
    rows = re.findall(r'\{([^{}]*)\}', _c_array(t, 'wma_lsp_book'))
    return bits, [[float(x) for x in re.findall(r'-?\d+\.\d+', r)] for r in rows]

def short_bands():
    """{(rate class, block): (count, sizes)} from src/wma_tables.h."""
    out = {}
    for rate, block, count, sizes in re.findall(r'\{ (\d+), (\d+), (\d+), \{ ([\d, ]+) \} \}',
                                                _c_array(os.path.join(SRC, 'wma_tables.h'), 'wma_short_bands')):
        out[(int(rate), int(block))] = (int(count), [int(x) for x in sizes.split(',')])
    return out

# ---------------------------------------------------------------------------
# Formats and the rules src/wma.c follows

CRITICAL = [100, 200, 300, 400, 510, 630, 770, 920, 1080, 1270, 1480, 1720, 2000, 2320, 2700, 3150, 3700, 4400,
            5300, 6400, 7700, 9500, 12000, 15500, 24500]  # the critical bands' edges, Hz

def critical_bands(rate, n, version=2):
    """Band sizes of an n-coefficient block from the critical bands: each edge rounded to a multiple of 4. WMA 1's
    are rounded to the nearest bin, while within the block, and the rest of it is a band, even when empty."""
    out, lpos = [], 0
    if version == 1:
        for hz in CRITICAL:
            pos = (n * 2 * hz + rate // 2) // rate
            if pos > n:
                break
            out.append(pos - lpos)
            lpos = pos
        return out + [n - lpos]
    for hz in CRITICAL:
        pos = min(((n * 2 * hz + (rate << 1)) // (4 * rate)) << 2, n)
        if pos > lpos:
            out.append(pos - lpos)
        if pos >= n:
            break
        lpos = pos
    return out

def gain_bits(gain):
    """The escape's level width at a gain."""
    return 13 if gain < 15 else 12 if gain < 32 else 11 if gain < 40 else 10 if gain < 45 else 9

class Format:
    def __init__(self, rate=44100, channels=2, bitrate=128000, flags=0x0f, version=2, extra=None):
        self.rate, self.channels, self.bitrate, self.flags, self.version = rate, channels, bitrate, flags, version
        self.tag = 0x15f + version
        self.block_align = int(bitrate / 8 * 16384 / rate + 0.5)
        # the codec data after the WAVEFORMATEX (mmreg.h): WMA 2's samples per block (4 bytes), encoding options (2)
        # and super block align (4), as Windows' encoder writes them; WMA 1's samples per block and options (2 each)
        if extra is not None:
            self.extra = extra
        elif version == 2:
            self.extra = bytes([0, 0x88, 0, 0, flags & 255, flags >> 8, 0, 0, 0, 0])
        else:
            self.extra = bytes([0, 0x08, flags & 255, flags >> 8])
        r = rate
        if version == 1:
            self.frame_bits = 9 if r <= 16000 else 10 if r <= 32000 else 11
        else:
            self.frame_bits = 9 if r <= 16000 else 10 if r <= 22050 else 11 if r <= 48000 else 12
        self.frame_len = F = 1 << self.frame_bits
        self.lsp = not flags & 1
        self.reservoir = bool(flags & 2)  # superframes; without, a packet is one frame
        if flags & 4:
            nb = ((flags >> 3) & 3) + 1 + (2 if bitrate // channels >= 32000 else 0)
            self.nb_sizes = min(nb, self.frame_bits - 7) + 1
        else:
            self.nb_sizes = 1
        self.size_bits = (self.nb_sizes - 1).bit_length()
        self.bps = bitrate / (channels * r)
        self.bps1 = self.bps * 1.6 if channels == 2 else self.bps
        self.offset_bits = int(math.log2(int(self.bps * F / 8 + 0.5))) + 2
        if version == 1:  # the rates themselves; others take the last rule
            rc = r if r in (44100, 22050, 16000, 11025, 8000) else 0
        else:
            rc = 44100 if r >= 44100 else 22050 if r >= 22050 else 16000 if r >= 16000 else 11025 if r >= 11025 else 8000
        self.rate_class = rc
        self.table = 'a' if r < 32000 or self.bps1 >= 1.16 else 'b' if self.bps1 >= 0.72 else 'c'
        self.noise = (self.bps1 < 0.61 if rc == 44100 else self.bps1 < 1.16 if rc == 22050 else
                      self.bps <= 0.75 if rc == 8000 else True)
        self.high = (0.4 if rc == 44100 else (0.7 if self.bps1 >= 0.72 else 0.6) if rc == 22050 else
                     (0.5 if self.bps > 0.5 else 0.3) if rc == 16000 else 0.7 if rc == 11025 else
                     (0.5 if self.bps <= 0.625 else 0.65) if rc == 8000 else
                     (0.75 if self.bps >= 0.8 else 0.6 if self.bps >= 0.6 else 0.5))
        # WMA 1 codes from bin 3 (noise coding fills bins 0 to 2), and three bins fewer at the top with VLC
        # exponents unless noise coding fills the top
        self.coef_start = 3 if version == 1 else 0

    def __repr__(self):
        return '%sWMA %d, %d Hz %d ch %d bit/s flags 0x%x' % ('', self.version, self.rate, self.channels, self.bitrate,
                                                           self.flags)

    def n(self, k):
        return self.frame_len >> k

    def ncoef(self, k):
        F = self.frame_len
        return (F - F * 9 // 100) >> k

    def coef_end(self, k):
        """The bin after the last coded coefficient."""
        return self.ncoef(k) - (3 if self.version == 1 and not self.noise and not self.lsp else 0)

    def bands(self, k):
        """Exponent band sizes of block size k, as src/wma.c has them (zero-size bands included)."""
        n, r = self.n(k), self.rate
        if self.version == 1:
            return critical_bands(r, n, 1)
        sclass = 44100 if r >= 44100 else 32000 if r >= 32000 else 22050 if r >= 22050 else 0
        tab = short_bands().get((sclass, n))
        if tab:
            count, sizes = tab
            b = sizes + [n - sum(sizes)]
            return b + [0] * (count - len(b))
        return critical_bands(r, n)

    def high_bands(self, k):
        """Noise coding's high bands of block size k: (first bin, size) each."""
        if not self.noise:
            return []
        start = int(self.n(k) * 2 * (self.rate * 0.5 * self.high) / self.rate + 0.5)
        out, pos = [], 0
        for s in self.bands(k):
            a, z = max(pos, start), min(pos + s, self.ncoef(k))
            if z > a:
                out.append((a, z - a))
            pos += s
        return out

    def codes(self, side=False):
        return Codes(self.table + ('1' if side else '0'))

    def unit(self, k, gain=60):
        """A level-1 coefficient at the largest exponent, in full scale (WMA 1 divides by sqrt(n/2), not n/2)."""
        norm = math.sqrt(self.n(k) / 2) if self.version == 1 else self.n(k) / 2
        return 10 ** (gain / 20) / norm / 32768

# ---------------------------------------------------------------------------
# Building streams

class BitWriter:
    def __init__(self):
        self.bits = []

    def put(self, v, n):
        self.bits += [v >> i & 1 for i in range(n - 1, -1, -1)]

    def puts(self, s):
        self.bits += [int(c) for c in s if c in '01']

    def bytes(self, size):
        b = bytearray()
        for i in range(0, len(self.bits), 8):
            chunk = self.bits[i:i + 8]
            chunk = chunk + [0] * (8 - len(chunk))
            b.append(int(''.join(map(str, chunk)), 2))
        return bytes(b[:size].ljust(size, b'\0'))

def exp_bits(exps, start=36, version=2):
    """Exponents in AAC's scale factor code: each the difference from the one before, the first from 36 (WMA 1: the
    first in 5 plain bits)."""
    w, last = '', start
    for i, e in enumerate(exps):
        w += format(e, '05b') if i == 0 and version == 1 else SF[e - last + 60]
        last = e
    return w

def gain_field(gain):
    g, w = gain - 1, ''
    while g >= 127:
        w += '1111111'
        g -= 127
    return w + format(g, '07b')

def block_bits(fmt, b, nxt, first=False, prev=0):
    w = ''
    if fmt.nb_sizes > 1:
        if first:
            w += format(prev, '0%db' % fmt.size_bits) + format(b['size'], '0%db' % fmt.size_bits)
        w += format(nxt, '0%db' % fmt.size_bits)
    coded = tuple(b.get('coded', (0,) * fmt.channels))
    if fmt.channels == 2:
        w += str(b.get('ms', 0))
    w += ''.join(map(str, coded[:fmt.channels]))
    if not any(coded):
        return w
    w += gain_field(b.get('gain', 60))
    w += b.get('noise', '')
    sent = b.get('exps') is not None or b.get('expbits') is not None
    if b['size'] != 0 and not b.get('raw'):  # raw: the exponents-present bit is in expbits already
        w += '1' if sent else '0'
    for ch in range(fmt.channels):
        if coded[ch] and b.get('expbits') is not None:
            w += b['expbits'] if ch == 0 or 'expbits2' not in b else b['expbits2']
        elif coded[ch] and b.get('exps') is not None:
            w += exp_bits(b['exps'] if ch == 0 or 'exps2' not in b else b['exps2'], version=fmt.version)
    if coded[0]:
        w += b.get('coef', '')
    if fmt.channels == 2 and coded[1]:
        if fmt.version == 1:  # from a byte of the frame (a WMA 1 frame is a block, from its packet's start)
            w += '0' * (-len(w) % 8)
        w += b.get('coef2', '')
    return w

def build(fmt, blocks, lead=True, tail=8):
    """Two superframes: [silent long block,] the blocks, `tail` silent long blocks; then three silent frames."""
    seq = ([{'size': 0}] if lead else []) + list(blocks) + [{'size': 0} for _ in range(tail)]
    if not fmt.reservoir:  # a packet per frame; block sizes run on from packet to packet
        out, w, pos = [], BitWriter(), 0
        for i, b in enumerate(seq):
            w.puts(block_bits(fmt, b, seq[i + 1]['size'] if i + 1 < len(seq) else 0, first=(i == 0)))
            pos += fmt.frame_len >> b['size']
            if pos % fmt.frame_len == 0:
                out.append(w.bytes(fmt.block_align))
                w = BitWriter()
        if pos % fmt.frame_len:
            raise ValueError('the blocks must fill whole frames')
        return out
    frames = pos = 0
    for b in seq:
        pos += fmt.frame_len >> b['size']
        if pos % fmt.frame_len == 0:
            frames += 1
    if pos % fmt.frame_len or frames + 1 > 15:
        raise ValueError('the blocks must fill whole frames, at most 13 of them')
    w = BitWriter()
    w.put(0, 4)
    w.put(frames + 1, 4)  # the frames that end in this superframe, counting the one before the stream (none)
    w.put(0, fmt.offset_bits + 3)
    for i, b in enumerate(seq):
        w.puts(block_bits(fmt, b, seq[i + 1]['size'] if i + 1 < len(seq) else 0, first=(i == 0)))
    sf0 = w.bytes(fmt.block_align)
    w = BitWriter()
    w.put(1, 4)
    w.put(3, 4)
    w.put(0, fmt.offset_bits + 3)
    for i in range(3):
        w.puts(block_bits(fmt, {'size': 0}, 0, first=(i == 0)))
    return [sf0, w.bytes(fmt.block_align)]

def run(fmt, blocks, **kw):
    return decode(fmt, build(fmt, blocks, **kw))

def frames_of(fmt, block, count=1):
    """`count` frames of the block's size, the block first in each and silent blocks after it."""
    per = fmt.frame_len // fmt.n(block['size'])
    return ([block] + [{'size': block['size']} for _ in range(per - 1)]) * count

# ---------------------------------------------------------------------------
# Reading coefficients back

_bases = {}

def _basis(n):
    if n not in _bases:
        t = np.arange(2 * n)
        k = np.arange(n)
        _bases[n] = np.cos(np.pi / n * np.outer(k + 0.5, t + 0.5 + n / 2))
    return _bases[n]

def window(n, prev, nxt):
    """A block's window: each half's sine slope as long as the shorter of it and that neighbour, centred."""
    w = np.zeros(2 * n)
    for half, m in ((0, prev), (1, nxt)):
        s = min(n, m)
        z = (n - s) // 2
        h = np.concatenate([np.zeros(z), np.sin(np.pi * (np.arange(s) + 0.5) / (2 * s)), np.ones(n - s - z)])
        w[half * n:(half + 1) * n] = h if half == 0 else h[::-1]
    return w

def coefs_at(pcm, start, n, ch=0, win=None):
    """Coefficients of the n-coefficient block whose 2n windowed samples start at output sample `start`."""
    w = window(n, n, n) if win is None else win
    x = pcm[start:start + 2 * n, ch].astype(np.float64)
    if len(x) < 2 * n:
        x = np.concatenate([x, np.zeros(2 * n - len(x))])
    return _basis(n) @ (x * w) / (n / 2)

def block_coefs(fmt, pcm, blocks, i, ch=0, scale=None):
    """Coefficients of blocks[i] of a stream built with build(lead=True), divided by `scale` if given."""
    F = fmt.frame_len
    n = fmt.n(blocks[i]['size'])
    pos = sum(fmt.n(b['size']) for b in blocks[:i])
    prev = fmt.n(blocks[i - 1]['size']) if i else F
    nxt = fmt.n(blocks[i + 1]['size']) if i + 1 < len(blocks) else F
    c = coefs_at(pcm, F // 2 + pos - n // 2, n, ch, window(n, prev, nxt))
    return c / scale if scale else c

def rms(x):
    return float(np.sqrt(np.mean(np.asarray(x, dtype=np.float64) ** 2)))

def db(x):
    return 20 * math.log10(x) if x > 0 else float('-inf')
