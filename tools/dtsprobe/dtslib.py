# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Hand-built DTS core frames, and the spec's synthesis in numpy (tools/dtsprobe).

frame() writes one core frame from plain numbers, with fixed-length codes only. Synth is
C.3.6's filter bank turned into impulse responses, so that a decoder's output can be taken back
to the subband samples behind it. oracle() is the black box the measurements go through.
"""
import math, os, sys
import numpy as np


class Bits:
    def __init__(self):
        self.parts = []
        self.n = 0

    def put(self, v, n):
        self.parts.append((int(v) & ((1 << n) - 1), n))
        self.n += n

    def bits(self, s):
        for c in s:
            self.put(int(c), 1)

    def tobytes(self, align=2):
        v, n = 0, 0
        out = bytearray()
        for x, k in self.parts:
            v = v << k | x
            n += k
            while n >= 8:
                n -= 8
                out.append((v >> n) & 255)
            v &= (1 << n) - 1
        if n:
            out.append((v << (8 - n)) & 255)
        while len(out) % align:
            out.append(0)
        return bytes(out)


class Band:
    """One subband in one subframe. Either vq (an index, and scale), or abits, scale and samples
    (8 per subsubframe) with pvq if it is predicted. All fields as they go in the stream."""

    def __init__(self, abits=0, scale=0, samples=None, pvq=None, vq=None, codes=None):
        self.abits, self.scale, self.samples, self.pvq, self.vq, self.codes = abits, scale, samples, pvq, vq, codes


def quant_bits(abits):
    assert abits >= 8, 'only the plain quantizers here'
    return abits - 3


def frame(subframes, nsubs, nvqsub, nblks, filts=1, hflag=1, sfreq=13, shuff=6, audio_sel=None):
    """subframes: lists of (nssc, {band: Band}) for one channel. Bands not named have no bits."""
    h = Bits()
    h.put(0x7ffe8001, 32)
    h.put(1, 1)      # FTYPE: normal
    h.put(31, 5)     # SHORT
    h.put(0, 1)      # CPF
    h.put(nblks - 1, 7)
    fsize_at = len(h.parts)
    h.put(0, 14)     # FSIZE, filled in below
    h.put(0, 6)      # AMODE: one channel
    h.put(sfreq, 4)
    h.put(15, 5)     # RATE
    h.put(0, 1)      # fixed bit
    h.put(0, 1)      # DYNF
    h.put(0, 1)      # TIMEF
    h.put(0, 1)      # AUXF
    h.put(0, 1)      # HDCD
    h.put(0, 3)      # EXT_AUDIO_ID
    h.put(0, 1)      # EXT_AUDIO
    h.put(0, 1)      # ASPF
    h.put(0, 2)      # LFF
    h.put(hflag, 1)
    h.put(filts, 1)
    h.put(7, 4)      # VERNUM
    h.put(0, 2)      # CHIST
    h.put(6, 3)      # PCMR
    h.put(0, 1)      # SUMF
    h.put(0, 1)      # SUMS
    h.put(0, 4)      # DIALNORM

    h.put(len(subframes) - 1, 4)
    h.put(0, 3)      # one primary channel
    h.put(nsubs - 2, 5)
    h.put(nvqsub - 1, 5)
    h.put(0, 3)      # JOINX
    h.put(3, 2)      # THUFF: the fixed-length book
    h.put(shuff, 3)  # SHUFF: 7-bit linear
    h.put(6, 3)      # BHUFF: 5-bit linear
    sel = audio_sel or {}
    h.put(sel.get(0, 1), 1)
    for n in range(1, 5):
        h.put(sel.get(n, 3), 2)
    for n in range(5, 10):
        h.put(sel.get(n, 7), 3)
    if sel.get(0, 1) == 0:
        h.put(0, 2)      # ADJ, where the book is a Huffman one: 1.0
    for n in range(1, 5):
        if sel.get(n, 3) < 3:
            h.put(0, 2)
    for n in range(5, 10):
        if sel.get(n, 7) < 7:
            h.put(0, 2)
    for nssc, bands in subframes:
        h.put(nssc - 1, 2)
        h.put(0, 3)  # PSC
        for n in range(nsubs):
            h.put(1 if n in bands and bands[n].pvq is not None else 0, 1)
        for n in range(nsubs):
            if n in bands and bands[n].pvq is not None:
                h.put(bands[n].pvq, 12)
        for n in range(nvqsub):
            h.put(bands[n].abits if n in bands else 0, 5)
        if nssc > 1:
            for n in range(nvqsub):
                if n in bands and bands[n].abits:
                    h.put(0, 2)  # TMODE 0 in the fixed-length book
        for n in range(nvqsub):
            if n in bands and bands[n].abits:
                h.put(bands[n].scale, 7 if shuff == 6 else 6)
        for n in range(nvqsub, nsubs):
            h.put(bands[n].scale if n in bands else 0, 7 if shuff == 6 else 6)
        for n in range(nvqsub, nsubs):
            h.put(bands[n].vq if n in bands else 0, 10)
        for s in range(nssc):
            for n in range(nvqsub):
                if n in bands and bands[n].abits:
                    b = bands[n]
                    if b.codes:     # whatever codes the caller wants, as (value, length)
                        for v, k in b.codes[8 * s:8 * s + 8]:
                            h.put(v, k)
                    else:
                        for m in range(8):
                            h.put(b.samples[8 * s + m], quant_bits(b.abits))
        h.put(0xffff, 16)
    size = max(len(h.tobytes()), 96)  # the shortest frame there may be
    h.parts[fsize_at] = (size - 1, 14)
    return h.tobytes().ljust(size, b'\0')


class Synth:
    """C.3.6's filter bank. responses[k][t]: output sample t for a 1 in subband k at slot 0."""

    def __init__(self, coeff):
        cos1 = np.array([[math.cos((2 * i + 1) * (2 * k + 1) * math.pi / 64) for i in range(16)] for k in range(16)])
        cos2 = np.array([[math.cos(i * (2 * k + 1) * math.pi / 32) for i in range(16)] for k in range(16)])
        sc = np.array([0.25 / (2 * math.cos((2 * k + 1) * math.pi / 128)) for k in range(16)])
        dc = np.array([-0.25 / (2 * math.sin((2 * k + 1) * math.pi / 128)) for k in range(16)])
        self.cos1, self.cos2, self.sc, self.dc = cos1, cos2, sc, dc
        self.coeff = np.array(coeff)
        self.responses = np.zeros((32, 32 * 18))
        for k in range(32):
            x = np.zeros((18, 32))
            x[0, k] = 1
            self.responses[k] = self.run(x)

    def run(self, xin):
        """Subband samples (slots x 32) to PCM, as the spec's loop has it."""
        X = np.zeros(512 + 32)
        Z = np.zeros(64 + 32)
        out = np.zeros(xin.shape[0] * 32)
        c = self.coeff
        for s in range(xin.shape[0]):
            v = xin[s]
            a = self.cos1 @ (v[0::2] + v[1::2])
            t = np.empty(16)
            t[0] = v[0]
            t[1:] = v[2::2][:15] + v[1::2][:15]
            b = self.cos2 @ t
            su, di = a + b, a - b
            # the newest 32 values take the front of the history
            X[32:544] = X[0:512]
            X[0:16] = self.sc * su
            X[31 - np.arange(16)] = self.dc * di
            z = np.zeros(96)
            for i in range(32):
                k = 31 - i
                for j in range(0, 512, 64):
                    z[i] += c[i + j] * (X[i + j] - X[j + k])
                    z[32 + i] += c[32 + i + j] * (-X[i + j] - X[j + k])
            Z[:64] = Z[:64] + z[:64]
            out[32 * s:32 * s + 32] = Z[:32]
            Z[:32] = Z[32:64]
            Z[32:64] = 0
        return out

    def forward(self, x):
        """All subband samples to PCM through the responses (fast and the same as run)."""
        n = x.shape[0]
        out = np.zeros((n + 18) * 32)
        for k in range(32):
            tap = np.zeros((n + 18) * 32)
            tap[::32][:n] = x[:, k]
            out += np.convolve(tap, self.responses[k])[:len(out)]
        return out[:n * 32]

    def adjoint(self, y):
        n = len(y) // 32
        x = np.zeros((n, 32))
        for k in range(32):
            c = np.correlate(y, self.responses[k], 'full')[len(self.responses[k]) - 1:]
            x[:, k] = c[::32][:n]
        return x

    def invert(self, y, iterations=12):
        """The subband samples behind the output."""
        g = (self.responses ** 2).sum()/32
        x = self.adjoint(y) / g
        for _ in range(iterations):
            x += self.adjoint(y - self.forward(x)) / g
        return x


def oracle(path):
    """The third-party decoder, as a function from frames to one channel of float samples."""
    sys.path.insert(0, path)
    import av

    def decode(frames):
        ctx = av.CodecContext.create('dca', 'r')
        out = []
        for f in frames:
            for o in ctx.decode(av.Packet(f)):
                out.append(o.to_ndarray())
        return np.concatenate(out, axis=1).astype(np.float64)
    return decode
