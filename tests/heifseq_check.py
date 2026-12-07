# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our HEIF image sequences (src\\heifseq.c) on the suite tests\\heifseq_mux.py writes (build\\heifseq):

- what a file shows: its sequence (gvg --anim-frames gives its frames) or its still (the primary item), as cases.json
  says (the major brand a sequence brand, or no primary item: the sequence);
- every frame's samples as decoded (gvg --seq-yuv) against the source stream's frame cases.json names, decoded as
  video (gvg --compare SOURCE --software --yuv): exactly, plane by plane; the alpha track's luma (--seq-yuv --alpha)
  likewise; each frame's duration (ms) as the muxer wrote it;
- how many times it plays: ours plays a sequence without an edit list forever, as browsers do (the muxer reads that
  as once), one with an edit list once or as often as it repeats;
- and for the broken files, what ours does against what the muxer expects (reported, not counted).

Usage: heifseq_check.py [DIR]
"""
import json, os, re, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from heif_check import video_frames  # noqa: E402


def seq_frames(path, alpha=False):
    """Ours: [(w, h, bits, chroma, delay, bytes)], and the log's plays."""
    out = os.path.join(ROOT, 'build', 'heifseq_ours.yuv')
    if os.path.exists(out):
        os.remove(out)
    r = subprocess.run([GVG, '--seq-yuv', path, out] + (['--alpha'] if alpha else []), capture_output=True, text=True,
                       errors='replace', timeout=600)
    m = re.search(r'seq-yuv: (\d+) frames, \S+ \d+, plays (\d+)', r.stderr)
    plays = int(m.group(2)) if m else None
    if not os.path.exists(out):
        return None, plays, r.stderr.strip()[-160:]
    d = open(out, 'rb').read()
    os.remove(out)
    frames, at = [], 0
    while at + 28 <= len(d):
        w, h, bits, chroma, matrix, full, delay = struct.unpack('<7I', d[at:at + 28])
        bps = 2 if bits > 8 else 1
        sx, sy = chroma in (1, 2), chroma == 1
        cw, ch = (w + sx) >> sx, (h + sy) >> sy
        size = (w * h + (2 * cw * ch if chroma else 0)) * bps
        frames.append((w, h, bits, chroma, delay, d[at + 28:at + 28 + size]))
        at += 28 + size
    return frames, plays, ''


def shows_animation(path):
    out = os.path.join(ROOT, 'build', 'heifseq_anim.bin')
    if os.path.exists(out):
        os.remove(out)
    subprocess.run([GVG, '--anim-frames', path, out], capture_output=True, timeout=600)
    if not os.path.exists(out):
        return None
    d = open(out, 'rb').read()
    os.remove(out)
    return struct.unpack('<3I', d[:12])


def same_planes(ours, video, luma_only=False):
    w, h, bits, chroma, delay, data = ours
    vw, vh, bps, vchroma, vdata = video
    if (w, h) != (vw, vh):
        return 'ours %dx%d, the video %dx%d' % (w, h, vw, vh)
    luma = w * h * (2 if bits > 8 else 1)
    if luma_only or chroma == 0 or vchroma == 4:
        return '' if data[:luma] == vdata[:luma] else 'luma differs'
    return '' if data == vdata else 'planes differ (ours chroma %d, %d bytes; video code %d, %d bytes)' % (
        chroma, len(data), vchroma, len(vdata))


def expected_plays(c):
    if not c.get('edits'):
        return 0  # (ours: forever, without an edit list)
    loops = c['presentation'].get('loops')
    return 0 if loops == 'forever' else int(loops)


def check(folder, c, broken=False):
    name, path = c['file'], os.path.join(folder, c['file'])
    problems = []
    anim = shows_animation(path)
    shown = 'animation' if anim else 'still'
    if shown != c['shows']:
        problems.append('shows its %s, want its %s' % (shown, c['shows']))
    if c['shows'] == 'animation' or broken:
        ours, plays, why = seq_frames(path)
        if ours is None:
            problems.append('no frames (%s)' % why)
        else:
            want = c['colour']['frames']
            if len(ours) != len(want):
                problems.append('%d frames, want %d' % (len(ours), len(want)))
            src = os.path.join(ROOT, c['colour']['src'])
            video = video_frames(src, max(want) + 1)
            for k, (o, idx) in enumerate(zip(ours, want)):
                bad = same_planes(o, video[idx]) if idx < len(video) else 'the video has no frame %d' % idx
                if not bad and k < len(c['durations_ms']) and abs(o[4] - c['durations_ms'][k]) > 1:
                    bad = 'duration %d ms, want %d' % (o[4], c['durations_ms'][k])
                if bad:
                    problems.append('frame %d: %s' % (k, bad))
                    break
            if not broken and plays != expected_plays(c):
                problems.append('plays %s, want %s' % (plays, expected_plays(c)))
        if c.get('alpha'):
            ours_a, _, why = seq_frames(path, alpha=True)
            want = c['alpha']['frames']
            if ours_a is None:
                problems.append('no alpha frames (%s)' % why)
            else:
                video = video_frames(os.path.join(ROOT, c['alpha']['src']), max(want) + 1)
                if len(ours_a) != len(want):
                    problems.append('%d alpha frames, want %d' % (len(ours_a), len(want)))
                for k, (o, idx) in enumerate(zip(ours_a, want)):
                    bad = same_planes(o, video[idx], luma_only=True) if idx < len(video) else 'no video frame %d' % idx
                    if bad:
                        problems.append('alpha frame %d: %s' % (k, bad))
                        break
    return problems


def main():
    folder = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'heifseq')
    suite = json.load(open(os.path.join(folder, 'cases.json')))
    good = 0
    for c in suite['cases']:
        p = check(folder, c)
        good += not p
        if p:
            print('%-32s %s' % (c['file'], '; '.join(p)))
    print('%d of %d as cases.json says' % (good, len(suite['cases'])))
    for c in suite.get('broken', []):
        p = check(folder, c, broken=True)
        print('broken %-32s %s | the muxer expects: %s' % (c['file'], '; '.join(p) or 'as a whole file', c['expected'][:90]))
    return 0


if __name__ == '__main__':
    sys.exit(main())
