# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""A DVD-Video folder for tests\\run_tests.ps1, made from the tests' DVD-style program streams.

Usage: mkdvd.py OUT_DIR LPCM.vob DTS.vob

LPCM.vob and DTS.vob are the same video with DVD LPCM (sub-stream 0xa0) and DTS (0x88) for sound
(build\\testmedia\\pcm\\dvdv.vob and build\\testmedia\\dts\\dtsv.vob). OUT_DIR gets VIDEO_TS\\ with:

  VIDEO_TS.IFO/.BUP  the video manager: 2 titles, title 1 in title set 1, title 2 in title set 2
  VTS_01_0.IFO/.BUP  title 1: one program chain of 2 cells, 2 chapters (a program a cell): the clip, then the
                     clip again with its clock starting over (an STC discontinuity), 16 s; audio stream 1 LPCM
                     in English (sub-stream 0xa0), stream 2 DTS in German, director's comments (0x89); two
                     subpicture streams (picsubs.py's units, yellow by the chain's palette): French in 0x20,
                     English in 0x21 for the wide picture (0x20 for 4:3), each twice a cell
  VTS_01_1.VOB, VTS_01_2.VOB  the title's VOBs, split in the middle of the first cell
  VTS_02_0.IFO       damaged (its id), so that its backup is read
  VTS_02_0.BUP       title 2: one cell, the clip once, 8 s, DTS only (stream 1 in the stream list, 0x88)
  VTS_02_1.VOB

Every pack is a 2048-byte sector; each cell starts with a navigation pack (system header, PCI, DSI), and one
comes every 15 frames of video. The clip's timestamps are kept, so the second cell has the first's again.
"""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # (also under python -I)
import picsubs

SECTOR = 2048
MUX_RATE = 25200  # 50 bytes/s units: 10.08 Mbit/s
PACK_TICKS = SECTOR * 90000 // (MUX_RATE * 50)


def packets(d):
    """A program stream's packets: start code, position, size."""
    pos = 0
    while pos + 4 <= len(d):
        if d[pos:pos + 3] != b'\0\0\1':
            pos += 1
            continue
        code = d[pos + 3]
        n = 14 + (d[pos + 13] & 7) if code == 0xba else 4 if code == 0xb9 else 6 + (d[pos + 4] << 8 | d[pos + 5])
        yield code, pos, n
        pos += n


def scr_of(h):
    q = h[4:9]
    return (q[0] >> 3 & 7) << 30 | (q[0] & 3) << 28 | q[1] << 20 | (q[2] >> 3) << 15 | (q[2] & 3) << 13 | q[3] << 5 | q[4] >> 3


def ts_bytes(prefix, t):
    return bytes([prefix << 4 | (t >> 29 & 0xe) | 1, t >> 22 & 0xff, (t >> 14 & 0xfe) | 1, t >> 7 & 0xff, (t << 1 & 0xfe) | 1])


def pack_header(scr, stuffing=0):
    base = scr
    b = bytes([0x44 | (base >> 27 & 0x38) | (base >> 28 & 3), base >> 20 & 0xff, 0x04 | (base >> 12 & 0xf8) | (base >> 13 & 3),
               base >> 5 & 0xff, (base << 3 & 0xf8) | 0x04, 0x01,  # SCR extension 0
               MUX_RATE >> 14 & 0xff, MUX_RATE >> 6 & 0xff, (MUX_RATE << 2 & 0xfc) | 3, 0xf8 | stuffing])
    return b'\0\0\1\xba' + b + b'\xff' * stuffing


def pes(sid, payload, pts=None, dts=None):
    if pts is None:
        flags, hdr = 0, b''
    elif dts is None or dts == pts:
        flags, hdr = 0x80, ts_bytes(2, pts)
    else:
        flags, hdr = 0xc0, ts_bytes(3, pts) + ts_bytes(1, dts)
    body = bytes([0x81, flags, len(hdr)]) + hdr + payload
    return b'\0\0\1' + bytes([sid]) + struct.pack('>H', len(body)) + body


def fill(scr, body):
    """One sector: a pack header, the packets, padding."""
    left = SECTOR - 14 - len(body)
    assert left >= 0
    if left == 0:
        return pack_header(scr) + body
    if left < 6:
        return pack_header(scr, left) + body
    return pack_header(scr) + body + b'\0\0\1\xbe' + struct.pack('>H', left - 6) + b'\xff' * (left - 6)


