# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our AVI reader on every form of file mp42avi.py writes: pixels and sound against the MP4 they came from.

Each AVI's video is decoded (software) and compared frame by frame with the source's, by each frame's
checksum; its sound against the source's by `gvg --compare --audio`, where Media Foundation decodes the
source. Where Windows opens the AVI too, it is compared with Windows as well.
Usage: avi_check.py MEDIA_DIR WORK_DIR [name-part ...]
"""
import hashlib, os, re, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__))
GVG = os.path.join(HERE, '..', 'build', 'gvg.exe')
MUX = os.path.join(HERE, 'mp42avi.py')


def frames_of(path, w, h, seconds=30):
    """Each decoded frame's checksum (--yuv writes them as I420)."""
    out = path + '.yuv'
    if os.path.exists(out):
        os.remove(out)
    r = subprocess.run([GVG, '--compare', path, '--software', '--yuv', out, '--frames', str(seconds * 60)], capture_output=True, text=True, errors='replace', timeout=300)
    if not os.path.exists(out):
        return None, r.stderr
    size = w * h * 3 // 2
    d = open(out, 'rb').read()
    os.remove(out)
    return [hashlib.md5(d[i:i + size]).hexdigest() for i in range(0, len(d), size)], r.stderr


def aligned(x, y):
    """Where x's sound is in y: bytes into y (negative: into x)."""
    k = min(len(x), len(y))
    if x[:k] == y[:k]:
        return 0
    probe = 1 << 16
    start = len(x) // 3
    i = y.find(x[start:start + probe])
    return None if i < 0 else i - start


def asf_to_avi(wmv, avi, cc):
    """An ASF file's video in an AVI, frames in the order they are stored."""
    sys.path.insert(0, os.path.join(HERE, '..', 'tools', 'wmvprobe'))
    import asfread, struct
    import mp42avi
    units, info = asfread.read(wmv)
    width, height, extra = info['width'], info['height'], info['config']
    bih = struct.pack('<IiiHH4sIiiII', 40 + len(extra), width, height, 1, 24, cc, width * height * 3, 0, 0, 0, 0) + extra
    strh = (b'vids', cc, 1, 30, 0, len(units), 0, (width, height))
    chunks = [(i / 30, b'00dc', u[0], u[2]) for i, u in enumerate(units)]
    mp42avi.write(avi, [(strh, bih)], chunks, 'idx1', False, 0, 0, None, chunks)


