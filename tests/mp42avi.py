# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Remux an MP4 (H.264 or HEVC video; AAC or AC-3 audio) into AVI (test tool).

Exercises our AVI reader: every kind of index, OpenDML's pieces, 'rec ' lists, H.264 and HEVC with start
codes or lengths, audio that chunks cut anywhere, empty frames, a file cut short.

Usage: mp42avi.py IN.mp4 OUT.avi [options]
  --index KIND       idx1 (default), opendml (with idx1 in the first piece), none
  --absolute         idx1 offsets from the start of the file, as some writers have them
  --rec N            N chunks to a 'rec ' list
  --piece BYTES      a new RIFF 'AVIX' piece after this many bytes (with --index opendml)
  --far              after the first piece, 6 GB of RIFF pieces holding only JUNK (a sparse file), so that the
                     rest of the data needs OpenDML's 64-bit offsets (with --piece)
  --lengths          H.264 as in MP4: lengths, the avcC after the format, fourcc AVC1
  --handler FOURCC   the video's fourcc (default H264 or HEVC)
  --audio-chunk N    audio in chunks of N bytes, whole frames or not
  --audio-raw FILE TAG RATE CHANNELS SAMPLES_PER_FRAME  in place of the MP4's audio: raw frames with this format tag
                     (DTS, MPEG audio), one to a chunk unless --audio-chunk
  --pcm              in place of the MP4's audio: 16-bit stereo tones, a block count at a time
  --empty N          an empty video chunk after every Nth (the picture before again; later pictures come that much later)
  --no-audio, --no-video
  --cut BYTES        leave only this much of the file
