# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""FLAC torture encoder: writes valid FLAC streams that use every coding tool
at random, plus the exact PCM they encode (int32 interleaved, .pcm), so a
decoder can be checked sample for sample (see flac_check.py). A test tool
(Python with numpy), not fast.

usage: flac_torture.py OUT_PREFIX --rate N --channels N --bits N --seconds S
       [--variable] [--seed N] [--wasted] [--rate-code auto|explicit|streaminfo]
"""
import argparse, hashlib, random, struct
import numpy as np

# ---------------------------------------------------------------------------
# CRCs


def _table(poly, width):
    top, mask = 1 << (width - 1), (1 << width) - 1
    t = []
    for i in range(256):
        c = i << (width - 8)
        for _ in range(8):
            c = ((c << 1) ^ poly) & mask if c & top else (c << 1) & mask
        t.append(c)
    return t


CRC8, CRC16 = _table(0x07, 8), _table(0x8005, 16)


def crc8(b):
    c = 0
    for x in b:
        c = CRC8[c ^ x]
    return c


def crc16(b):
    c = 0
    for x in b:
        c = ((c << 8) & 0xffff) ^ CRC16[(c >> 8) ^ x]
    return c

# ---------------------------------------------------------------------------
# Bit writer


class Bits:
    def __init__(self):
        self.acc, self.n = 0, 0

    def u(self, v, bits):
        assert 0 <= v < (1 << bits) or bits == 0, (v, bits)
        self.acc = (self.acc << bits) | v
        self.n += bits

    def s(self, v, bits):
        assert -(1 << (bits - 1)) <= v < (1 << (bits - 1)), (v, bits)
        self.u(v & ((1 << bits) - 1), bits)

    def unary(self, q):  # q zeros then a one
        self.acc = (self.acc << (q + 1)) | 1
        self.n += q + 1

    def align(self):
        if self.n % 8:
            self.u(0, 8 - self.n % 8)

    def bytes(self):
        assert self.n % 8 == 0
        return self.acc.to_bytes(self.n // 8, 'big') if self.n else b''

# ---------------------------------------------------------------------------
# Residual coding


def zigzag(r):
    return (r << 1) if r >= 0 else ((-r << 1) - 1)


def rice_cost(u, k):
    return int(np.sum(u >> k)) + len(u) * (k + 1)


def write_residual(w, res, block, order, rng):
    res = np.asarray(res, dtype=np.int64)
    assert np.all(res >= -(1 << 31)) and np.all(res < (1 << 31)), 'residual out of 32-bit range'
    method = rng.choice([0, 1]) if np.max(np.abs(res), initial=0) < (1 << 14) else 1
    pbits, escape = (4, 15) if method == 0 else (5, 31)
    # a valid partition order: block divisible by 2^po, first partition holds the warm-up
    orders = [po for po in range(9) if block % (1 << po) == 0 and (block >> po) >= order and (block >> po) > 0]
    po = rng.choice(orders)
    w.u(method, 2)
    w.u(po, 4)
    per = block >> po
    i = 0
    for part in range(1 << po):
        count = per - order if part == 0 else per
        chunk = res[i:i + count]
        i += count
        u = np.array([zigzag(int(r)) for r in chunk], dtype=np.int64)
        best = min(range(escape), key=lambda k: rice_cost(u, k)) if count else 0
        use_escape = rng.random() < 0.08 or (count and rice_cost(u, best) > count * 40)
        width = max((int(abs(r)).bit_length() + 1 for r in chunk), default=0)
        if width > 31:
            use_escape = False
        if use_escape:
            if width and rng.random() < 0.3:
                width = min(width + rng.randint(0, 3), 31)
            w.u(escape, pbits)
            w.u(width, 5)
            if width:
                for r in chunk:
                    w.s(int(r), width)
            continue
        k = best if rng.random() < 0.8 else rng.randint(max(0, best - 2), min(escape - 1, best + 2))
        w.u(k, pbits)
        for x in u:
            x = int(x)
            w.unary(x >> k)
            if k:
                w.u(x & ((1 << k) - 1), k)

# ---------------------------------------------------------------------------
# Subframes


FIXED = [[], [1], [2, -1], [3, -3, 1], [4, -6, 4, -1]]


def lpc_coefs(x, order, precision, rng):
    """Least-squares predictor, quantized; any predictor stays lossless."""
    x = x.astype(np.float64)
    n = len(x)
    if n > order + 4 and np.any(x):
        A = np.stack([x[order - 1 - j:n - 1 - j] for j in range(order)], axis=1)
        c, *_ = np.linalg.lstsq(A, x[order:], rcond=None)
    else:
        c = np.array([rng.uniform(-1, 1) for _ in range(order)])
    cmax = np.max(np.abs(c)) if np.any(c) else 1.0
    lim = (1 << (precision - 1)) - 1
    shift = 15
    while shift > 0 and cmax * (1 << shift) > lim:
        shift -= 1
    q = np.clip(np.round(c * (1 << shift)), -lim - 1, lim).astype(np.int64)
    return [int(v) for v in q], shift


def predict(x, order, coefs, shift):
    x = x.astype(np.int64)
    pred = np.zeros(len(x) - order, dtype=np.int64)
    for j, c in enumerate(coefs):
        pred += c * x[order - 1 - j:len(x) - 1 - j]
    return x[order:] - (pred >> shift)


def write_subframe(w, x, bits, rng, allow_wasted, force=None):
    block = len(x)
    x = np.asarray(x, dtype=np.int64)
    # wasted bits: trailing zeros shared by every sample (may declare fewer)
    wasted = 0
    if allow_wasted and np.any(x):
        tz = 0
        while tz < bits - 1 and np.all((x >> tz) & 1 == 0):
            tz += 1
        wasted = rng.randint(0, tz) if tz else 0
    xs = x >> wasted
    b = bits - wasted
    kinds = ['verbatim', 'fixed', 'lpc']
    if np.all(xs == xs[0]):
        kinds.append('constant')
    kind = force or rng.choice(kinds + ['fixed', 'lpc', 'lpc'])
    if kind == 'constant' and not np.all(xs == xs[0]):
        kind = 'verbatim'
    def header(t):
        w.u(0, 1)
        w.u(t, 6)
        if wasted:
            w.u(1, 1)
            w.unary(wasted - 1)
        else:
            w.u(0, 1)
    if kind == 'constant':
        header(0)
        w.s(int(xs[0]), b)
    elif kind == 'verbatim':
        header(1)
        for v in xs:
            w.s(int(v), b)
    elif kind == 'fixed':
        order = rng.randint(0, min(4, block))
        res = xs[order:].copy()
        for j, c in enumerate(FIXED[order]):
            res = res - c * xs[order - 1 - j:block - 1 - j]
        if np.any(np.abs(res) >= (1 << 31)):
            return write_subframe(w, x, bits, rng, allow_wasted, 'verbatim')
        header(8 + order)
        for v in xs[:order]:
            w.s(int(v), b)
        write_residual(w, res, block, order, rng)
    else:
        order = rng.randint(1, min(32, block))
        precision = rng.randint(1, 15)
        coefs, shift = lpc_coefs(xs, order, precision, rng)
        # the decoder's 32-bit shortcut must stay exact: keep sums in range
        res = predict(xs, order, coefs, shift)
        if np.any(np.abs(res) >= (1 << 31)):
            return write_subframe(w, x, bits, rng, allow_wasted, 'fixed')
        header(32 + order - 1)
        for v in xs[:order]:
            w.s(int(v), b)
        w.u(precision - 1, 4)
        w.s(shift, 5)
        for c in coefs:
            w.s(c, precision)
        write_residual(w, res, block, order, rng)

# ---------------------------------------------------------------------------
# Frames


RATE_CODES = {88200: 1, 176400: 2, 192000: 3, 8000: 4, 16000: 5, 22050: 6, 24000: 7, 32000: 8, 44100: 9, 48000: 10,
              96000: 11}
BITS_CODES = {8: 1, 12: 2, 16: 4, 20: 5, 24: 6, 32: 7}


def utf8_number(v):
    if v < 0x80:
        return bytes([v])
    for n in range(2, 8):
        if v < (1 << (5 * n + 1)) or n == 7:
            break
    out = []
    for _ in range(n - 1):
        out.append(0x80 | (v & 0x3f))
        v >>= 6
    lead = 0xfe if n == 7 else ((0xff << (8 - n)) & 0xff) | v
    return bytes([lead] + out[::-1])


def block_size_code(bs, rng):
    options = []
    if bs == 192:
        options.append((1, b''))
    for c in range(2, 6):
        if bs == 576 << (c - 2):
            options.append((c, b''))
    for c in range(8, 16):
        if bs == 256 << (c - 8):
            options.append((c, b''))
    if bs <= 256:
        options.append((6, bytes([bs - 1])))
    options.append((7, struct.pack('>H', bs - 1)))
    return rng.choice(options)


def rate_code(rate, mode, rng):
    options = []
    if mode in ('auto', 'streaminfo'):
        options.append((0, b''))
    if mode != 'streaminfo':
        if rate in RATE_CODES:
            options.append((RATE_CODES[rate], b''))
        if rate % 1000 == 0 and rate // 1000 < 256:
            options.append((12, bytes([rate // 1000])))
        if rate < 65536:
            options.append((13, struct.pack('>H', rate)))
        if rate % 10 == 0 and rate // 10 < 65536:
            options.append((14, struct.pack('>H', rate // 10)))
    return rng.choice(options)


def write_frame(pcm, first, number, variable, rate, bits, rng, args):
    block, ch = pcm.shape
    bs_code, bs_extra = block_size_code(block, rng)
    sr_code, sr_extra = rate_code(rate, args.rate_code, rng)
    bits_code = rng.choice([0, BITS_CODES[bits]]) if bits in BITS_CODES else 0
    assign = ch - 1
    if ch == 2 and bits < 32:
        assign = rng.choice([1, 8, 9, 10])
    hdr = bytearray([0xff, 0xf9 if variable else 0xf8, bs_code << 4 | sr_code, assign << 4 | bits_code << 1])
    hdr += utf8_number(first if variable else number)
    hdr += bs_extra + sr_extra
    hdr.append(crc8(hdr))
    w = Bits()
    l, r = (pcm[:, 0], pcm[:, 1]) if ch == 2 else (None, None)
    for c in range(ch):
        x, b = pcm[:, c], bits
        if assign == 8:
            x, b = (l, bits) if c == 0 else (l - r, bits + 1)
        elif assign == 9:
            x, b = (l - r, bits + 1) if c == 0 else (r, bits)
        elif assign == 10:
            x, b = ((l + r) >> 1, bits) if c == 0 else (l - r, bits + 1)
        write_subframe(w, x, b, rng, args.wasted)
    w.align()
    frame = bytes(hdr) + w.bytes()
    return frame + struct.pack('>H', crc16(frame))


def make_pcm(n, ch, bits, rate, rng, args):
    t = np.arange(n) / rate
    out = np.zeros((n, ch), dtype=np.int64)
    top = (1 << (bits - 1)) - 1
    for c in range(ch):
        f1, f2 = rng.uniform(50, 2000), rng.uniform(2000, min(15000, rate / 2.2))
        sig = 0.5 * np.sin(2 * np.pi * f1 * t + c) + 0.2 * np.sin(2 * np.pi * f2 * t) + rng.uniform(0.01, 0.2) * np.random.default_rng(args.seed + c).standard_normal(n)
        env = 0.5 + 0.5 * np.sin(2 * np.pi * 0.3 * t + c)
        v = np.clip(np.round(sig * env * top * 0.9), -top - 1, top).astype(np.int64)
        # stretches of silence, DC and full scale
        for _ in range(4):
            a = rng.randrange(0, max(1, n - 4000))
            kind = rng.choice(['zero', 'dc', 'max', 'min'])
            v[a:a + rng.randint(100, 4000)] = {'zero': 0, 'dc': rng.randint(-top, top), 'max': top, 'min': -top - 1}[kind]
        if args.wasted:  # some regions with trailing zeros
            a = rng.randrange(0, max(1, n - 20000))
            sh = rng.randint(1, max(1, bits - 2))
            v[a:a + 20000] = (v[a:a + 20000] >> sh) << sh
        out[:, c] = v
    if ch == 2 and rng.random() < 0.5:  # correlated stereo, as music is
        out[:, 1] = np.clip(out[:, 0] + (out[:, 1] >> 3), -top - 1, top)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('--rate', type=int, default=44100)
    ap.add_argument('--channels', type=int, default=2)
    ap.add_argument('--bits', type=int, default=16)
    ap.add_argument('--seconds', type=float, default=3)
    ap.add_argument('--variable', action='store_true')
    ap.add_argument('--wasted', action='store_true')
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--rate-code', default='auto', choices=['auto', 'explicit', 'streaminfo'])
    ap.add_argument('--block', type=int, default=4096)
    args = ap.parse_args()
    rng = random.Random(args.seed)
    n = int(args.rate * args.seconds)
    pcm = make_pcm(n, args.channels, args.bits, args.rate, rng, args)

    frames, pos, number, sizes, blocks = [], 0, 0, [], []
    while pos < n:
        if args.variable:
            block = rng.choice([16, 17, 100, 192, 255, 256, 576, 1000, 1152, 2304, 4096, 4608, 8192, 16384, rng.randint(16, 6000)])
        else:
            block = args.block
        block = min(block, n - pos)
        f = write_frame(pcm[pos:pos + block], pos, number, args.variable, args.rate, args.bits, rng, args)
        frames.append((pos, f))
        sizes.append(len(f))
        blocks.append(block)
        pos += block
        number += 1

    body = b''.join(f for _, f in frames)
    # STREAMINFO: a fixed-size stream's last block may be smaller and doesn't count
    counted = blocks if args.variable else (blocks[:-1] or blocks)
    min_block, max_block = min(counted), max(counted)
    md5 = hashlib.md5()
    le = pcm.astype('<i4' if args.bits > 16 else '<i2') if args.bits in (16, 24, 32) else None
    if args.bits == 24:
        raw = b''.join(int(v).to_bytes(3, 'little', signed=True) for v in pcm.reshape(-1))
        md5.update(raw)
    elif le is not None:
        md5.update(le.tobytes())
    si = bytearray()
    si += struct.pack('>HH', min_block, max_block)
    si += min(sizes).to_bytes(3, 'big') + max(sizes).to_bytes(3, 'big')
    packed = (args.rate << 44) | ((args.channels - 1) << 41) | ((args.bits - 1) << 36) | n
    si += packed.to_bytes(8, 'big')
    si += md5.digest()
    meta = bytearray(b'fLaC')
    meta += bytes([0]) + (34).to_bytes(3, 'big') + si
    # a seek table with a placeholder, every ~second
    points = []
    for pos, f in frames:
        if not points or pos - points[-1][0] >= args.rate:
            points.append((pos, sum(len(g) for p2, g in frames if p2 < pos), 0))
    seek = b''.join(struct.pack('>QQH', p, o, s) for p, o, s in points) + struct.pack('>QQH', 0xffffffffffffffff, 0, 0)
    meta += bytes([3]) + len(seek).to_bytes(3, 'big') + seek
    vendor = b'gvg torture'
    vc = struct.pack('<I', len(vendor)) + vendor + struct.pack('<I', 1) + struct.pack('<I', 9) + b'TITLE=abc'
    meta += bytes([4]) + len(vc).to_bytes(3, 'big') + vc
    meta += bytes([0x80 | 1]) + (100).to_bytes(3, 'big') + bytes(100)  # padding, last
    open(args.out + '.flac', 'wb').write(bytes(meta) + body)
    pcm.astype('<i4').tofile(args.out + '.pcm')
    print(args.out, 'frames', len(frames), 'bytes', len(meta) + len(body))


if __name__ == '__main__':
    main()
