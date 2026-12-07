# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The two code books the spec leaves out, measured through a decoder as a black box.

ETSI TS 102 114 D.10 says of both "Due to its extensive size, this table is not included here",
and Windows has no DTS decoder. So hand-built frames select every entry, and each value is worked
out from the PCM a third-party decoder (the libavcodec inside PyAV, as a binary; none of its source
or data was read) gives for them, through the spec's own filter bank (dtslib.Synth):

- High-frequency VQ: a vector is 32 subband samples times a scale. One frame carries 124 vectors.
  Each element must come out a whole number of sixteenths: how far it is from one is printed.
- ADPCM: an impulse into a predicted subband gives x[1] = a1 x[0], x[2] = a1 x[1] + a2 x[0], and so
  on. Subframes alternate with silent ones to clear the predictor's history. Of the 8 samples, the
  last three check the coefficients found from the first five.

It is run twice at different scales; both must agree. Also settles what the spec's print leaves
open: D65's four missing codes, D129's 37 printed twice, and every other audio code book is swept.
Usage: measure_vq.py SPEC.pdf AV_LIB_DIR OUT.json
"""
import json, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import dtslib as L
import spectables

# The decoder's gain, measured in first_look.py: output = subband * sqrt(2) * 128 / 2^23
GAIN = 2 ** 0.5 * 128 / 2 ** 23


def nearest_scale(t, value):
    return int(np.argmin(np.abs(np.array(t['rms7'][:125]) - value)))


def measure_hf(t, decode, synth, level):
    scale = nearest_scale(t, level)
    rms = t['rms7'][scale]
    per = 31 * 4
    book = np.zeros((1024, 32), dtype=np.int64)
    worst = 0.0
    for start in range(0, 1024, per):
        print('  HF vectors from', start, flush=True)
        idx = list(range(start, min(start + per, 1024)))
        idx += [0] * (per - len(idx))
        subs = []
        for s in range(4):
            bands = {n: L.Band(scale=scale, vq=idx[s * 31 + n - 1]) for n in range(1, 32)}
            subs.append((4, bands))
        # a silent frame after it, for the filter's tail
        y = decode([L.frame(subs, 32, 1, 128, filts=0), L.frame([(4, {})] * 4, 32, 1, 128, filts=0)])[0]
        x = synth.invert(y / GAIN)
        for s in range(4):
            for n in range(1, 32):
                v = x[32 * s:32 * s + 32, n] * 16 / rms
                r = np.rint(v)
                worst = max(worst, float(np.abs(v - r).max()))
                if start + s * 31 + n - 1 < 1024 and s * 31 + n - 1 < len(idx):
                    k = start + s * 31 + n - 1
                    if k < 1024:
                        book[k] = r
    print('  HF: elements %d to %d; furthest from a whole sixteenth %.5f (scale %d)' % (book.min(), book.max(), worst, rms))
    return book


def measure_adpcm(t, decode, synth, x0_level):
    abits, v = 16, 4000
    step = t['step_lossy'][abits] / 2 ** 22
    scale = nearest_scale(t, x0_level / (v * step))
    per = 8 * 32
    book = np.zeros((4096, 4), dtype=np.int64)
    worst_round = worst_check = 0.0
    for start in range(0, 4096, per):
        print('  ADPCM vectors from', start, flush=True)
        subs = []
        for s in range(8):
            bands = {}
            for n in range(32):
                k = start + s * 32 + n
                samples = [v] + [0] * 7
                bands[n] = L.Band(abits=abits, scale=scale, samples=samples, pvq=k % 4096)
            subs.append((1, bands))
            subs.append((1, {}))  # silence clears the history
        y = decode([L.frame(subs, 32, 32, 128, filts=0), L.frame([(4, {})] * 4, 32, 32, 128, filts=0)])[0]
        x = synth.invert(y / GAIN)
        for s in range(8):
            for n in range(32):
                k = start + s * 32 + n
                if k >= 4096:
                    continue
                r = x[16 * s:16 * s + 8, n]
                a = np.zeros(4)
                a[0] = r[1] / r[0]
                a[1] = (r[2] - a[0] * r[1]) / r[0]
                a[2] = (r[3] - a[0] * r[2] - a[1] * r[1]) / r[0]
                a[3] = (r[4] - a[0] * r[3] - a[1] * r[2] - a[2] * r[1]) / r[0]
                q = a * 8192
                book[k] = np.rint(q)
                worst_round = max(worst_round, float(np.abs(q - np.rint(q)).max()))
                c = book[k] / 8192
                for m in range(5, 8):
                    p = sum(c[i] * r[m - 1 - i] for i in range(4))
                    worst_check = max(worst_check, abs(p - r[m]) / abs(r[0]))
    print('  ADPCM: coefficients %d to %d; furthest from a whole 1/8192 %.4f; the last samples off by at most %.2e of the first' % (
        book.min(), book.max(), worst_round, worst_check))
    return book


def rows_for_abits(abits, sel):
    letter = 'ABCDEFG'[sel]
    levels = {1: 3, 2: 5, 3: 7, 4: 9, 5: 13, 6: 17, 7: 25, 8: 33, 9: 65, 10: 129}[abits]
    return '%s%d' % (letter, levels)


def missing_codes(rows, length):
    """The codes of `length` bits no row covers."""
    used = {(n, c) for _, n, c in rows}
    free = []
    for c in range(1 << length):
        ok = True
        for n, u in used:
            if n <= length and (c >> (length - n)) == u:
                ok = False
                break
        if ok:
            free.append(c)
    return free


def sweep_books(t, decode, synth):
    """Every code of every audio code book through the black box: the level it stands for."""
    books = dict(t['huff'])
    fixed = {}
    bad = 0
    d65 = missing_codes(books['D65'], 15)
    print('  codes D65 leaves free:', d65)
    for abits in range(1, 11):
        step = t['step_lossy'][abits] / 2 ** 22
        for sel in range(7 if abits >= 6 else 3 if abits >= 2 and abits < 6 else 1):
            name = rows_for_abits(abits, sel)
            rows = list(books[name])
            if name == 'D65':
                rows += [(None, 15, c) for c in d65]
            scale = nearest_scale(t, 2 ** 17 / max(1, abits * 4) / step)
            rms = t['rms7'][scale]
            codes = []
            for _, n, c in rows:
                codes.append((c, n))
            while len(codes) % 8:
                codes.append((rows[0][2], rows[0][1]))
            count = len(codes) // 8
            # eight codes to a subsubframe, in subband 0, a frame of them as needed
            frames = []
            subs = []
            for i in range(count):
                subs.append((1, {0: L.Band(abits=abits, scale=scale, codes=codes[8 * i:8 * i + 8])}))
            while len(subs) < 16 * ((len(subs) + 15) // 16):
                subs.append((1, {}))
            for i in range(0, len(subs), 16):
                frames.append(L.frame(subs[i:i + 16], 2, 2, 128, filts=0, audio_sel={abits - 1: sel}))
            frames.append(L.frame([(4, {})] * 4, 2, 2, 128, filts=0))
            y = decode(frames)[0]
            x = synth.invert(y / GAIN, 8)
            got = np.rint(x[:, 0][:len(codes)] / (step * rms)).astype(int)
            for i, row in enumerate(rows):
                if row[0] is None:
                    fixed.setdefault(name, []).append((int(got[i]), row[1], row[2]))
                elif got[i] != row[0]:
                    bad += 1
                    print('    %s: the spec says code %d (%d bits) is %d, the decoder %d' % (name, row[2], row[1], row[0], got[i]))
    print('  audio code books swept: %d disagreements; D65 adds %s' % (bad, fixed.get('D65')))
    return fixed


def main():
    spec, avlib, out = sys.argv[1], sys.argv[2], sys.argv[3]
    t = spectables.load(spec)
    decode = L.oracle(avlib)
    synth = L.Synth(t['fir_lossy'])
    fixed = sweep_books(t, decode, synth)
    hf = measure_hf(t, decode, synth, 1024)
    hf2 = measure_hf(t, decode, synth, 2896)
    print('  HF twice: %d differences' % (hf != hf2).sum())
    ad = measure_adpcm(t, decode, synth, 2 ** 19)
    ad2 = measure_adpcm(t, decode, synth, 2 ** 18 * 1.3)
    print('  ADPCM twice: %d differences; first entry %s (the spec: 9928)' % ((ad != ad2).sum(), ad[0].tolist()))
    json.dump({'hf': hf.tolist(), 'adpcm': ad.tolist(), 'hf2': hf2.tolist(), 'adpcm2': ad2.tolist(), 'd65': fixed.get('D65')}, open(out, 'w'))


if __name__ == '__main__':
    main()