"""
import math, os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
from mp42mkv import boxes, find, track, asc_from_esds
from audio2mkv import ac3_units  # noqa: F401


def fourcc(s):
    return s.encode('latin-1').ljust(4)[:4]


def chunk(id_, data):
    return id_ + struct.pack('<I', len(data)) + data + (b'\0' if len(data) & 1 else b'')


def lst(kind, *parts):
    body = kind + b''.join(parts)
    return b'LIST' + struct.pack('<I', len(body)) + body


def annexb(sample, config_sets, key):
    """Length-prefixed NAL units to start codes, the parameter sets before a key frame."""
    out = bytearray()
    if key:
        for s in config_sets:
            out += b'\0\0\0\1' + s
    p = 0
    while p + 4 <= len(sample):
        n = struct.unpack('>I', sample[p:p + 4])[0]
        out += b'\0\0\0\1' + sample[p + 4:p + 4 + n]
        p += 4 + n
    return bytes(out)


def avcc_sets(c):
    sets = []
    n = c[5] & 31
    p = 6
    for _ in range(n):
        size = c[p] << 8 | c[p + 1]
        sets.append(c[p + 2:p + 2 + size])
        p += 2 + size
    n = c[p]
    p += 1
    for _ in range(n):
        size = c[p] << 8 | c[p + 1]
        sets.append(c[p + 2:p + 2 + size])
        p += 2 + size
    return sets


def hvcc_sets(c):
    sets = []
    p = 23
    for _ in range(c[22]):
        count = c[p + 1] << 8 | c[p + 2]
        p += 3
        for _ in range(count):
            size = c[p] << 8 | c[p + 1]
            sets.append(c[p + 2:p + 2 + size])
            p += 2 + size
    return sets


def main():
    a = sys.argv[1:]
    if len(a) < 2:
        sys.exit(__doc__)
    src, dst = a[0], a[1]
    opt = lambda n: n in a
    val = lambda n, default: a[a.index(n) + 1] if n in a else default
    index_kind = val('--index', 'idx1')
    rec = int(val('--rec', 0))
    piece = int(val('--piece', 0))
    empty_every = int(val('--empty', 0))
    audio_chunk = int(val('--audio-chunk', 0))
    d = open(src, 'rb').read()
    moov = find(d, 0, len(d), [b'moov'])
    tracks = [track(d, s, e) for typ, s, e in boxes(d, moov[0], moov[1]) if typ == b'trak']
    vt = next((t for t in tracks if t['handler'] == b'vide'), None)
    at = next((t for t in tracks if t['handler'] == b'soun'), None)
    streams = []  # (kind, strh fields, strf, chunks: (time in seconds, id, bytes, key))
    video_chunks, audio_chunks = [], []
    if vt and not opt('--no-video'):
        hevc = vt['codec'] in (b'hvc1', b'hev1')
        sets = hvcc_sets(vt['config']) if hevc else avcc_sets(vt['config'])
        delta = vt['deltas'][0] if len(vt['deltas']) == 1 else min(vt['deltas'])
        lengths = opt('--lengths')
        cc = val('--handler', 'AVC1' if lengths else 'HEVC' if hevc else 'H264')
        extra = vt['config'] if lengths else b''
        for i, s in enumerate(vt['samples']):
            raw = d[s['off']:s['off'] + s['size']]
            data = raw if lengths else annexb(raw, sets, s['key'])
            video_chunks.append((len(video_chunks) * delta / vt['timescale'], b'00dc', data, s['key']))
            if empty_every and i % empty_every == empty_every - 1:
                video_chunks.append((len(video_chunks) * delta / vt['timescale'], b'00dc', b'', False))
        bih = struct.pack('<IiiHH4sIiiII', 40 + len(extra), vt['width'], vt['height'], 1, 24, fourcc(cc), vt['width'] * vt['height'] * 3,
                          0, 0, 0, 0) + extra
        strh = (b'vids', fourcc(cc), delta, vt['timescale'], 0, len(video_chunks), 0, (vt['width'], vt['height']))
        streams.append((strh, bih))
    audio_id = (b'%02dwb' % len(streams))
    if opt('--pcm') and not opt('--no-audio'):
        rate, seconds = 48000, 8
        data = b''.join(struct.pack('<hh', int(9000 * math.sin(i * 0.0314)), int(9000 * math.sin(i * 0.0628))) for i in range(rate * seconds))
        per = audio_chunk or 4800
        for i in range(0, len(data), per):
            audio_chunks.append((i / (rate * 4), audio_id, data[i:i + per], True))
        wfx = struct.pack('<HHIIHHH', 1, 2, rate, rate * 4, 4, 16, 0)
        strh = (b'auds', b'\0\0\0\0', 1, rate, 0, rate * seconds, 4, (0, 0))
        streams.append((strh, wfx))
    elif opt('--audio-raw') and not opt('--no-audio'):
        i = a.index('--audio-raw')
        path, tag, rate, ch, spf = a[i + 1], int(a[i + 2], 0), int(a[i + 3]), int(a[i + 4]), int(a[i + 5])
        data = open(path, 'rb').read()
        frames = split_frames(data, tag)
        size = sum(len(f) for f in frames)
        seconds = len(frames) * spf / rate
        avg = int(size / seconds)
        if audio_chunk:
            for k in range(0, size, audio_chunk):
                audio_chunks.append((k / avg, audio_id, data[k:k + audio_chunk], True))
            strh = (b'auds', b'\0\0\0\0', 1, avg, 0, size, 1, (0, 0))
        else:
            for k, f in enumerate(frames):
                audio_chunks.append((k * spf / rate, audio_id, f, True))
            strh = (b'auds', b'\0\0\0\0', spf, rate, 0, len(frames), 0, (0, 0))
        wfx = struct.pack('<HHIIHHH', tag, ch, rate, avg, 1, 0, 0)
        streams.append((strh, wfx))
    elif at and not opt('--no-audio'):
        samples = [d[s['off']:s['off'] + s['size']] for s in at['samples']]
        rate, ch = at['rate'], at['channels']
        if at['codec'] == b'mp4a':
            asc = asc_from_esds(at['config'])
            for k, s in enumerate(samples):
                audio_chunks.append((k * 1024 / rate, audio_id, s, True))
            avg = sum(map(len, samples)) * rate // (len(samples) * 1024)
            wfx = struct.pack('<HHIIHHH', 0xff, ch, rate, avg, 1, 16, len(asc)) + asc
            strh = (b'auds', b'\0\0\0\0', 1024, rate, 0, len(samples), 0, (0, 0))
        else:  # AC-3 as it stands
            data = b''.join(samples)
            avg = len(data) * rate // (len(samples) * 1536)
            per = audio_chunk or len(samples[0])
            for k in range(0, len(data), per):
                audio_chunks.append((k / avg, audio_id, data[k:k + per], True))
            wfx = struct.pack('<HHIIHHH', 0x2000, ch, rate, avg, 1, 0, 0)
            strh = (b'auds', b'\0\0\0\0', 1, avg, 0, len(data), 1, (0, 0))
        streams.append((strh, wfx))

    # Interleave by time
    merged = sorted(video_chunks + audio_chunks, key=lambda c: (c[0], c[1]))
    write(dst, streams, merged, index_kind, opt('--absolute'), rec, piece, vt, video_chunks, opt('--far'))
    if opt('--cut'):
        n = int(val('--cut', 0))
        with open(dst, 'r+b') as f:
            f.truncate(n)
    print('%s: %d video chunks, %d audio chunks' % (dst, len(video_chunks), len(audio_chunks)))


def split_frames(data, tag):
    frames, p = [], 0
    if tag == 0x2001:
        while p + 12 <= len(data):
            size = (int.from_bytes(data[p + 5:p + 8], 'big') >> 4 & 0x3fff) + 1
            frames.append(data[p:p + size])
            p += size
        return frames
    # MPEG audio
    rates = {3: [44100, 48000, 32000], 2: [22050, 24000, 16000], 0: [11025, 12000, 8000]}
    k1 = [0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320]
    k2 = [0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160]
    while p + 4 <= len(data):
        if data[p] != 0xff or data[p + 1] & 0xe0 != 0xe0:
            p += 1
            continue
        v = data[p + 1] >> 3 & 3
        br = (k1 if v == 3 else k2)[data[p + 2] >> 4] * 1000
        sr = rates[v][data[p + 2] >> 2 & 3]
        size = (144 if v == 3 else 72) * br // sr + (data[p + 2] >> 1 & 1)
        frames.append(data[p:p + size])
        p += size
    return frames


def write_sparse(dst, out, gaps):
    """The bytes with holes where the JUNK's data would be."""
    import ctypes, msvcrt
    with open(dst, 'wb') as f:
        kernel = ctypes.WinDLL('kernel32', use_last_error=True)
        got = ctypes.c_ulong(0)
        handle = ctypes.c_void_p(msvcrt.get_osfhandle(f.fileno()))
        kernel.DeviceIoControl(handle, 0x900c4, None, 0, None, 0, ctypes.byref(got), None)  # FSCTL_SET_SPARSE
        at = 0
        for where, size in gaps:
            f.write(out[at:where])
            f.seek(size, 1)
            at = where
        f.write(out[at:])


