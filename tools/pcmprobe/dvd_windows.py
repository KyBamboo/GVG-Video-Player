# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""DVD LPCM against Windows: it opens a program stream's LPCM only alongside video.

Takes a program stream with video and audio (the tests' build\\testmedia\\mfps.mpg),
puts LPCM of each layout in place of the audio (clips.with_dvd_lpcm), and compares
ours with Windows sample by sample, per channel.
Usage: dvd_windows.py PROGRAM_STREAM.mpg DIR
"""
import os, re, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import clips

GVG = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'build', 'gvg.exe')


def main():
    src, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    for bits in (16, 20, 24):
        for ch in (1, 2, 3, 4, 5, 6, 7, 8):
            for rate in (48000, 96000):
                if rate == 96000 and ch not in (1, 2):
                    continue
                name = os.path.join(out, 'd%d_%d_%d.vob' % (bits, ch, rate))
                clips.with_dvd_lpcm(src, name, bits, ch, rate)
                prefix = name + '.x'
                for e in ('.ours.f32', '.ref.f32'):
                    if os.path.exists(prefix + e):
                        os.remove(prefix + e)
                log = subprocess.run([GVG, '--compare', '--audio', name, '--dump', prefix, '--frames', '30'],
                                     capture_output=True, text=True, errors='replace').stderr
                if not os.path.exists(prefix + '.ref.f32'):
                    m = re.search(r'(Media Foundation audio unavailable[^\n]*)', log)
                    print('%2d bits, %d channels, %5d Hz: %s' % (bits, ch, rate, m.group(1) if m else 'no comparison'))
                    continue
                m = re.search(r'mf: audio codec ([^\n]*)', log)
                a = np.fromfile(prefix + '.ours.f32', dtype=np.float32)
                b = np.fromfile(prefix + '.ref.f32', dtype=np.float32)
                off = re.search(r'best match at (-?\d+)', log)
                k = min(len(a), len(b))
                same = np.abs(a[:k] - b[:k]).max() if k else -1
                print('%2d bits, %d channels, %5d Hz: Windows says %s; %d vs %d samples, at %s, largest difference %.3g' % (
                    bits, ch, rate, m.group(1) if m else '?', len(a), len(b), off.group(1) if off else '?', same), flush=True)
                os.remove(name)


if __name__ == '__main__':
    main()
