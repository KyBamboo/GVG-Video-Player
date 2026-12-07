# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Test files for our PCM readers (tools/pcmprobe): every layout, from one signal.

Each writer lays a known signal out as a container would and returns what a
decoder should output, so a check needs no other decoder. Where Windows reads
the file too, check.py also compares against it.

The signal: a different tone per channel (so that a swapped channel shows),
the full range at both ends, low-level noise that reaches the lowest bits.
"""
import math, struct, zlib
import numpy as np

FULL = {1: 'C', 2: 'L R', 3: 'L R C', 4: 'L R Ls Rs', 5: 'L R C Ls Rs', 6: 'L R C LFE Ls Rs'}


def signal(frames, channels, seed=1):
    """32-bit integers, one column per channel; the first frames hold both extremes."""
    rng = np.random.default_rng(seed)
    t = np.arange(frames)
    out = np.zeros((frames, channels), dtype=np.int64)
    for c in range(channels):
        f = 2 * math.pi * (0.002 + 0.0013 * c)
        tone = 0.6 * np.sin(f * t) * (1 + 0.3 * np.sin(2 * math.pi * 0.00007 * (c + 1) * t)) / 1.3
        noise = rng.integers(-1 << 20, 1 << 20, frames)
        out[:, c] = (tone * 2147483647).astype(np.int64) + noise
        out[:64, c] = np.where((np.arange(64) >> (c % 4 + 1)) & 1, 2147483647, -2147483648)
    return np.clip(out, -2147483648, 2147483647)


def reduce(sig, bits):
    """The signal in `bits` bits: the integers, and what a decoder should output for them."""
    v = sig >> (32 - bits)
    return v, (v / 2.0 ** (bits - 1)).astype(np.float32)


def pack_int(v, bytes_, big=False, unsigned=False, bits=None):
    """Integers (one array, any shape, flattened) in containers of `bytes_`, left-justified."""
    bits = bits or bytes_ * 8
    u = (v.astype(np.int64) << (bytes_ * 8 - bits)) & ((1 << (bytes_ * 8)) - 1)
    if unsigned:
        u ^= 1 << (bytes_ * 8 - 1)
    u = u.reshape(-1)
    b = np.zeros((len(u), bytes_), dtype=np.uint8)
    for k in range(bytes_):
        b[:, bytes_ - 1 - k if big else k] = (u >> (8 * k)) & 255
    return b.tobytes()


def mulaw_expand(code):
    v = ~code & 255
    s = ((v & 15) << 3) + 0x84 << ((v >> 4) & 7)
    return (0x84 - s if v & 0x80 else s - 0x84)


def alaw_expand(code):
    v = code ^ 0x55
    e, m = (v >> 4) & 7, v & 15
    s = (m << 4) + 8 if e == 0 else ((m << 4) + 0x108) << (e - 1)
    return s if v & 0x80 else -s


def g711(sig, law):
    """Codes covering all 256 values in turn, and what they expand to."""
    frames, channels = sig.shape
    codes = (np.arange(frames * channels) * 37 + (sig[:, :].reshape(-1) >> 24)) & 255
    table = np.array([(alaw_expand if law == 'a' else mulaw_expand)(i) for i in range(256)], dtype=np.float32) / 32768
    return codes.astype(np.uint8).tobytes(), table[codes].reshape(frames, channels)


# ---------------------------------------------------------------- RIFF family
PCM_GUID_TAIL = bytes.fromhex('000000001000800000aa00389b71')[2:]


def fmt_chunk(tag, channels, rate, bits, align, extensible=False, valid=None, mask=0, big=False):
    e = '>' if big else '<'
    avg = rate * align
    if extensible:
        guid = struct.pack(e + 'I', tag) + bytes.fromhex('000010008000' '00aa00389b71')
        return struct.pack(e + 'HHIIHHHHI', 0xfffe, channels, rate, avg, align, bits, 22, valid or bits, mask) + guid
    return struct.pack(e + 'HHIIHH', tag, channels, rate, avg, align, bits)


def chunk(name, data, big=False):
    return name + struct.pack('>I' if big else '<I', len(data)) + data + (b'\0' if len(data) & 1 else b'')


def wav(path, fmt, data, big=False, extra_before=b'', extra_after=b'', riff_size=None, data_size=None):
    """A RIFF WAVE file; data_size overrides the size field (as a stream writer leaves it)."""
    body = b'WAVE' + chunk(b'fmt ', fmt, big) + extra_before
    head = b'data' + struct.pack('>I' if big else '<I', len(data) if data_size is None else data_size)
    body += head + data + (b'\0' if len(data) & 1 else b'') + extra_after
    size = len(body) if riff_size is None else riff_size
    with open(path, 'wb') as f:
        f.write((b'RIFX' if big else b'RIFF') + struct.pack('>I' if big else '<I', size) + body)


def rf64(path, fmt, data, form=b'RF64'):
    ds64 = struct.pack('<QQQI', 4 + 8 + 28 + 8 + len(fmt) + 8 + len(data), len(data), len(data) // max(1, 4), 0)
    body = b'WAVE' + chunk(b'ds64', ds64) + chunk(b'fmt ', fmt) + b'data' + struct.pack('<I', 0xffffffff) + data
    with open(path, 'wb') as f:
        f.write(form + struct.pack('<I', 0xffffffff) + body)


W64_TAIL = bytes.fromhex('f3acd3118cd100c04f8edb8a')
W64_RIFF = b'riff' + bytes.fromhex('2e91cf11a5d628db04c10000')
W64_WAVE = b'wave' + W64_TAIL
W64_FMT = b'fmt ' + W64_TAIL
W64_DATA = b'data' + W64_TAIL


def w64(path, fmt, data):
    def ck(guid, d):
        return guid + struct.pack('<Q', 24 + len(d)) + d + bytes(-len(d) & 7)
    body = W64_WAVE + ck(W64_FMT, fmt) + ck(W64_DATA, data)
    with open(path, 'wb') as f:
        f.write(W64_RIFF + struct.pack('<Q', 24 + len(body)) + body)


# ---------------------------------------------------------------- AIFF, AU
def ext80(v):
    e = 16383 + 63
    m = int(v)
    while not m & (1 << 63):
        m <<= 1
        e -= 1
    return struct.pack('>HQ', e, m)


def aiff(path, channels, rate, bits, data, frames, kind=None, name=b'', tags=b''):
    """AIFF, or AIFC with the compression type `kind`; `tags`: chunks to add before the data."""
    comm = struct.pack('>hIh', channels, frames, bits) + ext80(rate)
    if kind:
        comm += kind + bytes([len(name)]) + name + (b'' if len(name) & 1 else b'\0')
    ssnd = struct.pack('>II', 0, 0) + data
    body = (b'AIFC' + chunk(b'FVER', struct.pack('>I', 0xa2805140), True) if kind else b'AIFF')
    body += chunk(b'COMM', comm, True) + tags + chunk(b'SSND', ssnd, True)
    with open(path, 'wb') as f:
        f.write(b'FORM' + struct.pack('>I', len(body)) + body)


def au(path, encoding, channels, rate, data, size=None):
    with open(path, 'wb') as f:
        f.write(b'.snd' + struct.pack('>IIIII', 28, len(data) if size is None else size, encoding, rate, channels) +
                b'\0\0\0\0' + data)


# ---------------------------------------------------------------- MPEG program stream, DVD layout
def ts33(prefix, v):
    return bytes([prefix << 4 | ((v >> 30) & 7) << 1 | 1, (v >> 22) & 255, ((v >> 15) & 127) << 1 | 1, (v >> 7) & 255,
                  (v & 127) << 1 | 1])


def pack_header(scr):
    b = bytes([0x44 | ((scr >> 30) & 7) << 3 | ((scr >> 28) & 3), (scr >> 20) & 255,
               ((scr >> 15) & 31) << 3 | 4 | ((scr >> 13) & 3), (scr >> 5) & 255, (scr & 31) << 3 | 4, 1,
               0x01, 0x89, 0xc3, 0xf8])
    return b'\0\0\1\xba' + b


def pes(stream_id, payload, pts=None):
    opt = ts33(2, pts) if pts is not None else b''
    h = bytes([0x81, 0x80 if pts is not None else 0, len(opt)]) + opt
    return b'\0\0\1' + bytes([stream_id]) + struct.pack('>H', len(h) + len(payload)) + h + payload


def dvd_group(v, bits):
    """One group of two frames per channel laid out as DVD-Video has it (v: frames x channels, frames even)."""
    frames, channels = v.shape
    if bits == 16:
        return pack_int(v, 2, big=True)
    msb = pack_int(v >> (bits - 16), 2, big=True)
    flat = v.reshape(-1)
    n = len(flat) // (2 * channels)
    per_group = 2 * channels
    msb_a = np.frombuffer(msb, dtype=np.uint8).reshape(n, per_group * 2)
    if bits == 24:
        low = (flat & 255).astype(np.uint8).reshape(n, per_group)
    else:
        nib = (flat & 15).astype(np.uint8).reshape(n, per_group)
        low = ((nib[:, 0::2] << 4) | nib[:, 1::2]).astype(np.uint8)
    return np.concatenate([msb_a, low], axis=1).tobytes()


DVD_RATES = {48000: 0, 96000: 1, 44100: 2, 32000: 3}
DVD_BITS = {16: 0, 20: 1, 24: 2}


def dvd_group_bytes(channels, bits):
    return channels * 4 if bits == 16 else channels * (5 if bits == 20 else 6)


def dvd_lpcm_ps(path, sig, rate, bits, sub=0xa0, packet=2000, video=False, pts0=90000, other=False, ac3_first=None):
    """A program stream with DVD-Video LPCM in private stream 1. Returns the expected output."""
    channels = sig.shape[1]
    frames = sig.shape[0] & ~1
    v, want = reduce(sig[:frames], bits)
    data = dvd_group(v, bits)
    group = dvd_group_bytes(channels, bits)
    per = packet // group * group
    out = bytearray()
    scr, fn, frames_done = pts0 - 9000, 0, 0
    bytes_per_frame = group // 2
    for at in range(0, len(data), per):
        piece = data[at:at + per]
        out += pack_header(scr)
        if at == 0:
            sysh = b'\0\0\1\xbb' + struct.pack('>H', 12) + bytes.fromhex('8089c304e1 7fb9e0e8 b8c000')[:12]
            out += sysh[:6 + 12]
        hdr = bytes([sub, 1, 0, 4, fn & 31, DVD_BITS[bits] << 6 | DVD_RATES[rate] << 4 | (channels - 1), 0x80])
        pts = pts0 + frames_done * 90000 // rate
        out += pes(0xbd, hdr + piece, pts)
        if other and at % (per * 4) == 0:  # another sub-stream: must not get mixed in
            out += pes(0xbd, bytes([sub + 1, 1, 0, 4, 0, 0x01, 0x80]) + bytes(400), pts)
        frames_done += len(piece) // bytes_per_frame
        scr = pts0 - 9000 + frames_done * 90000 // rate
        fn += 1
    out += b'\0\0\1\xb9'
    with open(path, 'wb') as f:
        f.write(out)
    return want


# ---------------------------------------------------------------- MPEG transport stream, Blu-ray layout
def crc32_mpeg(d):
    crc = 0xffffffff
    for b in d:
        crc ^= b << 24
        for _ in range(8):
            crc = (crc << 1) ^ 0x04c11db7 if crc & 0x80000000 else crc << 1
            crc &= 0xffffffff
    return crc


def section(table, ext, body):
    s = bytes([table]) + struct.pack('>H', 0xb000 | (5 + len(body) + 4)) + struct.pack('>H', ext) + bytes([0xc1, 0, 0]) + body
    return s + struct.pack('>I', crc32_mpeg(s))


class TsMux:
    def __init__(self, tp_extra=True):
        self.out = bytearray()
        self.cc = {}
        self.extra = tp_extra
        self.clock = 0

    def packet(self, pid, payload, start=False, pcr=None):
        cc = self.cc.get(pid, 0)
        self.cc[pid] = (cc + 1) & 15
        head = bytes([0x47, (0x40 if start else 0) | pid >> 8, pid & 255])
        room = 184
        af = b''
        if pcr is not None or len(payload) < 184:
            field = b''
            if pcr is not None:
                field = bytes([(pcr >> 25) & 255, (pcr >> 17) & 255, (pcr >> 9) & 255, (pcr >> 1) & 255,
                               (pcr & 1) << 7 | 0x7e, 0])
            need = 2 + len(field)
            take = min(len(payload), 184 - need)
            stuffing = 184 - need - take
            af = bytes([1 + len(field) + stuffing, 0x10 if pcr is not None else 0]) + field + b'\xff' * stuffing
            room = take
        else:
            take = 184
        pkt = head + bytes([(0x30 if af else 0x10) | cc]) + af + payload[:take]
        assert len(pkt) == 188
        if self.extra:
            self.out += struct.pack('>I', self.clock & 0x3fffffff)
        self.out += pkt
        return payload[take:]

    def psi(self, pid, sec):
        self.packet(pid, b'\0' + sec + b'\xff' * (183 - len(sec)), True)

    def pes(self, pid, data, pts, pcr=None):
        rest = pes(0xbd, data, pts)
        first = True
        while rest:
            rest = self.packet(pid, rest, first, pcr if first else None)
            first = False


def pat_pmt(mux, stream_type, hdmv=True, pid=0x1100):
    mux.psi(0, section(0, 1, struct.pack('>HH', 1, 0xe000 | 0x100)))
    info = bytes([5, 4]) + b'HDMV' if hdmv else b''
    body = struct.pack('>HH', 0xe000 | pid, 0xf000 | len(info)) + info
    body += bytes([stream_type]) + struct.pack('>HH', 0xe000 | pid, 0xf000)
    mux.psi(0x100, section(2, 1, body))


# channel code -> (channels, stored channels, stored names, the order written from WAVE order)
BD_LAYOUTS = {
    1: (1, 2, [0]),
    3: (2, 2, [0, 1]),
    4: (3, 4, [0, 1, 2]),
    5: (3, 4, [0, 1, 2]),
    6: (4, 4, [0, 1, 2, 3]),
    7: (4, 4, [0, 1, 2, 3]),
    8: (5, 6, [0, 1, 2, 3, 4]),
    9: (6, 6, [0, 1, 2, 4, 5, 3]),         # out: L R C LFE Ls Rs; stored: L R C Ls Rs LFE
    10: (7, 8, [0, 1, 2, 5, 3, 4, 6]),     # out: L R C Bl Br Sl Sr; stored: L R C Sl Bl Br Sr
    11: (8, 8, [0, 1, 2, 6, 4, 5, 7, 3]),  # out: L R C LFE Bl Br Sl Sr; stored: L R C Sl Bl Br Sr LFE
}
BD_RATES = {48000: 1, 96000: 4, 192000: 5}
BD_BITS = {16: 1, 20: 2, 24: 3}


def bd_lpcm_ts(path, sig, rate, bits, code, hdmv=True):
    """A BDAV transport stream with Blu-ray LPCM, stream type 0x80. Returns the expected output."""
    channels, stored, order = BD_LAYOUTS[code]
    assert sig.shape[1] == channels
    v, want = reduce(sig, bits)
    bytes_ = 2 if bits == 16 else 3
    s = np.zeros((v.shape[0], stored), dtype=np.int64)
    for k, c in enumerate(order):
        s[:, k] = v[:, c]
    data = pack_int(s, bytes_, big=True, bits=bits)
    frame_bytes = stored * bytes_
    per = rate // 200  # 5 ms
    au = per * frame_bytes
    head = struct.pack('>H', au) + bytes([code << 4 | BD_RATES[rate], BD_BITS[bits] << 6])
    mux = TsMux()
    pat_pmt(mux, 0x80, hdmv)
    pts0 = 90000
    n = v.shape[0] // per
    for i in range(n):
        pts = pts0 + i * per * 90000 // rate
        mux.clock = pts * 300
        if i % 40 == 0 and i:
            pat_pmt(mux, 0x80, hdmv)
        mux.pes(0x1100, head + data[i * au:(i + 1) * au], pts, pcr=(pts - 9000) if i % 8 == 0 else None)
    with open(path, 'wb') as f:
        f.write(mux.out)
    return want[:n * per]


# ---------------------------------------------------------------- Matroska
def vint_size(n):
    return struct.pack('>Q', n | 1 << 56)


def el(idb, data):
    return idb + vint_size(len(data)) + data


def euint(idb, v):
    n = max(1, (v.bit_length() + 7) // 8)
    return el(idb, v.to_bytes(n, 'big'))


def mka(path, codec, data, channels, rate, bits, frame_bytes, priv=None, block_frames=1024):
    ebml = el(b'\x1a\x45\xdf\xa3', el(b'\x42\x82', b'matroska') + euint(b'\x42\x87', 4) + euint(b'\x42\x85', 2))
    audio = el(b'\xb5', struct.pack('>d', rate)) + euint(b'\x9f', channels) + euint(b'\x62\x64', bits)
    track = euint(b'\xd7', 1) + euint(b'\x73\xc5', 1) + euint(b'\x83', 2) + el(b'\x86', codec) + el(b'\xe1', audio)
    if priv:
        track += el(b'\x63\xa2', priv)
    tracks = el(b'\x16\x54\xae\x6b', el(b'\xae', track))
    frames = len(data) // frame_bytes
    info = el(b'\x15\x49\xa9\x66', euint(b'\x2a\xd7\xb1', 1000000) + el(b'\x44\x89', struct.pack('>d', frames * 1000 / rate)))
    clusters = b''
    per = block_frames * frame_bytes
    for at in range(0, len(data), per * 8):
        t0 = (at // frame_bytes) * 1000 // rate
        c = euint(b'\xe7', t0)
        for b in range(at, min(at + 8 * per, len(data)), per):
            t = (b // frame_bytes) * 1000 // rate
            c += el(b'\xa3', b'\x81' + struct.pack('>h', t - t0) + b'\x80' + data[b:b + per])
        clusters += el(b'\x1f\x43\xb6\x75', c)
    segment = el(b'\x18\x53\x80\x67', info + tracks + clusters)
    with open(path, 'wb') as f:
        f.write(ebml + segment)


# ---------------------------------------------------------------- MP4 / QuickTime
def box(kind, *parts):
    body = b''.join(parts)
    return struct.pack('>I4s', 8 + len(body), kind) + body


def full(kind, version, flags, *parts):
    return box(kind, struct.pack('>I', version << 24 | flags), *parts)


def mov(path, fourcc, data, channels, rate, frame_bytes, bits, version=0, extra=b'', qt=True, chunk_frames=4096,
        stsz_one=False, flags=0):
    """A one-track file. version 0, 1 or 2 is the QuickTime sound description's."""
    frames = len(data) // frame_bytes
    common = bytes(6) + struct.pack('>H', 1) + struct.pack('>HH', version, 0) + bytes(4)
    if version == 2:
        entry = common + struct.pack('>HHHHI', 3, 16, 0xfffe, 0, 0x00010000) + struct.pack(
            '>IdIIIIII', 72, float(rate), channels, 0x7f000000, bits, flags, frame_bytes, 1)
    else:
        entry = common + struct.pack('>HHHHI', channels, bits, 0, 0, rate << 16)
        if version == 1:
            entry += struct.pack('>IIII', 1, frame_bytes // channels, frame_bytes, frame_bytes // channels)
    sd = box(fourcc, entry, extra)
    size = 1 if stsz_one else frame_bytes
    chunks = list(range(0, frames, chunk_frames))
    n_full = len(data) // (chunk_frames * frame_bytes)
    stsc = [(1, chunk_frames, 1)]
    if frames % chunk_frames:
        stsc.append((len(chunks), frames % chunk_frames, 1))

    def moov(off):
        stco = [off + c * frame_bytes for c in chunks]
        stbl = box(b'stbl', full(b'stsd', 0, 0, struct.pack('>I', 1), sd),
                   full(b'stts', 0, 0, struct.pack('>III', 1, frames, 1)),
                   full(b'stsc', 0, 0, struct.pack('>I', len(stsc)), *[struct.pack('>III', *e) for e in stsc]),
                   full(b'stsz', 0, 0, struct.pack('>II', size, frames)),
                   full(b'stco', 0, 0, struct.pack('>I', len(stco)), *[struct.pack('>I', o) for o in stco]))
        minf = box(b'minf', full(b'smhd', 0, 0, bytes(4)),
                   box(b'dinf', full(b'dref', 0, 0, struct.pack('>I', 1), full(b'url ', 0, 1))), stbl)
        mdia = box(b'mdia', full(b'mdhd', 0, 0, struct.pack('>IIII', 0, 0, rate, frames), struct.pack('>HH', 0x55c4, 0)),
                   full(b'hdlr', 0, 0, bytes(4), b'soun', bytes(12), b'sound\0'), minf)
        mat = struct.pack('>9I', 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000)
        tkhd = full(b'tkhd', 0, 7, struct.pack('>IIIII', 0, 0, 1, 0, frames * 1000 // rate), bytes(8),
                    struct.pack('>HHHH', 0, 0, 0x100, 0), mat, bytes(8))
        mvhd = full(b'mvhd', 0, 0, struct.pack('>IIII', 0, 0, 1000, frames * 1000 // rate),
                    struct.pack('>IH', 0x10000, 0x100), bytes(10), mat, bytes(24), struct.pack('>I', 2))
        return box(b'moov', mvhd, box(b'trak', tkhd, mdia))

    ftyp = box(b'ftyp', b'qt  ' if qt else b'isom', struct.pack('>I', 0x200), b'qt  ' if qt else b'isom')
    head = len(ftyp) + len(moov(0)) + 8
    with open(path, 'wb') as f:
        f.write(ftyp + moov(head) + box(b'mdat', data))


# ---------------------------------------------------------------- ASF
def guid(s):
    p = s.split('-')
    return struct.pack('<IHH', int(p[0], 16), int(p[1], 16), int(p[2], 16)) + bytes.fromhex(p[3] + p[4])


G_HEADER = guid('75B22630-668E-11CF-A6D9-00AA0062CE6C')
G_FILE = guid('8CABDCA1-A947-11CF-8EE4-00C00C205365')
G_STREAM = guid('B7DC0791-A9B7-11CF-8EE6-00C00C205365')
G_AUDIO = guid('F8699E40-5B4D-11CF-A8FD-00805F5C442B')
G_NOERR = guid('20FB5700-5B55-11CF-A8FD-00805F5C442B')
G_HEXT = guid('5FBF03B5-A92E-11CF-8EE3-00C00C205365')
G_R1 = guid('ABD3D211-A9BA-11CF-8EE6-00C00C205365')
G_DATA = guid('75B22636-668E-11CF-A6D9-00AA0062CE6C')


def asf(path, wfx, data, frame_bytes, rate, packet=4096, per_frames=512):
    """One audio stream, one media object per payload, 8-bit lengths and fixed packets."""
    per = per_frames * frame_bytes
    assert per + 64 < packet
    frames = len(data) // frame_bytes
    preroll = 0
    pkts = []
    send = 0
    for i, at in enumerate(range(0, len(data), per)):
        piece = data[at:at + per]
        t_ms = (at // frame_bytes) * 1000 // rate
        # error correction: none; length type: no multiple payloads, packet size implied, sequence none, padding 16-bit
        flags = 0x10  # padding length is a WORD
        prop = 0x5d  # replicated: byte, offset: dword, object: byte (ids as the ASF defaults)
        pad = packet - (1 + 1 + 2 + 4 + 2 + 1 + 1 + 4 + 1 + 8 + len(piece))
        p = bytes([flags, prop]) + struct.pack('<HIH', pad, t_ms, 0)
        p += bytes([0x81, i & 255]) + struct.pack('<I', 0) + bytes([8]) + struct.pack('<II', len(piece), t_ms) + piece
        p += bytes(pad)
        assert len(p) == packet
        pkts.append(p)
    dur = frames * 10000000 // rate
    fp = bytes(16) + struct.pack('<QQQQQQQIIII', 0, 0, len(pkts), dur, dur, preroll, 2, packet, packet, 0, 0)[:]
    fp = bytes(16) + struct.pack('<QQQQQQIIII', 0, 0, len(pkts), dur, dur, preroll, 2, packet, packet,
                                 rate * frame_bytes * 8)
    def obj(g, d):
        return g + struct.pack('<Q', 24 + len(d)) + d
    sp = G_AUDIO + G_NOERR + struct.pack('<QIIH', 0, len(wfx), 0, 1) + bytes(4) + wfx
    hext = G_R1 + struct.pack('<HI', 6, 0)
    objs = obj(G_FILE, fp) + obj(G_STREAM, sp) + obj(G_HEXT, hext)
    header = G_HEADER + struct.pack('<QIBB', 30 + len(objs), 3, 1, 2) + objs
    dat = G_DATA + struct.pack('<Q', 50 + packet * len(pkts)) + bytes(16) + struct.pack('<QH', len(pkts), 0x101)
    with open(path, 'wb') as f:
        f.write(header + dat + b''.join(pkts))