def write(dst, streams, merged, index_kind, absolute, rec, piece, vt, video_chunks, far=False):
    fps_scale = streams[0][0][2] if streams else 1
    fps_rate = streams[0][0][3] if streams else 1
    width, height = streams[0][0][7] if streams else (0, 0)
    opendml = index_kind == 'opendml'

    # A place for the super-indexes, filled in afterwards
    max_pieces = 64

    def strl(k, s):
        (kind, handler, scale, rate, start, length, sample, rect) = s[0]
        h = struct.pack('<4s4sIHHIIIIIIIIhhhh', kind, handler, 0, 0, 0, 0, scale, rate, start, length, 1 << 20, 0, sample, 0, 0, rect[0], rect[1])
        parts = [chunk(b'strh', h), chunk(b'strf', s[1])]
        if opendml:
            parts.append(chunk(b'indx', bytes(24 + 16 * max_pieces)))
        return lst(b'strl', *parts)

    avih = struct.pack('<IIIIIIIIII4I', int(1000000 * fps_scale / fps_rate), 0, 0, 0x10 if index_kind != 'none' else 0,
                       len(video_chunks), 0, len(streams), 1 << 20, width, height, 0, 0, 0, 0)
    hdrl = lst(b'hdrl', chunk(b'avih', avih), *[strl(k, s) for k, s in enumerate(streams)])
    out = bytearray(b'RIFF\0\0\0\0AVI ') + hdrl + chunk(b'JUNK', bytes(64))

    def begin_movi():
        at = len(out)
        out.extend(b'LIST\0\0\0\0movi')
        return at

    movi_at = begin_movi()
    first_movi = movi_at + 8
    riff_at = 0
    idx1 = []       # first piece's: (id, flags, offset, size)
    per_piece = {}  # stream number -> entries of the piece
    supers = {k: [] for k in range(len(streams))}
    first_piece = True

    gaps = []  # (place in `out`, bytes of hole)

    def file_pos():
        return len(out) + sum(size for _, size in gaps)

    def close_piece():
        nonlocal first_piece
        # standard indexes
        if opendml:
            for k, entries in sorted(per_piece.items()):
                if not entries:
                    continue
                base = entries[0][0] - 8
                id_ = entries[0][2]
                body = struct.pack('<HBBI4sQI', 2, 0, 1, len(entries), id_, base, 0)
                for off, size, name, key in entries:
                    body += struct.pack('<II', off - base, size | (0 if key else 0x80000000))
                pos = file_pos()
                out.extend(chunk(b'ix%02d' % k, body))
                supers[k].append((pos, 8 + len(body), len(entries)))
            per_piece.clear()
        struct.pack_into('<I', out, movi_at + 4, len(out) - movi_at - 8)
        if first_piece and index_kind in ('idx1', 'opendml'):
            body = b''
            for id_, flags, off, size in idx1:
                body += struct.pack('<4sIII', id_, flags, off + (first_movi if absolute else 0), size)
            out.extend(chunk(b'idx1', body))
        struct.pack_into('<I', out, riff_at + 4, len(out) - riff_at - 8)
        first_piece = False

    in_rec = 0
    rec_at = 0
    for t, id_, data, key in merged:
        if piece and opendml and len(out) - riff_at > piece and not in_rec:
            close_piece()
            if far and not gaps:
                for _ in range(2):  # 3 GB of nothing in a piece of its own
                    size = 3 << 30
                    out.extend(b'RIFF' + struct.pack('<I', size + 12) + b'AVIX' + b'JUNK' + struct.pack('<I', size))
                    gaps.append((len(out), size))
            riff_at = len(out)
            out.extend(b'RIFF\0\0\0\0AVIX')
            movi_at = begin_movi()
        if rec and not in_rec:
            rec_at = len(out)
            out.extend(b'LIST\0\0\0\0rec ')
        off = file_pos()
        out.extend(chunk(id_, data))
        k = int(id_[:2])
        if first_piece:
            idx1.append((id_, 0x10 if key else 0, off - first_movi, len(data)))
        per_piece.setdefault(k, []).append((off + 8, len(data), id_, key))
        if rec:
            in_rec += 1
            if in_rec == rec:
                struct.pack_into('<I', out, rec_at + 4, len(out) - rec_at - 8)
                in_rec = 0
    if rec and in_rec:
        struct.pack_into('<I', out, rec_at + 4, len(out) - rec_at - 8)
    close_piece()
    if opendml:  # the super-indexes, in their places
        p = 0
        k = 0
        while True:
            p = out.find(b'indx', p)
            if p < 0 or k >= len(streams):
                break
            entries = supers[k]
            id_ = (b'%02ddc' % k) if streams[k][0][0] == b'vids' else (b'%02dwb' % k)
            body = struct.pack('<HBBI4s12x', 4, 0, 0, len(entries), id_)
            for pos, size, dur in entries:
                body += struct.pack('<QII', pos, size, dur)
            out[p + 8:p + 8 + len(body)] = body
            p += 8
            k += 1
    if gaps:
        write_sparse(dst, out, gaps)
        return
    open(dst, 'wb').write(out)


if __name__ == '__main__':
    main()
