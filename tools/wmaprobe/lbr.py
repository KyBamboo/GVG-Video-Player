# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro's low bit rate mode: what it is, measured through Windows' encoder and decoder.

  lbr.py types                    the types the encoder offers
  lbr.py look [INDEX]             a stream: its extended headers, and what the core alone leaves out
  lbr.py ext SIGNAL [INDEX]       extended headers of each subframe on a steady signal (noise, tone, hiss, silence)
  lbr.py copy SIGNAL [INDEX]      how the top of a frame's spectrum relates to its core
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import wmapro_model as M


def lbr_types():
    return [t for t in L.types() if t.adv]


def steady(kind, t, seconds=4):
    n = int(t.rate * seconds)
    rng = np.random.default_rng(5)
    tt = np.arange(n) / t.rate
    if kind == 'noise':
        x = rng.standard_normal((n, 2)) * 3000
    elif kind == 'tone':
        x = np.stack([6000 * np.sin(2 * np.pi * 1000 * tt), 6000 * np.sin(2 * np.pi * 1500 * tt)], 1)
    elif kind == 'hiss':  # noise that only has highs
        w = rng.standard_normal((n + 1, 2)) * 3000
        x = w[1:] - w[:-1]
    elif kind == 'mono':
        x = rng.standard_normal((n, 1)) * 3000 * np.ones((n, 2))
    else:
        x = np.zeros((n, 2))
    return np.round(x).astype(np.int32)


def parsed(t, pk):
    fmt = M.Fmt(t.rate, t.channels, t.bits, t.flags, t.block_align)
    dec = M.Decoder(fmt)
    out = []
    for i, (_, b) in enumerate(L.frames(t, pk)):
        dec.log = []
        try:
            dec.frame(b[L.frame_len_field(t):])
            out.append((i, b, list(dec.log)))
        except Exception as e:
            out.append((i, b, None))
    return out


def core_of(t):
    class Core:
        pass
    c = Core()
    c.__dict__.update(t.__dict__)
    c.codec_data = t.codec_data[:16] + bytes(2)
    return c


