# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate: ours against Windows on real music, Windows' encoder at each low bit rate type.

Statistics only: nothing here prints a file's name.

  lbr7.py music FOLDER COUNT SECONDS [INDEX...]     the difference over each of COUNT tracks, and how it spreads
  lbr7.py worst FOLDER COUNT SECONDS INDEX [N]      block by block where the worst of them parts from Windows
  lbr7.py fails FOLDER COUNT SECONDS INDEX [N]      the extended headers that don't parse to their last bit
"""
import math, os, random, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr, lbr6, lbrparse

EXT = ('.flac', '.mp3', '.m4a', '.ogg', '.wav', '.opus', '.wma')


def tracks(folder):
    out = []
    for root, _, names in os.walk(folder):
        for n in names:
            if n.lower().endswith(EXT):
                out.append(os.path.join(root, n))
    return sorted(out)


def main():
    folder, count, seconds = sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
    ts = lbr.lbr_types()
    indices = [int(a) for a in sys.argv[5:]] or [12]
    all_ = tracks(folder)
    random.Random(11).shuffle(all_)
    print(len(all_), 'tracks found')
    for i in indices:
        t = ts[i]
        res = []
        worst_frames = 0
        total = 0
        damaged = 0
        n = 0
        for path in all_:
            if n >= count:
                break
            try:
                x = L.read_file(path, t.rate, t.channels, seconds)
            except Exception:
                continue
            if x is None or len(x) < t.rate:
                continue
            n += 1
            pk = L.encode(t, x)
            y = L.decode(t, pk)
            z, dmg = L.ours(t, pk)
            m = min(len(y), len(z))
            res.append(lbr6.diff_db(y, z))
            d = np.abs(y[:m] - z[:m]).max(axis=1)
            per = [float(d[j:j + 2048].max()) for j in range(0, m, 2048)]
            worst_frames += sum(1 for p in per if p > 1e-4)
            total += len(per)
            damaged += dmg
        res = np.array(res)
        print(i, t)
        if len(res):
            print('   %d tracks: difference %.1f dB at worst, median %.1f, best %.1f; frames off by more than 1e-4: %d of %d; damaged %d' % (len(res), res.min(), np.median(res), res.max(), worst_frames, total, damaged), flush=True)


def worst():
    folder, count, seconds, index = sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5])
    want = int(sys.argv[6]) if len(sys.argv) > 6 else 10
    t = lbr.lbr_types()[index]
    all_ = tracks(folder)
    random.Random(11).shuffle(all_)
    n = 0
    best = (999, None)
    for path in all_:
        if n >= count:
            break
        try:
            x = L.read_file(path, t.rate, t.channels, seconds)
        except Exception:
            continue
        if x is None or len(x) < t.rate:
            continue
        n += 1
        pk = L.encode(t, x)
        y = L.decode(t, pk)
        z, dmg = L.ours(t, pk)
        db = lbr6.diff_db(y, z)
        if db < best[0]:
            best = (db, x)
    print('worst of %d: %.1f dB' % (n, best[0]))
    frames = lbr6.blocks(t, 'worst', best[1], want)
    for k in frames[:int(sys.argv[7]) if len(sys.argv) > 7 else 0]:
        lbrparse.show_frame(t, best[1], k)


def fails():
    import collections
    folder, count, seconds, index = sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5])
    want = int(sys.argv[6]) if len(sys.argv) > 6 else 20
    t = lbr.lbr_types()[index]
    all_ = tracks(folder)
    random.Random(11).shuffle(all_)
    n = 0
    tot = collections.Counter()
    shown = 0
    for path in all_:
        if n >= count:
            break
        try:
            x = L.read_file(path, t.rate, t.channels, seconds)
        except Exception:
            continue
        if x is None or len(x) < t.rate:
            continue
        n += 1
        pk = L.encode(t, x)
        st = lbrparse.State()
        for i, b, log in lbr.parsed(t, pk):
            for s in (log or []):
                if not s['ext']:
                    continue
                tops = s['tops']
                starts = lbrparse.starts_of(s, t.rate)
                why = None
                try:
                    p = lbrparse.parse(s['ext'], s['n'], starts, st, t.rate, active=lbrparse.active_of(s))
                    if p['end'] != p['len']:
                        why = 'end %d of %d' % (p['end'], p['len'])
                except Exception as ex:
                    why = repr(ex)[:30]
                tot[(s['n'], why is None)] += 1
                if why and shown < want:
                    shown += 1
                    print('n %4d tops %s transmit %s %s %s: %d %s' % (s['n'], list(tops.values()), list(s['transmit'].values()), [g[1] for g in s['groups']], why, len(s['ext']), s['ext'][:64]))
    print(sorted(tot.items()))


if __name__ == '__main__':
    if sys.argv[1] == 'fails':
        fails()
    if sys.argv[1] == 'music':
        main()
    if sys.argv[1] == 'worst':
        worst()
