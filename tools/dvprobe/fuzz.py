# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""GVG's DV decoder (build/dvtest.dll) on damaged frames: random bytes, bit flips, runs of zeros or ones, random
headers (system, application ID, the VS pack's signal type), frames cut short, whole random frames; from random 25
Mb/s frames (dvenc.py) and, if build/samples/dv has them, a real DVCPRO HD frame of 1080/50i and one of 720/60p.
The frame ends against a page that can't be read and each output plane (the size the decoder says the frame is,
dt_info) against one that can't be written, so a read past the frame or a write past a plane stops the run (ctypes
raises it as an access violation). Every picture is decoded twice, into planes filled with 00h and with FFh: the
two must come out the same (every sample written, nothing taken from memory left as it was).

    py -3.11 fuzz.py [frames] [seed]"""
import ctypes, os, random, sys
import numpy as np
import dvenc as E, dvlib as D
from c_check import DLL

DLL.dt_info.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.POINTER(ctypes.c_int32)]
DLL.dt_decode_picture.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_void_p]

PAGE = 4096
K32 = ctypes.windll.kernel32
K32.VirtualAlloc.restype = ctypes.c_void_p
K32.VirtualAlloc.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.c_uint32]
K32.VirtualProtect.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint32)]
K32.VirtualFree.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint32]


class Guarded:
    """n bytes that end where a no-access page begins."""
    def __init__(self, n):
        pages = (n + PAGE - 1) // PAGE
        self.base = K32.VirtualAlloc(None, (pages + 1) * PAGE, 0x3000, 0x04)
        old = ctypes.c_uint32()
        if not self.base or not K32.VirtualProtect(self.base + pages * PAGE, PAGE, 0x01, ctypes.byref(old)):
            raise OSError('VirtualAlloc / VirtualProtect')
        self.addr, self.n = self.base + pages * PAGE - n, n

    def put(self, data):
        ctypes.memmove(self.addr, data, len(data))

    def fill(self, v):
        ctypes.memset(self.addr, v, self.n)

    def get(self):
        return ctypes.string_at(self.addr, self.n)

    def free(self):
        K32.VirtualFree(self.base, 0, 0x8000)


def damage(rng, f, pal):
    f = bytearray(f)
    kind = rng.randrange(8)
    if kind == 0:  # random bytes anywhere
        for _ in range(rng.choice([1, 10, 100, 3000])):
            f[rng.randrange(len(f))] = rng.randrange(256)
    elif kind == 1:  # bit flips
        for _ in range(rng.choice([1, 50, 2000])):
            f[rng.randrange(len(f))] ^= 1 << rng.randrange(8)
    elif kind == 2:  # a run of zeros or ones
        at = rng.randrange(len(f))
        n = rng.choice([77, 800, 12000, 60000])
        f[at:at + n] = bytes([rng.choice([0, 0xFF])]) * len(f[at:at + n])
    elif kind == 3:  # the header's system and application ID; the VS pack's signal type
        f[3] = (f[3] & 0x7F) | rng.choice([0, 0x80])
        f[4] = (f[4] & 0xF8) | rng.randrange(8)
        for at in range(3 * 80, min(len(f), 6 * 80), 80):
            for p in range(15):
                if f[at + 3 + 5 * p] == 0x60:
                    f[at + 3 + 5 * p + 3] = (f[at + 3 + 5 * p + 3] & 0xE0) | rng.choice([0, 4, 0x14, 0x15, 0x18,
                                                                                          rng.randrange(32)])
    elif kind == 4:  # all random after the first header block
        f[80:] = rng.randbytes(len(f) - 80)
    elif kind == 5:  # every video byte random
        for s in range(len(f) // 12000):
            for g in range(9):
                for v in range(15):
                    at = (s * 150 + 6 + g * 16 + 1 + v) * 80 + 3
                    f[at:at + 77] = rng.randbytes(77)
    elif kind == 6:  # DIF block IDs wrong
        for _ in range(rng.choice([1, 20, 500])):
            b = rng.randrange(len(f) // 80) * 80
            f[b + rng.randrange(3)] = rng.randrange(256)
    else:  # every QNO, STA and DC/class bit random: steps and areas everywhere
        for s in range(len(f) // 12000):
            for g in range(9):
                for v in range(15):
                    at = (s * 150 + 6 + g * 16 + 1 + v) * 80 + 3
                    f[at] = rng.randrange(256)
                    for o in (0, 14, 28, 42, 56, 66):
                        f[at + 1 + o] = rng.randrange(256)
                        f[at + 2 + o] = rng.randrange(256)
    if rng.randrange(6) == 0:  # cut short
        f = f[:rng.randrange(len(f))]
    return bytes(f)


def decode(frame, data, planes, picture, fillv):
    data.put(frame)
    for p in planes:
        p.fill(fillv)
    r = DLL.dt_decode_picture(ctypes.cast(data.addr, ctypes.c_char_p), len(frame), picture, planes[0].addr,
                              planes[1].addr, planes[2].addr)
    return r, [p.get() for p in planes]


def real_hd():
    """The first DIF frame of the real DVCPRO HD samples there are (1080/50i in QuickTime, 720/60p in MXF)."""
    out = []
    for name, size in (('DVCPROHD_1080i50.mov', 576000), (os.path.join('720p', '720p60_DVCProHD_problem.mxf'), 480000)):
        path = os.path.join(D.ROOT, 'build', 'samples', 'dv', name)
        if not os.path.exists(path):
            continue
        d = open(path, 'rb').read(4 << 20)
        at = d.find(b'\x1f\x07\x00')
        while at >= 0 and (d[at + 80] >> 5) != 1:
            at = d.find(b'\x1f\x07\x00', at + 1)
        if at >= 0 and at + size <= len(d):
            out.append((d[at:at + size], size == 576000))
    return out


def main():
    a = sys.argv[1:]
    n = int(a[0]) if a else 2000
    rng = random.Random(int(a[1]) if len(a) > 1 else 5)
    bases = []
    for (pal, c411), drop in [(k, d) for d in (False, True) for k in ((False, True), (True, False), (True, True))]:
        # (bits that fit their segments, and more than fit: dropped, the segments' codes cut off)
        f, _, _ = E.random_frame(pal, rng, ncodes=(0, 30 if drop else 12), max_level=255 if drop else 30,
                                 allow_drop=drop, c411=c411)
        if pal and c411:
            f = bytearray(f)
            for s in range(12):
                f[s * 12000 + 4] = 0xF8 | 1
            f = bytes(f)
        bases.append((f, pal))
    hd = real_hd()
    bases += hd
    counts = {-1: 0, 0: 0, 'bad': 0}
    differ = 0
    for t in range(n):
        f, pal = bases[t % len(bases)]
        g = damage(rng, f, pal)
        # the planes the decoder says the frame needs, exactly
        info = (ctypes.c_int32 * 8)()
        if DLL.dt_info(g, len(g), info) == 0:
            w, h, cw, ch, pictures = info[0], info[1], info[2], info[3], info[6]
        else:
            w, h, cw, ch, pictures = 1, 1, 1, 1, 1
        data = Guarded(max(len(g), 1))
        planes = [Guarded(w * h), Guarded(cw * ch), Guarded(cw * ch)]
        try:
            for pic in range(pictures):
                r0, out0 = decode(g, data, planes, pic, 0)
                r1, out1 = decode(g, data, planes, pic, 0xFF)
                if r0 >= 0 and (r0 != r1 or out0 != out1):
                    break
        except OSError as e:
            print('frame %d: %s (damage of %d bytes, %dx%d)' % (t, e, len(g), w, h))
            open('fuzz_fault.dv', 'wb').write(g)
            sys.exit(1)
        finally:
            data.free()
            for p in planes:
                p.free()
        counts[r0 if r0 <= 0 else 'bad'] += 1
        if w > 720:
            counts['hd'] = counts.get('hd', 0) + 1
        if r0 >= 0 and (r0 != r1 or out0 != out1):
            differ += 1
            if differ <= 5:
                y0 = np.frombuffer(out0[0], np.uint8).reshape(h, w)
                y1 = np.frombuffer(out1[0], np.uint8).reshape(h, w)
                rows, cols = np.nonzero(y0 != y1)
                print('frame %d (%dx%d): decoded differently into 00h and FFh planes (%d luma samples; first at %s)' % (
                    t, w, h, len(rows), (int(rows[0]), int(cols[0])) if len(rows) else None))
    print('%d damaged frames (%d decoded as DVCPRO HD; %d real HD frames to damage): %d not DV (or cut short), '
          '%d read cleanly, %d with segments in trouble; nothing read or written out of bounds; %s' % (
              n, counts.get('hd', 0), len(hd), counts[-1], counts[0], counts['bad'],
              'every sample written' if not differ else '%d decoded differently by what was in the planes' % differ))
    sys.exit(1 if differ else 0)


if __name__ == '__main__':
    main()
