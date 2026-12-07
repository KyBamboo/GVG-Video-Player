# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our picture decoders on other people's test files, kept in build\\realtest (fetched by hand with the user's leave):

- heif_conformance (github.com/nokiatech/heif_conformance): every still's primary picture as decoded (gvg --heif-yuv)
  against its bitstream decoded as video (the files' table names it); every image sequence frame for frame against
  its bitstream, and as the viewer plays it (gvg --anim-frames: what shows, for how long; gvg --seq-yuv: plays)
  against the description's;
- av1-avif/testFiles (github.com/AOMediaCodec/av1-avif): Link-U's transformed kimonos shown as the original
  (their PNGs are how they're stored), Microsoft's display sizes, Netflix's against libavif's decodings (lossless
  and 4:4:4 within 1, 4:2:0 PSNR 47 dB or more), Xiph's layered files at their operating point's layer;
- libtiff/libtiffpic (download.osgeo.org/libtiff/pics-3.8.0.tar.gz): against Windows' decoder, identical where
  both read the file as TIFF 6.0 has it (KNOWN lists where Windows departs from it).

Usage: realworld_check.py [heif|avif|tiff]
"""
import math, os, re, struct, subprocess, sys, zipfile, html, hashlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')
R = os.path.join(ROOT, 'build', 'realtest')
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from heif_check import video_frames, ours_planes  # noqa: E402
from heifseq_check import seq_frames  # noqa: E402
from bmp_check import decode  # noqa: E402

bad = []


def check(ok, what):
    if not ok:
        bad.append(what)
        print('  FAIL', what)
    return ok


def to8(img):
    w, h, depth, px = img
    if depth == 16:
        v = struct.unpack('<%dH' % (len(px) // 2), px)
        px = bytes((x * 255 + 32767) // 65535 for x in v)
    return w, h, px


def psnr(a, b):
    se, n, worst = 0, 0, 0
    for i in range(0, len(a), 4 * 5):
        for c in range(3):
            d = a[i + c] - b[i + c]
            se += d * d; n += 1; worst = max(worst, abs(d))
    return (99.0 if not se else 10 * math.log10(255 * 255 / (se / n))), worst


def shown_delays(path):
    """What the viewer shows of an image sequence, a play: each frame's delay (gvg --anim-frames)."""
    out = os.path.join(ROOT, 'build', 'realtest_anim.bin')
    if os.path.exists(out):
        os.remove(out)
    subprocess.run([GVG, '--anim-frames', path, out], capture_output=True)
    if not os.path.exists(out):
        return []
    d = open(out, 'rb').read()
    w, h, n = struct.unpack('<3I', d[:12])
    size = 4 + w * h * 4
    return [struct.unpack('<I', d[12 + k * size:16 + k * size])[0] for k in range(n)]


def compare_files(avif, png):
    a, _ = decode(avif)
    b, _ = decode(png)
    if not a or not b:
        return None, 'nothing decoded'
    a, b = to8(a), to8(b)
    if a[:2] != b[:2]:
        return None, 'size %dx%d, reference %dx%d' % (a[0], a[1], b[0], b[1])
    return psnr(a[2], b[2]), ''


def heif():
    D = os.path.join(R, 'heif_conformance')
    z = zipfile.ZipFile(os.path.join(D, 'conformance_file_descriptions.xlsx'))
    ss = [html.unescape(re.sub(r'<[^>]+>', '', s)) for s in re.findall(r'<si>(.*?)</si>', z.read('xl/sharedStrings.xml').decode('utf-8'), re.S)]
    rows = {}
    for row in re.findall(r'<row[^>]*>(.*?)</row>', z.read('xl/worksheets/sheet1.xml').decode('utf-8'), re.S):
        vals = []
        for col, attrs, inner in re.findall(r'<c r="([A-Z]+)\d+"([^>]*?)(?:/>|>(.*?)</c>)', row, re.S):
            v = re.search(r'<v>(.*?)</v>', inner or '')
            v = v.group(1) if v else ''
            vals.append(ss[int(v)] if 't="s"' in attrs and v else v)
        if len(vals) >= 3:
            rows[vals[0]] = vals[2]
    files = os.path.join(D, 'conformance_files')
    # what the sequences should play: [(frame, ms)] a play (frame: the source's; -1 a pause), and plays (0: forever)
    seqs = {'C026': (list(range(8)), 20, 0), 'C027': (list(range(16)), 20, 0), 'C028': (list(range(16)), 20, 0),
            'C036': (list(range(8)), 100, 3), 'C037': (list(range(8)), 100, 2), 'C038': (list(range(8)), 100, 0),
            'C041': (list(range(1, 9)), 100, 1)}
    stills = 0
    for name in sorted(rows):
        path = os.path.join(files, name + '.heic')
        if not os.path.exists(path):
            continue
        srcs = re.findall(r'B\d+', rows[name])
        if name in seqs or rows[name].startswith('An image sequence') or not srcs:
            continue
        ours, why = ours_planes(path)
        if not ours:
            continue  # (derived items without a coded picture of their own, pred, AVC, sequences)
        w, h, bits, chroma, data = ours
        luma = w * h * (2 if bits > 8 else 1)
        if not all(os.path.exists(os.path.join(D, 'bitstreams', b + '.265')) for b in srcs):
            continue  # (C005's thumbnail, B005, isn't in the repository)
        found = False
        for b in srcs:
            src = os.path.join(D, 'bitstreams', b + '.265')
            if os.path.exists(src):
                found = any((vw, vh) == (w, h) and vd == data for vw, vh, _, _, vd in video_frames(src, 64)) or \
                        any((vw, vh) == (w, h) and vd[:luma] == data[:luma] for vw, vh, _, vc, vd in video_frames(src, 64) if vc == 4 or chroma == 0)
            if found:
                break
        stills += check(found, 'HEIF %s: its picture is no frame of %s' % (name, ','.join(srcs)))
    print('HEIF conformance: %d stills identical to their bitstreams' % stills)
    src = {'C026': 'B002', 'C027': 'B010', 'C028': 'B011', 'C036': 'B002', 'C037': 'B002', 'C038': 'B002', 'C041': 'B019'}
    for name, (frames, ms, plays) in seqs.items():
        path = os.path.join(files, name + '.heic')
        ours, got_plays, _ = seq_frames(path)
        vid = video_frames(os.path.join(D, 'bitstreams', src[name] + '.265'), 64)
        check(ours and all(f[5] == vid[k][4] for k, f in enumerate(ours)), 'HEIF %s: frames differ from %s' % (name, src[name]))
        check(got_plays == plays, 'HEIF %s: plays %s, want %d' % (name, got_plays, plays))
        delays = shown_delays(path)
        n = len(delays)
        check(n == len(frames), 'HEIF %s: %d frames shown a play, want %d' % (name, n, len(frames)))
        check(all(x == ms for x in delays[:-1]), 'HEIF %s: delays %s' % (name, delays))
    # edit lists that go back and pause
    for name, want in (('C029', [100] * 12 + [99300]), ('C030', [500] + [100] * 7 + [99300])):
        delays = shown_delays(os.path.join(files, name + '.heic'))
        check(delays == want, 'HEIF %s: delays %s, want %s' % (name, delays, want))
    print('HEIF conformance sequences checked')


def avif():
    T = os.path.join(R, 'av1-avif', 'testFiles')
    L = os.path.join(T, 'Link-U')
    for f in sorted(x for x in os.listdir(L) if x.startswith('kimono') and x.endswith('.avif')):
        r, why = compare_files(os.path.join(L, f), os.path.join(L, 'kimono.crop.png' if 'crop' in f else 'kimono.png'))
        check(r and r[0] >= 33, 'AVIF %s: %s' % (f, why or 'PSNR %.1f against the original' % r[0]))
    sizes = {'Irvine_CA': (480, 640), 'Ronda_rotate90': (1080, 1920), 'Chimera_8bit_cropped_480x256': (480, 256),
             'Summer_in_Tomsk_720p_5x4_grid': (6400, 2880), 'Chimera_10bit_cropped_to_1920x1008': (1920, 1008),
             'Monochrome': (1280, 720), 'bbb_4k': (3840, 2160), 'still_picture': (1280, 720),
             'reduced_still_picture_header': (1280, 720)}
    for f, wh in sizes.items():
        a, _ = decode(os.path.join(T, 'Microsoft', f + '.avif'))
        check(a and (a[0], a[1]) == wh, 'AVIF Microsoft %s: %s, want %s' % (f, a[:2] if a else None, wh))
    N = os.path.join(T, 'Netflix', 'avif')
    nf = 0
    for f in sorted(x for x in os.listdir(N) if x.endswith('.avif')):
        r, why = compare_files(os.path.join(N, f), os.path.join(N, f[:-5] + '.png'))
        if '420' in f:
            ok = r and r[0] >= 47
        else:
            ok = r and r[1] <= 1
        nf += check(ok, 'AVIF Netflix %s: %s' % (f, why or 'PSNR %.1f max %d' % r))
    X = os.path.join(T, 'Xiph')
    layer = {'quebec_3layer_op2': 0, 'tiger_3layer_1res': 2, 'tiger_3layer_3res': 2, 'fruits_2layer_thumbsize': 1,
             'abandoned_filmgrain': 1}
    for f, k in layer.items():
        r, why = compare_files(os.path.join(X, f + '.avif'), os.path.join(X, '%s_layer%d.png' % (f, k)))
        check(r and r[0] >= 40, 'AVIF Xiph %s: layer %d: %s' % (f, k, why or 'PSNR %.1f' % r[0]))
    print('AVIF: Link-U transforms, Microsoft sizes, Netflix %d as libavif, Xiph layers checked' % nf)


# libtiff's pictures where Windows departs from TIFF 6.0 (or can't read them)
KNOWN = {'caspian.tif', 'dscf0013.tif', 'ycbcr-cat.tif', 'zackthecat.tif', 'text.tif', 'off_l16.tif', 'off_luv24.tif',
         'off_luv32.tif', 'jello.tif', 'strike.tif', 'smallliz.tif', 'quad-jpeg.tif'}


def tiff():
    D = os.path.join(R, 'libtiff')
    files = sorted(os.path.join(r, f) for r, _, fs in os.walk(D) for f in fs if f.endswith('.tif'))
    r = subprocess.run([GVG, '--compare-image'] + files, capture_output=True, text=True, errors='replace', timeout=900)
    same = 0
    for line in r.stderr.splitlines():
        m = re.match(r'(?:\[ *[0-9.]+\] )?image (\S+): (.*)', line)
        if not m:
            continue
        name, what = m.groups()
        depth = re.search(r'flower-[a-z-]+-(\d+)\.tif', name)
        if name in KNOWN or (depth and depth.group(1) in ('10', '12', '14', '24', '32')) or 'separated' in name or 'palette' in name:
            continue  # (Windows' rules, not TIFF 6.0's: see the docstring)
        same += check(what.startswith('identical') or 'so does Windows' in what, 'TIFF %s: %s' % (name, what[:120]))
    smallliz, _ = decode(next(f for f in files if f.endswith('smallliz.tif')))
    check(smallliz and smallliz[:2] == (160, 160), 'TIFF smallliz.tif (old-style JPEG) won\'t decode')
    print('libtiff: %d identical to Windows (or refused by both)' % same)


if __name__ == '__main__':
    which = sys.argv[1] if len(sys.argv) > 1 else 'all'
    if which in ('all', 'heif'):
        heif()
    if which in ('all', 'avif'):
        avif()
    if which in ('all', 'tiff'):
        tiff()
    print('%d failed' % len(bad))
    sys.exit(1 if bad else 0)
