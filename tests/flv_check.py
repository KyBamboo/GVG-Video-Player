# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our FLV reader (src\\flv.c) on the files tests\\mp42flv.py writes into build\\flv: every decoded frame against the
same stream decoded from its source (MP4 or IVF), from the start and after seeks (with the keyframe index, and by
halving the file where there is none); the sound against Media Foundation's decoding of the source.

Usage: flv_check.py   (after: the commands in tests\\run_tests.ps1, or the ones below, have written build\\flv)
"""
import hashlib, os, re, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')
FLV = os.path.join(ROOT, 'build', 'flv')
M = os.path.join(ROOT, 'build', 'testmedia')
A = os.path.join(ROOT, 'build', 'aomvec')

# FLV, its video source(s), its sound source, seek times (s)
CASES = [
    ('av.flv', [M + r'\av.mp4'], M + r'\av.mp4', (5.0, 9.3)),
    ('av_nometa.flv', [M + r'\av.mp4'], M + r'\av.mp4', (5.0, 9.3)),
    ('av_enh.flv', [M + r'\av.mp4'], M + r'\av.mp4', (5.0,)),
    ('bf.flv', [M + r'\bf.mp4'], M + r'\bf.mp4', (3.0,)),
    ('hevc10_12.flv', [M + r'\hevc10.mp4'], M + r'\hevc10.mp4', (5.5,)),
    ('hevc10_enh.flv', [M + r'\hevc10.mp4'], None, (5.5,)),
    ('av1.flv', [A + r'\av1-1-b8-02-allintra.ivf'], None, (6.0,)),
    ('av1_10bit.flv', [A + r'\av1-1-b10-00-quantizer-00.ivf'], None, ()),
    ('join.flv', [M + r'\av.mp4', FLV + r'\small.mp4'], None, (14.0,)),
    ('mp3.flv', [], M + r'\tagged\music_v23.mp3', ()),
    ('pcm.flv', [], M + r'\tagged\tones.wav', ()),
]


def frames(path, start=None):
    """Checksums of the frames our software decoder gives (gvg --compare --yuv), and the log."""
    out = os.path.join(FLV, 'check.yuv')
    if os.path.exists(out):
        os.remove(out)
    cmd = [GVG, '--compare', path, '--software', '--yuv', out, '--frames', '100000']
    if start is not None:
        cmd += ['--start', '%.3f' % start]
    r = subprocess.run(cmd, capture_output=True, text=True, errors='replace', timeout=600)
    sums = []
    if os.path.exists(out):
        d = open(out, 'rb').read()
        os.remove(out)
        at = 0
        while at + 12 <= len(d):
            w, h, bps = struct.unpack('<3I', d[at:at + 12])
            size = (w * h + 2 * ((w + 1) // 2) * ((h + 1) // 2)) * (bps & 0xffff)
            sums.append(hashlib.md5(d[at + 12:at + 12 + size]).hexdigest())
            at += 12 + size
    return sums, r.stderr


def main():
    bad = 0
    for name, videos, sound, seeks in CASES:
        path = os.path.join(FLV, name)
        if videos:
            want = []
            for v in videos:
                want += frames(v)[0]
            got, log = frames(path)
            ok = got == want and got
            print('%-16s video: %d of %d frames as from its source%s' % (
                name, sum(a == b for a, b in zip(got, want)), len(want), '' if ok else '  <-- differs'))
            bad += not ok
            for s in seeks:
                # from a seek: the frames must be a stretch of the whole, ending with it, the first at or before s
                g, log = frames(path, s)
                ok = bool(g) and len(g) <= len(want) and g == want[len(want) - len(g):]
                print('%-16s   from %.1f s: %d frames, %s' % (name, s, len(g), 'a stretch of the whole, to its end'
                                                             if ok else 'NOT the same frames  <--'))
                bad += not ok
        if sound:
            r = subprocess.run([GVG, '--compare', path, '--audio', '--ref-file', sound, '--frames', '30'],
                               capture_output=True, text=True, errors='replace', timeout=600)
            snr = [float(x) for x in re.findall(r'SNR (-?[0-9.]+) dB', r.stderr)]
            ok = snr and min(snr) > 90
            print('%-16s sound: SNR %s dB against Media Foundation on its source%s' % (
                name, ', '.join('%.1f' % x for x in snr) or 'none', '' if ok else '  <-- low'))
            if not ok:
                print('\n'.join(r.stderr.splitlines()[-6:]))
            bad += not ok
    print('%d problems' % bad)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
