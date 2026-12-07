# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Check our H.264 decoders against the JVT conformance bitstreams (ITU-T H.264.1) (test tool).

The bitstreams come as zips from https://www.itu.int/wftp3/av-arch/jvt-site/draft_conformance/ (AVCv1 and
FRExt; not kept here). Unzip each into a folder of its own under FOLDER: a raw Annex B stream (.264, .26l, .jsv,
.avc, .jvt, .h264, .bit, .bin; Professional_profiles' 2008 streams come unzipped, as .bits) and the reference decoder's output (a .yuv or .qcif, planar 4:2:0, 4:2:2 or 4:4:4 as
the stream is, monochrome with mid-gray 4:2:0 chroma, cropped as the SPS says). For each stream this runs `gvg --compare STREAM --yuv FILE` on the GPU (the default here; streams it
can't decode, such as those above 8 bits, fall back to software) or in software (--software) and compares the frames
byte for byte; a mismatch is narrowed down to the first frame and plane. Above 8 bits both are 16-bit little-endian.

--16bit has the software decoder keep 8-bit pictures in 16-bit samples, the code it uses above 8 bits, and narrows
an 8-bit stream's frames back to bytes before comparing: the 8-bit streams' references check that code too.

Some streams come without a reference YUV (the Professional_profiles PPH10I*, PPH422I* and 4:4:4 ones; most of the
High 4:2:2 Hi422*_SONY). For those a STREAM.framecrc beside the stream, FFmpeg's FATE reference for it
(tests/ref/fate/h264-conformance-frext-*: the PPH10I and PPH422I ones, hi422fr1_sony_a and hi422fr6_sony_a), is checked instead:
frame sizes and Adler-32 checksums (started at 0) of the frames as gvg writes them, so a second independent decoder
rather than the JVT's own. Streams with neither (FREH10-1/-2, the Hi422 ones with P and B pictures, the 4:4:4 ones)
are listed and skipped, unless tests/jm_reference.py --write gave them the JM reference decoder's output
(STREAM_jm_dec.yuv; 4:4:4 RGB in the coded planes' order, G, B, R, as gvg --yuv writes it), or with --crc its
framecrc lines (STREAM_jm_dec.framecrc, for the 2008 4:4:4 streams, whose YUVs would take 16 GB).

Usage: h264_conformance.py FOLDER [--gvg build\\gvg.exe] [--only TEXT] [--software] [--16bit]
"""
import os, struct, subprocess, sys, tempfile, zlib

STREAM_EXT = ('.264', '.26l', '.jsv', '.avc', '.jvt', '.h264', '.bit', '.bin', '.bits')


def frames(path):
    """The frames gvg --yuv wrote: width, height and bytes per sample (plus chroma_format_idc << 16 for 4:2:2 and
    4:4:4), then planar YUV: width, height, bytes per sample, the chroma planes' width and height, the frame's bytes."""
    data = open(path, 'rb').read()
    i = 0
    while i + 12 <= len(data):
        w, h, word = struct.unpack_from('<3I', data, i)
        bps, fmt = word & 0xffff, word >> 16
        cw, ch = w if fmt == 3 else (w + 1) // 2, h if fmt >= 2 else (h + 1) // 2
        i += 12
        n = (w * h + 2 * cw * ch) * bps
        yield w, h, bps, cw, ch, data[i:i + n]
        i += n


def narrowed(got):
    """--16bit: an 8-bit stream's frames in 16-bit samples back to bytes. A stream with samples above 255 is
    deeper than 8 bits (its chroma alone is mostly above 255) and stays as it is."""
    if not got or any(bps != 2 or any(data[1::2]) for _, _, bps, _, _, data in got):
        return got
    return [(w, h, 1, cw, ch, data[0::2]) for w, h, _, cw, ch, data in got]


def find_files(folder):
    """The stream and the reference (a YUV, else FFmpeg's framecrc), wherever in the folder they are."""
    streams, yuvs, crcs = [], [], []
    for root, _, files in os.walk(folder):
        for f in files:
            p = os.path.join(root, f)
            low = f.lower()
            if low.endswith(STREAM_EXT):
                streams.append(p)
            elif low.endswith(('.yuv', '.qcif')): # the MW streams' reference is a _rec.qcif
                yuvs.append(p)
            elif low.endswith('.framecrc'):
                crcs.append(p)
    streams.sort(key=os.path.getsize, reverse=True)
    # the decoder's output, not the encoder's input: "dec" in the name, else the one named like the stream.
    # Where Sony gives two: "-norpt" has each frame once (the other repeats frames as pic_struct says) and
    # "_nogray" is cropped as the SPS says (the other is the whole coded frame).
    yuvs.sort(key=lambda p: (not any(k in os.path.basename(p).lower() for k in ('norpt', 'nogray')),
                             'dec' not in os.path.basename(p).lower(), 'rec' in os.path.basename(p).lower(),
                             -os.path.getsize(p)))
    # the JM decoder's output that tests/jm_reference.py --write made comes last: after the stream's own reference
    # output and FFmpeg's checksums
    jm = [p for p in yuvs if p.lower().endswith('_jm_dec.yuv')]
    yuvs = [p for p in yuvs if p not in jm]
    ref = yuvs[0] if yuvs else crcs[0] if crcs else jm[0] if jm else None
    return (streams[0] if streams else None), ref


def compare_framecrc(ours, crc_path):
    """'' if the frames have the sizes and Adler-32s of FFmpeg's framecrc lines, else where they first differ."""
    want = []
    for line in open(crc_path):
        if line.strip() and not line.startswith('#'):
            fields = [x.strip() for x in line.split(',')]
            want.append((int(fields[4]), int(fields[5], 16)))
    for k, (w, h, bps, cw, ch, data) in enumerate(ours):
        if k >= len(want):
            return 'ours has %d frames, FFmpeg %d' % (len(ours), len(want))
        if len(data) != want[k][0] or zlib.adler32(data, 0) != want[k][1]:
            return 'frame %d differs from FFmpeg\'s (size %d, Adler-32 %08x; FFmpeg %d, %08x)' % (
                k, len(data), zlib.adler32(data, 0), want[k][0], want[k][1])
    if len(ours) != len(want):
        return 'ours has %d frames, FFmpeg %d' % (len(ours), len(want))
    return ''


def compare(ours, ref_path):
    """'' if the frames are the reference's, else where they first differ."""
    ref = open(ref_path, 'rb').read()
    at = 0
    for k, (w, h, bps, cw, ch, data) in enumerate(ours):
        if ref[at:at + len(data)] != data:
            off = 0
            for name, pw, ph in (('Y', w, h), ('Cb', cw, ch), ('Cr', cw, ch)):
                n = pw * ph * bps
                a, b = data[off:off + n], ref[at + off:at + off + n]
                if a != b: # (samples of bps bytes, little-endian)
                    sa = [int.from_bytes(a[j:j + bps], 'little') for j in range(0, len(a), bps)]
                    sb = [int.from_bytes(b[j:j + bps], 'little') for j in range(0, len(b), bps)]
                    i = next((j for j in range(min(len(sa), len(sb))) if sa[j] != sb[j]), min(len(sa), len(sb)))
                    bad = sum(1 for j in range(min(len(sa), len(sb))) if sa[j] != sb[j])
                    return 'frame %d %s (%d, %d): ours %d, reference %d; %d samples differ' % (
                        k, name, i % pw, i // pw, sa[i] if i < len(sa) else -1, sb[i] if i < len(sb) else -1, bad)
                off += n
        at += len(data)
    if at != len(ref):
        return '%d frames match; ours %d bytes, the reference %d (%d frames of this size)' % (
            k + 1 if at else 0, at, len(ref), len(ref) // max(1, len(data)) if at else 0)
    return ''


def main():
    args = sys.argv[1:]
    folder = args[0]
    gvg = args[args.index('--gvg') + 1] if '--gvg' in args else os.path.join(
        os.path.dirname(os.path.abspath(__file__)), '..', 'build', 'gvg.exe')
    only = args[args.index('--only') + 1] if '--only' in args else ''
    software = ['--software'] if '--software' in args else []
    sixteen = '--16bit' in args
    if sixteen:
        software += ['--software', '--16bit']
    fd, out = tempfile.mkstemp(suffix='.yuv')
    os.close(fd)
    passed = failed = 0
    for name in sorted(os.listdir(folder), key=str.lower):
        sub = os.path.join(folder, name)
        if not os.path.isdir(sub) or only.lower() not in name.lower():
            continue
        stream, yuv = find_files(sub)
        if not stream or not yuv:
            print('%-28s no stream or no reference YUV' % name)
            continue
        if os.path.exists(out):
            os.remove(out)
        r = subprocess.run([gvg, '--compare', stream, '--yuv', out, '--frames', '1000000'] + software,
                           capture_output=True, text=True, errors='replace')
        backend = next((l.split('test: ', 1)[1] for l in r.stderr.splitlines() if 'test: ' in l), 'no decoder')
        got = list(frames(out)) if os.path.exists(out) else []
        if sixteen:
            got = narrowed(got)
        check = compare_framecrc if yuv.lower().endswith('.framecrc') else compare
        why = check(got, yuv) if got else 'no frames: ' + ' | '.join(
            [l for l in r.stderr.splitlines() if any(k in l.lower() for k in ('h264', 'error', 'unavailable'))][-3:])
        if not got and r.returncode not in (0, 2): # (2: nothing to decode it with) a crash, such as 0xC0000005
            why += ' | gvg exit 0x%08X' % (r.returncode & 0xffffffff)
        if not why:
            passed += 1
            result = 'ok, %d frames %dx%d%s' % (len(got), got[0][0], got[0][1], '' if check is not compare_framecrc
                                                else ' (as JM, by checksum)' if yuv.lower().endswith('_jm_dec.framecrc')
                                                else ' (as FFmpeg)')
        else:
            failed += 1
            result = 'FAIL: ' + why
        print('%-28s %-24s %s' % (name, backend[:24], result), flush=True)
    if os.path.exists(out):
        os.remove(out)
    print('%d passed, %d failed' % (passed, failed))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
