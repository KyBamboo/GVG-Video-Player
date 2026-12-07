# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our DEFLATE decoder (build\\inflatetest.dll) against Python's zlib.

Usage: check.py [COUNT]

Compresses data of every kind (empty, short, text, random, runs, long repeats far back, each level and strategy,
stored blocks, raw DEFLATE and zlib-wrapped, several blocks) and checks ours inflates each to the same bytes; then
that damaged and truncated streams are refused or come out short without a crash.
"""
import ctypes, os, random, sys, zlib

root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
dll = ctypes.CDLL(os.path.join(root, 'build', 'inflatetest.dll'))
dll.it_inflate.restype = ctypes.c_int
dll.it_inflate.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.c_char_p, ctypes.c_int]


def ours(data, wrapped, cap):
    out = ctypes.create_string_buffer(max(cap, 1))
    n = dll.it_inflate(data, len(data), 1 if wrapped else 0, out, cap)
    return None if n < 0 else out.raw[:n]


def samples(rng):
    yield b''
    yield b'a'
    yield b'hello hello hello hello'
    yield bytes(rng.getrandbits(8) for _ in range(5000))
    yield b'\0' * 100000
    yield (b'The quick brown fox jumps over the lazy dog. ' * 2000)
    base = bytes(rng.getrandbits(8) for _ in range(40000))
    yield base + base  # a match 40000 back: beyond the window, so literals; and 32768 within
    yield bytes(rng.choice(b'ACGT') for _ in range(200000))
    for _ in range(40):
        n = rng.randint(1, 70000)
        kind = rng.randint(0, 3)
        if kind == 0:
            yield bytes(rng.getrandbits(8) for _ in range(n))
        elif kind == 1:
            yield bytes(rng.choice(b'ab') for _ in range(n))
        elif kind == 2:
            chunk = bytes(rng.getrandbits(8) for _ in range(rng.randint(1, 300)))
            yield (chunk * (n // len(chunk) + 1))[:n]
        else:
            yield bytes((i * 7 + (i >> 5)) & 255 for i in range(n))


def main():
    rng = random.Random(1)
    checked = failed = 0
    for data in samples(rng):
        for level in (0, 1, 6, 9):
            for strategy in (zlib.Z_DEFAULT_STRATEGY, zlib.Z_FIXED, zlib.Z_HUFFMAN_ONLY, zlib.Z_RLE):
                for wrapped in (True, False):
                    c = zlib.compressobj(level, zlib.DEFLATED, 15 if wrapped else -15, 9, strategy)
                    if len(data) > 20000:  # several blocks: a full flush between pieces
                        z = b''.join(c.compress(data[i:i + 20000]) + c.flush(zlib.Z_FULL_FLUSH) for i in range(0, len(data), 20000))
                        z += c.flush()
                    else:
                        z = c.compress(data) + c.flush()
                    got = ours(z, wrapped, len(data) + 16)
                    checked += 1
                    if got != data:
                        failed += 1
                        if failed < 10:
                            print('differs: %d bytes, level %d, strategy %d, %s' % (len(data), level, strategy,
                                  'zlib' if wrapped else 'raw'))
    # damage: must not crash, and a cut stream must not claim to be whole
    damaged = 0
    for _ in range(300):
        data = bytes(rng.getrandbits(8) for _ in range(rng.randint(1, 3000))) * rng.randint(1, 4)
        z = bytearray(zlib.compress(data, rng.choice((1, 6, 9))))
        if rng.random() < 0.5:
            for _ in range(rng.randint(1, 4)):
                z[rng.randrange(len(z))] ^= 1 << rng.randrange(8)
        else:
            z = z[:rng.randrange(len(z))]
        got = ours(bytes(z), True, len(data) + 16)
        damaged += 1
        if got is not None and len(z) < len(zlib.compress(data)) - 4 and got == data:
            print('a cut stream came out whole?')
    # too long for the room given: refused
    big = b'x' * 10000
    if ours(zlib.compress(big), True, 5000) is not None:
        print('longer than allowed, not refused')
        failed += 1
    print('%d inflated, %d differ; %d damaged streams survived' % (checked, failed, damaged))
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
