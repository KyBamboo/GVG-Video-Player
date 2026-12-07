# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate at 32 kHz (0x20c6): GVG's decoder (build/wmaprotest.dll) against Windows'.

  lbr35.py compare SIGNAL...   lbr11's synthetic signals (cached with CACHE=DIR, as lbr12): SNR overall and by frame
                               kind (whole frames with only a full high band set; with an envelope set; second-form
                               high bands; frames with short blocks), low band (below bin 940) and high band apart
  lbr35.py music N [SEED]      N random tracks from the music library, 20 s each, encoded in memory: the same
                               statistics (nothing is written to disk, no names printed)
  lbr35.py seek SIGNAL         decodes from three points as after a seek (wmapro_reset): how soon it matches

Frame kinds come from the headers as lbr32 reads them: 'normal' frames are decoded exactly (the stereo to 60-70 dB,
the high band to ~116 dB); the others use what isn't worked out yet (envelope sets, short blocks' high band, the
stereo around transients).
"""
import collections, ctypes, json, os, random, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr, lbr12, lbr32

F = 2048
t = lbr.lbr_types()[0]
RATIO = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'lbr_measured.json')))['hb32_ratio']


def kinds(info):
    """Per frame: 'split', 'second' (high band without a full set), 'normal+env', 'normal', or 'unparsed'."""
    whole = [(lg[0]['ext'] if lg and len(lg) == 1 and lg[0]['n'] == F else None) for _, _, lg in info]
    ch = lbr32.stereo_chain(whole)
    out = []
    for i, (_, b, lg) in enumerate(info):
        if not lg:
            out.append('?')
        elif len(lg) > 1:
            out.append('split')
        elif not ch[i]:
            out.append('unparsed')
        else:
            h = whole[i][ch[i][1]:]
            if not h or h[0] == '0':
                out.append('second')
                continue
            b2 = lbr32.Bits(h)
            try:
                head = b2.get(10)
                n = {1: 4, 3: 5, 5: 6, 7: 7, 10: 8, 13: 9, 16: 10, 19: 11, 22: 12, 25: 13, 28: 14}[int(head[5:], 2)]
                lv0 = b2.num(8)
                if lv0 > 128:
                    for j in range(n - 1):
                        lbr32.read_hb_level(b2)
                    for j in range(n):
                        noise = b2.get() == '1'
                        mixed = head[2] == '1' and not noise and b2.get() == '1'
                        if head[3] == '1' and not mixed and b2.get() == '1':
                            b2.get()
                        if head[4] == '1':
                            b2.get()
                        b2.num(6)
                        if mixed:  # noise position and the ratio code
                            b2.num(6)
                            c = ''
                            while c not in RATIO:
                                c += b2.get()
                                if len(c) > 14:
                                    raise ValueError('ratio')
                out.append('normal+env' if int(h[b2.p:b2.p + 5].ljust(5, '0'), 2) else 'normal')
            except Exception:
                out.append('normal?')
    return out


def stats(pk, tot):
    info = lbr.parsed(t, pk)
    ks = kinds(info)
    y = L.decode(t, pk)
    o, dmg = L.ours(t, pk)
    n = min(len(y), len(o))
    for k in range(2, n // F - 2):
        a, b = y[k * F:(k + 1) * F], o[k * F:(k + 1) * F]
        lo = hi = elo = ehi = 0.0
        for c in (0, 1):
            A = L.coefs_at(y, (k - 1) * F + F // 2, F, c)
            B = L.coefs_at(o, (k - 1) * F + F // 2, F, c)
            lo += (A[:940] ** 2).sum(); elo += ((A - B)[:940] ** 2).sum()
            hi += (A[940:] ** 2).sum(); ehi += ((A - B)[940:] ** 2).sum()
        f = k + 1  # output frame k is mostly stereo frame k + 1's slots
        kind = ks[f] if f < len(ks) else '?'
        prev = ks[f - 1] if f - 1 < len(ks) else '?'
        key = kind if kind != 'normal' or prev == 'normal' else 'normal after ' + prev
        v = tot[key]
        for i, x in enumerate((((a - b) ** 2).sum(), (a ** 2).sum(), elo, lo, ehi, hi)):
            v[i] += x
        v[6] += 1
    return len(y), len(o), dmg


def report(tot):
    db = lambda a, b: 10 * np.log10(b / max(a, 1e-30)) if b > 0 else 0
    allf = sum(v[6] for v in tot.values()) or 1
    for key, v in sorted(tot.items(), key=lambda kv: -kv[1][6]):
        print('    %-24s %5d frames (%4.1f%%): SNR %6.1f dB   low band %6.1f dB   high band %6.1f dB' % (
            key, v[6], 100 * v[6] / allf, db(v[0], v[1]), db(v[2], v[3]), db(v[4], v[5])))
    s = [sum(v[i] for v in tot.values()) for i in range(6)]
    print('    overall SNR %.1f dB, low band %.1f dB, high band %.1f dB' % (db(s[0], s[1]), db(s[2], s[3]), db(s[4], s[5])))


def seek(pk, label):
    dll = ctypes.CDLL(os.path.join(L.BUILD, 'wmaprotest.dll'))
    dll.wpt_decode_from.argtypes = [ctypes.c_int] * 4 + [ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p, ctypes.c_int,
                                                         ctypes.c_int, ctypes.c_int64, ctypes.c_void_p, ctypes.c_int,
                                                         ctypes.c_char_p, ctypes.POINTER(ctypes.c_int64)]
    dll.wpt_frames_begun.argtypes = [ctypes.c_int] * 4 + [ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p]
    full, _ = L.ours(t, pk)
    data = b''.join(pk)
    begun = [dll.wpt_frames_begun(t.rate, t.channels, t.bitrate, t.block_align, t.codec_data, len(t.codec_data), p) for p in pk]
    for first in (len(pk) // 5, len(pk) // 3, len(pk) // 2):
        cap = (len(pk) - first) * 8192 + 16 * 8192
        pcm = (ctypes.c_float * cap)()
        start = ctypes.c_int64()
        n = dll.wpt_decode_from(t.rate, t.channels, t.bitrate, t.block_align, t.codec_data, len(t.codec_data), data,
                                len(pk), first, sum(begun[:first]), pcm, cap, ctypes.create_string_buffer(128),
                                ctypes.byref(start))
        o = np.frombuffer(pcm, dtype=np.float32, count=n * 2).reshape(-1, 2).astype(np.float64)
        rows = []
        for after in (0, 2, 6, 12):
            a = after * F
            if a + F > n or start.value + a + F > len(full):
                break
            x, y = o[a:a + F], full[start.value + a:start.value + a + F]
            e, s = ((x - y) ** 2).sum(), (y ** 2).sum()
            rows.append('+%2d frames %6.1f dB' % (after, 10 * np.log10(s / max(e, 1e-30)) if s > 0 else 0))
        print('%s: from packet %d: against the whole decode %s' % (label, first, '  '.join(rows)), flush=True)


def main():
    cmd = sys.argv[1]
    if cmd == 'compare':
        for name in sys.argv[2:]:
            tot = collections.defaultdict(lambda: [0.0] * 6 + [0])
            ny, no, dmg = stats(lbr12.encoded(t, name), tot)
            print('%s: Windows %d samples, ours %d, damaged %d' % (name, ny, no, dmg))
            report(tot)
    if cmd == 'music':
        n = int(sys.argv[2])
        seed = int(sys.argv[3]) if len(sys.argv) > 3 else 7
        root = os.path.join(os.path.expanduser('~'), 'Documents', 'music')
        files = [os.path.join(dp, f) for dp, dn, fn in os.walk(root) for f in fn if f.lower().endswith('.mp3')]
        random.Random(seed).shuffle(files)
        tot = collections.defaultdict(lambda: [0.0] * 6 + [0])
        for path in files[:n]:
            pcm = L.read_file(path, t.rate, t.channels, 20)
            if pcm is not None:
                stats(L.encode(t, pcm), tot)
        report(tot)
    if cmd == 'seek':
        seek(lbr12.encoded(t, sys.argv[2]), sys.argv[2])


if __name__ == '__main__':
    main()
