# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our WMA decoder against Windows' on a .wma file (tools/wmaprobe).

Runs `gvg --compare --audio FILE --dump` (build/gvg.exe decodes the file with
both and aligns them), then from the two outputs: the SNR per channel; and
for noise-coded streams, where the noise is each decoder's own, the SNR
below the noise bands (and above WMA 1's noise-filled lowest bins) and, in
each band from there up (and in those bins), the energy of ours against
Windows' (frame by frame with a 2048-point Hann STFT, summed).
Only numbers are printed, not the file's name.
Usage: compare.py FILE.wma [--frames SECONDS] [--start SECONDS]
"""
import math, os, re, struct, subprocess, sys, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmalib as w

STREAM_PROPERTIES = bytes.fromhex('9107dcb7b7a9cf118ee600c00c205365')
AUDIO = bytes.fromhex('409e69f84d5bcf11a8fd00805f5c442b')

def asf_format(path):
    """The WAVEFORMATEX of the first audio stream in the ASF header."""
    d = open(path, 'rb').read(1 << 20)
    hsize, count = struct.unpack_from('<QI', d, 16)
    at = 30
    for _ in range(count):
        size = struct.unpack_from('<Q', d, at + 16)[0]
        if d[at:at + 16] == STREAM_PROPERTIES and d[at + 24:at + 40] == AUDIO:
            n = struct.unpack_from('<I', d, at + 64)[0]
            x = d[at + 78:at + 78 + n]
            tag, ch, rate, avg, align, bits, cb = struct.unpack_from('<HHIIHHH', x, 0)
            extra = x[18:18 + cb]
            if tag == 0x160:  # WMA 1: the options after 2 bytes of samples per block
                return tag, w.Format(rate, ch, avg * 8, extra[2] | extra[3] << 8, version=1, extra=extra)
            return tag, w.Format(rate, ch, avg * 8, extra[4] | extra[5] << 8 if len(extra) >= 6 else 0)
        at += size
    sys.exit('no audio stream in the ASF header')

def band_energies(ours, ref, fmt):
    r = fmt.rate
    hz = r * 0.5 * fmt.high
    limit = fmt.ncoef(0) / fmt.frame_len * r / 2
    low = fmt.coef_start / fmt.frame_len * r / 2  # WMA 1's bins below the coded ones
    edges = ([0, low] if low else [0]) + [hz] + [c for c in w.CRITICAL if hz < c < limit] + [limit, r / 2]
    win = np.hanning(2048)
    fb = np.fft.rfftfreq(2048, 1 / r)
    for ch in range(fmt.channels):
        X, Y = np.fft.rfft(ours[:, ch]), np.fft.rfft(ref[:, ch])
        f = np.fft.rfftfreq(len(ours), 1 / r)
        lo = (f > low * 1.5) & (f < hz * 0.97)
        xl, yl = np.fft.irfft(X * lo, len(ours)), np.fft.irfft(Y * lo, len(ours))
        d = np.sum((xl - yl) ** 2)
        print('  channel %d: %s %.0f Hz SNR %.1f dB; energy ours/Windows by band:' % (
            ch, 'from %.0f to' % (low * 1.5) if low else 'below', hz * 0.97,
            10 * math.log10(np.sum(yl ** 2) / d) if d > 0 else float('inf')))
        frames = range(0, len(ours) - 2048, 1024)
        P = np.array([np.abs(np.fft.rfft(ours[i:i + 2048, ch] * win)) ** 2 for i in frames])
        Q = np.array([np.abs(np.fft.rfft(ref[i:i + 2048, ch] * win)) ** 2 for i in frames])
        for a, b in zip(edges[:-1], edges[1:]):
            m = min(30, (b - a) / 4)
            sel = (fb >= a + m) & (fb < b - m)
            p, q = P[:, sel].sum(axis=1), Q[:, sel].sum(axis=1)
            print('    %5.0f-%5.0f Hz: %+.2f dB' % (a, b, 10 * math.log10(p.sum() / q.sum()) if q.sum() > 0 else 0))

if __name__ == '__main__':
    args = sys.argv[1:]
    path = args[0]
    tag, fmt = asf_format(path)
    print('WMA format 0x%x, %s; code table %s%s%s' % (tag, fmt, fmt.table.upper(), ', noise coding' if fmt.noise
                                                    else '', ', LSP exponents' if fmt.lsp else ''))
    extra = []
    for name in ('--frames', '--start'):
        if name in args:
            extra += [name, args[args.index(name) + 1]]
    with tempfile.TemporaryDirectory() as tmp:
        prefix = os.path.join(tmp, 'pcm')
        r = subprocess.run([os.path.join(w.BUILD, 'gvg.exe'), '--compare', '--audio', path, '--dump', prefix] + extra,
                           capture_output=True, text=True, errors='replace')
        m = re.search(r'ours starts (-?\d+) samples after Media Foundation by timestamp; best match at (-?\d+)', r.stderr)
        backend = re.search(r'wma: [^\n]*', r.stderr)
        if not m:
            sys.exit('no comparison: %s' % (backend.group(0) if backend else r.stderr[-300:]))
        base, best = int(m.group(1)), int(m.group(2))
        print('timestamps: ours starts %d samples after Windows\'; the samples line up at %d%s' % (
            base, best, '' if base == best else ' (NOT the same)'))
        ours = np.fromfile(prefix + '.ours.f32', dtype=np.float32).reshape(-1, fmt.channels).astype(np.float64)
        ref = np.fromfile(prefix + '.ref.f32', dtype=np.float32).reshape(-1, fmt.channels).astype(np.float64)
    # our sample i is Windows' i + best
    a, b = max(0, -best), max(0, best)
    n = min(len(ours) - a, len(ref) - b)
    ours, ref = ours[a:a + n], ref[b:b + n]
    for ch in range(fmt.channels):
        d = np.sum((ours[:, ch] - ref[:, ch]) ** 2)
        print('  channel %d: %d samples, SNR %.1f dB, largest difference %.2e' % (
            ch, n, 10 * math.log10(np.sum(ref[:, ch] ** 2) / d) if d > 0 else float('inf'),
            float(np.abs(ours[:, ch] - ref[:, ch]).max())))
    if fmt.noise:
        band_energies(ours, ref, fmt)