def nav_pack(scr):
    rate = MUX_RATE
    sysh = bytes([0x80 | rate >> 15, rate >> 7 & 0xff, (rate << 1 & 0xfe) | 1, 1 << 2 | 0 << 1 | 0, 0xe1, 0xff])
    sysh += bytes([0xb9, 0xe0, 0xe8, 0xb8, 0xc0, 0x20, 0xbd, 0xe0, 0x3a, 0xbf, 0xe0, 0x02])
    body = b'\0\0\1\xbb' + struct.pack('>H', len(sysh)) + sysh
    body += b'\0\0\1\xbf' + struct.pack('>H', 980) + b'\0' * 980      # PCI (sub-stream 0)
    body += b'\0\0\1\xbf' + struct.pack('>H', 1018) + b'\1' + b'\0' * 1017  # DSI (sub-stream 1)
    assert 14 + len(body) == SECTOR
    return pack_header(scr) + body


def clip_packets(lpcm_vob, dts_vob):
    """The clip's video and the kinds of audio asked for, each packet with its pack's SCR, in clock order.
    Video: ('v', scr, pts, dts, es); audio: ('a', scr, packet bytes)."""
    out = {}
    for path, want in ((lpcm_vob, 'lpcm'), (dts_vob, 'dts')):
        d = open(path, 'rb').read()
        scr, seq, items = 0, 0, []
        for c, p, n in packets(d):
            if c == 0xba:
                scr = scr_of(d[p:p + 14])
            elif c == 0xe0 and want == 'lpcm':
                h = d[p:p + n]
                hl = h[8]
                pts = dts = None
                if h[7] & 0x80:
                    pts = (h[9] >> 1 & 7) << 30 | h[10] << 22 | (h[11] >> 1) << 15 | h[12] << 7 | h[13] >> 1
                    dts = pts
                if h[7] & 0x40:
                    g = h[14:19]
                    dts = (g[0] >> 1 & 7) << 30 | g[1] << 22 | (g[2] >> 1) << 15 | g[3] << 7 | g[4] >> 1
                items.append((scr, seq, ('v', scr, pts, dts, h[9 + hl:])))
            elif c == 0xbd:
                sub = d[p + 9 + d[p + 8]]
                if (want == 'lpcm' and sub == 0xa0) or (want == 'dts' and sub == 0x88):
                    items.append((scr, seq, ('a', scr, d[p:p + n])))
            seq += 1
        out[want] = items
    return out


def resub(item, sub):
    """An audio packet sent as another sub-stream."""
    s, q, it = item
    pk = bytearray(it[2])
    pk[9 + pk[8]] = sub
    return s, q, ('a', it[1], bytes(pk))


def mux(items, scr0):
    """The packets in sectors, a navigation pack first and then every 15 frames: the sectors and the last
    navigation pack's sector."""
    items = sorted(items, key=lambda x: (x[0], x[1]))
    sectors, scr, frames, last_nav = [], scr0, 0, 0

    def clock(want):
        nonlocal scr
        scr = max(scr + PACK_TICKS, want)
        return scr

    for _, _, it in items:
        if it[0] == 'v':
            if frames % 15 == 0:
                last_nav = len(sectors)
                sectors.append(nav_pack(clock(it[1])))
            frames += 1
            es, first = it[4], True
            while es or first:
                room = SECTOR - 14 - 9 - (10 if first and it[2] is not None and it[3] != it[2] else 5 if first and it[2] is not None else 0)
                piece, es = es[:room], es[room:]
                pk = pes(0xe0, piece, it[2], it[3]) if first else pes(0xe0, piece)
                sectors.append(fill(clock(it[1]), pk))
                first = False
        else:
            sectors.append(fill(clock(it[1]), it[2]))
    return sectors, last_nav


