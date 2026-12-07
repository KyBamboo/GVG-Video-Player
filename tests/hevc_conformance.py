# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Check our HEVC decoders against the JCT-VC conformance bitstreams (test tool).

The bitstreams come as zips from
https://www.itu.int/wftp3/av-arch/jctvc-site/bitstream_exchange/draft_conformance/
(HEVC_v1 for version 1, RExt for the range extensions; not kept here). Unzip
each into a folder of its own under FOLDER (the stream may sit in a folder
inside that): a raw NAME.bit (or .bin) stream and an MD5 of the decoded YUV
file (NAME_yuv.md5, NAME.md5, md5sum.txt..., whichever line names the decoded
output rather than the bitstream), sometimes the YUV itself. For each stream
this runs `gvg --compare STREAM --yuv FILE`, which decodes with our software
decoder (--software, the default here) or on the GPU (--gpu), and compares the
MD5 of the frames it wrote with the expected one. Where they differ, the
reference YUV (if it came along) gives the first frame, plane and sample that
differ; and the decoded picture hash SEI messages most streams carry (an MD5,
CRC or checksum of each plane of each picture) name the first picture, in
output order, that matches none of them.

The YUV files are planar, cropped to the conformance window, in the stream's
chroma format (4:0:0 as its luma alone); above 8 bits each sample is a
little-endian 16-bit word at its own bit depth.

Usage: hevc_conformance.py FOLDER [--gvg build\\gvg.exe] [--only TEXT] [--gpu]
"""
import hashlib, os, re, struct, subprocess, sys, tempfile

STREAM_EXT = ('.bit', '.bin')
OUTPUT_EXT = ('.yuv', '.gbr', '.rgb')


def plane_sizes(w, h, layout):
    """(width, height) of each plane of a frame gvg --yuv wrote."""
    if layout == 4:
        return [(w, h)]
    if layout == 3:
        return [(w, h)] * 3
    cw = (w + 1) // 2
    ch = h if layout == 2 else (h + 1) // 2
    return [(w, h), (cw, ch), (cw, ch)]


def frames(path):
    """The frames gvg --yuv wrote: width, height, bytes per sample, plane sizes and the planes' bytes."""
    data = open(path, 'rb').read()
    i = 0
    while i + 12 <= len(data):
        w, h, word = struct.unpack_from('<3I', data, i)
        bps, layout = word & 0xffff, (word >> 16) & 0xff
        i += 12
        sizes = plane_sizes(w, h, layout)
        n = sum(pw * ph for pw, ph in sizes) * bps
        yield w, h, bps, sizes, data[i:i + n]
        i += n


def expected_md5(files):
    """The MD5 of the decoded output from the folder's MD5 files: a line naming a .yuv (.gbr, .rgb) file,
    else one naming no file, never one of the bitstream."""
    best = None
    for path in files:
        low = os.path.basename(path).lower()
        if not (low.endswith('.md5') or ('md5' in low and low.endswith('.txt'))):
            continue
        if low.endswith(('.bit.md5', '.bin.md5', '_bit.md5', '_bin.md5')):
            continue # the bitstream's own MD5, its name in the file's
        named_yuv = 'yuv' in low
        text = open(path, 'rb').read().decode('latin-1')
        for line in text.splitlines():
            bsd = re.match(r'\s*MD5\s*\((.*)\)\s*=\s*([0-9a-fA-F]{32})', line) # MD5 (NAME) = HASH
            words = [bsd.group(2), bsd.group(1)] if bsd else line.split()
            if not words or len(words[0]) != 32:
                continue
            name = words[1].lstrip('*').lower() if len(words) > 1 else ''
            if name.endswith(STREAM_EXT):
                continue
            rank = 0 if name.endswith(OUTPUT_EXT) or (not name and named_yuv) else 1
            if best is None or rank < best[0]:
                best = (rank, words[0].lower())
    return best[1] if best else None