def main():
    media, work = sys.argv[1], sys.argv[2]
    only = sys.argv[3:]
    os.makedirs(work, exist_ok=True)
    av, ac3 = os.path.join(media, 'av.mp4'), os.path.join(media, 'ac3.mp4')
    bf = os.path.join(work, 'bframes.mp4')
    if not os.path.exists(bf):  # with B-frames, for pictures coming out in another order than they go in
        subprocess.run([os.path.join(HERE, '..', 'build', 'mktestvid.exe'), bf, '--seconds', '8', '--profile', 'high', '--bframes', '2'],
                       capture_output=True)
    forms = [
        ('bframes', bf, []),
        ('bfopendml', bf, ['--index', 'opendml', '--piece', '200000']),
        ('hevc', os.path.join(media, 'hevc10.mp4'), []),
        ('plain', av, []),
        ('lengths', av, ['--lengths']),
        ('noindex', av, ['--index', 'none']),
        ('absolute', av, ['--absolute']),
        ('rec', av, ['--rec', '4']),
        ('opendml', av, ['--index', 'opendml']),
        ('pieces', av, ['--index', 'opendml', '--piece', '200000']),
        ('piecesrec', av, ['--index', 'opendml', '--piece', '200000', '--rec', '3']),
        ('far', av, ['--index', 'opendml', '--piece', '200000', '--far']),
        ('nosound', av, ['--no-audio']),
        ('ac3', ac3, []),
        ('ac3cut', ac3, ['--audio-chunk', '4096']),
        ('ac3noidx', ac3, ['--audio-chunk', '1000', '--index', 'none']),
        ('pcm', av, ['--pcm', '--no-video']),
        ('pcmodd', av, ['--pcm', '--no-video', '--audio-chunk', '1000']),
        ('cut', av, ['--cut', '300000']),
    ]
    w, h = 1280, 720
    bad = 0
    source = {}
    # WMV 9 and VC-1, from Windows' encoder's ASF files
    for name, wmv, cc in (('wmv9', 'wmv9.wmv', b'WMV3'), ('wmv9b', 'wmv9b.wmv', b'WMV3'), ('vc1', 'vc1.wmv', b'WVC1'), ('vc1b', 'vc1b.wmv', b'WVC1')):
        if only and not any(o in name for o in only):
            continue
        src = os.path.join(media, wmv)
        path = os.path.join(work, name + '_w.avi')
        asf_to_avi(src, path, cc)
        want, _ = frames_of(src, w, h)
        got, log = frames_of(path, w, h)
        if got is None or want is None:
            print('%-10s NOT DECODED: %s' % (name, log[-140:].replace('\n', ' | ')))
            bad += 1
            continue
        same = sum(a == b for a, b in zip(got, want))
        ok = same == len(want) == len(got)
        bad += not ok
        print('%-10s video %d of %d frames, %d identical%s' % (name, len(got), len(want), same, '' if ok else ' WRONG'), flush=True)
    # DTS, whole frames to a chunk and cut anywhere, against the same frames in Matroska
    dts = os.path.join(media, 'dts', 'dts51.dts')
    for name, opts in (('dts', []), ('dtscut', ['--audio-chunk', '3000'])):
        if (only and not any(o in name for o in only)) or not os.path.exists(dts):
            continue
        path = os.path.join(work, name + '.avi')
        subprocess.run([sys.executable, MUX, av, path, '--no-video', '--audio-raw', dts, '0x2001', '48000', '6', '512'] + opts, capture_output=True)
        base = os.path.join(work, 'dtsbase')
        subprocess.run([GVG, '--compare', '--audio', os.path.join(media, 'dts', 'dts51.mka'), '--frames', '30', '--dump', base], capture_output=True, timeout=120)
        subprocess.run([GVG, '--compare', '--audio', path, '--frames', '30', '--dump', path + '.a'], capture_output=True, timeout=120)
        x, y = open(path + '.a.ours.f32', 'rb').read(), open(base + '.ours.f32', 'rb').read()
        ok = x == y
        bad += not ok
        print('%-10s sound DTS, %d of %d bytes, %s' % (name, len(x), len(y), 'exactly as from Matroska' if ok else 'DIFFERENT'), flush=True)
    for name, src, opts in forms:
        if only and not any(o in name for o in only):
            continue
        path = os.path.join(work, name + '.avi')
        r = subprocess.run([sys.executable, MUX, src, path] + opts, capture_output=True, text=True, errors='replace')
        if r.returncode:
            print(name, 'mux failed', r.stderr[-300:])
            bad += 1
            continue
        line = '%-10s' % name
        # Video
        if '--no-video' not in opts:
            if src not in source:
                source[src] = frames_of(src, w, h)[0]
            got, log = frames_of(path, w, h)
            want = source[src]
            if got is None or want is None:
                line += ' video: NOT DECODED (%s)' % log[-120:].replace('\n', ' | ')
                bad += 1
            else:
                n = min(len(got), len(want))
                same = sum(a == b for a, b in zip(got, want))
                # (a file cut short loses the B-frames that would have come before its last picture)
                ok = same >= n - 2 if name == 'cut' else same == n and len(got) == len(want)
                bad += not ok
                line += ' video %d of %d frames, %d identical%s;' % (len(got), len(want), same, '' if ok else ' WRONG')
        # Sound
        if '--no-audio' not in opts:
            prefix = path + '.a'
            args = [GVG, '--compare', '--audio', path, '--frames', '30', '--dump', prefix]
            if '--pcm' not in opts:
                args += ['--ref-file', src]
            r = subprocess.run(args, capture_output=True, text=True, errors='replace', timeout=120)
            m = re.search(r'track: (\S+) in AVI, (\d+) Hz, (\d+) channels', r.stderr)
            if not m or not os.path.exists(prefix + '.ours.f32'):
                line += ' sound: NOT OURS (%s)' % r.stderr[-120:].replace('\n', ' | ')
                bad += 1
            elif '--pcm' in opts:
                c = re.findall(r'SNR (-?[\d.]+) dB', r.stderr)
                line += ' sound %s, against Windows reading the AVI: SNR %s' % (m.group(1), min(map(float, c)) if c else 'no reference')
            else:  # our decoder reading the source's sound, exactly
                base = os.path.join(work, 'src' + str(abs(hash(src)) % 1000))
                subprocess.run([GVG, '--compare', '--audio', src, '--frames', '30', '--dump', base], capture_output=True, timeout=120)
                x, y = open(prefix + '.ours.f32', 'rb').read(), open(base + '.ours.f32', 'rb').read()
                # An MP4 places its sound by its tables, which an AVI doesn't have: compare from where they meet
                shift = aligned(x, y)
                a, b = (x, y[shift:]) if shift >= 0 else (x[-shift:], y)
                k = min(len(a), len(b))
                same = shift is not None and k and a[:k] == b[:k]
                ok = same and (len(a) == len(b) or name == 'cut')
                bad += not ok
                line += ' sound %s, %d of %d bytes, %s%s' % (m.group(1), len(x), len(y), 'exactly as from the MP4' if ok else 'DIFFERENT',
                                                            ', %d bytes later' % shift if shift else '')
        print(line, flush=True)
    print(bad, 'bad')


if __name__ == '__main__':
    main()