def bcd(v):
    return (v // 10) << 4 | v % 10


def ptime(seconds, frames=0, rate=3):
    return bytes([bcd(seconds // 3600), bcd(seconds // 60 % 60), bcd(seconds % 60), rate << 6 | bcd(frames)])


def pgc(cells, programs, audio_ctl, sub_ctl, total_seconds):
    """A program chain: cells are (category byte, seconds, first, last VOBU start, last, vob id, cell id)."""
    b = bytearray(0xec)
    b[2], b[3] = len(programs), len(cells)
    b[4:8] = ptime(total_seconds)
    for i, c in enumerate(audio_ctl):
        b[0x0c + 2 * i:0x0e + 2 * i] = struct.pack('>H', c)
    for i, c in enumerate(sub_ctl):
        b[0x1c + 4 * i:0x20 + 4 * i] = struct.pack('>I', c)
    for i in range(16):  # the palette (0, Y, Cr, Cb): black, yellow, black, dark grey, then greys
        y, cr, cb = [(16, 128, 128), (210, 146, 16), (16, 128, 128), (80, 128, 128)][i] if i < 4 else (16 + i * 14, 128, 128)
        b[0xa4 + 4 * i:0xa8 + 4 * i] = bytes([0, y, cr, cb])
    pmap = bytes(programs) + (b'\0' if len(programs) & 1 else b'')
    cinfo = b''.join(bytes([cat, 0, 0, 0]) + ptime(sec) + struct.pack('>IIII', first, 0, lv, last)
                     for cat, sec, first, lv, last, _, _ in cells)
    cpos = b''.join(struct.pack('>HBB', vob, 0, cid) for *_, vob, cid in cells)
    struct.pack_into('>HHHH', b, 0xe4, 0, 0xec, 0xec + len(pmap), 0xec + len(pmap) + len(cinfo))
    return bytes(b) + pmap + cinfo + cpos


def sector_pad(b):
    return b + b'\0' * (-len(b) % SECTOR)


def audio_attr(coding, channels, lang, extension, rate_q=0):
    return bytes([coding << 5 | 1 << 2, rate_q << 6 | (channels - 1), ord(lang[0]), ord(lang[1]), 0, extension, 0, 0])


def vts_ifo(titles, audio, subs, vob_sectors):
    """A title set's IFO: titles are (pgc bytes, [(pgcn, pgn), ...]), one chain a title."""
    ifo_sectors = 3
    m = bytearray(SECTOR)
    m[0:12] = b'DVDVIDEO-VTS'
    struct.pack_into('>I', m, 0x0c, ifo_sectors * 2 + vob_sectors - 1)  # the set's last sector (with the backup)
    struct.pack_into('>I', m, 0x1c, ifo_sectors - 1)
    struct.pack_into('>H', m, 0x20, 0x0011)
    struct.pack_into('>I', m, 0x80, 0x3ff)
    struct.pack_into('>IIII', m, 0xc0, 0, ifo_sectors, 1, 2)
    m[0x200:0x202] = bytes([0x4d, 0x00])  # MPEG-2, NTSC, 16:9 (what the attributes would say)
    struct.pack_into('>H', m, 0x202, len(audio))
    for i, a in enumerate(audio):
        m[0x204 + 8 * i:0x20c + 8 * i] = a
    struct.pack_into('>H', m, 0x254, len(subs))
    for i, lang in enumerate(subs):
        m[0x256 + 6 * i:0x25c + 6 * i] = bytes([1, 0, ord(lang[0]), ord(lang[1]), 0, 1])
    # part-of-title table
    ptt_lists = [b''.join(struct.pack('>HH', c, p) for c, p in parts) for _, parts in titles]
    head = 8 + 4 * len(titles)
    offs, at = [], head
    for l in ptt_lists:
        offs.append(at)
        at += len(l)
    ptt = struct.pack('>HHI', len(titles), 0, at - 1) + b''.join(struct.pack('>I', o) for o in offs) + b''.join(ptt_lists)
    # program chain table
    chains = [p for p, _ in titles]
    at = 8 + 8 * len(chains)
    srp = b''
    for i, c in enumerate(chains):
        srp += struct.pack('>II', 0x80000000 | (i + 1) << 24, at)
        at += len(c)
    pgcit = struct.pack('>HHI', len(chains), 0, at - 1) + srp + b''.join(chains)
    ifo = bytes(m) + sector_pad(ptt) + sector_pad(pgcit)
    assert len(ifo) == ifo_sectors * SECTOR
    return ifo


def vmg_ifo(titles, nvts):
    """The video manager: titles are (title set, its title number, chapters, the set's first sector)."""
    m = bytearray(SECTOR)
    m[0:12] = b'DVDVIDEO-VMG'
    struct.pack_into('>I', m, 0x0c, 2 * 2 - 1)
    struct.pack_into('>I', m, 0x1c, 1)
    struct.pack_into('>H', m, 0x20, 0x0011)
    struct.pack_into('>HHB', m, 0x26, 1, 1, 1)
    struct.pack_into('>H', m, 0x3e, nvts)
    struct.pack_into('>I', m, 0x80, 0x4eb)
    struct.pack_into('>I', m, 0x84, 0x400)
    struct.pack_into('>I', m, 0xc4, 1)
    fp = bytearray(0xec)  # first play: no cells (a disc's would jump to a menu or the title)
    m[0x400:0x400 + 0xec] = fp
    tt = b''.join(bytes([0x3c, 1]) + struct.pack('>HHBBI', ch, 0, vts, ttn, first) for vts, ttn, ch, first in titles)
    tt = struct.pack('>HHI', len(titles), 0, 8 + len(tt) - 1) + tt
    return bytes(m) + sector_pad(tt)


SUBPICTURES = {0x20: [(1.0, 3.0, ['Sous-titre DVD, un']), (4.5, 6.5, ['Sous-titre DVD, deux'])],
               0x21: [(1.0, 3.0, ['DVD subtitle one']), (4.5, 6.5, ['DVD subtitle two'])]}


def subpictures(clip):
    """The clip's subpicture units (720x480, the palette's colours 0-3), in packets timed from its first picture."""
    t0 = min(it[2] for _, _, it in clip['lpcm'] if it[0] == 'v' and it[2] is not None)
    items = []
    for sub, events in SUBPICTURES.items():
        for start, stop, lines in events:
            pts = t0 + round(start * 90000)
            unit = picsubs.spu_for(lines, 720, 480, stop - start)
            for k, pk in enumerate(picsubs.spu_packets(unit, sub, pts)):
                scr = pts - 45000
                items.append((scr, 1 << 30 | sub << 8 | k, ('a', scr, pk)))
    return items


def main():
    out, lpcm_vob, dts_vob = sys.argv[1], sys.argv[2], sys.argv[3]
    vt = os.path.join(out, 'VIDEO_TS')
    os.makedirs(vt, exist_ok=True)
    w = lambda name, data: open(os.path.join(vt, name), 'wb').write(data)

    clip = clip_packets(lpcm_vob, dts_vob)
    scr0 = min(i[0] for i in clip['lpcm'])
    both = clip['lpcm'] + [resub(x, 0x89) for x in clip['dts']] + subpictures(clip)
    a, a_nav = mux(both, scr0)
    b, b_nav = mux(both, scr0)  # the clip again, its clock starting over
    vobs = b''.join(a + b)
    split = len(a) * 3 // 5 * SECTOR
    w('VTS_01_1.VOB', vobs[:split])
    w('VTS_01_2.VOB', vobs[split:])
    na = len(a)
    cells = [(0x00, 8, 0, a_nav, na - 1, 1, 1),
             (0x02, 8, na, na + b_nav, na + len(b) - 1, 2, 1)]
    # subpicture streams: French in sub-stream 0x20; English in 0x21 for the wide picture (0x20 for 4:3)
    title1 = pgc(cells, [1, 2], [0x8000 | 0 << 8, 0x8000 | 1 << 8], [0x80000000, 0x80010000], 16)
    ifo1 = vts_ifo([(title1, [(1, 1), (1, 2)])],
                   [audio_attr(4, 2, 'en', 0), audio_attr(6, 6, 'de', 3)], ['fr', 'en'], len(a) + len(b))
    w('VTS_01_0.IFO', ifo1)
    w('VTS_01_0.BUP', ifo1)

    video = [x for x in clip['lpcm'] if x[2][0] == 'v']
    c, c_nav = mux(video + [resub(x, 0x88) for x in clip['dts']], scr0)
    w('VTS_02_1.VOB', b''.join(c))
    title2 = pgc([(0x00, 8, 0, c_nav, len(c) - 1, 1, 1)], [1], [0x8000 | 0 << 8], [], 8)
    ifo2 = vts_ifo([(title2, [(1, 1)])], [audio_attr(6, 6, 'ja', 0)], [], len(c))
    w('VTS_02_0.IFO', b'NOTAVIDEO-VT' + ifo2[12:])
    w('VTS_02_0.BUP', ifo2)

    vts1_sectors = 3 * 2 + len(a) + len(b)
    vmg = vmg_ifo([(1, 1, 2, 4), (2, 1, 1, 4 + vts1_sectors)], 2)
    w('VIDEO_TS.IFO', vmg)
    w('VIDEO_TS.BUP', vmg)
    print('cells: %d + %d sectors (split at %d), title 2 %d sectors' % (len(a), len(b), split // SECTOR, len(c)))


if __name__ == '__main__':
    main()
