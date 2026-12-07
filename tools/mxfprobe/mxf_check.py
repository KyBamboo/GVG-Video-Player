# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""MXF files through the player (src/mxf.c) against what's in them, found here on its own: the essence elements
by key (SMPTE ST 379-1: the track number is the key's last four bytes, its first byte the item kind), walked KLV by
KLV from the header partition. Nothing comes from the header metadata except MPEG-4's headers where a descriptor holds
them (Sony's proxies).

    py -3.11 mxf_check.py [FILE_OR_FOLDER ...] [--only NAME] [--frames N]

The default is build/samples/mxf, the DVCPRO HD 720p file in build/samples/dv/720p and the MXF files in
build/samples/d10, vc3 and avci. For each file:
  - pictures: the elements of the first picture track joined into the stream they carry. MPEG-2 becomes a raw .m2v,
    DV a raw .dif and VC-3 a raw file of its coding units. H.264 and MPEG-4 go into an AVI (h263_check.py's writer), one chunk per element when frame-wrapped
    (ST 379-1: element type 05), cut into pictures here otherwise. The player decodes both (gvg --compare --software
    --yuv --no-crop, the first N pictures, default 250), and the MXF's pictures must be the stream's, all of them and
    in order (D-10's coded lines all, as the raw stream has them, not just those MXF says to show).
    Then from halfway (--start): what comes must be a run of those pictures, starting less than 2 s before the time
    asked for and no more than three pictures after it (an open GOP's leading pictures need pictures from before the
    seek point, so they're dropped).
  - sound: every audio track the player lists is dumped (--compare --audio --track N --dump) and found among the
    sound elements, decoded here as PCM (little-endian integers, ST 382: AES3's and BWF's elements alike), A-law
    (G.711) or D-10's eight-channel AES3 elements (ST 331). DV sound is checked against the same DIF frames as a raw
    .dif (pro_audio.py checks the decoding itself).
    For each pair the edges between frames must be no rougher than the rest of the sound, which they would be if
    sound came from the wrong place.
  - what the player refuses (AVC-Intra without parameter sets, say) it must name; EXPECT lists what each sample here
    should do."""
import hashlib, os, re, struct, subprocess, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')
WORK = os.path.join(ROOT, 'build', 'mxfcheck')
DEFAULT = [os.path.join(ROOT, 'build', 'samples', 'mxf'),
           os.path.join(ROOT, 'build', 'samples', 'dv', '720p', '720p60_DVCProHD_problem.mxf')] + [
    os.path.join(ROOT, 'build', 'samples', sub, f) for sub in ('d10', 'vc3', 'avci')
    if os.path.isdir(os.path.join(ROOT, 'build', 'samples', sub))
    for f in sorted(os.listdir(os.path.join(ROOT, 'build', 'samples', sub))) if f.lower().endswith('.mxf')]
# What each sample should do: video 'plays' or 'refused'; sound tracks the player should list (None: don't count)
EXPECT = {
    '1sec_mxf_test_A5270C779.1.mxf': (None, 1),
    '1sec_mxf_test_Video5270C795.mxf': ('plays', 0),
    'AVC-LongG_25_1080-59.94i.MXF': ('plays', 4),
    'AVCI50_Test.mxf': ('refused', 1),
    'C0023S01.mxf': ('plays', 4),
    'MXFa003a_cgop.mxf': ('plays', None),
    'PAL_SD_DV50_colorbar.mxf': ('plays', 16),
    'camsvidonly.mxf': ('plays', 4),
    'freeMXF-mxf-dv-1.mxf': ('plays', None),
    'freeMXF-mxf1.mxf': ('plays', None),
    'freeMXF-mxf1a.mxf': ('plays', None),
    'h264_vid.mxf': ('plays', 0),
    'mxf+dvvideo+++fail_to_remux_P2_mxf_file.mxf': ('plays', None),
    'mxf+mpeg2video+pcm_s16le++34582.mxf': ('plays', 1),
    'mxf+mpeg2video+pcm_s16le++op1a_mpeg_wav.mxf': ('plays', 1),
    'pal_imx_720_576.mxf': ('plays', 1),
    'pcm_s24le_to_pcm_s16le.mxf': (None, None),
    'sonyx180-1080-i50.MXF': ('refused', 0),
    '720p60_DVCProHD_problem.mxf': ('plays', 4),
    'ebu_small_d10_50_audio_resampling_problem.mxf': ('plays', 1),
    'ntsc_imx_720_486.mxf': ('plays', 1),
    'DNXDH-DLBYE-MXF-TRUNCATED.mxf': ('plays', None),
    'DNxHD_from_Adobe_Premiere_Pro_CC.mxf': ('plays', None),
    'AVCI100_Test.mxf': ('refused', None),
    'Sport (AVC-Intra, 100 Mbps, No Frames SPS-PPS Header).mxf': ('refused', None),
    'Train (AVC-Intra, 50 Mbps, No Frames SPS-PPS Header).mxf': ('refused', None),
}
PARTITION = bytes.fromhex('060e2b34020501010d010201')
ESSENCE = (bytes.fromhex('0d010301'), bytes.fromhex('0e040301'))  # (the second Avid's)


def ber(d, p):
    b = d[p]
    if b < 0x80:
        return b, p + 1
    n = b & 0x7F
    return int.from_bytes(d[p + 1:p + 1 + n], 'big'), p + 1 + n


def walk(d):
    """The file's essence: {track number (4 bytes): [(element type, body), ...]} in file order (the last element cut
    where the file ends); for each number, each element's place in its run (elements of the number with no other
    essence between: Sony's XAVC sound tracks share one number and take turns); where the first element is."""
    p = d.find(PARTITION, 0, 65536 + 16)
    if p < 0 or d[p + 13] not in (2, 3, 4):
        return None, None, None
    tracks, runs, first, last = {}, {}, None, None
    while p + 17 <= len(d):
        key = d[p:p + 16]
        n, v = ber(d, p + 16)
        if key[:4] == b'\x06\x0e\x2b\x34' and key[4] == 1 and key[8:12] in ESSENCE:
            k = key[12:16]
            tracks.setdefault(k, []).append((key[14], d[v:v + n]))
            r = runs.setdefault(k, [])
            r.append(r[-1] + 1 if last == k and r else 0)
            last = k
            first = p if first is None else first
        p = v + n
    return tracks, runs, first


def mpeg4_headers(d, end):
    """MPEG-4 headers a descriptor item holds (Sony's proxies keep the VOL there, not in the elements): the item's
    value from its start code on, else b''."""
    for m in re.finditer(b'\x00\x00\x01[\xb0\x00-\x1f]', d[:end]):
        s = m.start()
        n = struct.unpack('>H', d[s - 2:s])[0]
        if 8 <= n <= 256 and (d.find(b'\x00\x00\x01\x20', s, s + n) >= 0 or d.find(b'\x00\x00\x01\x21', s, s + n) >= 0):
            return d[s:s + n]
    return b''


def start_codes(b):
    """(position, code byte) of every 00 00 01 xx."""
    out, p = [], b.find(b'\x00\x00\x01')
    while 0 <= p < len(b) - 3:
        out.append((p, b[p + 3]))
        p = b.find(b'\x00\x00\x01', p + 3)
    return out


def mpeg4_pictures(b):
    """An MPEG-4 Part 2 stream cut into pictures: each VOP with the headers (VOS, VO, VOL, GOV, user data) before it."""
    cuts, after_vop = [0], False
    for p, c in start_codes(b):
        if after_vop and c != 0xB2:  # (user data after a VOP stays with it)
            cuts.append(p)
            after_vop = False
        if c == 0xB6:
            after_vop = True
    cuts = sorted(set(cuts)) + [len(b)]
    out = [b[a:z] for a, z in zip(cuts, cuts[1:]) if z > a]
    return out, [mpeg4_key(x) for x in out]


def mpeg4_key(x):
    p = x.find(b'\x00\x00\x01\xb6')
    return p >= 0 and p + 4 < len(x) and x[p + 4] >> 6 == 0


def h264_pictures(b):
    """H.264 in start codes cut into access units (7.4.1.2.3): a new one at an access unit delimiter, SPS, PPS, SEI or
    types 14-18 after a picture's slices, or at a slice whose first_mb_in_slice is 0."""
    cuts, vcl = [0], False
    for p, c in start_codes(b):
        t = c & 31
        q = p - 1 if p > 0 and b[p - 1] == 0 else p  # (a 4-byte start code)
        if t in (1, 5):
            first_mb_zero = p + 4 < len(b) and b[p + 4] & 0x80
            if vcl and first_mb_zero:
                cuts.append(q)
            vcl = True
        elif t in (6, 7, 8, 9, 14, 15, 16, 17, 18) and vcl:
            cuts.append(q)
            vcl = False
    cuts = sorted(set(cuts)) + [len(b)]
    out = [b[a:z] for a, z in zip(cuts, cuts[1:]) if z > a]
    keys = [any(c & 31 == 5 for _, c in start_codes(x)) for x in out]
    return out, keys


def avi(path, packets, keys, w, h, fourcc):
    """h263_check.py's AVI: one video stream, an idx1."""
    cc = fourcc.encode()
    n, big = len(packets), max(map(len, packets))

    def ck(i, data):
        return i + struct.pack('<I', len(data)) + data + (b'\0' if len(data) & 1 else b'')

    def lst(kind, *parts):
        body = kind + b''.join(parts)
        return b'LIST' + struct.pack('<I', len(body)) + body
    avih = struct.pack('<10I4I', 40000, 0, 0, 0x10, n, 0, 1, big, w, h, 0, 0, 0, 0)
    strh = b'vids' + cc + struct.pack('<IHHIIIIIIiI4h', 0, 0, 0, 0, 1, 25, 0, n, big, -1, 0, 0, 0, w, h)
    strf = struct.pack('<IiiHH4sIiiII', 40, w, h, 1, 24, cc, w * h * 3, 0, 0, 0, 0)
    hdrl = lst(b'hdrl', ck(b'avih', avih), lst(b'strl', ck(b'strh', strh), ck(b'strf', strf)))
    movi, idx = [], []
    at = 4
    for data, key in zip(packets, keys):
        idx.append(b'00dc' + struct.pack('<III', 0x10 if key else 0, at, len(data)))
        c = ck(b'00dc', data)
        movi.append(c)
        at += len(c)
    body = b'AVI ' + hdrl + lst(b'movi', *movi) + ck(b'idx1', b''.join(idx))
    with open(path, 'wb') as f:
        f.write(b'RIFF' + struct.pack('<I', len(body)) + body)


def run(args, timeout=1800):
    return subprocess.run([GVG] + args, capture_output=True, text=True, errors='replace', timeout=timeout)


def listing(path):
    """The player's tracks: {'video': [(codec, name, channels, rate)], 'audio': [...]}; each kind's duration (s) and
    packets."""
    out = os.path.join(WORK, 'packets.txt')
    r = run(['--compare', '--packets', out, path])
    tracks, durations = {'video': [], 'audio': []}, {}
    if not os.path.exists(out):
        return tracks, durations, r.stderr
    kind = None
    for ln in open(out, encoding='utf-8', errors='replace'):
        m = re.match(r'(video|audio) \S+.* codec ([0-9a-f]{8}) duration (\d+) packets (\d+)', ln)
        if m:
            kind = m.group(1)
            durations[kind] = (int(m.group(3)) / 1e7, int(m.group(4)))
            continue
        m = re.match(r'\s+\*?\d+: ([0-9a-f]{8}) (.*), (\d+) channels, (\d+) Hz', ln)
        if m and kind:
            tracks[kind].append((m.group(1), m.group(2), int(m.group(3)), int(m.group(4))))
    os.remove(out)
    return tracks, durations, r.stderr


def yuv_hashes(path):
    """The --yuv file's pictures as hashes of their bytes (so that big files needn't stay in memory)."""
    out = []
    if not os.path.exists(path):
        return out
    with open(path, 'rb') as f:
        while True:
            head = f.read(12)
            if len(head) < 12:
                break
            w, h, word = struct.unpack('<3I', head)
            bps, cf = word & 0xFFFF, word >> 16  # (chroma_format_idc << 16 for 4:2:2, 4:4:4 and luma alone)
            cw, ch = (w, h) if cf == 3 else ((w + 1) // 2, h) if cf == 2 else (0, 0) if cf == 4 else                 ((w + 1) // 2, (h + 1) // 2)
            n = (w * h + 2 * cw * ch) * bps
            body = f.read(n)
            if len(body) < n:
                break
            out.append((w, h, hashlib.md5(body).hexdigest()))
    return out


def decode(path, frames, start=None):
    out = os.path.join(WORK, 'pictures.yuv')
    if os.path.exists(out):
        os.remove(out)
    args = ['--compare', path, '--software', '--yuv', out, '--frames', str(frames), '--no-crop']
    if start is not None:
        args += ['--start', '%.4f' % start]
    r = run(args)
    got = yuv_hashes(out)
    if os.path.exists(out):
        os.remove(out)
    return got, r.stderr


def refusal(stderr):
    lines = [ln.split('] ', 1)[-1] for ln in stderr.splitlines() if ln.strip()]
    return lines[-1] if lines else '?'


def picture_stream(name, d, tracks, first, size):
    """The first picture track's elements as a file the player reads some other way: (path, how), or (None, why)."""
    pics = [(k, v) for k, v in tracks.items() if k[0] in (0x15, 0x18, 0x05)]
    if not pics:
        return None, 'no picture elements'
    number, elems = pics[0]
    body = b''.join(e for _, e in elems)
    base = os.path.join(WORK, os.path.splitext(name)[0])
    if number[0] == 0x18:
        path = base + '.dif'
        open(path, 'wb').write(body)
        return path, 'DV as raw DIF'
    if len(body) > 0x2c and body[:2] == b'\x00\x00' and 1 <= body[4] <= 5 and body[0x28:0x2a] == b'\x00\x00' and body[0x2a] in (4, 5):
        path = base + '.vc3'
        open(path, 'wb').write(body)
        return path, 'VC-3 as raw coding units'
    z = 0
    while z < len(body) and z < 4096 and body[z] == 0:
        z += 1
    vop = body.find(bytes([0, 0, 1, 0xB6]), 0, 1 << 16) >= 0  # (MPEG-4's GOV start code is MPEG-2's sequence header's)
    if z >= 2 and body[z] == 1 and body[z + 1] == 0xB3 and not vop:
        path = base + '.m2v'
        open(path, 'wb').write(body)
        return path, 'MPEG-2 as a raw .m2v'
    frame_wrapped = all(t == 0x05 for t, _ in elems)
    if z >= 2 and body[z] == 1 and body[z + 1] < 0x80 and body[z + 1] & 0x1F in (1, 5, 6, 7, 8, 9):
        if frame_wrapped:
            pk = [e for _, e in elems]
            keys = [any(c & 31 == 5 for _, c in start_codes(x)) for x in pk]
        else:
            pk, keys = h264_pictures(body)
        path, cc = base + '.avi', 'H264'
    else:
        heads = mpeg4_headers(d, first) if body.find(b'\x00\x00\x01\x20') < 0 else b''
        if body.find(b'\x00\x00\x01\xb6') < 0:
            return None, 'not a stream this check knows'
        if frame_wrapped:
            pk = [e for _, e in elems]
            keys = [mpeg4_key(x) for x in pk]
        else:
            pk, keys = mpeg4_pictures(body)
        if heads:
            pk[0] = heads + pk[0]
        path, cc = base + '.avi', 'FMP4'
    avi(path, pk, keys, size[0], size[1], cc)
    return path, '%s in an AVI, %d chunks%s' % ('H.264' if cc == 'H264' else 'MPEG-4', len(pk),
                                                  '' if frame_wrapped else ', cut into pictures here')


def check_video(name, path, d, tracks, first, listed, durations, frames, expect):
    vt = listed['video']
    playable = vt and vt[0][0] != '00000000'
    if not playable:
        why = vt[0][1] if vt else 'no video track listed'
        got, err = decode(path, 1)
        said = refusal(err)
        ok = expect in (None, 'refused') and not got
        print('  video: refused (%s): "%s"%s' % (why, said.replace('decoder to test unavailable: ', ''),
                                                '' if ok else '  <-- look'))
        return ok
    mine, err = decode(path, frames)
    if not mine:
        print('  video: no pictures: %s  <-- look' % refusal(err))
        return False
    raw, how = picture_stream(name, d, tracks, first, mine[0][:2])
    if not raw:
        print('  video: %d pictures, %dx%d (%s: not compared)' % (len(mine), mine[0][0], mine[0][1], how))
        return expect != 'refused'
    theirs, err2 = decode(raw, frames)
    os.remove(raw)
    same = sum(a == b for a, b in zip(mine, theirs))
    ok = same == len(mine) == len(theirs) and expect != 'refused'
    print('  video: %d pictures %dx%d, %d of %d the same as the stream\'s (%s)%s' % (
        len(mine), mine[0][0], mine[0][1], same, len(theirs), how, '' if ok else '  <-- look'))
    # Seeking: from halfway through what was decoded. The rate from the track's packets (DVCPRO HD 720p's two
    # pictures to a DIF frame); of runs that match (files of colour bars repeat pictures) the nearest the time
    duration, packets = durations.get('video', (0, 0))
    per = 2 if vt[0][0] == '64767364' and mine[0][1] == 720 else 1
    fps = packets * per / duration if duration and packets else 25
    t = len(mine) / fps / 2
    seek, _ = decode(path, 10, t)
    runs = [i for i in range(len(mine)) if seek and mine[i:i + len(seek)] == seek]
    fits = [i for i in runs if t - 2 <= i / fps <= t + 3.5 / fps]  # (an open GOP's leading pictures are dropped)
    at = min(fits or runs, key=lambda i: abs(i - t * fps)) if runs else -1
    when = at / fps
    sok = at >= 0 and t - 2 <= when <= t + 3.5 / fps
    print('  seek to %.2f s: %s%s' % (t, 'picture %d (%.2f s) and the %d after it' % (at, when, len(seek) - 1)
                                      if at >= 0 else 'not a run of the pictures (%d of %d found)' % (
                                          sum(x in mine for x in seek), len(seek)), '' if sok else '  <-- look'))
    return ok and sok


def dump_audio(path, track, prefix):
    for ext in ('.ours.f32', '.ref.f32'):
        if os.path.exists(prefix + ext):
            os.remove(prefix + ext)
    r = run(['--compare', path, '--audio', '--track', str(track + 1), '--frames', '100000', '--dump', prefix])
    f = prefix + '.ours.f32'
    a = np.fromfile(f, np.float32) if os.path.exists(f) else None
    for ext in ('.ours.f32', '.ref.f32'):
        if os.path.exists(prefix + ext):
            os.remove(prefix + ext)
    return a, r.stderr


def alaw(b):
    """G.711 A-law to 16-bit linear."""
    a = np.frombuffer(b, np.uint8).astype(np.int32) ^ 0x55
    seg = (a >> 4) & 7
    t = (a & 15) << 4
    t = np.where(seg == 0, t + 8, (t + 0x108) << np.maximum(seg - 1, 0))
    return np.where(a & 0x80, t, -t)


def pcm(b, bits):
    n = (bits + 7) // 8
    a = np.frombuffer(b[:len(b) // n * n], np.uint8).reshape(-1, n).astype(np.int64)
    v = np.zeros(len(a), np.int64)
    for i in range(n):
        v |= a[:, i] << (8 * i)
    v = np.where(v >= 1 << (8 * n - 1), v - (1 << (8 * n)), v)
    return v.astype(np.float64) / (1 << (8 * n - 1))


def aes3(elements, channels, bits):
    """D-10's sound (ST 331 7.3): each element a header byte, the sample count (little-endian), a byte of channel
    valid flags, then a 32-bit little-endian word for each sample of each of 8 channels (3 bits of channel number,
    F, the 24 audio bits a0-a23, then V, U, C and P). The first channels' samples, cut to their top bits."""
    out = []
    for e in elements:
        n = e[1] | e[2] << 8 if len(e) >= 4 else 0
        if not n or 4 + n * 32 > len(e):
            continue
        w = np.frombuffer(e[4:4 + n * 32], '<u4').reshape(n, 8)[:, :channels].astype(np.int64)
        v = (w >> 4) & 0xffffff
        v = np.where(v >= 1 << 23, v - (1 << 24), v) >> (24 - bits)
        out.append(v.reshape(-1).astype(np.float64) / (1 << (bits - 1)))
    return np.concatenate(out) if out else np.zeros(0)


def roughness(x, channels, period):
    """How much rougher the sound is across frame edges than elsewhere: the second difference's largest size near
    each edge (period samples apart, rounded: 525/60's frames hold 1600 or 1602 samples at 48 kHz) over the same
    halfway between edges, both averaged. About 1 for sound that runs on; per channel the worst; None if silent."""
    if period <= 0 or len(x) < 4 * period * channels:
        return None
    s = x.reshape(-1, channels).astype(np.float64)
    worst = None
    for c in range(channels):
        v = s[:, c]
        d2 = np.abs(v[2:] - 2 * v[1:-1] + v[:-2])
        if not d2.any():
            continue

        def near(at):
            at = np.round(at).astype(np.int64) - 1  # (d2[i] is centred on sample i + 1)
            at = at[(at >= 1) & (at < len(d2) - 1)]
            return np.maximum(np.maximum(d2[at - 1], d2[at]), d2[at + 1]).mean()
        k = np.arange(1, int(len(v) / period))
        r = near(k * period) / max(near((k + 0.5) * period), 1e-12)
        worst = r if worst is None else max(worst, r)
    return worst


def check_audio(name, path, d, tracks, runs, first, listed, expect_count):
    at = listed['audio']
    ok = expect_count is None or len(at) == expect_count
    if not at:
        print('  sound: no tracks listed%s' % ('' if ok else '  <-- look (%d expected)' % expect_count))
        return ok
    prefix = os.path.join(WORK, 'sound')
    sound = {}
    d10 = {'track %s\'s AES3 elements' % k.hex(): [e for _, e in v] for k, v in tracks.items() if k[0] == 0x06}
    for k, v in tracks.items():
        if k[0] != 0x16:
            continue
        sound['track %s\'s elements' % k.hex()] = b''.join(e for _, e in v)
        turns = max(runs[k]) + 1
        for j in range(turns if turns > 1 else 0):  # (elements taking turns: each turn's)
            sound['track %s\'s elements, turn %d of %d' % (k.hex(), j + 1, turns)] = b''.join(
                e for (_, e), r in zip(v, runs[k]) if r % turns == j)
    dvraw = None
    dv_index = 0
    results, claimed = [], set()
    for i, (codec, nm, ch, rate) in enumerate(at):
        if codec == '00000000':
            results.append('%d %s: refused' % (i + 1, nm))
            continue
        a, err = dump_audio(path, i, prefix)
        if a is None or not len(a):
            results.append('%d %s: nothing decoded (%s)  <-- look' % (i + 1, nm, refusal(err)))
            ok = False
            continue
        if codec == '64766361':  # DV sound: against the same frames as a raw .dif
            pics = [v for k, v in tracks.items() if k[0] == 0x18]
            if dvraw is None:
                dvraw = os.path.join(WORK, os.path.splitext(name)[0] + '.dif')
                open(dvraw, 'wb').write(b''.join(e for _, e in pics[0]))
            b, _ = dump_audio(dvraw, dv_index, prefix)
            dv_index += 1
            same = b is not None and len(b) == len(a) and np.array_equal(a, b)
            pal = pics[0][0][1][3] >> 7  # (the header block's DSF: 625/50, else 525/60)
            rr = roughness(a, ch, rate / 25 if pal else rate * 1001 / 30000)
            per = rate // 25 * ch
            repeated = pal and len(a) >= 2 * per and all(np.array_equal(a[:per], a[k:k + per])
                                                         for k in range(per, len(a) - per + 1, per))
            good = same and (rr is None or rr < 3 or repeated)
            results.append('%d %s: %d samples, %s the raw DIF\'s; frame edges %s%s' % (
                i + 1, nm, len(a) // ch, 'the same as' if same else 'NOT', 'silent' if rr is None else
                '%.2fx the rest%s' % (rr, ' (every frame\'s sound the same: the file repeats one frame)' if repeated
                                      else ''), '' if good else '  <-- look'))
            ok &= good
            continue
        found = None
        pool = d10 if nm == 'D-10 AES3' else sound
        for k, v in sorted(pool.items(), key=lambda kv: kv[0] in claimed):  # (alike tracks: each its own)
            cands = [('A-law', alaw(v) / 32768.0)] if 'A-law' in nm else \
                [('%d-bit AES3' % bits, aes3(v, ch, bits)) for bits in (16, 24)] if pool is d10 else \
                [('%d-bit PCM' % bits, pcm(v, bits)) for bits in (16, 24, 32)]
            for label, ref in cands:
                n = len(ref) // ch * ch
                if len(a) == n and np.array_equal(a.astype(np.float64), ref[:n].astype(np.float32).astype(np.float64)):
                    found = (k, label)
                    break
            if found:
                break
        if found:
            claimed.add(found[0])
            results.append('%d %s: %d samples, %s, %s exactly' % (i + 1, nm, len(a) // ch, found[1], found[0]))
        else:
            results.append('%d %s: %d samples, matching no sound elements  <-- look' % (i + 1, nm, len(a) // ch))
            ok = False
    if dvraw and os.path.exists(dvraw):
        os.remove(dvraw)
    print('  sound: %d tracks%s' % (len(at), '' if expect_count is None or len(at) == expect_count else
                                    '  <-- look (%d expected)' % expect_count))
    for ln in results:
        print('    ' + ln)
    return ok


def check(path, frames):
    name = os.path.basename(path)
    expect_video, expect_sound = EXPECT.get(name, (None, None))
    print(name)
    d = open(path, 'rb').read()
    tracks, runs, first = walk(d)
    listed, durations, err = listing(path)
    if tracks is None:
        ok = not listed['video'] and not listed['audio'] and expect_video in (None, 'refused')
        _, err = decode(path, 1)
        print('  no partition pack (a file without its header?): "%s"%s' % (
            refusal(err).replace('decoder to test unavailable: ', ''), '' if ok else '  <-- look'))
        return ok
    print('  %s' % ', '.join('%s x%d' % (k.hex(), len(v)) for k, v in tracks.items()))
    ok = check_video(name, path, d, tracks, first, listed, durations, frames, expect_video)
    ok &= check_audio(name, path, d, tracks, runs, first, listed, expect_sound)
    return ok


def main():
    args = sys.argv[1:]
    only = args[args.index('--only') + 1] if '--only' in args else None
    frames = int(args[args.index('--frames') + 1]) if '--frames' in args else 250
    paths = [a for i, a in enumerate(args) if not a.startswith('--') and (i == 0 or args[i - 1] not in ('--only',
                                                                                                         '--frames'))]
    files = []
    for p in paths or DEFAULT:
        if os.path.isdir(p):
            files += sorted(os.path.join(p, f) for f in os.listdir(p) if f.lower().endswith('.mxf'))
        elif os.path.isfile(p):
            files.append(p)
    files = [f for f in files if not only or os.path.basename(f) == only]
    if not files:
        print('no MXF files (build/samples/mxf)')
        return 0
    os.makedirs(WORK, exist_ok=True)
    bad = [f for f in files if not check(f, frames)]
    print('all %d files as they should be' % len(files) if not bad else '%d of %d files to look at: %s' % (
        len(bad), len(files), ', '.join(os.path.basename(f) for f in bad)))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