def first_difference(ours, ref_path):
    """Frame, plane and position of the first sample that differs from the reference YUV."""
    ref = open(ref_path, 'rb').read()
    at = 0
    for k, (w, h, bps, sizes, data) in enumerate(ours):
        if ref[at:at + len(data)] != data:
            off = 0
            for name, (pw, ph) in zip(('Y', 'Cb', 'Cr'), sizes):
                n = pw * ph * bps
                a, b = data[off:off + n], ref[at + off:at + off + n]
                if a != b:
                    i = next((j for j in range(0, n, bps) if a[j:j + bps] != b[j:j + bps]), 0) // bps
                    va = int.from_bytes(a[i * bps:(i + 1) * bps], 'little')
                    vb = int.from_bytes(b[i * bps:(i + 1) * bps], 'little') if len(b) >= (i + 1) * bps else -1
                    return 'frame %d %s (%d, %d): ours %d, reference %d' % (k, name, i % pw, i // pw, va, vb)
                off += n
        at += len(data)
    return 'the frames match as far as ours go (ours %d bytes, reference %d)' % (at, len(ref))


# ---------------------------------------------------------------------------
# Decoded picture hash SEI messages (D.3.19)

def nal_units(data):
    """The NAL units of an Annex B byte stream, emulation prevention removed."""
    starts = []
    i = data.find(b'\x00\x00\x01')
    while i >= 0:
        starts.append(i + 3)
        i = data.find(b'\x00\x00\x01', i + 3)
    for k, s in enumerate(starts):
        e = starts[k + 1] - 3 if k + 1 < len(starts) else len(data)
        nal = data[s:e].rstrip(b'\x00')
        yield nal.replace(b'\x00\x00\x03', b'\x00\x00')


def picture_hashes(stream):
    """The decoded picture hashes of a stream: (hash_type, [per-component values]) in decoding order."""
    out = []
    for nal in nal_units(open(stream, 'rb').read()):
        if len(nal) < 3 or ((nal[0] >> 1) & 0x3f) not in (39, 40):
            continue
        i = 2
        while i < len(nal) and nal[i] != 0x80:
            ptype = 0
            while i < len(nal) and nal[i] == 0xff:
                ptype += 255
                i += 1
            if i >= len(nal):
                break
            ptype += nal[i]
            i += 1
            size = 0
            while i < len(nal) and nal[i] == 0xff:
                size += 255
                i += 1
            if i >= len(nal):
                break
            size += nal[i]
            i += 1
            payload = nal[i:i + size]
            i += size
            if ptype == 132 and payload:
                kind = payload[0]
                width = {0: 16, 1: 2, 2: 4}.get(kind)
                if width:
                    vals = [payload[1 + c * width:1 + (c + 1) * width] for c in range((len(payload) - 1) // width)]
                    out.append((kind, vals))
    return out


def crc16(data):
    crc = 0xffff
    for byte in data + b'\x00\x00':
        for bit in range(8):
            msb = (crc >> 15) & 1
            crc = (((crc << 1) + ((byte >> (7 - bit)) & 1)) & 0xffff) ^ (msb * 0x1021)
    return crc


def checksum(samples, pw, two):
    total = 0
    for i, v in enumerate(samples):
        x, y = i % pw, i // pw
        mask = (x & 0xff) ^ (y & 0xff) ^ (x >> 8) ^ (y >> 8)
        total += (v & 0xff) ^ mask
        if two:
            total += (v >> 8) ^ mask
    return total & 0xffffffff


def plane_hashes(kind, plane, bps, pw):
    """The values a hash of this kind can take for one plane: samples of 1 or (if they fit) 2 bytes."""
    samples = list(plane) if bps == 1 else list(struct.unpack('<%dH' % (len(plane) // 2), plane))
    forms = [(plane, bps == 2)]
    if bps == 2 and max(samples, default=0) < 256:
        forms.append((bytes(samples), False))
    result = set()
    for raw, two in forms:
        if kind == 0:
            result.add(hashlib.md5(raw).digest())
        elif kind == 1:
            result.add(crc16(raw).to_bytes(2, 'big'))
        else:
            result.add(checksum(samples, pw, two).to_bytes(4, 'big'))
    return result


def sei_report(gvg, stream, software, out):
    """The first picture (output order) that no decoded picture hash of the stream matches."""
    hashes = picture_hashes(stream)
    if not hashes:
        return ''
    if os.path.exists(out):
        os.remove(out)
    subprocess.run([gvg, '--compare', stream, '--yuv', out, '--frames', '1000000', '--no-crop'] + software,
                   capture_output=True)
    got = list(frames(out)) if os.path.exists(out) else []
    kind = hashes[0][0]
    if kind == 1 and sum(len(d) for *_, d in got) > 50000000:
        return ''  # (CRCs in Python are slow)
    wanted = [h for k, h in hashes if k == kind]
    for n, (w, h, bps, sizes, data) in enumerate(got):
        off, mine = 0, []
        for pw, ph in sizes:
            size = pw * ph * bps
            mine.append(plane_hashes(kind, data[off:off + size], bps, pw))
            off += size
        best = None
        for vals in wanted:
            bad = [c for c, v in enumerate(vals[:len(mine)]) if v not in mine[c]]
            if not bad:
                best = None
                break
            if best is None or len(bad) < len(best):
                best = bad
        else:
            if best is not None:
                return '; picture %d (output order) matches no picture hash (closest: %s wrong)' % (
                    n, '/'.join('Y Cb Cr'.split()[c] for c in best))
    return '; every picture matches a picture hash of the stream' if got else ''


def main():
    args = sys.argv[1:]
    folder = args[0]
    gvg = args[args.index('--gvg') + 1] if '--gvg' in args else os.path.join(
        os.path.dirname(os.path.abspath(__file__)), '..', 'build', 'gvg.exe')
    only = args[args.index('--only') + 1] if '--only' in args else ''
    software = [] if '--gpu' in args else ['--software']
    fd, out = tempfile.mkstemp(suffix='.yuv')
    os.close(fd)
    passed = failed = 0
    for name in sorted(os.listdir(folder)):
        sub = os.path.join(folder, name)
        if not os.path.isdir(sub) or only not in name:
            continue
        files = [os.path.join(r, f) for r, _, fs in os.walk(sub) for f in fs]
        streams = sorted(f for f in files if f.lower().endswith(STREAM_EXT))
        md5 = expected_md5(files)
        if not streams or not md5:
            print('%-40s no stream or no MD5 of the YUV' % name)
            continue
        if os.path.exists(out):
            os.remove(out)
        r = subprocess.run([gvg, '--compare', streams[0], '--yuv', out, '--frames', '1000000']
                           + software, capture_output=True, text=True, errors='replace')
        backend = next((l.split('test: ', 1)[1] for l in r.stderr.splitlines() if 'test: ' in l), 'no decoder')
        got = list(frames(out)) if os.path.exists(out) else []
        digest = hashlib.md5(b''.join(d for *_, d in got)).hexdigest()
        if got and digest == md5:
            passed += 1
            result = 'ok, %d frames' % len(got)
        else:
            failed += 1
            result = 'FAIL, %d frames' % len(got)
            yuv = [f for f in files if f.lower().endswith(OUTPUT_EXT)]
            if got and yuv:
                result += ': ' + first_difference(got, yuv[0])
            elif not got:
                errs = [l for l in r.stderr.splitlines() if 'hevc' in l or 'error' in l.lower()][-3:]
                result += ': ' + ' | '.join(errs)
            if got:
                result += sei_report(gvg, streams[0], software, out)
        print('%-40s %-26s %s' % (name[:40], backend, result))
        sys.stdout.flush()
    if os.path.exists(out):
        os.remove(out)
    print('%d passed, %d failed' % (passed, failed))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
