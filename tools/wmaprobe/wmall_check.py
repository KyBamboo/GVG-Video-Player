# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""GVG's WMA Lossless decoder (build/wmalltest.dll) against Windows' and the input (tools/wmaprobe).

  types    every format Windows' encoder offers, on a test signal, noise, loud noise (raw PCM), near silence and
           silence: Windows' decode, ours and (on what the first packets hold) the model's must all give back the
           input (Windows' decoder gives no more than 48 frames for a packet: silence at 88.2 and 96 kHz, with
           hundreds of frames to a packet, comes out short)
  crafted  random streams built field by field with every feature Windows decodes (subframe layouts, fixed filters,
           LMS cascades with coefficients sent, MCLMS, mid/side, transients, LPC, raw PCM, shifts, quantiser steps,
           seekable frames anywhere) at 8 to 192 kHz, 1 to 8 channels, 16, 20 and 24 bits: ours and the model
           against Windows (--count N streams, --seed S)
  files    .wma files written by build/mktestvid.exe (Windows' encoder and ASF writer), then `gvg --compare --audio`
           against Media Foundation from the start and after two seeks: test tones in every format the writer keeps
           whole, and with --dir DIR (default the user's Music folder) --count N tracks of real music, 30 s each;
           only counts and statistics are printed, never names
Usage: wmall_check.py types|crafted|files [--count N] [--seed S] [--dir DIR]
"""
import copy, os, random, re, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as w
import wmalllib as L

def args(name, default):
    a = sys.argv
    return type(default)(a[a.index(name) + 1]) if name in a else default

def signals(rate, ch, bits, seconds, rng):
    full = (1 << (bits - 1)) - 1
    n = int(rate * seconds)
    yield 'test signal', w.signal(rate, ch, seconds + 0.01, bits=bits, seed=3)[:n]
    yield 'noise', rng.normal(0, full / 30, (n, ch))
    yield 'loud noise', rng.normal(0, full / 2, (n, ch))
    yield 'near silence', rng.normal(0, 2, (n, ch))
    yield 'silence', np.zeros((n, ch))

def types():
    rng = np.random.default_rng(1)
    bad = 0
    for rate, ch, bits in L.FORMATS:
        t = L.lossless(rate, ch, bits)
        full = (1 << (bits - 1)) - 1
        for name, x in signals(rate, ch, bits, 3, rng):
            x = np.clip(np.round(x), -full - 1, full).astype(np.int64)
            data, st = L.encode(t, x)
            y = L.decode(t, data)
            c, dmg = L.ours(t, data, len(x))
            # the model (slow) on the first packets: what they hold, up to half a second
            m = L.model(t, data[:t.block_align * max(2, len(data) // t.block_align * int(rate * 0.5) // len(x))])
            part = min(len(m), int(rate * 0.5))
            res = [L.first_difference(y, x), L.first_difference(c, x), L.first_difference(m[:part], x[:part])]
            ok = all(r is None for r in res)
            bad += not ok
            print('%6d Hz %d ch %d bit %-13s Windows %s, ours %s, model %s%s' % (
                rate, ch, bits, name, *('= input' if r is None else 'differs at %d' % r for r in res),
                '' if not dmg else ' (%d damaged)' % dmg), flush=True)
    print('%d streams differ' % bad)

def make_stream(pyr, rng):
    """A random stream of every feature Windows decodes: (format, frames as Writer.frame arguments, features)."""
    rate = pyr.choice([8000, 16000, 22050, 32000, 44100, 48000, 96000, 192000])
    ch = pyr.choice([1, 2, 2, 2, 3, 6, 8])
    bits = pyr.choice([16, 16, 20, 24])
    while True:  # Windows loses streams with subframes under 16 samples, or over 32 of them
        fmt = dict(rate=rate, channels=ch, bits=bits, block_align=pyr.choice([4096, 12288, 13375]),
                   flags=pyr.choice([0x181, 0x189, 0x199, 0x1a1, 0x1a9, 0x0a1, 0x121]) | pyr.choice([0, 0, 2, 4]))
        d = L.Writer(L.Made(**fmt)).d
        F, ms = d.F, d.min_sub
        if ms >= 16 and d.max_sub <= 32:
            break
    frames, what = [], set()
    for f in range(pyr.randint(2, 4)):
        lens, at = [], 0
        while at < F:
            n = min(F - at, ms * pyr.choice([1, 2, 4, F // ms, F // ms]))
            lens.append(n)
            at += n
        subs = []
        for j, n in enumerate(lens):
            kw = dict(res=L.random_residues(rng, ch, n, scale=pyr.choice([1, 2, 5]), first=pyr.randint(-50, 50)),
                      ave=[pyr.randint(0, 5) for _ in range(ch)])
            if (f, j) == (0, 0) or pyr.random() < 0.1:
                nlms = pyr.randint(1, 4)
                p = L.settings(ch, inter=pyr.randint(0, 1), movave=pyr.randint(1, 7),
                               quant=pyr.choice([1, 1, 2, 7, 128]),
                               ac=pyr.choice([None, (1, 6, [61]), (2, 8, [100, 50]), (4, 12, [900, 300, 100, 1])]),
                               lms=[[(pyr.choice([8, 16, 32, 64]), pyr.randint(1, 12), None)
                                     for _ in range(nlms)] for _ in range(ch)])
                if pyr.random() < 0.3:
                    p['send'] = 1
                    nbits = lambda s: min(4, (1 << M_ceil_log2(s + 1)) + 1)  # what its field can say
                    p['lms'] = [[(o, s, (pyr.randint(1, o), nbits(s),
                                         [pyr.randint(-(1 << (nbits(s) - 1)), (1 << (nbits(s) - 1)) - 1)
                                          for _ in range(o)])) for o, s, co in fs] for fs in p['lms']]
                    p['lms'] = [[(o, s, (cnt, nb, v[:cnt])) for o, s, (cnt, nb, v) in fs] for fs in p['lms']]
                    what.add('LMS coefficients sent')
                if pyr.random() < 0.3:
                    p['mclms'] = dict(order=pyr.choice([2, 4, 8]), scaling=pyr.randint(4, 12))
                    if pyr.random() < 0.5:
                        o = p['mclms']['order']
                        p['mclms']['send'] = (5, [pyr.randint(-16, 15) for _ in range(o * ch * ch)],
                                              [pyr.randint(-16, 15) for _ in range(ch * (ch - 1) // 2)])
                    what.add('MCLMS')
                kw['seek'] = p
                what.add('seekable')
            if pyr.random() < 0.1:
                kw['raw'] = 1
                kw['shift'] = sh = pyr.choice([0, 3])
                lim = 1 << (bits - sh - 3)
                kw['res'] = [[pyr.randint(-lim, lim) for _ in range(n)] for _ in range(ch)]
                what.add('raw')
            else:
                if pyr.random() < 0.3:
                    kw['coded'] = [pyr.randint(0, 1) for _ in range(ch)]
                if pyr.random() < 0.3:
                    kw['transient'] = [(pyr.randint(0, 1), pyr.randrange(1 << M_log2(n))) for _ in range(ch)]
                    what.add('transients')
                if pyr.random() < 0.3:
                    kw['shift'] = pyr.randint(1, 5)
                if fmt['flags'] & 0x100 and pyr.random() < 0.3:
                    o = pyr.randint(1, 8)
                    kw['lpc'] = (o, 10, 2, [[pyr.randint(-400, 400) for _ in range(o)] for _ in range(ch)])
                    what.add('LPC')
            subs.append(kw)
        skip = (None, pyr.randint(0, F - 1)) if f == 2 and pyr.random() < 0.3 else None
        frames.append(dict(lens=lens, subs=subs, drc=pyr.randint(0, 255), skip=skip, fixed=pyr.randint(0, 1)))
    return fmt, frames, what

def build(fmt, frames):
    t = L.Made(**fmt)
    wr = L.Writer(t)
    data = L.pack(t, [wr.frame(**copy.deepcopy(f)) for f in frames], ['seek' in f['subs'][0] for f in frames])
    return t, data

def crafted():
    count, seed = args('--count', 40), args('--seed', 1)
    rng = np.random.default_rng(seed)
    pyr = random.Random(seed)
    same = 0
    for k in range(count):
        fmt, frames, what = make_stream(pyr, rng)
        t, data = build(fmt, frames)
        y, z, c = L.compare(t, data)
        dz, dc = L.first_difference(y, z), L.first_difference(y, c)
        ok = y is not None and dz is None and dc is None
        same += ok
        print('%2d: %s, %d frames%s: %s' % (k, t, len(frames), ' (' + ', '.join(sorted(what)) + ')' if what else '',
              'Windows, the model and ours the same' if ok else 'Windows %s; model differs at %s, ours at %s' % (
                  'refuses' if y is None else '%d samples' % len(y), dz, dc)), flush=True)
    print('%d of %d streams the same' % (same, count))

def M_log2(n):
    return n.bit_length() - 1

def M_ceil_log2(n):
    return (n - 1).bit_length()

def gvg_compare(path, start=None):
    a = [os.path.join(w.BUILD, 'gvg.exe'), '--compare', path, '--audio']
    if start is not None:
        a += ['--start', str(start)]
    out = subprocess.run(a, capture_output=True, text=True, timeout=600).stderr
    snr = [float(x) for x in re.findall(r'SNR ([0-9.]+) dB', out)]
    n = re.findall(r'audio: (\d+) vs (\d+) samples', out)
    ours = 'WMA Lossless' in out
    if not ours or not snr:
        return 'not decoded by ours' if not ours else 'nothing compared'
    return '%s over %s samples' % ('exact' if min(snr) >= 998 else 'SNR %.1f dB' % min(snr), n[0][0] if n else '?')

def files():
    out_dir = os.path.join(w.BUILD, 'wmaprobe', 'wmall_files')
    os.makedirs(out_dir, exist_ok=True)
    gen = os.path.join(w.BUILD, 'mktestvid.exe')
    todo = []
    for rate, ch, bits in ((44100, 2, 16), (44100, 2, 24), (48000, 2, 24), (48000, 6, 24), (88200, 2, 24),
                           (96000, 2, 24)):
        p = os.path.join(out_dir, 'tone_%d_%d_%d.wma' % (rate, ch, bits))
        subprocess.run([gen, p, '--seconds', '8', '--wmalossless', '--rate', str(rate), '--channels', str(ch),
                        '--bits', str(bits)], capture_output=True, timeout=600)
        todo.append(('test tone, %d Hz %d ch %d bit' % (rate, ch, bits), p))
    music_dir = args('--dir', os.path.join(os.path.expanduser('~'), 'Documents', 'music'))
    tracks = []
    for dp, dn, fn in os.walk(music_dir):
        if 'GVG Video Player' in dp:
            continue
        tracks += [os.path.join(dp, f) for f in fn if f.lower().endswith(('.mp3', '.m4a', '.wma', '.flac', '.wav'))]
    random.Random(7).shuffle(tracks)
    for i, src in enumerate(tracks[:args('--count', 4)]):
        p = os.path.join(out_dir, 'music%d.wma' % i)
        subprocess.run([gen, p, '--seconds', '30', '--wmalossless', '--audio-input', src, '--rate', '44100'],
                       capture_output=True, timeout=600)
        todo.append(('music track %d, 44100 Hz 2 ch 16 bit' % (i + 1), p))
    for name, p in todo:
        if not os.path.exists(p):
            print('%-36s not written' % name)
            continue
        print('%-36s from the start: %s; from 2.5 s: %s; from 5.3 s: %s' % (
            name, gvg_compare(p), gvg_compare(p, 2.5), gvg_compare(p, 5.3)), flush=True)

if __name__ == '__main__':
    what = sys.argv[1] if len(sys.argv) > 1 else ''
    if what not in ('types', 'crafted', 'files'):
        sys.exit(__doc__)
    {'types': types, 'crafted': crafted, 'files': files}[what]()
