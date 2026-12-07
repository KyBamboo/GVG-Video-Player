# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our HEIF reader (src\\heif.c) on the suite tests\\heif_mux.py writes (build\\heifcheck):

- the size it shows (after grids, clean apertures, rotations) against the size cases.json works out from the
  specification;
- the primary picture's samples (a grid's first tile), as decoded (gvg --heif-yuv), against the same picture decoded as
  video from its source (gvg --compare SOURCE --software --yuv): exactly, plane by plane;
- its RGB against Windows' decoder (gvg --compare-image), for the record: Windows differs where the muxer's check
  found it does (BT.709 for 8-bit single pictures whatever the colr says, BT.601 for grids, crops on even pixels only,
  odd grids shifted, no alpha, items in several extents refused).

Usage: heif_check.py [DIR]
"""
import json, os, re, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')


def video_frames(src, count, cache={}):
    """The source's frames as the video path decodes them: [(w, h, bps, chroma code, bytes)]."""
    key = (src, count)
    if key in cache:
        return cache[key]
    out = os.path.join(ROOT, 'build', 'heifcheck_video.yuv')
    if os.path.exists(out):
        os.remove(out)
    subprocess.run([GVG, '--compare', src, '--software', '--yuv', out, '--frames', str(count)], capture_output=True,
                   timeout=600)
    frames = []
    if os.path.exists(out):
        d = open(out, 'rb').read()
        os.remove(out)
        at = 0
        while at + 12 <= len(d):
            w, h, third = struct.unpack('<3I', d[at:at + 12])
            bps, chroma = third & 0xffff, third >> 16
            cw, ch = ((w + 1) // 2, (h + 1) // 2) if chroma in (0, 1) else ((w + 1) // 2, h) if chroma == 2 else (w, h)
            size = (w * h if chroma == 4 else w * h + 2 * cw * ch) * bps
            frames.append((w, h, bps, chroma, d[at + 12:at + 12 + size]))
            at += 12 + size
    cache[key] = frames
    return frames


def ours_planes(path):
    out = os.path.join(ROOT, 'build', 'heifcheck_ours.yuv')
    if os.path.exists(out):
        os.remove(out)
    r = subprocess.run([GVG, '--heif-yuv', path, out], capture_output=True, text=True, errors='replace', timeout=120)
    if not os.path.exists(out):
        return None, r.stderr.strip()[-120:]
    d = open(out, 'rb').read()
    os.remove(out)
    w, h, bits, chroma, matrix, full = struct.unpack('<6I', d[:24])
    return (w, h, bits, chroma, d[24:]), ''


def main():
    folder = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'heifcheck')
    cases = json.load(open(os.path.join(folder, 'cases.json')))
    # ours against Windows, and the size we show
    shown, windows = {}, {}
    names = [c['file'] for c in cases]
    for i in range(0, len(names), 40):
        r = subprocess.run([GVG, '--compare-image'] + names[i:i + 40], cwd=folder, capture_output=True, text=True,
                           errors='replace', timeout=900)
        for line in r.stderr.splitlines():
            line = re.sub(r'^\[ *[0-9.]+\] ', '', line)
            m = re.match(r'image (\S+): (.*)', line)
            if not m:
                continue
            windows[m.group(1)] = m.group(2)
            s = re.search(r'(\d+)x(\d+), (\d+)-bit', m.group(2)) or re.search(r'sizes differ: ours (\d+)x(\d+)', m.group(2))
            if s:
                shown[m.group(1)] = [int(s.group(1)), int(s.group(2))]
    size_bad = exact = compared = 0
    for c in cases:
        name = c['file']
        want = c['output_size']
        if shown.get(name) != want:
            size_bad += 1
            print('%-30s size: ours %s, the specification %s  (%s)' % (name, shown.get(name), want, windows.get(name, '')[:90]))
        # the primary picture, or a grid's first tile, against the video path
        item = next((it for it in c['items'] if it.get('role') == 'primary' and it.get('source')), None)
        if c.get('grid'):
            first = c['grid']['tiles'][0]
            item = next((it for it in c['items'] if it['id'] == first), None)
        if not item or item.get('output_frame') is None or not item.get('source'):
            continue
        src = os.path.join(ROOT, item['source'])
        ours, why = ours_planes(os.path.join(folder, name))
        frames = video_frames(src, item['output_frame'] + 1)
        compared += 1
        if not ours or len(frames) <= item['output_frame']:
            print('%-30s planes: %s' % (name, why or 'the video path gave no such frame'))
            continue
        w, h, bits, chroma, data = ours
        vw, vh, bps, vchroma, vdata = frames[item['output_frame']]
        luma = w * h * (2 if bits > 8 else 1)
        if (w, h) != (vw, vh):
            print('%-30s planes: ours %dx%d, the video %dx%d' % (name, w, h, vw, vh))
        elif chroma == 0 or vchroma == 4:
            ok = data[:luma] == vdata[:luma]
            exact += ok
            print('%-30s luma %s' % (name, 'identical' if ok else 'DIFFERS')) if not ok else None
        else:
            ok = data == vdata[:len(data)] and len(vdata) >= len(data)
            exact += ok
            if not ok:
                print('%-30s planes DIFFER from the video path\'s' % name)
    print('%d files: %d shown at the size the specification gives; primary pictures identical to the video path in '
          '%d of %d' % (len(cases), len(cases) - size_bad, exact, compared))
    return 1 if size_bad or exact < compared else 0


if __name__ == '__main__':
    sys.exit(main())
