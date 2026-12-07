# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our picture subtitle decoders (build\\picsubtest.dll) on good and damaged data.

Usage: fuzz.py [ROUNDS]

First the test generator's own units (tests\\picsubs.py) must decode to the places and times it put them at; then
each is damaged ROUNDS times (bytes changed, cut short, grown, zeroed, sizes and offsets pointed anywhere) and must
not crash the decoders. The .sup file likewise.
"""
import ctypes, os, random, sys
here = os.path.dirname(os.path.abspath(__file__))
root = os.path.dirname(os.path.dirname(here))
sys.path.insert(0, os.path.join(root, 'tests'))
import picsubs

dll = ctypes.CDLL(os.path.join(root, 'build', 'picsubtest.dll'))
dll.pt_spu.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.POINTER(ctypes.c_int64)]
dll.pt_sup.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.POINTER(ctypes.c_int64)]

SETUP = ('size: 1280x720\npalette: ' + ', '.join('%06x' % c for c in picsubs.PALETTE) + '\n').encode()


def spu(d):
    info = (ctypes.c_int64 * 8)()
    return dll.pt_spu(d, len(d), SETUP, len(SETUP), info), list(info)


def sup(d):
    info = (ctypes.c_int64 * 3)()
    dll.pt_sup(d, len(d), info)
    return list(info)


def damage(rng, d):
    d = bytearray(d)
    k = rng.randrange(6)
    if k == 0 and d:
        for _ in range(rng.randint(1, 8)):
            d[rng.randrange(len(d))] = rng.getrandbits(8)
    elif k == 1:
        d = d[:rng.randrange(len(d) + 1)]
    elif k == 2:
        d += bytes(rng.getrandbits(8) for _ in range(rng.randint(1, 200)))
    elif k == 3 and d:
        at = rng.randrange(len(d))
        d[at:at + rng.randint(1, 64)] = bytes(min(64, len(d) - at))
    elif k == 4 and len(d) >= 4:  # the size or the control sequence's place anywhere
        at = rng.choice([0, 2])
        d[at:at + 2] = rng.getrandbits(16).to_bytes(2, 'big')
    elif len(d) > 8:  # a field offset or area anywhere: find a 0x06 or 0x05 command and change what follows
        idx = [i for i in range(len(d) - 6) if d[i] in (5, 6)]
        if idx:
            i = rng.choice(idx)
            d[i + 1:i + 5] = bytes(rng.getrandbits(8) for _ in range(4))
    return bytes(d)


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 300
    rng = random.Random(7)
    problems = 0
    units = []
    for start, stop, lines in picsubs.EVENTS:
        dur = None if stop is None else stop - start
        u = picsubs.spu_for(lines, 1280, 720, dur)
        shown, info = spu(u)
        parts = picsubs.render(lines, 1280, 720)
        x0 = min(x for x, _, _ in parts)
        y0 = min(y for _, y, _ in parts)
        want_stop = -1 if dur is None else round(round(dur * 90000 / 1024) * 1024 / 90)
        # (the decoder trims clear edges: the place is at or inside the area)
        if not shown or info[0] < x0 or info[1] < y0 or info[4] != 0 or abs(info[5] - want_stop) > 1:
            problems += 1
            print('unit for %r: shown %d, info %s' % (lines, shown, info[:7]))
        units.append(u)
    for u in units:
        for _ in range(rounds):
            spu(damage(rng, u))
    path = os.path.join(here, '..', '..', 'build', 'fuzz.sup')
    picsubs.write_sup(path, 1280, 720)
    d = open(path, 'rb').read()
    os.remove(path)
    good = sup(d)
    if good[0] != 4 or good[1] != 3:
        problems += 1
        print('the .sup showed %d and cleared %d (want 4 and 3)' % (good[0], good[1]))
    for _ in range(rounds * 4):
        sup(damage(rng, d))
    print('%d units and the .sup decoded as made; %d damaged units and %d damaged .sup files survived; %d problems' %
          (len(units), rounds * len(units), rounds * 4, problems))
    sys.exit(1 if problems else 0)


if __name__ == '__main__':
    main()
