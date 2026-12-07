# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Remux into an MPEG transport stream (test tool).

Video from an MP4 (H.264, HEVC or MPEG-4 Part 2) or a raw MPEG-1/2 video stream (.m1v,
.m2v); audio from an MP4 (AAC, put in ADTS; AC-3 or E-AC-3; MP3). Exercises
our transport stream reader: PAT/PMT, PES packets put together from 188-byte
packets (192 for Blu-ray/AVCHD .m2ts), H.264/HEVC access units turned back
into length-prefixed NAL units with the parameter sets found in the stream,
ADTS headers, AC-3 as ATSC or DVB carry it, timestamps that wrap, programs
without video, and damage.

Usage: mp42ts.py IN OUT.ts [options]
  --audio FILE.mp4   take the audio track from this MP4 (default: IN's, when IN is an MP4)
  --lpcm             in place of an audio track, Blu-ray LPCM (a tone, 16-bit stereo; with --m2ts)
  --dts FILE.dts     in place of an audio track, these DTS core frames (with --m2ts)
  --pgs FILE.sup     PGS subtitles (stream type 0x90, English), a segment a PES packet, timed from the video's start
  --m2ts             192-byte packets with a 4-byte arrival time first, an HDMV registration
  --dvb              AC-3/E-AC-3 as private data (stream type 0x06) with DVB's descriptor
  --radio-first      an audio-only program listed before the main one
  --pts-start S      the first timestamp, in 90 kHz units (default 900000; 8589000000 wraps soon after)
  --damage           drop some packets in the middle and break the sync of one
  --video-only, --audio-only
"""
import math, os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
from mp42mkv import boxes, find, track, asc_from_esds

PMT_PID, RADIO_PMT_PID, VIDEO_PID, AUDIO_PID, RADIO_PID, PGS_PID = 0x1000, 0x1001, 0x100, 0x101, 0x110, 0x1200

def crc32_mpeg(b):
    crc = 0xffffffff
    for x in b:
        crc ^= x << 24
        for _ in range(8):
            crc = ((crc << 1) ^ 0x04c11db7 if crc & 0x80000000 else crc << 1) & 0xffffffff
    return crc

def section(table_id, ext, body):
    content = struct.pack('>HBBB', ext, 0xc1, 0, 0) + body  # version 0, current, section 0 of 0
    n = len(content) + 4
    sec = bytes([table_id, 0xb0 | n >> 8, n & 0xff]) + content
    return sec + struct.pack('>I', crc32_mpeg(sec))

def ts_field(prefix, v):
    v &= (1 << 33) - 1
    return bytes([prefix | (v >> 29) & 0x0e | 1, v >> 22 & 0xff, (v >> 14) & 0xfe | 1, v >> 7 & 0xff, (v << 1) & 0xfe | 1])

def pes(stream_id, data, pts, dts=None, bounded=True):
    head = ts_field(0x30 if dts is not None else 0x20, pts) + (ts_field(0x10, dts) if dts is not None else b'')
    body = bytes([0x80, 0xc0 if dts is not None else 0x80, len(head)]) + head + data
    n = len(body) if bounded and len(body) < 65536 else 0
    return b'\x00\x00\x01' + bytes([stream_id]) + struct.pack('>H', n) + body

class Muxer:
    def __init__(self, m2ts):
        self.out = bytearray()
        self.cc = {}
        self.m2ts = m2ts
        self.clock = 0  # 27 MHz, for the .m2ts arrival times

    def packet(self, pid, start, chunk, pcr=None):
        af = b''
        if pcr is not None:
            base, ext = pcr // 300 & ((1 << 33) - 1), pcr % 300
            af = bytes([0x10, base >> 25 & 0xff, base >> 17 & 0xff, base >> 9 & 0xff, base >> 1 & 0xff,
                        (base & 1) << 7 | 0x7e | ext >> 8, ext & 0xff])
        room = 184 - len(chunk)  # adaptation field bytes, its length byte included
        assert room >= 0 and (not af or room >= 1 + len(af))
        if room == 0:
            field = b''
        elif room == 1:
            field = b'\x00'
        else:
            flags = af or b'\x00'
            field = bytes([room - 1]) + flags + b'\xff' * (room - 1 - len(flags))
        cc = self.cc.get(pid, 0)
        self.cc[pid] = (cc + 1) & 15
        head = bytes([0x47, (0x40 if start else 0) | pid >> 8, pid & 0xff, (0x30 if field else 0x10) | cc])
        if self.m2ts:
            self.clock += 27000000 * 188 * 8 // 20000000  # as if at 20 Mbit/s
            self.out += struct.pack('>I', self.clock & 0x3fffffff)
        self.out += head + field + chunk

    def psi(self, pid, sec):
        data = b'\x00' + sec
        self.packet(pid, True, data + b'\xff' * (184 - len(data)))

    def stream(self, pid, data, pcr=None):
        first = True
        i = 0
        while i < len(data):
            room = 184 - (8 if first and pcr is not None else 0)
            chunk = data[i:i + room]
            self.packet(pid, first, chunk, pcr if first else None)
            i += len(chunk)
            first = False

# ---------------------------------------------------------------- inputs
def mp4_tracks(path):
    d = open(path, 'rb').read()
    moov = find(d, 0, len(d), [b'moov'])
    tracks = [track(d, s, e) for typ, s, e in boxes(d, moov[0], moov[1]) if typ == b'trak']
    return d, tracks

def nal_video(d, t, pts_start):
    """Access units of an H.264/HEVC track in Annex B, with a delimiter first and the parameter sets before key frames."""
    c = t['config']
    hevc = t['codec'] in (b'hvc1', b'hev1')
    ps = []
    if hevc:
        nls = (c[21] & 3) + 1
        p = 23
        for _ in range(c[22]):
            n = struct.unpack('>H', c[p + 1:p + 3])[0]
            p += 3
            for _ in range(n):
                k = struct.unpack('>H', c[p:p + 2])[0]
                ps.append(c[p + 2:p + 2 + k])
                p += 2 + k
        aud = b'\x00\x00\x00\x01\x46\x01\x50'
    else:
        nls = (c[4] & 3) + 1
        p = 6
        for _ in range(c[5] & 31):
            k = struct.unpack('>H', c[p:p + 2])[0]
            ps.append(c[p + 2:p + 2 + k])
            p += 2 + k
        for _ in range(c[p]):
            k = struct.unpack('>H', c[p + 1:p + 3])[0]
            ps.append(c[p + 3:p + 3 + k])
            p += 2 + k
        aud = b'\x00\x00\x00\x01\x09\xf0'
    ts = t['timescale']
    shift = max([0] + [s['dts'] - s['cts'] for s in t['samples']])  # keep PTS >= DTS
    units = []
    for s in t['samples']:
        raw = d[s['off']:s['off'] + s['size']]
        out = bytearray(aud)
        if s['key']:
            for n in ps:
                out += b'\x00\x00\x00\x01' + n
        i = 0
        while i + nls <= len(raw):
            k = int.from_bytes(raw[i:i + nls], 'big')
            nal = raw[i + nls:i + nls + k]
            i += nls + k
            typ = nal[0] >> 1 & 63 if hevc else nal[0] & 31
            if typ in ((32, 33, 34, 35) if hevc else (7, 8, 9)):
                continue  # ours go first
            out += b'\x00\x00\x00\x01' + nal
        pts = pts_start + (s['cts'] + shift) * 90000 // ts
        dts = pts_start + s['dts'] * 90000 // ts
        units.append(dict(data=bytes(out), pts=pts, dts=dts, key=s['key']))
    return (0x24 if hevc else 0x1b), units

def mp4v_video(d, t, pts_start):
    """MPEG-4 Part 2 (stream type 0x10): a VOP to a PES packet, the headers (the decoder specific info) before each
    key frame."""
    dsi = asc_from_esds(t['config'])
    ts = t['timescale']
    shift = max([0] + [s['dts'] - s['cts'] for s in t['samples']])
    units = []
    for s in t['samples']:
        raw = d[s['off']:s['off'] + s['size']]
        pts = pts_start + (s['cts'] + shift) * 90000 // ts
        dts = pts_start + s['dts'] * 90000 // ts
        units.append(dict(data=(dsi if s['key'] else b'') + raw, pts=pts, dts=dts, key=s['key']))
    return 0x10, units

def mpeg_video(path, pts_start):
    """Pictures of a raw MPEG-1/2 video stream (two field pictures go in one unit), timed from temporal_reference."""
    d = open(path, 'rb').read()
    rates = [(30, 1), (24000, 1001), (24, 1), (25, 1), (30000, 1001), (30, 1), (50, 1), (60000, 1001), (60, 1)]
    codes = []
    i = d.find(b'\x00\x00\x01')
    while i >= 0:
        codes.append(i)
        i = d.find(b'\x00\x00\x01', i + 3)
    seq = d.find(b'\x00\x00\x01\xb3')
    frc = d[seq + 7] & 15
    num, den = rates[frc if 1 <= frc <= 8 else 0]
    mpeg2 = d.find(b'\x00\x00\x01\xb5') >= 0
    # units: from the headers before a picture to the next header after it
    pics = []  # (start, end, temporal_reference, structure, type)
    start, pic = None, None
    for i in codes + [len(d)]:
        code = d[i + 3] if i < len(d) else 0xb7
        if start is None:
            start = i
        if code in (0xb3, 0xb8, 0x00, 0xb7) and pic is not None:
            pics.append((start, i) + tuple(pic))
            start, pic = i, None
        if i < len(d) and code == 0x00:
            pic = [(d[i + 4] << 2 | d[i + 5] >> 6), 3, d[i + 5] >> 3 & 7]
        elif i < len(d) and code == 0xb5 and pic is not None and d[i + 4] >> 4 == 8:
            pic[1] = d[i + 6] & 3
    # the GOPs: display index = frames before the GOP + temporal_reference
    units, frames_before, frames_in_gop, decoded = [], 0, 0, 0
    k = 0
    while k < len(pics):
        s, e, tr, structure, ptype = pics[k]
        if d.find(b'\x00\x00\x01\xb8', s, e) >= 0:  # temporal_reference counts from the GOP header
            frames_before += frames_in_gop
            frames_in_gop = 0
        if structure != 3 and k + 1 < len(pics) and pics[k + 1][2] == tr and pics[k + 1][3] != 3:
            e = pics[k + 1][1]  # the second field with the first
            k += 1
        k += 1
        frames_in_gop = max(frames_in_gop, tr + 1)
        disp = frames_before + tr
        pts = pts_start + (disp + 1) * 90000 * den // num
        dts = pts_start + decoded * 90000 * den // num
        decoded += 1
        units.append(dict(data=d[s:e], pts=pts, dts=dts, key=ptype == 1))
    return (0x02 if mpeg2 else 0x01), units

def audio_units(d, t, pts_start):
    codec = t['codec']
    ts = t['timescale']
    units = []
    if codec == b'mp4a':
        asc = asc_from_esds(t['config'])
        aot, sfi, ch = asc[0] >> 3, (asc[0] & 7) << 1 | asc[1] >> 7, asc[1] >> 3 & 15
    for s in t['samples']:
        raw = d[s['off']:s['off'] + s['size']]
        if codec == b'mp4a':
            n = len(raw) + 7
            raw = bytes([0xff, 0xf1, (aot - 1) << 6 | sfi << 2 | ch >> 2, (ch & 3) << 6 | n >> 11, n >> 3 & 0xff,
                         (n & 7) << 5 | 0x1f, 0xfc]) + raw
        units.append(dict(data=raw, pts=pts_start + s['cts'] * 90000 // ts, dts=None))
    kind = {b'mp4a': 'aac', b'ac-3': 'ac3', b'ec-3': 'eac3', b'.mp3': 'mp3'}[codec]
    return kind, units

def lpcm_units(duration, pts_start):
    """Blu-ray LPCM, 5 ms to a unit: a tone in each channel, an octave apart."""
    units = []
    for i in range(duration * 200 // 90000):
        pcm = b''.join(struct.pack('>hh', int(9000 * math.sin(k * 0.0314)), int(9000 * math.sin(k * 0.0628)))
                       for k in range(i * 240, (i + 1) * 240))
        units.append(dict(data=struct.pack('>HBB', len(pcm), 3 << 4 | 1, 1 << 6) + pcm, pts=pts_start + i * 450, dts=None))
    return 'lpcm', units

def dts_units(path, pts_start):
    """Each core frame of a raw stream, by its header's sizes."""
    d = open(path, 'rb').read()
    units, p, at = [], 0, 0
    while p + 12 <= len(d):
        v = int.from_bytes(d[p + 4:p + 8], 'big')
        samples = ((v >> 18) & 0x7f) + 1 << 5
        size = ((v >> 4) & 0x3fff) + 1
        units.append(dict(data=d[p:p + size], pts=pts_start + at * 90000 // 48000, dts=None))
        at += samples
        p += size
    return 'dts', units

# ---------------------------------------------------------------- main
def pgs_units(path, pts_start):
    """A .sup's segments: ("PG", PTS, DTS, the segment) each."""
    d, units, at = open(path, 'rb').read(), [], 0
    while at + 13 <= len(d) and d[at:at + 2] == b'PG':
        pts = struct.unpack('>I', d[at + 2:at + 6])[0]
        n = d[at + 11] << 8 | d[at + 12]
        units.append({'pts': pts_start + pts, 'data': d[at + 10:at + 13 + n]})
        at += 13 + n
    return units


def main():
    a = sys.argv[1:]
    if len(a) < 2:
        sys.exit(__doc__)
    src, dst = a[0], a[1]
    opt = lambda name: name in a
    val = lambda name, default: a[a.index(name) + 1] if name in a else default
    pts_start = int(val('--pts-start', 900000))
    video, audio = None, None
    head = open(src, 'rb').read(1024)
    zeros = len(head) - len(head.lstrip(b'\x00'))
    if zeros >= 2 and head[zeros:zeros + 2] == b'\x01\xb3':  # an MPEG video stream: a sequence header first
        if not opt('--audio-only'):
            video = mpeg_video(src, pts_start)
        audio_src = val('--audio', None)
    else:
        audio_src = val('--audio', src)
        if not opt('--audio-only'):
            d, tracks = mp4_tracks(src)
            vt = next((t for t in tracks if t['handler'] == b'vide'), None)
            if vt:
                video = (mp4v_video if vt['codec'] == b'mp4v' else nal_video)(d, vt, pts_start)
    if opt('--dts'):
        audio = dts_units(val('--dts', None), pts_start)
    elif opt('--lpcm'):
        audio = lpcm_units(max(u['pts'] for u in video[1]) - pts_start, pts_start)
    elif audio_src and not opt('--video-only'):
        d, tracks = mp4_tracks(audio_src)
        at = next((t for t in tracks if t['handler'] == b'soun'), None)
        if at:
            audio = audio_units(d, at, pts_start)

    m = Muxer(opt('--m2ts'))
    hdmv = b'\x05\x04HDMV' if opt('--m2ts') else b''
    streams = []
    if video:
        streams.append((video[0], VIDEO_PID, b''))
    if audio:
        kind = audio[0]
        if kind in ('ac3', 'eac3') and opt('--dvb'):
            streams.append((0x06, AUDIO_PID, b'\x6a\x01\x00' if kind == 'ac3' else b'\x7a\x01\x00'))
        else:
            types = {'aac': 0x0f, 'mp3': 0x03, 'ac3': 0x81, 'eac3': 0x84 if opt('--m2ts') else 0x87, 'lpcm': 0x80, 'dts': 0x82}
            streams.append((types[kind], AUDIO_PID, b''))
    subs = pgs_units(val('--pgs', None), pts_start) if opt('--pgs') else []
    if subs:
        streams.append((0x90, PGS_PID, b'\x0a\x04eng\x00'))
    pcr_pid = VIDEO_PID if video else AUDIO_PID
    programs = [(1, PMT_PID)]
    if opt('--radio-first'):
        programs.insert(0, (2, RADIO_PMT_PID))
    pat = section(0, 1, b''.join(struct.pack('>HH', n, 0xe000 | pid) for n, pid in [(0, 0x10)] + programs))
    pmt = section(2, 1, struct.pack('>HH', 0xe000 | pcr_pid, 0xf000 | len(hdmv)) + hdmv + b''.join(
        bytes([typ]) + struct.pack('>HH', 0xe000 | pid, 0xf000 | len(desc)) + desc for typ, pid, desc in streams))
    radio = section(2, 2, struct.pack('>HH', 0xe000 | RADIO_PID, 0xf000) + bytes([0x03]) + struct.pack('>HH', 0xe000 | RADIO_PID, 0xf000))

    # Interleave by decoding time; tables before every video key frame and every 40 audio frames.
    events = []
    if video:
        events += [(u['dts'], 0, k, u) for k, u in enumerate(video[1])]
    if audio:
        events += [(u['pts'], 1, k, u) for k, u in enumerate(audio[1])]
    events += [(u['pts'] - 45000, 2, k, u) for k, u in enumerate(subs)]  # (half a second early)
    events.sort(key=lambda e: (e[0], e[1], e[2]))
    audio_id = 0xbd if audio and audio[0] in ('ac3', 'eac3', 'lpcm', 'dts') else 0xc0
    tables = lambda: [m.psi(0, pat)] + ([m.psi(RADIO_PMT_PID, radio)] if opt('--radio-first') else []) + [m.psi(PMT_PID, pmt)]
    tables()
    for n, (t, kind, k, u) in enumerate(events):
        if (kind == 0 and u['key']) or (not video and k % 40 == 0):
            tables()
        pcr = ((u['dts'] if kind == 0 else t) - 9000) * 300 if kind != 2 and (kind == 0) == bool(video) else None
        if kind == 2:
            m.stream(PGS_PID, pes(0xbd, u['data'], u['pts']))
        elif kind == 0:
            m.stream(VIDEO_PID, pes(0xe0, u['data'], u['pts'], u['dts'] if u['dts'] != u['pts'] else None, False), pcr)
        else:
            m.stream(AUDIO_PID, pes(audio_id, u['data'], u['pts']), pcr)
    out = m.out
    if opt('--damage'):
        size = 192 if opt('--m2ts') else 188
        mid = len(out) // size // 2 * size
        out = out[:mid] + out[mid + 7 * size:]  # seven packets lost
        bad = mid + 40 * size + (4 if opt('--m2ts') else 0)
        out[bad] = 0x00  # a packet out of sync
    open(dst, 'wb').write(out)
    print('%s: %d packets, video %s units, audio %s units' % (dst, len(out) // (192 if opt('--m2ts') else 188),
          len(video[1]) if video else 0, len(audio[1]) if audio else 0))

if __name__ == '__main__':
    main()
