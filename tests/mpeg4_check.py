# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our MPEG-4 Part 2 decoder through each container on the clips tools\\mp4vprobe\\clips.py makes: every frame, by
its checksum, against the models' pictures (expected.json); and with --seek, that decoding from the middle gives
the same frames as from the start.

Usage: mpeg4_check.py CLIP_DIR [name-part ...]
"""
import hashlib, json, os, struct, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__))
GVG = os.path.join(HERE, '..', 'build', 'gvg.exe')


def frames_of(path, count, start=None):
    """Each decoded frame's checksum (--yuv writes them as I420 after a 12-byte header), and the log."""
    out = path + '.yuv'
    if os.path.exists(out):
        os.remove(out)
    cmd = [GVG, '--compare', path, '--software', '--yuv', out, '--frames', str(count)]
    if start is not None:
        cmd += ['--start', '%.3f' % start]
    r = subprocess.run(cmd, capture_output=True, text=True, errors='replace', timeout=300)
    if not os.path.exists(out):
        return None, r.stderr
    d = open(out, 'rb').read()
    os.remove(out)
    sums, at = [], 0
    while at + 12 <= len(d):
        w, h, bps = struct.unpack('<3I', d[at:at + 12])
        size = (w * h + 2 * ((w + 1) // 2) * ((h + 1) // 2)) * bps
        sums.append(hashlib.md5(d[at + 12:at + 12 + size]).hexdigest())
        at += 12 + size
    return sums, r.stderr


def main():
    folder = sys.argv[1]
    parts = sys.argv[2:]
    expected = json.load(open(os.path.join(folder, 'expected.json')))
    bad = 0
    for clip, e in sorted(expected.items()):
        if parts and not any(p in clip for p in parts):
            continue
        want = e['frames']
        got, log = frames_of(os.path.join(folder, clip), len(want) + 5)
        backend = 'GVG MPEG-4' in log
        if got is None or not backend:
            print('%-12s not decoded by ours: %s' % (clip, log.strip().splitlines()[-1:] if log else ''))
            bad += 1
            continue
        same = sum(1 for a, b in zip(got, want) if a == b)
        first = next((i for i, (a, b) in enumerate(zip(got, want)) if a != b), None)
        ok = same == len(want) and len(got) == len(want)
        print('%-12s %d of %d frames as the model%s%s' % (clip, same, len(want), '' if len(got) == len(want) else
                                                          ' (%d decoded)' % len(got), '' if first is None else ', first wrong: %d' % first))
        bad += not ok
        # from the middle: the frames from the key frame at or before it on must be the same ones
        mid = len(want) // 2 / 30.0
        got2, _ = frames_of(os.path.join(folder, clip), len(want), start=mid)
        if got2:
            k = want.index(got2[0]) if got2[0] in want else -1
            tail = want[k:k + len(got2)] if k >= 0 else []
            ok2 = k >= 0 and got2 == tail
            print('%-12s from %.2f s: %d frames, from frame %d%s' % (clip, mid, len(got2), k, '' if ok2 else ' WRONG'))
            bad += not ok2
        else:
            print('%-12s from %.2f s: nothing' % (clip, mid))
            bad += 1
    print('all as the model' if not bad else '%d wrong' % bad)
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
