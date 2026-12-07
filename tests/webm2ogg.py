# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Remux the Vorbis or Opus track of a WebM/Matroska file into Ogg (test tool).

Granule positions follow each codec's rules. Vorbis: each packet ends
(previous block + this block) / 4 samples after the previous one, the first
packet ending at 0; block sizes come from the identification header and the
setup header's modes, which this parses (skipping codebooks, floors,
residues and mappings). Opus: packets are counted in 48 kHz samples from
their table of contents, from 0, and the last block's DiscardPadding trims
the end (RFC 7845).
Usage: webm2ogg.py IN.webm OUT.ogg
"""
import struct, sys, zlib

# ---------------------------------------------------------------- Matroska
def vint(d, i, keep_marker=False):
    b = d[i]
    n = 1
    while n <= 8 and not (b & (0x80 >> (n - 1))):
        n += 1
    v = b if keep_marker else b & ((0x80 >> (n - 1)) - 1)
    for k in range(1, n):
        v = (v << 8) | d[i + k]
    return v, n

def elements(d, start, end):
    i = start
    while i < end:
        eid, n1 = vint(d, i, True)
        size, n2 = vint(d, i + n1)
        if size == (1 << (7 * n2)) - 1:  # unknown size
            size = end - (i + n1 + n2)
        yield eid, i + n1 + n2, size
        i += n1 + n2 + size

MASTER = {0x18538067, 0x1654AE6B, 0xAE, 0x1F43B675, 0xA0, 0xE1}

def walk(d, start, end, out):
    for eid, pos, size in elements(d, start, end):
        out.append((eid, pos, size))
        if eid in MASTER:
            walk(d, pos, min(pos + size, end), out)

def xiph_sizes(d, i, count):
    sizes = []
    for _ in range(count):
        s = 0
        while True:
            b = d[i]; i += 1
            s += b
            if b != 255:
                break
        sizes.append(s)
    return sizes, i

def block_frames(d, pos, size, track):
    num, n = vint(d, pos)
    if num != track:
        return []
    flags = d[pos + n + 2]
    i = pos + n + 3
    end = pos + size
    lacing = (flags >> 1) & 3
    if lacing == 0:
        return [d[i:end]]
    count = d[i] + 1; i += 1
    if lacing == 1:
        sizes, i = xiph_sizes(d, i, count - 1)
    elif lacing == 3:
        first, k = vint(d, i); i += k
        sizes = [first]
        for _ in range(count - 2):
            v, k = vint(d, i); i += k
            v -= (1 << (7 * k - 1)) - 1  # signed
            sizes.append(sizes[-1] + v)
    else:
        sizes = [(end - i) // count] * (count - 1)
    sizes.append(end - i - sum(sizes))
    frames = []
    for s in sizes:
        frames.append(d[i:i + s]); i += s
    return frames

# ---------------------------------------------------------------- Vorbis setup
class Bits:
    def __init__(self, d):
        self.d = d; self.pos = 0
    def get(self, n):
        v = 0
        for k in range(n):
            byte = self.d[self.pos >> 3]
            v |= ((byte >> (self.pos & 7)) & 1) << k
            self.pos += 1
        return v

def ilog(x):
    return x.bit_length() if x > 0 else 0

def lookup1(entries, dims):
    v = 1
    while (v + 1) ** dims <= entries:
        v += 1
    return v

def mode_blockflags(setup, channels):
    b = Bits(setup); b.pos = 56
    for _ in range(b.get(8) + 1):  # codebooks
        assert b.get(24) == 0x564342
        dims = b.get(16); entries = b.get(24)
        if not b.get(1):
            sparse = b.get(1)
            for _ in range(entries):
                if not sparse or b.get(1):
                    b.get(5)
        else:
            cur = 0; b.get(5)
            while cur < entries:
                cur += b.get(ilog(entries - cur))
        t = b.get(4)
        if t in (1, 2):
            b.get(32); b.get(32)
            vb = b.get(4) + 1; b.get(1)
            n = lookup1(entries, dims) if t == 1 else entries * dims
            b.pos += n * vb
    for _ in range(b.get(6) + 1):
        b.get(16)
    for _ in range(b.get(6) + 1):  # floors
        t = b.get(16)
        if t == 0:
            b.get(8); b.get(16); b.get(16); b.get(6); b.get(8)
            for _ in range(b.get(4) + 1):
                b.get(8)
        else:
            parts = b.get(5)
            pc = [b.get(4) for _ in range(parts)]
            dims = {}
            for c in range(max(pc) + 1 if pc else 0):
                dims[c] = b.get(3) + 1
                subs = b.get(2)
                if subs:
                    b.get(8)
                for _ in range(1 << subs):
                    b.get(8)
            b.get(2); rb = b.get(4)
            for p in pc:
                b.pos += dims[p] * rb
    for _ in range(b.get(6) + 1):  # residues
        b.get(16); b.get(24); b.get(24); b.get(24)
        classes = b.get(6) + 1; b.get(8)
        casc = []
        for _ in range(classes):
            lo = b.get(3); hi = b.get(5) if b.get(1) else 0
            casc.append(hi * 8 + lo)
        for c in casc:
            b.pos += 8 * bin(c).count('1')
    for _ in range(b.get(6) + 1):  # mappings
        b.get(16)
        submaps = b.get(4) + 1 if b.get(1) else 1
        if b.get(1):
            for _ in range(b.get(8) + 1):
                b.get(ilog(channels - 1)); b.get(ilog(channels - 1))
        b.get(2)
        if submaps > 1:
            b.pos += 4 * channels
        b.pos += 24 * submaps
    flags = []
    for _ in range(b.get(6) + 1):
        flags.append(b.get(1)); b.get(16); b.get(16); b.get(8)
    assert b.get(1) == 1, 'setup parse went wrong'
    return flags

# ---------------------------------------------------------------- Ogg
CRC = []
for i in range(256):
    c = i << 24
    for _ in range(8):
        c = ((c << 1) ^ 0x04c11db7) if c & 0x80000000 else c << 1
    CRC.append(c & 0xffffffff)

def ogg_crc(p):
    c = 0
    for x in p:
        c = ((c << 8) & 0xffffffff) ^ CRC[(c >> 24) ^ x]
    return c

def page(packets, granule, seq, flags, serial=0x12345678):
    lacing = b''
    body = b''
    for p in packets:
        n = len(p)
        lacing += b'\xff' * (n // 255) + bytes([n % 255])
        body += p
    assert len(lacing) <= 255
    head = struct.pack('<4sBBqIIIB', b'OggS', 0, flags, granule, serial, seq, 0, len(lacing)) + lacing
    data = bytearray(head + body)
    struct.pack_into('<I', data, 22, ogg_crc(data))
    return bytes(data)

def opus_samples(p):
    toc = p[0]
    if toc & 0x80:
        fs = 120 << ((toc >> 3) & 3)
    elif (toc & 0x60) == 0x60:
        fs = 960 if toc & 8 else 480
    else:
        s = (toc >> 3) & 3
        fs = 2880 if s == 3 else 480 << s
    c = toc & 3
    n = 1 if c == 0 else 2 if c < 3 else p[1] & 63
    return fs * n

def opus(d, els, track, head):
    frames = []
    discard = 0
    for eid, pos, size in els:
        if eid in (0xA3, 0xA1):
            frames += block_frames(d, pos, size, track)
        elif eid == 0x75A2:  # DiscardPadding, ns, of the enclosing block group
            v = int.from_bytes(d[pos:pos + size], 'big', signed=True)
            discard = v * 48000 // 1000000000
    tags = b'OpusTags' + struct.pack('<I', 7) + b'webm2og' + struct.pack('<I', 0)
    out = [page([head], 0, 0, 2), page([tags], 0, 1, 0)]
    seq = 2; granule = 0; pend = []; plen = 0
    for k, f in enumerate(frames):
        if not f:
            continue
        granule += opus_samples(f)
        pend.append(f); plen += len(f)
        last = k == len(frames) - 1
        if plen > 4000 or len(pend) > 50 or last:
            out.append(page(pend, granule - (discard if last else 0), seq, 4 if last else 0)); seq += 1
            pend = []; plen = 0
    open(sys.argv[2], 'wb').write(b''.join(out))
    print('opus: %d channels, pre-skip %d, %d packets, %d samples, %d discarded at the end' % (
        head[9], head[10] | head[11] << 8, len(frames), granule, discard))

def main():
    d = open(sys.argv[1], 'rb').read()
    els = []
    walk(d, 0, len(d), els)
    track = None; priv = None; codec = None
    cur_num = None; cur_codec = None
    for eid, pos, size in els:
        if eid == 0xAE:
            cur_num = cur_codec = None
        elif eid == 0xD7:
            cur_num = int.from_bytes(d[pos:pos + size], 'big')
        elif eid == 0x86:
            cur_codec = d[pos:pos + size].decode()
        elif eid == 0x63A2 and cur_codec in ('A_VORBIS', 'A_OPUS'):
            priv = d[pos:pos + size]
        if cur_codec in ('A_VORBIS', 'A_OPUS') and cur_num is not None and track is None:
            track = cur_num; codec = cur_codec
    assert track and priv, 'no Vorbis or Opus track'
    if codec == 'A_OPUS':
        return opus(d, els, track, priv)
    count = priv[0] + 1
    sizes, i = xiph_sizes(priv, 1, count - 1)
    heads = []
    for s in sizes:
        heads.append(priv[i:i + s]); i += s
    heads.append(priv[i:])
    ident, comment, setup = heads
    channels = ident[11]
    bs = [1 << (ident[28] & 15), 1 << (ident[28] >> 4)]
    flags = mode_blockflags(setup, channels)
    mode_bits = ilog(len(flags) - 1)

    frames = []
    for eid, pos, size in els:
        if eid in (0xA3, 0xA1):
            frames += block_frames(d, pos, size, track)

    out = [page([ident], 0, 0, 2), page([comment, setup], 0, 1, 0)]
    seq = 2; granule = 0; prev = 0; pend = []; plen = 0
    for k, f in enumerate(frames):
        if not f or f[0] & 1:
            continue
        mode = (f[0] >> 1) & ((1 << mode_bits) - 1)
        cur = bs[flags[mode]]
        if prev:
            granule += (prev + cur) // 4
        prev = cur
        pend.append(f); plen += len(f)
        last = k == len(frames) - 1
        if plen > 4000 or len(pend) > 50 or last:
            out.append(page(pend, granule, seq, 4 if last else 0)); seq += 1
            pend = []; plen = 0
    if pend:
        out.append(page(pend, granule, seq, 4))
    open(sys.argv[2], 'wb').write(b''.join(out))
    print('%d channels, blocks %s, %d modes, %d packets, %d samples' % (channels, bs, len(flags), len(frames), granule))

if __name__ == '__main__':
    main()