def main():
    cmd = sys.argv[1]
    if cmd == 'copy':
        ts = lbr_types()
        t = ts[int(sys.argv[3]) if len(sys.argv) > 3 else 12]
        pk = L.encode(t, steady(sys.argv[2], t))
        y = L.decode(t, pk)
        z, dmg = L.ours(core_of(t), pk)
        print(t, 'samples', len(y), len(z), 'damaged', dmg)
        info = parsed(t, pk)
        F = 2048
        # frames whose neighbours are whole-frame blocks too, so the sine window holds
        whole = [i for i, b, log in info if log and len(log) == 1 and log[0]['n'] == F]
        for k in [i for i in whole if i - 1 in whole and i + 1 in whole][4:7]:
            s = info[k][2][0]
            print('frame %d: q %s groups %s' % (k, s['qs'], [(g[1], sum(g[2]) if g[2] else None) for g in s['groups']]))
            for ch in range(2):
                X = L.coefs_at(y, (k - 1) * F, F, ch)
                C = L.coefs_at(z, (k - 1) * F, F, ch)
                top = np.nonzero(np.abs(C) > 1e-7)[0]
                cut = top.max() + 1 if len(top) else 0
                same = np.abs(X[:cut] - C[:cut])
                print(' channel %d: core ends at bin %d (%.0f Hz); below it, largest difference from the output %.2e (core peak %.3f)' % (ch, cut, cut * t.rate / 2 / F, same.max() if cut else 0, np.abs(C).max()))
                # The bins above: the shift into the core that matches each stretch best, and the gain
                w = 32
                row = []
                for a in range(cut, F - w, w):
                    x = X[a:a + w]
                    if np.abs(x).max() < 1e-7:
                        row.append('%d: silent' % a)
                        continue
                    best = (0, 0, 0)
                    for at in range(0, cut - w):
                        c = C[at:at + w]
                        den = np.sqrt((c @ c) * (x @ x))
                        if den > 0:
                            r = (c @ x) / den
                            if abs(r) > abs(best[0]):
                                best = (r, at, (c @ x) / (c @ c))
                    row.append('%d: %.3f at %d gain %.3f, rms %.5f' % (a, best[0], best[1], best[2], np.sqrt((x * x).mean())))
                print('   ' + '\n   '.join(row[:40]))
        return
    if cmd == 'ext':
        ts = lbr_types()
        t = ts[int(sys.argv[3]) if len(sys.argv) > 3 else 12]
        print(t)
        pk = L.encode(t, steady(sys.argv[2], t))
        for i, b, log in parsed(t, pk)[:60]:
            if log is None:
                print('%3d %d bits unparsed' % (i, len(b)))
                continue
            for s in log:
                print('%3d %4d+%4d %3d %s' % (i, s['off'], s['n'], len(s['ext']), s['ext'][:150]))
        return
    if cmd == 'types':
        for t in lbr_types():
            print(t, 'codec data', t.codec_data.hex())
        return
    if cmd == 'look':
        ts = lbr_types()
        t = ts[int(sys.argv[2]) if len(sys.argv) > 2 else 0]
        print(t)
        pcm = L.signal(t.rate, t.channels, 6, t.bits)
        pk = L.encode(t, pcm)
        y = L.decode(t, pk)
        print(len(pk), 'packets,', len(y), 'samples out of', len(pcm))
        fr = L.frames(t, pk)
        print(len(fr), 'frames; sizes', [len(b) for _, b in fr[:12]])
        fmt = M.Fmt(t.rate, t.channels, t.bits, t.flags, t.block_align)
        print('frame length', fmt.frame_len, 'most subframes', fmt.max_sub, 'length field', L.frame_len_field(t))
        dec = M.Decoder(fmt)
        lens = {}
        ok = bad = 0
        shown = 0
        for i, (_, b) in enumerate(fr):
            dec.log = []
            try:
                dec.frame(b[L.frame_len_field(t):])
                ok += 1
            except Exception as e:
                bad += 1
                if bad < 4:
                    print('frame', i, 'of', len(b), 'bits:', repr(e))
                continue
            for s in dec.log:
                lens.setdefault(s['n'], []).append(len(s['ext']))
                if s['ext'] and shown < 14 and i > 10:
                    print('frame %d off %d n %d ext %d: %s  transmit %s q %s' % (i, s['off'], s['n'], len(s['ext']), s['ext'][:120], list(s['transmit'].values()), s['qs']))
                    shown += 1
        print('parsed', ok, 'bad', bad)
        for n, v in sorted(lens.items()):
            print('subframes of %d: %d; extended header bits min %d, mean %.1f, max %d, none in %d' % (n, len(v), min(v), sum(v) / len(v), max(v), sum(1 for x in v if not x)))
        # The core alone: our decoder, told there is no extension
        class Core:
            pass
        c = Core()
        c.__dict__.update(t.__dict__)
        c.codec_data = t.codec_data[:16] + bytes(2)
        z, dmg = L.ours(c, pk)
        print('core alone: %d samples, %d damaged frames; Windows %d' % (len(z), dmg, len(y)))
        n = min(len(z), len(y))
        win = np.hanning(2048)
        def spectrum(x):
            s = np.zeros(1025)
            for k in range(0, n - 2048, 1024):
                s += np.abs(np.fft.rfft(x[k:k + 2048, 0] * win)) ** 2
            return s
        sy, sz, sd = spectrum(y), spectrum(z), spectrum(y[:n] - z[:n])
        hz = t.rate / 2048
        for a in range(0, 1025, 64):
            b = a + 64
            print('%6.0f Hz: Windows %6.1f dB, core %6.1f dB, difference %6.1f dB' % (a * hz, 10 * np.log10(sy[a:b].sum() + 1e-9), 10 * np.log10(sz[a:b].sum() + 1e-9), 10 * np.log10(sd[a:b].sum() + 1e-9)))


if __name__ == '__main__':
    main()
