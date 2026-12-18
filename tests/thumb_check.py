# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""File Explorer's thumbnails of 3D models and pictures (src/thumbs.c), asked for as Explorer does: COM's class object
from build\\gvgthumb.dll, the file's contents as a stream, a size, and a bitmap back.

    py -3.11 -I tests\\thumb_check.py FILE or FOLDER ... [--dll DLL] [--size N] [--threads N] [--out DIR] [--quiet]
    py -3.11 -I tests\\thumb_check.py FOLDER --broken
    py -3.11 -I tests\\thumb_check.py FOLDER --damage N [--seed S]

Prints each one's size, how much of it is the model and how long it took; --out saves them as PNGs. Each must be as large as
asked for, hold something, and have nothing (alpha 0) at a model's corners, its colours not times their alpha (File
Explorer does that, as it does with Windows' own thumbnails of PNGs). A picture's is compared with the same picture
as `gvg --decode --colour` gives it (the player's decoding; --gvg says which gvg.exe), shrunk here the same way; where the
player has none, there must be no thumbnail. --threads asks for several at once, as Explorer
does. --broken: files that are damaged (model_check.py --keep leaves some in build\\model_tests\\damaged), where a
thumbnail or none is as good, but never a crash. --damage: the same with N damaged copies of each file, made for it: cut
short, bytes changed (mostly near the start, where the sizes are), a piece taken out or put in twice."""
import argparse
import ctypes as c
import os
import random
import struct
import subprocess
import sys
import tempfile
import threading
import time
import uuid
import zlib
from concurrent.futures import ThreadPoolExecutor
from ctypes import wintypes as w

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CLASSES = {'.stl': '0', '.obj': '1', '.3mf': '2', '.fbx': '3', '.dxf': '4', '.step': '5', '.stp': '5'}
PICTURES = {'.qoi', '.tga', '.psd', '.psb', '.exr', '.hdr', '.pic', '.dds', '.pbm', '.pgm', '.ppm', '.pnm', '.pam'}
DRAWINGS = {'.svg', '.svgz'}
CLASSES.update({e: '6' for e in PICTURES}, **{e: '7' for e in DRAWINGS})
CLASS_ROOT = '3D7C506A-5E61-4BE3-8C3D-76CAD01282B'
FACTORY = '00000001-0000-0000-C000-000000000046'
INIT = 'B824B49D-22AC-4161-AC8A-9916E8FA3F7F'
PROVIDER = 'E357FCCD-A995-4576-B01F-234630154E96'
RGB, ARGB = 1, 2  # WTS_ALPHATYPE


class Bitmap(c.Structure):
    _fields_ = [('type', w.LONG), ('width', w.LONG), ('height', w.LONG), ('stride', w.LONG), ('planes', w.WORD),
                ('bits', w.WORD), ('data', c.c_void_p)]


def guid(s):
    return (c.c_ubyte * 16).from_buffer_copy(uuid.UUID(s).bytes_le)


def method(obj, i, *types):
    """Entry i of a COM object's table"""
    table = c.cast(obj, c.POINTER(c.POINTER(c.c_void_p)))[0]
    f = c.WINFUNCTYPE(c.c_long, c.c_void_p, *types)(table[i])
    return lambda *a: f(obj, *a)


def release(obj):
    return method(obj, 2)()


class Thumbnails:
    def __init__(self, dll):
        self.thread = threading.local()
        self.dll = c.WinDLL(os.path.abspath(dll))
        self.dll.DllGetClassObject.argtypes = [c.c_void_p] * 3
        self.dll.DllGetClassObject.restype = c.c_long
        self.mem = c.windll.shlwapi.SHCreateMemStream
        self.mem.argtypes, self.mem.restype = [c.c_char_p, w.UINT], c.c_void_p
        self.gdi = c.windll.gdi32
        self.gdi.GetObjectW.argtypes = [c.c_void_p, c.c_int, c.c_void_p]
        self.gdi.DeleteObject.argtypes = [c.c_void_p]

    def idle(self):
        return self.dll.DllCanUnloadNow() == 0

    def get(self, data, ext, size):
        """(width, height, BGRA rows from the top, alpha type), or the error's number"""
        if not hasattr(self.thread, 'com'):
            self.thread.com = c.windll.ole32.CoInitializeEx(None, 0)
        factory, init, provider, bitmap, kind = c.c_void_p(), c.c_void_p(), c.c_void_p(), c.c_void_p(), c.c_int(-1)
        hr = self.dll.DllGetClassObject(guid(CLASS_ROOT + CLASSES[ext.lower()]), guid(FACTORY), c.byref(factory))
        if hr:
            return hr
        out = c.POINTER(c.c_void_p)
        assert method(factory, 3, c.c_void_p, c.c_void_p, out)(None, guid(INIT), c.byref(init)) == 0
        release(factory)
        stream = self.mem(data, len(data))
        assert method(init, 3, c.c_void_p, w.DWORD)(stream, 0) == 0
        assert method(init, 3, c.c_void_p, w.DWORD)(stream, 0) != 0  # (only once)
        assert method(init, 0, c.c_void_p, out)(guid(PROVIDER), c.byref(provider)) == 0
        release(init)
        hr = method(provider, 3, w.UINT, out, c.POINTER(c.c_int))(size, c.byref(bitmap), c.byref(kind))
        release(provider)
        release(c.c_void_p(stream))
        if hr:
            assert not bitmap
            return hr
        b = Bitmap()
        assert self.gdi.GetObjectW(bitmap, c.sizeof(b), c.byref(b)) and b.bits == 32 and b.data
        px = c.string_at(b.data, b.width * b.height * 4)
        self.gdi.DeleteObject(bitmap)
        return b.width, b.height, px, kind.value


def png(path, wide, high, px, kind, behind=None):
    """behind: a colour to lay it over, else it keeps its alpha"""
    rows = bytearray()
    for y in range(high):
        rows.append(0)
        for x in range(wide):
            i = 4 * (y * wide + x)
            b, g, r, a = px[i:i + 4]
            if behind is not None:
                rows += bytes((v * a + behind * (255 - a) + 127) // 255 for v in (r, g, b)) + b'\xff'
            else:
                rows += bytes((r, g, b, a))

    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', wide, high, 8, 6, 0, 0, 0)) +
                chunk(b'IDAT', zlib.compress(bytes(rows))) + chunk(b'IEND', b''))


def shrunk(px, wide, high, w2, h2):
    """RGBA rows averaged to w2 x h2, as BGRA times its alpha (floats)"""
    def spread(n, m):
        out = [[] for _ in range(m)]  # for each new one, the old ones under it and how much of each
        for i in range(n):
            j = i * m // n
            while j < m and j * n < (i + 1) * m:
                out[j].append((i, (min((i + 1) * m, (j + 1) * n) - max(i * m, j * n)) / n))
                j += 1
        return out
    across = spread(wide, w2)
    rows = []
    for y in range(high):
        row = px[4 * y * wide:4 * (y + 1) * wide]
        new = []
        for under in across:
            b = g = r = a = 0
            for i, k in under:
                al = row[4 * i + 3] * k
                a += al
                al /= 255
                r, g, b = r + row[4 * i] * al, g + row[4 * i + 1] * al, b + row[4 * i + 2] * al
            new += [b, g, r, a]
        rows.append(new)
    return [sum(rows[i][x] * k for i, k in under) for under in spread(high, h2) for x in range(4 * w2)]


def players(gvg, f):
    """(width, height, RGBA rows) as the player decodes it for an sRGB display, or None"""
    out = os.path.join(tempfile.gettempdir(), 'thumb_check %d %d.bin' % (os.getpid(), threading.get_ident()))
    try:
        for how in ('--colour', '--viewer'):  # (its own decoder, else Windows')
            r = subprocess.run([os.path.abspath(gvg), '--decode', f, out, how], capture_output=True, timeout=120)
            if not r.returncode:
                break
        else:
            return None
        with open(out, 'rb') as h:
            d = h.read()
        wide, high, _ = struct.unpack('<3I', d[:12])
        return wide, high, d[12:]
    finally:
        if os.path.exists(out):
            os.remove(out)


def picture_faults(got, size, want, drawing):
    wide, high, px, kind = got
    w, h, rgba = want
    longer = max(w, h)
    w2, h2 = (w, h) if longer <= size else (max((w * size + longer // 2) // longer, 1), max((h * size + longer // 2) // longer, 1))
    if (wide, high) != (w2, h2):
        return 'is %d x %d, not %d x %d' % (wide, high, w2, h2)
    if (kind == RGB) != (min(px[3::4]) == 255):
        return 'has alpha type %d' % kind
    if w * h > 4000000:  # (too slow here)
        return ''
    worst, want = 0, shrunk(rgba, w, h, w2, h2)
    if drawing and kind == RGB and min(want[3::4]) < 254:  # (one that's all dark or all light: white or dark behind it)
        at = min(range(3, len(want), 4), key=lambda i: want[i])
        behind = (255, 255, 255) if px[at - 3] - want[at - 3] > 128 * (1 - want[at] / 255) else (28, 23, 22)
        want = [255 if i & 3 == 3 else v + behind[i & 3] * (1 - want[i | 3] / 255) for i, v in enumerate(want)]
    if drawing and kind != RGB:  # (it lies round what's more solid than what it's on, so not all over what's half see-through)
        for y in range(h2):
            for x in range(w2):
                own = want[4 * (y * w2 + x) + 3]
                if px[4 * (y * w2 + x) + 3] > own + 1.6 and not any(
                        want[4 * (j * w2 + i) + 3] > own + 0.5 for j in range(max(y - 1, 0), min(y + 2, h2)) for i in range(max(x - 1, 0), min(x + 2, w2))):
                    return 'has something added at %d, %d, where nothing ends' % (x, y)
    for i, v in enumerate(want):
        if not drawing or px[i | 3] <= want[i | 3] + 1.01:  # (the line round what's dark or light adds to a drawing)
            worst = max(worst, abs((px[i] if i & 3 == 3 else px[i] * px[i | 3] / 255) - v))
    return 'is off by %.1f' % worst if worst > (2.51 if drawing else 1.51) else ''  # (where the line is faintest)


def faults(got, size):
    wide, high, px, kind = got
    if max(wide, high) != size or min(wide, high) < size // 3:
        return 'is %d x %d' % (wide, high)
    alpha = px[3::4]
    if kind not in (RGB, ARGB):
        return 'has alpha type %d' % kind
    if kind == RGB:
        if min(alpha) != 255:
            return 'is said to be solid but has holes'
        if len(set(px[i:i + 4] for i in range(0, len(px), 4))) < 2:
            return 'is all one colour'
    else:
        if size >= 64 and any(alpha[i] for i in (0, wide - 1, wide * (high - 1), wide * high - 1)):
            return 'reaches into the corners'
        if max(alpha) < 128:
            return 'is empty'
        rows = [y for y in range(high) if any(alpha[y * wide:(y + 1) * wide])]
        columns = [x for x in range(wide) if any(alpha[x::wide])]
        if max(rows[-1] - rows[0], columns[-1] - columns[0]) + 1 < size * 0.55:  # (a rod seen end on is the least)
            return 'has the model too small: %d x %d' % (columns[-1] - columns[0] + 1, rows[-1] - rows[0] + 1)
        soft = [i for i in range(wide * high) if 0 < alpha[i] < 128]  # (its edges)
        if len(soft) > 50 and not any(px[4 * i + k] > alpha[i] for i in soft for k in range(3)):
            return 'has colours times their alpha'
    return ''


def broken(files, dll, size):
    """Each batch in a process of its own; one that ends it is looked for by itself"""
    def run(some):
        try:
            return subprocess.run([sys.executable, '-I', os.path.abspath(__file__), '--dll', dll, '--size', str(size), '--quiet', '--threads', '4',
                                   '--any'] + some, capture_output=True, timeout=60 + 20 * len(some))
        except subprocess.TimeoutExpired:
            return None
    bad = made = 0
    batches = [files[i:i + 60] for i in range(0, len(files), 60)]
    with ThreadPoolExecutor(4) as pool:
        for some, r in zip(batches, pool.map(run, batches)):
            if r and r.returncode == 0:
                made += int(r.stdout.split()[-1])
                continue
            for f in some:
                r = run([f])
                if not r or r.returncode:
                    bad += 1
                    print('WRONG: %s: %s' % (f, 'took too long' if not r else hex(r.returncode & 0xffffffff)))
    print('%d damaged files, %d with a thumbnail all the same, %d wrong' % (len(files), made, bad))
    sys.exit(1 if bad else 0)


def damaged(d, rng):
    d = bytearray(d)
    how = rng.randrange(5)
    if how == 0:
        return bytes(d[:rng.randrange(len(d))])
    if how == 1:
        a = rng.randrange(len(d))
        b = min(len(d), a + rng.randrange(1, 200))
        return bytes(d[:a] + (d[a:b] * 2 if rng.random() < 0.5 else b'') + d[b:])
    for _ in range(rng.choice((1, 2, 5, 20))):
        at = rng.randrange(min(len(d), 64 if how == 2 else 600 if how == 3 else len(d)))
        d[at] = rng.choice((0, 1, 0x7f, 0x80, 0xff, rng.randrange(256)))
    return bytes(d)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('what', nargs='+')
    ap.add_argument('--dll', default=os.path.join(ROOT, 'build', 'gvgthumb.dll'))
    ap.add_argument('--gvg', default=os.path.join(ROOT, 'build', 'gvg.exe'))
    ap.add_argument('--size', type=int, default=256)
    ap.add_argument('--out')
    ap.add_argument('--behind', type=int, help='0 to 255: lay them over this grey')
    ap.add_argument('--quiet', action='store_true', help='only what is wrong, and the sum')
    ap.add_argument('--threads', type=int, default=1)
    ap.add_argument('--broken', action='store_true')
    ap.add_argument('--damage', type=int, metavar='N')
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--any', action='store_true', help=argparse.SUPPRESS)  # (for --broken)
    args = ap.parse_args()
    files = []
    for p in args.what:
        if os.path.isdir(p):
            for d, _, names in os.walk(p):
                files += [os.path.join(d, n) for n in sorted(names)]
        else:
            files.append(p)
    files = [f for f in files if os.path.splitext(f)[1].lower() in CLASSES]
    if args.damage:
        rng = random.Random(args.seed)
        with tempfile.TemporaryDirectory(prefix='gvg damaged ') as top:
            made = []
            for k, f in enumerate(files):
                with open(f, 'rb') as h:
                    d = h.read()
                for n in range(args.damage):
                    made.append(os.path.join(top, '%d %d %s' % (k, n, os.path.basename(f))))
                    with open(made[-1], 'wb') as h:
                        h.write(damaged(d, rng))
            broken(made, args.dll, args.size)
    if args.broken:
        broken(files, args.dll, args.size)
    if args.out:
        os.makedirs(args.out, exist_ok=True)
    t = Thumbnails(args.dll)

    def ask(f):
        with open(f, 'rb') as h:
            data = h.read()
        start = time.perf_counter()
        ext = os.path.splitext(f)[1].lower()
        got = t.get(data, ext, args.size)
        took = time.perf_counter() - start
        if args.any:
            return f, got, took, ''
        if ext in PICTURES | DRAWINGS:
            want = players(args.gvg, f)
            if isinstance(got, int) or not want:
                seen = want and any(want[2][3::4])
                said = 'is missing' if seen and isinstance(got, int) else 'is there, but the player has none' if not want and not isinstance(got, int) else ''
            else:
                said = picture_faults(got, args.size, want, ext in DRAWINGS)
        else:
            said = '' if isinstance(got, int) else faults(got, args.size)
        return f, got, took, said
    if args.any:
        with ThreadPoolExecutor(args.threads) as pool:
            print(sum(not isinstance(got, int) for _, got, _, _ in pool.map(ask, files)))
        sys.exit(0 if t.idle() else 1)
    good = none = wrong = 0
    slowest, total = (0, ''), 0
    pool = ThreadPoolExecutor(args.threads)
    for f, got, took, fault in pool.map(ask, files):
        slowest, total = max(slowest, (took, f)), total + took
        wrong += bool(fault)
        if isinstance(got, int):
            none += not fault
            said = 'WRONG: ' + fault if fault else 'none (0x%08X)' % (got & 0xffffffff)
        else:
            good += not fault
            said = 'WRONG: ' + fault if fault else '%d x %d, %s, %d%% covered' % (
                got[0], got[1], 'solid' if got[3] == RGB else 'clear', 100 * sum(map(bool, got[2][3::4])) // (got[0] * got[1]))
            if args.out:
                name = os.path.join(args.out, '%s %d.png' % (os.path.basename(f), args.size))
                png(name, *got, behind=args.behind)
        if not args.quiet or said.startswith('WRONG'):
            print('%-44s %7.0f ms  %s' % (os.path.basename(f)[:44], took * 1000, said), flush=True)
    if not t.idle():
        wrong += 1
        print('WRONG: something is still held')
    print('%d thumbnails, %d files without, %d wrong; %.0f ms each, the slowest %.1f s (%s)' % (
        good, none, wrong, total / max(len(files), 1) * 1000, slowest[0], os.path.basename(slowest[1])))
    sys.exit(1 if wrong else 0)


if __name__ == '__main__':
    main()
