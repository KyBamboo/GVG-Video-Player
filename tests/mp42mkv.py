# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Remux an MP4 (H.264 or HEVC video, AAC audio) into Matroska (test tool).

Exercises the parts of our Matroska reader that the WebM files at hand
don't: H.264/HEVC and AAC tracks, B-frame timestamps, laced audio, Block
groups, header stripping, files without an index, live recordings with
unknown sizes, and damaged data.

Usage: mp42mkv.py IN.mp4 OUT.mkv [options]
  --no-cues           no Cues (seeking must bisect)
  --lacing KIND       none (default), xiph, ebml or fixed: up to 8 audio frames per Block
  --groups            BlockGroups (ReferenceBlock, BlockDuration) instead of SimpleBlocks
  --live              unknown Segment and Cluster sizes; no SeekHead, Cues or Duration
  --strip             header stripping: the video frames' common first bytes go to the track header
  --aac-legacy        CodecID A_AAC/MPEG4/LC without CodecPrivate
  --no-default-duration
  --damage            zero a Block's header in the middle Cluster (the reader must resync)
  --chapters          chapters at a third and two thirds of the way (and the start); a hidden one between, and
                      another edition that isn't the default, which the reader should pass over
  --video-only, --audio-only

Timestamps are milliseconds, from the MP4's composition times without its
edit lists.
"""
import struct, sys

# ---------------------------------------------------------------- MP4
def boxes(d, start, end):
    i = start
    while i + 8 <= end:
        size, typ = struct.unpack('>I4s', d[i:i + 8])
        hdr = 8
        if size == 1:
            size = struct.unpack('>Q', d[i + 8:i + 16])[0]
            hdr = 16
        elif size == 0:
            size = end - i
        if size < hdr:
            break
        yield typ, i + hdr, min(i + size, end)
        i += size

def find(d, start, end, path):
    for typ, s, e in boxes(d, start, end):
        if typ == path[0]:
            return (s, e) if len(path) == 1 else find(d, s, e, path[1:])
    return None

def u32(d, i):
    return struct.unpack('>I', d[i:i + 4])[0]

def track(d, s, e):
    t = {}
    hd = find(d, s, e, [b'mdia', b'hdlr'])
    t['handler'] = d[hd[0] + 8:hd[0] + 12]
    md = find(d, s, e, [b'mdia', b'mdhd'])
    v = d[md[0]]
    t['timescale'] = u32(d, md[0] + (20 if v == 1 else 12))
    stbl = find(d, s, e, [b'mdia', b'minf', b'stbl'])
    a, b = stbl
    sd = find(d, a, b, [b'stsd'])
    entry = next(boxes(d, sd[0] + 8, sd[1]))
    t['codec'] = entry[0]
    es, ee = entry[1], entry[2]
    if t['handler'] == b'vide':
        t['width'], t['height'] = struct.unpack('>HH', d[es + 24:es + 28])
        inner = es + 78
    else:
        t['channels'] = struct.unpack('>H', d[es + 16:es + 18])[0]
        t['rate'] = u32(d, es + 24) >> 16
        inner = es + 28
    for typ, cs, ce in boxes(d, inner, ee):
        if typ in (b'avcC', b'hvcC', b'esds'):
            t['config'] = d[cs:ce]
    # sample tables
    sz = find(d, a, b, [b'stsz'])
    fixed, count = struct.unpack('>II', d[sz[0] + 4:sz[0] + 12])
    sizes = [fixed] * count if fixed else list(struct.unpack('>%dI' % count, d[sz[0] + 12:sz[0] + 12 + 4 * count]))
    co = find(d, a, b, [b'stco'])
    if co:
        n = u32(d, co[0] + 4)
        chunks = struct.unpack('>%dI' % n, d[co[0] + 8:co[0] + 8 + 4 * n])
    else:
        co = find(d, a, b, [b'co64'])
        n = u32(d, co[0] + 4)
        chunks = struct.unpack('>%dQ' % n, d[co[0] + 8:co[0] + 8 + 8 * n])
    sc = find(d, a, b, [b'stsc'])
    n = u32(d, sc[0] + 4)
    stsc = [struct.unpack('>III', d[sc[0] + 8 + 12 * k:sc[0] + 20 + 12 * k]) for k in range(n)]
    offsets = []
    for k, (first, per, _) in enumerate(stsc):
        last = stsc[k + 1][0] if k + 1 < len(stsc) else len(chunks) + 1
        for c in range(first, last):
            off = chunks[c - 1]
            for _ in range(per):
                if len(offsets) == count:
                    break
                offsets.append(off)
                off += sizes[len(offsets) - 1]
    ts = find(d, a, b, [b'stts'])
    n = u32(d, ts[0] + 4)
    dts = []
    t_ = 0
    for k in range(n):
        c, delta = struct.unpack('>II', d[ts[0] + 8 + 8 * k:ts[0] + 16 + 8 * k])
        for _ in range(c):
            dts.append(t_)
            t_ += delta
    t['deltas'] = sorted(set(struct.unpack('>I', d[ts[0] + 12 + 8 * k:ts[0] + 16 + 8 * k])[0] for k in range(n)))
    cts = list(dts)
    ct = find(d, a, b, [b'ctts'])
    if ct:
        n = u32(d, ct[0] + 4)
        i = 0
        for k in range(n):
            c, off = struct.unpack('>Ii', d[ct[0] + 8 + 8 * k:ct[0] + 16 + 8 * k])
            for _ in range(c):
                if i < count:
                    cts[i] += off
                i += 1
    ss = find(d, a, b, [b'stss'])
    if ss:
        n = u32(d, ss[0] + 4)
        sync = set(struct.unpack('>%dI' % n, d[ss[0] + 8:ss[0] + 8 + 4 * n]))
    else:
        sync = None
    t['samples'] = [dict(off=offsets[i], size=sizes[i], dts=dts[i], cts=cts[i],
                         key=sync is None or (i + 1) in sync) for i in range(count)]
    return t

def asc_from_esds(e):
    p = 4
    while p < len(e):
        tag = e[p]; p += 1
        n = 0
        for _ in range(4):
            c = e[p]; p += 1
            n = n << 7 | (c & 0x7f)
            if not c & 0x80:
                break
        if tag == 3:
            flags = e[p + 2]; p += 3
            if flags & 0x80: p += 2
            if flags & 0x40: p += 1 + e[p]
            if flags & 0x20: p += 2
            continue
        if tag == 4:
            p += 13
            continue
        if tag == 5:
            return e[p:p + n]
        p += n
    raise ValueError('no AudioSpecificConfig')

# ---------------------------------------------------------------- EBML
def ebml_id(i):
    return i.to_bytes((i.bit_length() + 7) // 8, 'big')

def size_field(n, width=None):
    if width is None:
        width = 1
        while n >= (1 << (7 * width)) - 1:
            width += 1
    return ((1 << (7 * width)) | n).to_bytes(width, 'big')

UNKNOWN = b'\x01\xff\xff\xff\xff\xff\xff\xff'

def el(i, payload, unknown=False):
    return ebml_id(i) + (UNKNOWN if unknown else size_field(len(payload))) + payload

def uint(i, v, width=None):
    if width is None:
        width = max(1, (v.bit_length() + 7) // 8)
    return el(i, v.to_bytes(width, 'big'))

def sint(i, v):
    width = 1
    while not -(1 << (8 * width - 1)) <= v < (1 << (8 * width - 1)):
        width += 1
    return el(i, v.to_bytes(width, 'big', signed=True))

def flt(i, v):
    return el(i, struct.pack('>d', v))

def string(i, s):
    return el(i, s.encode())

def xiph(n):
    return b'\xff' * (n // 255) + bytes([n % 255])

def ebml_lace_sizes(sizes):
    out = size_field(sizes[0])
    for a, b in zip(sizes, sizes[1:-1]):
        diff = b - a
        width = 1
        while not -(1 << (7 * width - 1)) + 1 <= diff <= (1 << (7 * width - 1)) - 1:
            width += 1
        out += size_field(diff + (1 << (7 * width - 1)) - 1, width)
    return out

# ---------------------------------------------------------------- main
def main():
    args = sys.argv[1:]
    src, dst = args[0], args[1]
    opt = set(a for a in args[2:] if a.startswith('--'))
    lacing = args[args.index('--lacing') + 1] if '--lacing' in args else 'none'
    d = open(src, 'rb').read()
    moov = find(d, 0, len(d), [b'moov'])
    tracks = []
    for typ, s, e in boxes(d, moov[0], moov[1]):
        if typ == b'trak':
            tracks.append(track(d, s, e))
    video = next((t for t in tracks if t['handler'] == b'vide'), None)
    audio = next((t for t in tracks if t['handler'] == b'soun'), None)
    if '--audio-only' in opt: video = None
    if '--video-only' in opt: audio = None

    # Track entries and frames
    entries = []
    items = []  # (decode time, track number, [frames], pts ms, key, duration ms)
    strip = b''
    num = 0
    if video:
        num += 1
        video['num'] = num
        codec = 'V_MPEG4/ISO/AVC' if video['codec'] in (b'avc1', b'avc3') else 'V_MPEGH/ISO/HEVC'
        frames = [d[s['off']:s['off'] + s['size']] for s in video['samples']]
        if '--strip' in opt:
            k = 0
            while k < 8 and all(len(f) > k and f[k] == frames[0][k] for f in frames):
                k += 1
            strip = frames[0][:k]
            frames = [f[k:] for f in frames]
            print('stripping %d bytes' % k)
        body = uint(0xD7, num) + uint(0x73C5, num) + uint(0x83, 1) + string(0x86, codec) + el(0x63A2, video['config'])
        frame_ms = video['deltas'][0] / video['timescale'] * 1000
        if '--no-default-duration' not in opt and len(video['deltas']) == 1:
            body += uint(0x23E383, round(frame_ms * 1e6))
        body += el(0xE0, uint(0xB0, video['width']) + uint(0xBA, video['height']))
        if strip:
            body += el(0x6D80, el(0x6240, uint(0x5032, 1) + uint(0x5033, 0) +
                                  el(0x5034, uint(0x4254, 3) + el(0x4255, strip))))
        entries.append(el(0xAE, body))
        ts = video['timescale']
        for s, f in zip(video['samples'], frames):
            items.append((s['dts'] / ts, num, [f], round(s['cts'] / ts * 1000), s['key'], round(frame_ms)))
    if audio:
        num += 1
        audio['num'] = num
        if '--aac-legacy' in opt:
            body = uint(0xD7, num) + uint(0x73C5, num) + uint(0x83, 2) + string(0x86, 'A_AAC/MPEG4/LC')
        else:
            body = (uint(0xD7, num) + uint(0x73C5, num) + uint(0x83, 2) + string(0x86, 'A_AAC') +
                    el(0x63A2, asc_from_esds(audio['config'])))
        body += el(0xE1, flt(0xB5, float(audio['rate'])) + uint(0x9F, audio['channels']))
        entries.append(el(0xAE, body))
        ts = audio['timescale']
        per = 8 if lacing != 'none' else 1
        smp = audio['samples']
        for k in range(0, len(smp), per):
            group = smp[k:k + per]
            items.append((group[0]['dts'] / ts, num, [d[s['off']:s['off'] + s['size']] for s in group],
                          round(group[0]['cts'] / ts * 1000), True,
                          round(sum(1024 for _ in group) / audio['rate'] * 1000)))
    items.sort(key=lambda x: (x[0], x[1]))
    duration_ms = max(i[3] + i[5] for i in items)

    # Blocks into Clusters: a new one at video keyframes (after a second) or every 2 s
    clusters = []  # (timestamp, [block elements])
    cues = []      # (time, track, cluster index)
    cur = None
    for _, n, frames, pts, key, dur in items:
        is_video = video and n == video['num']
        start = cur is None or pts - cur[0] > 30000 or pts - cur[0] < -30000
        if cur and is_video and key and pts - cur[0] >= 1000:
            start = True
        if cur and not video and pts - cur[0] >= 2000:
            start = True
        if start:
            cur = (pts, [])
            clusters.append(cur)
            if (video and is_video and key) or not video:
                cues.append((pts, n, len(clusters) - 1))
        rel = pts - cur[0]
        sizes = [len(f) for f in frames]
        if len(frames) == 1:
            flags, lace = 0, b''
        elif lacing == 'xiph':
            flags, lace = 0x02, bytes([len(frames) - 1]) + b''.join(xiph(s) for s in sizes[:-1])
        elif lacing == 'fixed' and len(set(sizes)) == 1:
            flags, lace = 0x04, bytes([len(frames) - 1])
        else:
            flags, lace = 0x06, bytes([len(frames) - 1]) + ebml_lace_sizes(sizes)
        if '--groups' in opt:
            block = el(0xA1, size_field(n) + struct.pack('>hB', rel, flags) + lace + b''.join(frames))
            extra = b'' if key else sint(0xFB, -1)
            extra += uint(0x9B, dur)
            cur[1].append(el(0xA0, block + extra))
        else:
            cur[1].append(el(0xA3, size_field(n) + struct.pack('>hB', rel, flags | (0x80 if key else 0)) +
                             lace + b''.join(frames)))

    live = '--live' in opt
    info = el(0x1549A966, uint(0x2AD7B1, 1000000) + string(0x4D80, 'mp42mkv') + string(0x5741, 'mp42mkv') +
              (b'' if live else flt(0x4489, float(duration_ms))))
    tracks_el = el(0x1654AE6B, b''.join(entries))
    chapters_el = b''
    if '--chapters' in opt:
        def atom(ms, hidden=False):
            return el(0xB6, uint(0x73C4, ms + 1) + uint(0x91, ms * 1000000) +
                      (uint(0x98, 1) if hidden else b'') + el(0x80, string(0x85, 'Chapter')))
        third = duration_ms // 3
        other = el(0x45B9, uint(0x45BC, 1) + atom(0) + atom(duration_ms // 2))
        default = el(0x45B9, uint(0x45BC, 2) + uint(0x45DB, 1) + atom(0) + atom(2 * third) + atom(third) +
                     atom(third + third // 2, hidden=True))
        chapters_el = el(0x1043A770, other + default)
    cluster_els = [el(0x1F43B675, uint(0xE7, c[0]) + b''.join(c[1]), unknown=live) for c in clusters]
    damage_at = None  # in the middle Cluster, the header of its fifth Block
    if '--damage' in opt:
        c = clusters[len(clusters) // 2]
        head = len(cluster_els[len(clusters) // 2]) - len(uint(0xE7, c[0]) + b''.join(c[1]))
        damage_at = (len(clusters) // 2, head + len(uint(0xE7, c[0])) + sum(len(x) for x in c[1][:4]))

    # Positions relative to the Segment's body; the SeekHead has fixed-width positions.
    def seekhead(info_pos, tracks_pos, cues_pos, chapters_pos):
        def seek(i, p):
            return el(0x4DBB, el(0x53AB, ebml_id(i)) + uint(0x53AC, p, 8))
        return el(0x114D9B74, seek(0x1549A966, info_pos) + seek(0x1654AE6B, tracks_pos) +
                  (seek(0x1C53BB6B, cues_pos) if cues_pos is not None else b'') +
                  (seek(0x1043A770, chapters_pos) if chapters_pos is not None else b''))
    with_cues = not live and '--no-cues' not in opt
    sh_len = 0 if live else len(seekhead(0, 0, 0 if with_cues else None, 0 if chapters_el else None))
    info_pos = sh_len
    tracks_pos = info_pos + len(info)
    chapters_pos = tracks_pos + len(tracks_el)
    pos = chapters_pos + len(chapters_el)
    cluster_pos = []
    for c in cluster_els:
        cluster_pos.append(pos)
        pos += len(c)
    cues_el = b''
    if with_cues:
        cues_el = el(0x1C53BB6B, b''.join(
            el(0xBB, uint(0xB3, max(t, 0)) + el(0xB7, uint(0xF7, n) + uint(0xF1, cluster_pos[ci])))
            for t, n, ci in cues))
    body = ((b'' if live else seekhead(info_pos, tracks_pos, pos if with_cues else None,
                                       chapters_pos if chapters_el else None)) + info + tracks_el + chapters_el +
            b''.join(cluster_els) + cues_el)
    header = el(0x1A45DFA3, uint(0x4286, 1) + uint(0x42F7, 1) + uint(0x42F2, 4) + uint(0x42F3, 8) +
                string(0x4282, 'matroska') + uint(0x4287, 4) + uint(0x4285, 2))
    out = bytearray(header + el(0x18538067, body, unknown=live))
    if damage_at:
        at = len(out) - len(body) + cluster_pos[damage_at[0]] + damage_at[1]
        out[at:at + 16] = bytes(16)
        print('zeroed 16 bytes at %d' % at)
    open(dst, 'wb').write(out)
    print('%d clusters, %d cues, %d ms, %d bytes' % (len(clusters), len(cues), duration_ms, len(out)))

if __name__ == '__main__':
    main()
