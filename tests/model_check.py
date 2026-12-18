# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""3D models and drawings (STL, OBJ, 3MF, FBX, DXF, STEP) as GVG reads them, against models made here whose shape is known.

gvg --model-info FILE --dump OUT reads each one as the player does and writes out its vertices, triangles and lines;
the numbers of them, the box round them, their area and volume and their colours must be what went in. Then each good
file is damaged (cut short, bytes changed, numbers made enormous): GVG must say why it can't show it, or show what it
can, and never crash or go on for long.

Usage: model_check.py [--gvg EXE] [--out DIR] [--only stl,obj,3mf,fbx,dxf,step,damage] [--damaged N] [--seed N] [--keep]
Needs numpy."""
import argparse, io, os, re, struct, subprocess, sys, time, zipfile, zlib
from concurrent.futures import ThreadPoolExecutor

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tests'))
import model_make as mk  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument('--gvg', default=os.path.join(ROOT, 'build', 'gvg.exe'))
ap.add_argument('--out', default=os.path.join(ROOT, 'build', 'model_tests'))
ap.add_argument('--only', default='stl,obj,3mf,fbx,dxf,step,damage')
ap.add_argument('--damaged', type=int, default=40, help='how many damaged copies of each file')
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--keep', action='store_true', help='leave the damaged files (for tests/thumb_check.py --broken)')
args = ap.parse_args()
os.makedirs(args.out, exist_ok=True)
only = args.only.split(',')
SECONDS = 20  # the longest any file here may take

VERTEX = np.dtype([('p', '<f4', 3), ('n', '<i2', 4), ('rgba', 'u1', 4), ('uv', '<f4', 2)])
LINE = np.dtype([('a', '<f4', 3), ('b', '<f4', 3), ('rgba', 'u1', 4)])
GROUP = np.dtype([('first', '<u4'), ('count', '<u4'), ('texture', '<i4'), ('clear', '<i4')])

passed = failed = 0
good = []  # the files that opened, to be damaged
scenes = []  # FBX ones, to be written with something wrong in them


def check(name, ok, what=''):
    global passed, failed
    if ok:
        passed += 1
    else:
        failed += 1
        print('FAIL %s: %s' % (name, what))
    return ok


def put(name, data):
    path = os.path.join(args.out, name)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as f:
        f.write(data)
    return path


class Read:
    """What gvg made of a file"""

    def __init__(self, path, dump=True):
        out = path + '.dump'
        if os.path.exists(out):
            os.remove(out)
        t = time.perf_counter()
        try:
            r = subprocess.run([args.gvg, '--model-info', path] + (['--dump', out] if dump else []), capture_output=True,
                               timeout=SECONDS)
            self.code, self.log = r.returncode, r.stderr.decode('utf-8', 'replace')
        except subprocess.TimeoutExpired:
            self.code, self.log = 'took over %d s' % SECONDS, ''
        self.seconds = time.perf_counter() - t
        self.ok = self.code == 0
        m = re.search(r'model: failed: (.*)', self.log)
        self.error = m.group(1).strip() if m else ''
        m = re.search(r'model: note \[(.*)\]', self.log)
        self.note = m.group(1) if m else ''
        m = re.search(r'model: unit \[(.*)\], (\w) up(, flat)?', self.log)
        self.unit, self.up, self.flat = (m.group(1), m.group(2), bool(m.group(3))) if m else ('', '', False)
        m = re.search(r'model: (.*), [\d.]+ ms', self.log)
        self.format = m.group(1) if m else ''
        if self.ok and dump:
            d = open(out, 'rb').read()
            os.remove(out)
            nv, nt, nl, ng = struct.unpack_from('<4I', d, 4)
            self.origin = np.frombuffer(d, '<f8', 3, 20)
            at = 44
            self.v = np.frombuffer(d, VERTEX, nv, at)
            at += nv * VERTEX.itemsize
            self.t = np.frombuffer(d, '<u4', nt * 3, at).reshape(-1, 3)
            at += nt * 12
            self.l = np.frombuffer(d, LINE, nl, at)
            at += nl * LINE.itemsize
            self.g = np.frombuffer(d, GROUP, ng, at)
            self.p = self.v['p'].astype(float) + self.origin
            used = [self.p[self.t.ravel()]] if nt else []
            if nl:
                used += [self.l['a'] + self.origin, self.l['b'] + self.origin]
            used = np.concatenate(used) if used else np.zeros((1, 3))
            self.lo, self.hi = used.min(0), used.max(0)

    def volume(self):
        return mk.mesh_volume(self.p - self.lo, self.t)

    def area(self):
        return mk.mesh_area(self.p, self.t)

    def normal_error(self):
        """The most a vertex's normal is off its triangles' own, as 1 - the cosine"""
        a, b, c = (self.p[self.t[:, i]] for i in range(3))
        n = np.cross(b - a, c - a)
        n /= np.maximum(np.linalg.norm(n, axis=1), 1e-300)[:, None]
        return max((1 - (self.v['n'][self.t[:, i], :3] / 32767.0 * n).sum(1)).max() for i in range(3))

    def worst_normal(self):
        """Where normal_error comes from"""
        a, b, c = (self.p[self.t[:, i]] for i in range(3))
        n = np.cross(b - a, c - a)
        n /= np.maximum(np.linalg.norm(n, axis=1), 1e-300)[:, None]
        e = np.max([1 - (self.v['n'][self.t[:, i], :3] / 32767.0 * n).sum(1) for i in range(3)], axis=0)
        k = int(e.argmax())
        return '%s %s' % (self.p[self.t[k]].round(4).tolist(), (self.v['n'][self.t[k], :3] / 32767).round(3).tolist())

    def length(self):
        """Its lines' length in all"""
        return np.linalg.norm(self.l['a'].astype(float) - self.l['b'], axis=1).sum()

    def open_sides(self):
        """How many sides of triangles have none on the other side, by place: 0 for a closed solid"""
        key = np.round((self.p - self.lo) / max((self.hi - self.lo).max(), 1e-300) * 2 ** 21).astype(np.int64)
        _, at = np.unique(key, axis=0, return_inverse=True)
        t = at.reshape(-1)[self.t]
        t = t[(t[:, 0] != t[:, 1]) & (t[:, 1] != t[:, 2]) & (t[:, 2] != t[:, 0])]
        e = np.concatenate([t[:, [0, 1]], t[:, [1, 2]], t[:, [2, 0]]]).astype(np.int64)
        n = at.max() + 1
        there, back = e[:, 0] * n + e[:, 1], e[:, 1] * n + e[:, 0]
        k, c = np.unique(np.concatenate([there, back]), return_counts=True)
        signed = np.zeros(len(k), np.int64)
        np.add.at(signed, np.searchsorted(k, there), 1)
        np.add.at(signed, np.searchsorted(k, back), -1)
        return int((signed != 0).sum())

    def colors(self):
        """Its triangles' colours, as a set of (r, g, b, a)"""
        return {tuple(int(x) for x in c) for c in self.v['rgba'][np.unique(self.t)]}


def near(a, b, by):
    return np.all(np.abs(np.asarray(a, float) - np.asarray(b, float)) <= by)


def expect(name, data, tris=None, lo=None, hi=None, volume=None, area=None, lines=None, by=1e-4, rel=1e-6, unit=None,
           note=None, closed=False, colors=None, flat=None, damage=True, up=None):
    """Writes the file, reads it with gvg, and checks what's given"""
    path = put(name, data) if data is not None else os.path.join(args.out, name)
    r = Read(path)
    if not check(name, r.ok, r.error or r.code):
        return r
    if damage:
        good.append(path)
    if tris is not None:
        check(name, len(r.t) == tris, '%d triangles, not %d' % (len(r.t), tris))
    if lines is not None:
        check(name, len(r.l) == lines, '%d lines, not %d' % (len(r.l), lines))
    if lo is not None:
        check(name, near(r.lo, lo, by) and near(r.hi, hi, by), 'box %s to %s, not %s to %s' % (r.lo, r.hi, lo, hi))
    if volume is not None:
        check(name, near(r.volume(), volume, abs(volume) * rel), 'volume %.9g, not %.9g' % (r.volume(), volume))
    if area is not None:
        check(name, near(r.area(), area, area * rel), 'area %.9g, not %.9g' % (r.area(), area))
    if unit is not None:
        check(name, r.unit == unit, 'unit %r, not %r' % (r.unit, unit))
    if note is not None:
        check(name, re.search(note, r.note) if note else not r.note, 'note %r' % r.note)
    if closed:
        check(name, r.open_sides() == 0, '%d open sides' % r.open_sides())
    if colors is not None:
        check(name, r.colors() == set(colors), 'colours %s, not %s' % (sorted(r.colors())[:9], sorted(colors)[:9]))
    if flat is not None:
        check(name, r.flat == flat, 'flat %s' % r.flat)
    if up is not None:
        check(name, r.up == up, '%s up' % r.up)
    return r


def refuse(name, data, why):
    """gvg mustn't open it, and must say why"""
    r = Read(put(name, data))
    check(name, r.code == 1 and re.search(why, r.error), '%s, %r' % (r.code, r.error))


# ---------------------------------------------------------------------------


def stl():
    v, t = mk.torus()
    vol, area = mk.mesh_volume(v, t), mk.mesh_area(v, t)
    whole = dict(tris=len(t), lo=(-40, -40, -10), hi=(40, 40, 10), volume=vol, area=area, closed=True, note='', up='Z')
    r = expect('stl/binary.stl', mk.stl_binary(v, t), rel=1e-5, **whole)
    check('stl/binary.stl', len(r.v) == len(v), '%d vertices, not %d (a smooth torus shares them)' % (len(r.v), len(v)))
    check('stl/binary.stl', r.normal_error() < 0.02, 'normals off by %g' % r.normal_error())
    expect('stl/says solid.stl', mk.stl_binary(v, t, b'solid but binary'), rel=1e-5, **whole)
    expect('stl/says solid facet.stl', mk.stl_binary(v, t, b'solid\nfacet normal 0 0 0'), rel=1e-5, **whole)
    expect('stl/text.stl', mk.stl_text(v, t), rel=1e-5, **whole)
    expect('stl/text crlf.stl', mk.stl_text(v, t, eol='\r\n', number='%+.8E'), rel=1e-5, **whole)
    expect('stl/text caps.stl', mk.stl_text(v, t).upper(), rel=1e-5, **whole)

    v, t = mk.box(1, 2, 3, 11, 22, 33)
    b = dict(tris=12, lo=(1, 2, 3), hi=(11, 22, 33), volume=6000, area=2 * (200 + 300 + 600), closed=True)
    r = expect('stl/box.stl', mk.stl_binary(v, t), **b)
    check('stl/box.stl', len(r.v) == 24, '%d vertices, not 24 (each corner has three sides)' % len(r.v))
    check('stl/box.stl', r.normal_error() < 1e-6, 'normals off by %g' % r.normal_error())
    expect('stl/far off.stl', mk.stl_text(v + 1e7, t, number='%.12g'), tris=12, lo=np.array((1, 2, 3)) + 1e7,
           hi=np.array((11, 22, 33)) + 1e7, volume=6000, by=0.5)
    expect('stl/tiny.stl', mk.stl_text(v * 1e-9, t), tris=12, lo=np.array((1, 2, 3)) * 1e-9, by=1e-14,
           hi=np.array((11, 22, 33)) * 1e-9, volume=6000e-27)
    # VisCAM and SolidView: bit 15 set, red from the top; Magics: bit 15 clear, blue from the top, and the header's own
    red, blue = 0x8000 | 31 << 10, 0x8000 | 31
    expect('stl/viscam.stl', mk.stl_binary(v, t, colors=[red] * 6 + [blue] * 5 + [0]), colors=[
        (255, 0, 0, 255), (0, 0, 255, 255), (0, 0, 0, 0)], **b)
    expect('stl/magics.stl', mk.stl_binary(v, t, b'COLOR=\x10\x20\x30\xff', [31] * 6 + [31 << 10] * 5 + [0x8000]), colors=[
        (255, 0, 0, 255), (0, 0, 255, 255), (16, 32, 48, 255)], **b)
    expect('stl/cut short.stl', mk.stl_binary(v, t)[:-70], tris=10, note='cut short: 10 of 12')
    expect('stl/more after.stl', mk.stl_binary(v, t) + b'and more', **b)
    refuse('stl/empty.stl', b'', 'empty')
    refuse('stl/no triangles.stl', b'solid nothing\nendsolid nothing\n', 'no triangles')
    refuse('stl/none.stl', mk.stl_binary(v, t[:0]), 'not an STL|nothing in it')
    refuse('stl/words.stl', b'these are just words, and more of them than there are bytes in the header ' * 20, 'not an STL')
    refuse('stl/no numbers.stl', mk.stl_binary(np.full((8, 3), np.nan), t), 'nothing in it')


def obj():
    v, t = mk.torus()
    vol = mk.mesh_volume(v, t)
    places = ''.join('v %.9g %.9g %.9g\n' % tuple(p) for p in v)
    whole = dict(tris=len(t), lo=(-40, -40, -10), hi=(40, 40, 10), volume=vol, rel=1e-5, closed=True, note='', up='Y')
    expect('obj/torus.obj', ('# a torus\n' + places + ''.join('f %d %d %d\n' % tuple(f + 1) for f in t)).encode(), **whole)
    expect('obj/back.obj', (places + ''.join('f %d %d %d\n' % tuple(f - len(v)) for f in t)).encode(), **whole)
    expect('obj/cr.obj', (places + ''.join('f %d// %d// %d//\n' % tuple(f + 1) for f in t)).encode().replace(b'\n', b'\r'),
           **whole)
    quads = ''.join('f %d %d %d \\\n %d\n' % (a + 1, b + 1, c + 1, d + 1) for (a, b, c), (_, _, d) in zip(t[::2], t[1::2]))
    expect('obj/quads.obj', (places + quads).encode(), tris=len(t), lo=(-40, -40, -10), hi=(40, 40, 10), closed=True)
    expect('obj/quads crlf.obj', (places + quads).encode().replace(b'\n', b'\r\n'), tris=len(t), closed=True)

    # An L's two ends and its sides, each a polygon; the ends aren't convex
    ell = [(0, 0), (40, 0), (40, 10), (10, 10), (10, 30), (0, 30)]
    n = len(ell)
    text = ''.join('v %g %g 0\nv %g %g 5\n' % (x, y, x, y) for x, y in ell)
    text += 'f ' + ' '.join(str(2 * i + 1) for i in reversed(range(n))) + '\nf ' + ' '.join(str(2 * i + 2) for i in range(n))
    text += '\n' + ''.join('f %d %d %d %d\n' % (2 * i + 1, 2 * k + 1, 2 * k + 2, 2 * i + 2) for i, k in
                           ((i, (i + 1) % n) for i in range(n)))
    expect('obj/ell.obj', text.encode(), tris=2 * 4 + 2 * n, lo=(0, 0, 0), hi=(40, 30, 5), volume=600 * 5, closed=True,
           area=2 * 600 + 140 * 5)
    # A comb of 400 teeth, one polygon
    teeth = [(x, 100 if x % 2 else 1) for x in range(400)] + [(399, 0), (0, 0)]
    a = np.array(teeth, float)
    size = abs((a[:, 0] * np.roll(a[:, 1], -1) - a[:, 1] * np.roll(a[:, 0], -1)).sum() / 2)
    expect('obj/comb.obj', (''.join('v %g 0 %g\n' % p for p in teeth) + 'f ' + ' '.join(
        str(i + 1) for i in range(len(teeth)))).encode(), tris=len(teeth) - 2, area=size)

    # Normals given are kept; unused places don't count towards the box; lines, with a place's own colour
    text = 'v 0 0 0\nv 10 0 0\nv 0 10 0\nv 999 999 999\nvn 0 0.6 0.8\nvn 0 0 -5\nf 1//1 2//1 3//2\nl 1 2 3\n'
    r = expect('obj/normals.obj', text.encode(), tris=1, lines=2, lo=(0, 0, 0), hi=(10, 10, 0))
    check('obj/normals.obj', near(r.v['n'][r.t[0], :3] / 32767, [(0, .6, .8), (0, .6, .8), (0, 0, -1)], 1e-4), 'normals')
    r = expect('obj/colours.obj', b'v 0 0 0 1 0 0\nv 1 0 0 0 1 0\nv 0 1 0 0 0 1\nf 1 2 3\n', colors=[
        (255, 0, 0, 255), (0, 255, 0, 255), (0, 0, 255, 255)])
    r = expect('obj/colours 255.obj', b'v 0 0 0 1 255 0 0\nv 1 0 0 1 255 0 0\nv 0 1 0 1 255 0 0\nf 1 2 3\n', colors=[
        (255, 0, 0, 255)])

    # Materials: a box with a colour or a picture to each side
    v, t = mk.box(0, 0, 0, 10, 10, 10)
    corners = ['1', '2', '3', '4']
    mtl = ('newmtl red one\nKd 1 0 0\nKa 0 0 0\nnewmtl glass\nKd 0 0.5 1\nd 0.25\nnewmtl also glass\nKd 0 0.5 1\nTr 0.75\n'
           'newmtl map\nKd 0.2 0.2 0.2\nmap_Kd -s 1 1 1 -clamp on tex\\my picture.png\nnewmtl tga\nmap_Kd tex/two.tga\n'
           'newmtl lost\nKd 0 1 0\nmap_Kd nowhere.png\n')
    put('obj/some materials.mtl', mtl.encode())
    put('obj/tex/my picture.png', mk.png(mk.quarters()))
    put('obj/tex/two.tga', mk.tga(mk.quarters()))
    names = ['red one', 'glass', 'also glass', 'map', 'tga', 'lost']
    text = 'mtllib some materials.mtl\n' + ''.join('v %g %g %g\n' % tuple(p) for p in v) + 'vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n'
    for name, (a, b, c), (_, _, d) in zip(names, t[::2], t[1::2]):
        text += 'usemtl %s\nf ' % name + ' '.join('%d/%s' % (i + 1, k) for i, k in zip((a, b, c, d), corners)) + '\n'
    r = expect('obj/materials.obj', text.encode(), tris=12, volume=1000, closed=True, note='picture not found: nowhere', colors=[
        (255, 0, 0, 255), (0, 128, 255, 64), (255, 255, 255, 255), (0, 255, 0, 255)])
    check('obj/materials.obj', sorted((int(g['texture']), int(g['clear']), int(g['count'])) for g in r.g) == [
        (-1, 0, 12), (-1, 1, 12), (0, 0, 6), (1, 0, 6)], 'groups %s' % r.g)
    side = np.unique(r.t.ravel()[r.g['first'][r.g['texture'] == 0][0]:][:6])
    check('obj/materials.obj', {tuple(x) for x in r.v['uv'][side]} == {(0, 0), (1, 0), (1, 1), (0, 1)}, 'picture places')
    # (a name that isn't there, a file that isn't there, a name with .. in it)
    expect('obj/no materials.obj', text.replace('mtllib some materials.mtl', 'mtllib ../secret.mtl C:/x.mtl').encode(),
           tris=12, colors=[(0, 0, 0, 0)])

    # Thousands of changes of material are still few groups
    text = 'mtllib some materials.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\n'
    text += ''.join('usemtl %s\nf 1 2 3\n' % ('map' if i & 1 else 'red one') for i in range(5000))
    r = expect('obj/changes.obj', text.encode(), tris=5000)
    check('obj/changes.obj', len(r.g) == 2, '%d groups' % len(r.g))

    expect('obj/bad faces.obj', b'v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\nf 1 2 4\nf 0 1 2\nf 1 2\nf -9 1 2\nf a b c\nv 1 2\nf 1 2 4\n',
           tris=1, note='6 damaged parts')
    expect('obj/curves.obj', b'v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\ncstype bezier\ndeg 3\ncurv 0 1 1 2 3 1\n', tris=1,
           note='curved surfaces')
    refuse('obj/empty.obj', b'# nothing\n', 'not an OBJ')
    refuse('obj/only places.obj', b'v 1 2 3\nv 4 5 6\n', 'nothing in it')


def threemf():
    v, t = mk.torus()
    vol = mk.mesh_volume(v, t)
    torus = '<object id="1" type="model">%s</object>' % mk.mesh_xml(v, t)
    whole = dict(tris=len(t), lo=(-40, -40, -10), hi=(40, 40, 10), volume=vol, rel=1e-5, closed=True, note='', up='Z')
    item = '<item objectid="1"/>'

    def one(resources, build=item, **k):
        return mk.threemf({'3D/3dmodel.model': mk.model_xml(resources, build, **k)})
    expect('3mf/torus.3mf', one(torus), unit='mm', **whole)
    expect('3mf/inch.3mf', one(torus, unit='inch'), unit='in', **whole)
    expect('3mf/no unit.3mf', one(torus, unit=''), unit='mm', **whole)
    expect('3mf/utf-16.3mf', one(torus, encoding='utf-16'), **whole)
    xml = mk.model_xml(torus, item)
    expect('3mf/stored.3mf', mk.threemf({'3D/3dmodel.model': xml}, stored=True), **whole)
    expect('3mf/zip64.3mf', mk.threemf({'3D/3dmodel.model': xml}, zip64=True), **whole)
    expect('3mf/other name.3mf', mk.threemf({'a/B &.MODEL': xml}, root='/A/b &amp;.model'), **whole)
    expect('3mf/no rels.3mf', mk.threemf({'3D/3dmodel.model': xml}, rels=False), **whole)
    expect('3mf/comment.3mf', mk.threemf({'3D/3dmodel.model': xml})[:-2] + struct.pack('<H', 300) + b'PK\5\6' * 75, **whole)

    # Objects made of objects, turned, moved, mirrored; a modifier shape (type other) that isn't shown
    v, t = mk.box(0, 0, 0, 10, 20, 30)
    box = '<object id="7">%s</object>' % mk.mesh_xml(v, t)
    turn = '0 1 0 -1 0 0 0 0 1 100 0 0'     # a quarter turn round z, then 100 along x: to 80..100, 0..10, 0..30
    mirror = '-1 0 0 0 1 0 0 0 1 0 0 0'     # to -10..0, 0..20, 0..30
    twice = '2 0 0 0 2 0 0 0 2 0 0 50'      # to 0..20, 0..40, 50..110
    made = ('<object id="8"><components><component objectid="7" transform="%s"/><component objectid="7" transform="%s"/>'
            '<component objectid="9"/></components></object>' % (turn, mirror))
    other = '<object id="9" type="other">%s</object>' % mk.mesh_xml(v + 500, t)
    r = expect('3mf/components.3mf', one(box + other + made, '<item objectid="8"/><item objectid="7" transform="%s"/>' % twice),
               tris=36, lo=(-10, 0, 0), hi=(100, 40, 110), volume=6000 + 6000 + 48000, closed=True, note='')
    check('3mf/components.3mf', r.normal_error() < 1e-6, 'normals off by %g' % r.normal_error())
    expect('3mf/nested.3mf', one(box + made.replace('<component objectid="9"/>', '') + '<object id="10"><components><component '
           'objectid="8" transform="%s"/></components></object>' % twice, '<item objectid="10" transform="%s"/>' % turn),
           tris=24, lo=(100 - 40, -20, 50), hi=(100, 200, 110), volume=96000)
    expect('3mf/only other.3mf', one(other, '<item objectid="9"/>'), tris=12, note='')
    expect('3mf/no build.3mf', one(box + made.replace('<component objectid="9"/>', ''), ''), tris=24, volume=12000)
    expect('3mf/lost part.3mf', one(box + made, '<item objectid="8"/><item objectid="77"/>'), tris=24, note='2 damaged parts')

    # Parts in files of their own (Production)
    far = mk.model_xml(box, '')
    expect('3mf/parts.3mf', mk.threemf({'3D/3dmodel.model': mk.model_xml(
        '<object id="1"><components><component p:path="/3D/Objects/one.model" objectid="7"/></components></object>',
        item + '<item p:path="/3D/Objects/one.model" objectid="7" transform="%s"/>' % turn), '3D/Objects/one.model': far}),
        tris=24, volume=12000, lo=(0, 0, 0), hi=(100, 20, 30), note='')

    # Colours: materials, colours at corners, a picture, mixtures, layers
    mats = ('<basematerials id="2"><base name="a" displaycolor="#FF0000"/><base name="b" displaycolor="#00ff0080"/>'
            '</basematerials><m:colorgroup id="3"><m:color color="#0000FF"/><m:color color="#FFFFFFFF"/></m:colorgroup>')
    props = ['', '', 'pid="2" p1="1"', 'pid="2" p1="1"', 'pid="3" p1="0" p2="1" p3="0"'] + [''] * 7
    r = expect('3mf/colours.3mf', one(mats + '<object id="1" pid="2" pindex="0">%s</object>' % mk.mesh_xml(v, t, props)),
               tris=12, volume=6000, colors=[(255, 0, 0, 255), (0, 255, 0, 128), (0, 0, 255, 255), (255, 255, 255, 255)])
    check('3mf/colours.3mf', sorted((int(g['clear']), int(g['count'])) for g in r.g) == [(0, 30), (1, 6)], 'groups %s' % r.g)
    tex = ('<m:texture2d id="4" path="/3D/Textures/q.png" contenttype="image/png"/><m:texture2dgroup id="5" texid="4">'
           '<m:tex2coord u="0" v="0"/><m:tex2coord u="1" v="0"/><m:tex2coord u="1" v="1"/><m:tex2coord u="0" v="1"/>'
           '</m:texture2dgroup>')
    mix = ('<m:compositematerials id="6" matid="2" matindices="0 1"><m:composite values="0.5 0.5"/></m:compositematerials>'
           '<m:multiproperties id="8" pids="2 3"><m:multi pindices="0 0"/><m:multi pindices="1"/></m:multiproperties>')
    props = ['pid="5" p1="0" p2="1" p3="2"', 'pid="5" p1="0" p2="2" p3="3"', 'pid="6" p1="0"', 'pid="8" p1="0"'] + ['pid="8" p1="1"'] * 8
    r = expect('3mf/picture.3mf', mk.threemf({'3D/3dmodel.model': mk.model_xml(
        mats + tex + mix + '<object id="1">%s</object>' % mk.mesh_xml(v, t, props), item),
        '3D/Textures/q.png': mk.png(mk.quarters())}), tris=12, note='',
        colors=[(255, 255, 255, 255), (128, 128, 0, 192), (0, 0, 255, 255)])
    check('3mf/picture.3mf', [int(g['count']) for g in r.g if g['texture'] == 0] == [6], 'groups %s' % r.g)
    expect('3mf/beams.3mf', one('<object id="1"><mesh><vertices><vertex x="0" y="0" z="0"/><vertex x="5" y="6" z="7"/></vertices>'
           '<triangles/><b:beamlattice><b:beams><b:beam v1="0" v2="1"/><b:beam v1="0" v2="9"/></b:beams></b:beamlattice></mesh>'
           '</object>'), tris=0, lines=1, hi=(5, 6, 7), lo=(0, 0, 0), note='beams')

    # An object in itself, and one that doubles a hundred times over: refused or cut off, not followed for ever
    Read(put('3mf/itself.3mf', one('<object id="1"><components><component objectid="1"/></components></object>')))
    many = box + ''.join('<object id="%d"><components><component objectid="%d"/><component objectid="%d"/></components></object>' % (
        i + 8, i + 7, i + 7) for i in range(30))
    refuse('3mf/doubling.3mf', one(many, '<item objectid="37"/>'), 'too many')
    refuse('3mf/not a zip.3mf', b'solid' * 100, 'not a 3MF')
    refuse('3mf/no model.3mf', mk.threemf({'a.txt': b'hello'}), 'no model')
    refuse('3mf/empty.3mf', one('', ''), 'nothing in it')
    refuse('3mf/cut.3mf', one(torus)[:-30], 'not a 3MF|cut short')


def turned(degrees, order=0):
    """Turned round x, y and z, in the order FBX numbers, as a 3 x 3 matrix"""
    c, s = np.cos(np.radians(degrees)), np.sin(np.radians(degrees))
    one = [np.array([[1, 0, 0], [0, c[0], -s[0]], [0, s[0], c[0]]]), np.array([[c[1], 0, s[1]], [0, 1, 0], [-s[1], 0, c[1]]]),
           np.array([[c[2], -s[2], 0], [s[2], c[2], 0], [0, 0, 1]])]
    out = np.eye(3)
    for axis in ((0, 1, 2), (0, 2, 1), (1, 2, 0), (1, 0, 2), (2, 0, 1), (2, 1, 0))[order]:
        out = one[axis] @ out
    return out


class Placed:
    """Where a model is, worked out from the formula in Autodesk's help ("Computing transformation matrices")"""

    def __init__(self, parent=None, move=(0, 0, 0), turn=(0, 0, 0), size=(1, 1, 1), order=0, active=True, before=(0, 0, 0), after=(0, 0, 0),
                 turn_offset=(0, 0, 0), turn_pivot=(0, 0, 0), size_offset=(0, 0, 0), size_pivot=(0, 0, 0), inherit=0,
                 own_move=(0, 0, 0), own_turn=(0, 0, 0), own_size=(1, 1, 1)):
        self.given = dict(
            Lcl__Translation=move, Lcl__Rotation=turn, Lcl__Scaling=size, RotationOrder=order, RotationActive=int(active), PreRotation=before,
            PostRotation=after, RotationOffset=turn_offset, RotationPivot=turn_pivot, ScalingOffset=size_offset, ScalingPivot=size_pivot,
            InheritType=inherit, GeometricTranslation=own_move, GeometricRotation=own_turn, GeometricScaling=own_size)
        self.given = {k: tuple(float(x) for x in v) if isinstance(v, tuple) else v for k, v in self.given.items()}

        def four(m=np.eye(3), o=(0, 0, 0)):
            out = np.eye(4)
            out[:3, :3], out[:3, 3] = m, o
            return out

        def to(o):
            return four(o=np.asarray(o, float))
        back = np.negative
        turns = turned(before) @ turned(turn, order) @ turned(after).T if active else turned(turn)
        self.size = np.diag(np.asarray(size, float))
        local = (to(move) @ to(turn_offset) @ to(turn_pivot) @ four(turns) @ to(back(turn_pivot)) @ to(size_offset) @ to(size_pivot)
                 @ four(self.size) @ to(back(size_pivot)))
        if parent is None:
            self.all, self.turn = local, turns
        else:
            self.all, self.turn = parent.all @ local, parent.turn @ turns
            scaling = parent.turn.T @ parent.all[:3, :3]
            if inherit == 2:
                scaling = scaling @ np.linalg.inv(parent.size)
            if inherit != 1:
                self.all[:3, :3] = self.turn @ scaling @ self.size
        self.mesh = self.all @ to(own_move) @ four(turned(own_turn)) @ four(np.diag(np.asarray(own_size, float)))

    def at(self, points):
        return np.asarray(points, float) @ self.mesh[:3, :3].T + self.mesh[:3, 3]


def fbx():
    v, t = mk.torus()
    whole = dict(tris=len(t), lo=(-40, -40, -10), hi=(40, 40, 10), volume=mk.mesh_volume(v, t), rel=1e-5, closed=True, note='', up='Y',
                 unit='cm')

    def both(name, scene, **k):
        """As a binary and a text file"""
        scenes.append((name, scene))
        expect('fbx/%s text.fbx' % name, scene.text(), **k)
        return expect('fbx/%s.fbx' % name, scene.binary(), **k)
    for six in (False, True):
        s = mk.Scene(six)
        s.mesh(v, t)
        n = 'six' if six else 'seven'
        for name, data, says in (
                ('', s.binary(), 'binary'), (' stored', s.binary(deflate=False), 'binary'), (' text', s.text(), 'text'),
                (' text crlf', s.text(eol='\r\n'), 'text'), (' text cr', s.text(eol='\r'), 'text'), (' text wrapped', s.text(wrap=5), 'text')):
            r = expect('fbx/%s%s.fbx' % (n, name), data, **whole)
            check('fbx/%s%s.fbx' % (n, name), r.format == 'FBX %s (%s)' % ('6.1' if six else '7.4', says), r.format)
            check('fbx/%s%s.fbx' % (n, name), len(r.v) == len(v) and r.normal_error() < .02, '%d vertices' % len(r.v))
        if not six:
            r = expect('fbx/seven wide.fbx', s.binary(7700), **whole)
            check('fbx/seven wide.fbx', r.format == 'FBX 7.7 (binary)', r.format)

    # Polygons: a box's, an L's ends, a comb, a triangle with two edges by themselves
    b, _ = mk.box(1, 2, 3, 11, 22, 33)
    s = mk.Scene()
    s.mesh(b, mk.BOX_FACES)
    r = both('box', s, tris=12, volume=6000, lo=(1, 2, 3), hi=(11, 22, 33), closed=True, colors=[(0, 0, 0, 0)])
    check('fbx/box.fbx', len(r.v) == 24 and r.normal_error() < 1e-6, '%d vertices, normals off by %g' % (len(r.v), r.normal_error()))
    ell = [(0, 0), (40, 0), (40, 10), (10, 10), (10, 30), (0, 30)]
    n = len(ell)
    s = mk.Scene()
    s.mesh([(x, y, z) for z in (0, 5) for x, y in ell], [tuple(reversed(range(n))), tuple(range(n, 2 * n))] + [
        (i, (i + 1) % n, n + (i + 1) % n, n + i) for i in range(n)])
    both('ell', s, tris=2 * 4 + 2 * n, volume=600 * 5, area=2 * 600 + 140 * 5, closed=True)
    teeth = np.array([(x, 100 if x % 2 else 1) for x in range(400)] + [(399, 0), (0, 0)], float)
    s = mk.Scene()
    s.mesh([(x, 0, z) for x, z in teeth], [tuple(range(len(teeth)))])
    both('comb', s, tris=len(teeth) - 2, rel=1e-5,
         area=abs((teeth[:, 0] * np.roll(teeth[:, 1], -1) - teeth[:, 1] * np.roll(teeth[:, 0], -1)).sum() / 2))
    s = mk.Scene()
    s.mesh(b, [(0, 1, 2), (5, 6), (7,), (4, 7)])
    both('edges', s, tris=1, lines=2, note='')

    # Normals, given each way they can be; what's made of a wrong one is worked out here
    L = mk.Scene.layer
    four = [(0, 0, 0), (9, 0, 0), (9, 9, 0), (0, 9, 0)]
    two = [(0, 1, 2), (0, 2, 3)]
    a, c, up = (0, .6, .8), (.6, 0, .8), (0, 0, 1)
    for name, layer, want in (
            ('corner', L('Normal', [a, a, c, c, a, a]), [a, a, c, c, a, a]),
            ('corner index', L('Normal', [c, a], index=[0, 0, 1, 1, 0, 1]), [c, c, a, a, c, a]),
            ('point', L('Normal', [a, c, a, c], 'ByVertice'), [a, c, a, a, a, c]),
            ('point index', L('Normal', [a, c], 'ByControlPoint', index=[1, 1, 0, 0]), [c, c, a, c, a, a]),
            ('face', L('Normal', [a, c], 'ByPolygon'), [a, a, a, c, c, c]),
            ('same', L('Normal', [c], 'AllSame'), [c] * 6),
            ('no index', L('Normal', [a, a, c, c, a, a], reference='IndexToDirect'), [a, a, c, c, a, a]),
            ('not unit', L('Normal', [np.multiply(a, 50)], 'AllSame'), [a] * 6),
            ('by edge', L('Normal', [a] * 5, 'ByEdge'), [up] * 6),
            ('out of range', L('Normal', [a], index=[0, 0, 7, -1, 0, 0]), [a, a, up, up, a, a]),
            ('too few', L('Normal', [a, a]), [a, a, up, up, up, up])):
        s = mk.Scene()
        s.mesh(four, two, layer)
        r = both('normals ' + name, s, tris=2)
        check('fbx/normals ' + name, r.ok and near(r.v['n'][r.t.ravel(), :3] / 32767, want, 1e-4), 'normals %s' % (
            r.v['n'][r.t.ravel(), :3] / 32767).round(2).tolist() if r.ok else '')

    # Placements, against the formula worked out here: everything at once, each order of turning, each way of taking a
    # parent's scaling, mirrored ones. A lopsided solid, so that anything out of place shows
    p, f = np.array([(0, 0, 0), (7, 1, 0), (1, 5, 1), (2, 1, 3)], float), [(0, 2, 1), (0, 1, 3), (1, 2, 3), (2, 0, 3)]
    size = mk.mesh_volume(p, np.array(f))
    flat = np.array([(b - a) for a, b in zip(p[[q[0] for q in f]], p[[q[1] for q in f]])])
    face_n = np.cross(flat, p[[q[2] for q in f]] - p[[q[0] for q in f]])

    def tries():
        rng = np.random.default_rng(7)

        def some(by):
            return tuple(rng.uniform(-by, by, 3).round(3).tolist())
        yield 'moved', [dict(move=(5., 6, 7))]
        yield 'turned', [dict(turn=(90., 0, 0))]
        yield 'before', [dict(before=(-90., 0, 0), turn=(0., 30, 0))]
        yield 'not active', [dict(before=(-90., 20, 0), after=(0., 10, 5), turn=(10., 20, 30), order=3, active=False)]
        for order in range(6):
            yield 'order %d' % order, [dict(turn=(20., 35, 50), order=order)]
        for inherit in range(3):
            yield 'inherit %d' % inherit, [dict(size=(1., 2, 3), turn=(0., 0, 30)), dict(turn=(40., 20, 10), size=(2., 1, .5), inherit=inherit),
                                           dict(turn=(15., 0, 70), move=(1., 2, 3), inherit=inherit)]
        yield 'mirrored', [dict(size=(-1., 2, 1))]
        yield 'mirrored twice', [dict(size=(-1., 2, 1)), dict(size=(1., 1, -1), turn=(10., 20, 30), inherit=1)]
        yield 'own mirrored', [dict(own_size=(1., -1, 1), own_turn=(0., 0, 45), own_move=(1., 2, 3))]
        yield 'own not passed on', [dict(own_move=(100., 0, 0), own_size=(5., 5, 5)), dict(move=(1., 0, 0))]
        yield 'many turns', [dict(turn=(360. * 1000 + 30, -720 * 5000., 45))]
        for k in range(12):
            yield 'all %d' % k, [dict(
                move=some(20), turn=some(180), size=tuple(np.abs(some(2)).round(3) + .2), order=int(rng.integers(0, 6)), before=some(90),
                after=some(90), turn_offset=some(5), turn_pivot=some(5), size_offset=some(5), size_pivot=some(5),
                inherit=int(rng.integers(0, 3)), own_move=some(5), own_turn=some(90), own_size=tuple(np.abs(some(2)).round(3) + .2)) for _ in range(3)]
    for name, chain in tries():
        for six in (False, True):
            s = mk.Scene(six)
            parent, where = None, None
            for i, one in enumerate(chain):
                where = Placed(where, **one)
                parent = s.mesh(p, f, L('Normal', face_n, 'ByPolygon'), to=parent, **where.given) if i == len(chain) - 1 else s.model(
                    parent, 'Null', **where.given)
            file = 'fbx/place %s%s.fbx' % (name, ' six' if six else '')
            r = expect(file, s.binary() if len(name) % 2 == six else s.text(), tris=4, rel=1e-4, note='', closed=True,
                       volume=size * abs(np.linalg.det(where.mesh[:3, :3])), damage=name in ('all 1', 'inherit 2'))
            if r.ok:
                want = where.at(p)
                got = {tuple(sorted(map(tuple, (r.p[q].round(3) + 0.0).tolist()))) for q in r.t}
                off = max(np.abs(np.array(sorted(map(tuple, r.p[q]))) - np.array(sorted(map(tuple, want[list(w)])))).max() for q, w in zip(r.t, f))
                check(file, off < 2e-3, 'off by %g: %s' % (off, got))
                check(file, r.normal_error() < 5e-5, 'normals off by %g' % r.normal_error())

    # Axes and units
    for name, axes, up, want in (
            ('z up', dict(UpAxis=2, FrontAxis=1, FrontAxisSign=-1), 'Z', lambda x, y, z: (x, y, z)),
            ('turned round', dict(FrontAxisSign=-1, CoordAxisSign=-1), 'Y', lambda x, y, z: (x, y, z)),
            ('x up', dict(UpAxis=0, FrontAxis=2, CoordAxis=1, CoordAxisSign=-1), 'Y', lambda x, y, z: (-y, x, z)),
            ('left-handed', dict(FrontAxisSign=-1), 'Y', lambda x, y, z: (x, y, -z)),
            ('upside down', dict(UpAxisSign=-1, CoordAxisSign=-1), 'Y', lambda x, y, z: (-x, -y, z)),
            ('no axes', dict(UpAxis=7), 'Y', lambda x, y, z: (x, y, z))):
        for six in (False, True):
            s = mk.Scene(six, **axes)
            s.mesh(p, f)
            r = expect('fbx/%s%s.fbx' % (name, ' six' if six else ''), s.binary(), tris=4, volume=size, up=up, closed=True, rel=1e-5)
            q = np.array([want(*x) for x in p])
            check('fbx/%s.fbx' % name, near(r.lo, q.min(0), 1e-5) and near(r.hi, q.max(0), 1e-5), 'box %s %s' % (r.lo, r.hi))
    for cm, unit, by in ((.1, 'mm', 1), (1., 'cm', 1), (100., 'm', 1), (2.54, 'in', 1), (30.48, 'ft', 1), (7.5, 'cm', 7.5), (0., 'cm', 1)):
        s = mk.Scene(UnitScaleFactor=cm)
        s.mesh(b, mk.BOX_FACES)
        expect('fbx/unit %g.fbx' % cm, s.text(), unit=unit, lo=np.array((1, 2, 3)) * by, hi=np.array((11, 22, 33)) * by, damage=False)

    # One mesh in three places, one of them in another
    s = mk.Scene()
    m = s.mesh(b, mk.BOX_FACES)
    s.link(s.last_geometry, s.model(m, Lcl__Translation=(100., 0., 0.)))
    s.link(s.last_geometry, s.model(Lcl__Scaling=(-2., 2., 2.)))
    both('instances', s, tris=36, volume=6000 * 10, lo=(-22, 2, 3), hi=(111, 44, 66), closed=True, note='')

    # Materials: for each face, one for all, none, see-through ones, an old name for the colour, more than there are
    s = mk.Scene()
    m = s.mesh(b, mk.BOX_FACES, L('Material', [0, 1, 2, 3, 4, 9], 'ByPolygon'))
    for k in (dict(DiffuseColor=(1., 0., 0.)), dict(DiffuseColor=(0., 1., .5), DiffuseFactor=.5), dict(Diffuse=(0., 0., 1.)),
              dict(DiffuseColor=(1., 1., 0.), TransparentColor=(1., 1., 1.), TransparencyFactor=.75),
              dict(DiffuseColor=(1., 0., 1.), Opacity=.5, TransparencyFactor=0.)):
        s.add('Material', '', [('ShadingModel', ['lambert'], None)], m, **k)
    r = both('materials', s, tris=12, volume=6000, closed=True, note='', colors=[
        (255, 0, 0, 255), (0, 128, 64, 255), (0, 0, 255, 255), (255, 255, 0, 64), (255, 0, 255, 128), (0, 0, 0, 0)])
    check('fbx/materials.fbx', sorted((int(g['clear']), int(g['count'])) for g in r.g) == [(0, 24), (1, 12)], 'groups %s' % r.g)
    s = mk.Scene()
    m = s.mesh(b, mk.BOX_FACES, L('Material', [1], 'AllSame'))
    s.add('Material', '', to=m, DiffuseColor=(1., 0., 0.)), s.add('Material', '', to=m)
    both('material for all', s, tris=12, colors=[(204, 204, 204, 255)])  # (what its kind has when it doesn't say)
    s = mk.Scene()
    m = s.mesh(b, mk.BOX_FACES)
    s.add('Material', '', to=m, DiffuseColor=(1., 0., 0.), TransparentColor=(1., 1., 1.), TransparencyFactor=1.)
    both('wholly clear', s, tris=12, colors=[(255, 0, 0, 255)])

    # Colours at corners: instead of the material's, unless they're all white
    points = [(1., 0., 0., 1.), (0., 1., 0., 0.)] * 4
    for name, values, want in (('colours', points, [(255, 0, 0, 255), (0, 255, 0, 255)]), ('white', [(1.,) * 4] * 8, [(0, 0, 255, 255)])):
        s = mk.Scene()
        m = s.mesh(b, mk.BOX_FACES, L('Color', values, 'ByVertice'))
        s.add('Material', '', to=m, DiffuseColor=(0., 0., 1.))
        both(name, s, tris=12, colors=want)

    # Pictures: in the file, beside it, gone; which set of places they use, moved and scaled; their alpha
    png = mk.png(mk.quarters())
    put('fbx/tex/side.png', png)
    put('fbx/near.png', png)
    corners = [(0, 0), (1, 0), (1, 1), (0, 1)]
    uv = L('UV', corners, index=[0, 1, 2, 3] * 6, name='map1')
    other = L('UV', [(.5, .5)], 'AllSame', name='light', nth=1)
    for name, texture, note in (
            ('picture inside', dict(content=png), ''), ('picture beside', dict(file='D:\\a\\b\\tex\\side.png', relative='..\\b\\tex\\side.png'), ''),
            ('picture near', dict(relative='../../far/near.png'), ''), ('picture empty', dict(content=b'', relative='tex/side.png'), ''),
            ('picture gone', dict(), 'picture not found: nowhere.png'), ('picture damaged', dict(content=b'not a picture' * 9), 'picture not found')):
        s = mk.Scene()
        m = s.mesh(b, mk.BOX_FACES, uv, other)
        s.picture(s.add('Material', '', to=m, DiffuseColor=(1., 0., 0.)), UVSet='map1', **texture)
        r = both(name, s, tris=12, note=note, colors=[(255, 0, 0, 255) if note else (255,) * 4])
        check('fbx/%s.fbx' % name, note or [int(g['texture']) for g in r.g] == [0], 'groups %s' % r.g)
        check('fbx/%s.fbx' % name, note or {tuple(x) for x in r.v['uv'].tolist()} == {(0, 1), (1, 1), (1, 0), (0, 0)}, 'picture places')
    for name, texture, want in (('second set', dict(UVSet='light'), {(.5, .5)}), ('no such set', dict(UVSet='what'), {(0, 1), (1, 1), (1, 0), (0, 0)}),
                                ('laid', dict(Scaling=(2., 4., 1.), Translation=(.5, .25, 0.)), {(.5, .75), (2.5, .75), (2.5, -3.25), (.5, -3.25)}),
                                ('laid old', dict(uv=(.5, .25, 2, 4)), {(.5, .75), (2.5, .75), (2.5, -3.25), (.5, -3.25)})):
        s = mk.Scene()
        m = s.mesh(b, mk.BOX_FACES, uv, other)
        s.picture(s.add('Material', '', to=m), content=png, **texture)
        r = both('picture ' + name, s, tris=12, note='')
        check('fbx/picture ' + name, {tuple(x) for x in r.v['uv'].tolist()} == want, 'places %s' % {tuple(x) for x in r.v['uv'].tolist()})
    half = np.dstack([mk.quarters(), np.full((64, 64), 128, np.uint8)])
    for name, slots, clear in (('solid', ['DiffuseColor'], 0), ('clear', ['DiffuseColor', 'TransparentColor'], 1)):
        s = mk.Scene()
        m = s.mesh(b, mk.BOX_FACES, uv)
        k = s.add('Material', '', to=m)
        tex = s.picture(k, slots[0], mk.png(half))
        for slot in slots[1:]:
            s.link(tex, k, slot)
        r = both('picture ' + name, s, tris=12, note='')
        check('fbx/picture ' + name, [int(g['clear']) for g in r.g] == [clear], 'groups %s' % r.g)
    s = mk.Scene()
    m = s.mesh(b, mk.BOX_FACES, uv)
    s.picture(s.add('LayeredTexture', '', to=s.add('Material', '', to=m), slot='DiffuseColor'), None, png)
    r = both('picture layered', s, tris=12, note='')
    check('fbx/picture layered', [int(g['texture']) for g in r.g] == [0], 'groups %s' % r.g)
    # Version 6: pictures belong to the model, and faces say which
    s = mk.Scene(True)
    m = s.mesh(b, mk.BOX_FACES, uv, L('Texture', [0, 0, 1, 1, -1, -1], 'ByPolygon'), L('Material', [0], 'AllSame'))
    s.add('Material', '', to=m, DiffuseColor=(0., 1., 0.))
    s.picture(m, None, png), s.picture(m, None, None, relative='near.png')
    r = both('picture six', s, tris=12, note='', colors=[(255,) * 4, (0, 255, 0, 255)])
    check('fbx/picture six', sorted((int(g['texture']), int(g['count'])) for g in r.g) == [(-1, 12), (0, 12), (1, 12)], 'groups %s' % r.g)

    # What isn't shown, and what's said of it
    s = mk.Scene()
    group = s.model(None, 'LodGroup')
    for x in (10, 20, 30):
        s.mesh(b, mk.BOX_FACES[:x // 10], to=group)
    both('levels', s, tris=2, note='')
    s = mk.Scene()
    s.mesh(b, mk.BOX_FACES)
    off = s.mesh(b + 100, mk.BOX_FACES, Visibility=0.)
    s.mesh(b + 200, mk.BOX_FACES, to=off), s.mesh(b + 50, mk.BOX_FACES, to=off, Visibility__Inheritance=0), s.mesh(b + 300, mk.BOX_FACES, Show=0)
    both('hidden', s, tris=24, hi=(61, 72, 83), note='3 hidden objects not shown')
    s = mk.Scene()
    s.mesh(b, mk.BOX_FACES, Visibility=0.)
    both('all hidden', s, tris=12, note='')
    s = mk.Scene()
    s.mesh(b, mk.BOX_FACES)
    for moves in ((1., 1., 1.), (1., 1., 2.)):
        s.add('AnimationCurve', '', [('KeyTime', [np.arange(3, dtype='<i8')], None), ('KeyValueFloat', [np.array(moves, '<f4')], None)])
    both('animated', s, tris=12, note='animation')
    s.objects.pop()
    both('not animated', s, tris=12, note='')
    s = mk.Scene()
    s.mesh(b, mk.BOX_FACES)
    s.add('Geometry', 'NurbsSurface', [('Points', [np.zeros(16)], None)], s.model()), s.add('Geometry', 'Shape', [('Indexes', [np.arange(3)], None)])
    both('nurbs too', s, tris=12, note='not shown: NurbsSurface')
    s = mk.Scene()
    s.add('Geometry', 'NurbsSurface', [('Points', [np.zeros(16)], None)], s.model())
    refuse('fbx/only nurbs.fbx', s.binary(), 'no meshes.*NurbsSurface')
    s = mk.Scene()
    s.model(s.model(None, 'LimbNode'), 'LimbNode')
    refuse('fbx/only bones.fbx', s.text(), 'no meshes')
    refuse('fbx/empty.fbx', mk.Scene().binary(), 'no meshes')

    # Files that make little sense
    s = mk.Scene()
    s.mesh(b, [(0, 1, 2), (0, 1, 8), (0, 99999999, 2), (2, 1, 3)])
    both('bad faces', s, tris=2, note='2 damaged faces')
    s.objects[-1][2][2][1][0][-1] = 3  # (the last face has no end)
    both('no end', s, tris=1, note='3 damaged faces')
    s = mk.Scene()
    one = s.mesh(b, mk.BOX_FACES, Lcl__Translation=(1., 0., 0.))
    two = s.model(one)
    s.links = s.links[1:]
    s.link(one, two), s.link(two, two), s.link(5, 6)
    both('in itself', s, tris=12)
    s = mk.Scene()
    s.mesh(v, t, L('Normal', [(0, 0, 1)], 'AllSame'), L('UV', np.zeros((len(t) * 3, 2))))
    s.links = []
    both('no links', s, tris=len(t), volume=whole['volume'], rel=1e-5)
    whole_file = s.binary(deflate=False)
    expect('fbx/cut short.fbx', whole_file[:whole_file.index(b'Connections') - 400], note='cut short', tris=len(t), closed=True)
    s = mk.Scene()  # records in records, thousands deep: passed over
    s.mesh(b, mk.BOX_FACES)
    deep = b'Model: 1, "a" {\n' * 3000
    both('box again', s, tris=12)
    expect('fbx/deep.fbx', deep + b'}' * 3000 + s.text(), tris=12, note='', damage=False)
    refuse('fbx/deep open.fbx', deep + b'}' * 2900 + s.text(), 'not an FBX')
    refuse('fbx/version 5.fbx', s.text(5800), 'only 6 and 7')
    refuse('fbx/version 5 binary.fbx', s.binary(5000), 'only 6 and 7')
    refuse('fbx/words.fbx', b'these are just words: and more, {of them}\n' * 20, 'not an FBX')
    refuse('fbx/short.fbx', s.binary()[:24], 'cut short')
    refuse('fbx/only a head.fbx', s.binary()[:27], 'cut short')
    # Counts and sizes that can't be
    for k, (a, n) in enumerate(((b'd\x18\0\0\0\1\0\0\0', b'd\xff\xff\xff\xff\1\0\0\0'), (b'd\x18\0\0\0\1\0\0\0', b'd\x19\0\0\0\1\0\0\0'),
                                (b'i\x18\0\0\0\1\0\0\0', b'i\xff\xff\xff\x7f\0\0\0\0'), (b'i\x18\0\0\0\1\0\0\0', b'x\x18\0\0\0\1\0\0\0'))):
        d = s.binary()
        check('fbx/counts %d.fbx' % k, a in d, 'nothing to change')
        r = Read(put('fbx/counts %d.fbx' % k, d.replace(a, n)))
        check('fbx/counts %d.fbx' % k, r.code in (0, 1) and r.seconds < 5, 'exit %s after %.1f s' % (r.code, r.seconds))


def dxf():
    D = mk.Drawing
    pi = np.pi

    def drawing(*entities, **k):
        d = D(**k)
        for e in entities:
            d.entities.append(e)
        return d

    def lines(name, d, length, rel=2e-4, data=None, **k):
        r = expect('dxf/%s.dxf' % name, data or d.text(), **k)
        check('dxf/%s.dxf' % name, r.ok and near(r.length(), length, length * rel + 1e-9), '%.9g long, not %.9g' % (
            r.length() if r.ok else 0, length))
        return r
    E = D.entity
    d = drawing(E('LINE', p10=(1, 2, 0), p11=(4, 6, 0)), E('LINE', p10=(1, 2, 0), p11=(1, 12, 0)))
    flat = dict(lines=2, lo=(1, 2, 0), hi=(4, 12, 0), flat=True, unit='mm', note='', up='Z')
    lines('line', d, 15, **flat)
    lines('line lf', d, 15, data=d.text(eol='\n'), **flat)
    lines('line binary', d, 15, data=d.binary(), **flat)
    lines('line binary old', d, 15, data=d.binary(two=False), **flat)
    lines('line only', d, 15, data=d.text(tags=[(0, 'SECTION'), (2, 'ENTITIES')] + sum(d.entities, []) + [(0, 'ENDSEC'), (0, 'EOF')]),
          lines=2)
    lines('line in space', drawing(E('LINE', p10=(0, 0, 0), p11=(3, 4, 12))), 13, flat=False, hi=(3, 4, 12))
    for units, name in ((1, 'in'), (6, 'm'), (0, '')):
        expect('dxf/units %d.dxf' % units, drawing(*d.entities, units=units).text(), unit=name)

    lines('circle', drawing(E('CIRCLE', (40, 5.0), p10=(10, 20, 0))), 10 * pi, lo=(5, 15, 0), hi=(15, 25, 0), by=2e-3, flat=True)
    lines('circle on edge', drawing(E('CIRCLE', (40, 5.0), p10=(10, 20, 3), p210=(1, 0, 0))), 10 * pi, lo=(3, 5, 15),
          hi=(3, 15, 25), by=2e-3, flat=False)  # (its plane's x is y, and its y is z)
    lines('arc', drawing(E('ARC', (40, 2.0), (50, 350.0), (51, 100.0), p10=(0, 0, 0))), 2 * pi * 2 * 110 / 360,
          hi=(2, 2, 0), lo=(2 * np.cos(np.radians(100)), 2 * np.sin(np.radians(350)), 0), by=1e-3)
    lines('arc upside down', drawing(E('ARC', (40, 2.0), (50, 0.0), (51, 90.0), p10=(1, 0, 0), p210=(0, 0, -1))), pi,
          lo=(-3, 0, 0), hi=(-1, 2, 0), by=1e-3)
    lines('ellipse', drawing(E('ELLIPSE', (40, 0.5), (41, 0.0), (42, 2 * pi), p10=(0, 0, 0), p11=(0, 10, 0))), 48.4422411,
          lo=(-5, -10, 0), hi=(5, 10, 0), by=2e-3)
    square = [(90, 4), (70, 1)] + [t for x, y in ((0, 0), (10, 0), (10, 10), (0, 10)) for t in ((10, float(x)), (20, float(y)))]
    lines('lwpolyline', drawing(E('LWPOLYLINE', square)), 40, lines=4, tris=0)
    slot = [(90, 4), (70, 1)] + [t for x, y, b in ((0, 0, 0), (10, 0, 1), (10, 4, 0), (0, 4, 1)) for t in (
        (10, float(x)), (20, float(y)), (42, float(b)))]
    lines('bulges', drawing(E('LWPOLYLINE', slot)), 20 + 4 * pi, lo=(-2, 0, 0), hi=(12, 4, 0), by=1e-3)
    r = lines('wide', drawing(E('LWPOLYLINE', (43, 2.0), square)), 40, tris=8, lo=(-1, -1, 0), hi=(11, 11, 0))
    check('dxf/wide.dxf', near(r.area(), 144 - 64, 1e-3), 'area %g' % r.area())
    old = [E('POLYLINE', (66, 1), (70, 1), p10=(0, 0, 0))] + [E('VERTEX', (42, b), p10=(x, y, 0)) for x, y, b in (
        (0, 0, 0.0), (10, 0, 1.0), (10, 4, 0.0), (0, 4, 1.0))] + [E('SEQEND')]
    lines('polyline', drawing(*old), 20 + 4 * pi, lo=(-2, 0, 0), hi=(12, 4, 0), by=1e-3)
    old = [E('POLYLINE', (66, 1), (70, 8), p10=(0, 0, 0))] + [E('VERTEX', (70, 32), p10=p) for p in (
        (0, 0, 0), (3, 4, 0), (3, 4, 12))] + [E('SEQEND')]
    lines('polyline 3d', drawing(*old, E('LINE', p10=(0, 0, 0), p11=(1, 0, 0))), 18, lines=3, flat=False)

    # A quarter circle as a rational spline; a straight cubic; points with a smooth curve through them
    q = [(70, 4), (71, 2), (72, 6), (73, 3), (74, 0)] + [(40, float(k)) for k in (0, 0, 0, 1, 1, 1)]
    q += [(41, 1.0), (41, 2 ** -.5), (41, 1.0)] + [t for p in ((4, 0, 0), (4, 4, 0), (0, 4, 0)) for t in D.at(10, p)]
    lines('spline', drawing(E('SPLINE', q)), 2 * pi, lo=(0, 0, 0), hi=(4, 4, 0))
    r = lines('spline fit', drawing(E('SPLINE', (70, 8), (71, 3), (72, 0), (73, 0), (74, 13), [t for a in range(13) for t in D.at(
        11, (4 * np.cos(a * pi / 6), 4 * np.sin(a * pi / 6), 0))])), 8 * pi, rel=3e-3)

    # Fills
    def hatch(paths, solid=1, style=0, pattern=()):
        return E('HATCH', *D.at(10, (0, 0, 0)), *D.at(210, (0, 0, 1)), (2, 'SOLID' if solid else 'X'), (70, solid), (71, 0),
                 (91, len(paths)), *[t for p in paths for t in p], (75, style), (76, 1), *pattern, (98, 0))

    def ring(points, bulges=None):
        return [(92, 3), (72, int(bool(bulges))), (73, 1), (93, len(points))] + [t for i, (x, y) in enumerate(points) for t in [
            (10, float(x)), (20, float(y))] + ([(42, float(bulges[i]))] if bulges else [])] + [(97, 0)]
    def sq(a, b):
        return [(a, a), (b, a), (b, b), (a, b)]
    for style, size in ((0, 100 - 36 + 4), (1, 100 - 36), (2, 100)):
        expect('dxf/hatch style %d.dxf' % style, drawing(hatch([ring(sq(0, 10)), ring(sq(2, 8)[::-1]), ring(sq(4, 6))], style=style)).text(),
               area=size, lines=0, flat=True)
    expect('dxf/hatch round.dxf', drawing(hatch([ring([(0, 0), (4, 0)], (1, 1))])).text(), area=4 * pi, rel=1e-3)
    edges = [(92, 1), (93, 4), (72, 1), (10, 0.0), (20, 0.0), (11, 8.0), (21, 0.0), (72, 2), (10, 8.0), (20, 2.0), (40, 2.0),
             (50, -90.0), (51, 90.0), (73, 1), (72, 1), (10, 8.0), (20, 4.0), (11, 0.0), (21, 4.0), (72, 3), (10, 0.0), (20, 2.0),
             (11, 0.0), (21, 2.0), (40, 0.5), (50, 0.0), (51, 180.0), (73, 1), (97, 1), (330, '1F')]
    expect('dxf/hatch edges.dxf', drawing(hatch([edges])).text(), area=32 + 2 * pi + pi, rel=1e-3, lo=(-1, 0, 0), hi=(10, 4, 0), by=2e-3)
    cw = [(92, 1), (93, 1), (72, 2), (10, 5.0), (20, 5.0), (40, 3.0), (50, 0.0), (51, 360.0), (73, 0), (97, 0)]
    expect('dxf/hatch clockwise.dxf', drawing(hatch([cw])).text(), area=9 * pi, rel=1e-3)
    level = [(52, 0.0), (41, 1.0), (77, 0), (78, 1), (53, 0.0), (43, 0.0), (44, 0.5), (45, 0.0), (46, 1.0), (79, 0)]
    lines('hatch lines', drawing(hatch([ring(sq(0, 10)), ring(sq(2, 8))], 0, pattern=level)), 10 * 10 - 6 * 6, lines=10 + 6, tris=0)
    dashed = level[:-1] + [(79, 2), (49, 0.5), (49, -0.5)]
    lines('hatch dashes', drawing(hatch([ring(sq(0, 10))], 0, pattern=dashed)), 50, tris=0)
    slanted = [(52, 45.0), (41, 1.0), (77, 0), (78, 1), (53, 45.0), (43, 0.0), (44, 0.0), (45, -.05), (46, .05), (79, 0)]
    lines('hatch slanted', drawing(hatch([ring(sq(0, 10))], 0, pattern=slanted)), 100 / (.05 * 2 ** .5), rel=1e-2)
    expect('dxf/hatch no pattern.dxf', drawing(hatch([ring(sq(0, 10))], 0, pattern=[(78, 0)])).text(), area=100)
    expect('dxf/solid.dxf', drawing(E('SOLID', (62, 1), p10=(0, 0, 0), p11=(4, 0, 0), p12=(0, 3, 0), p13=(4, 3, 0))).text(),
           area=12, tris=2, colors=[(255, 0, 0, 255)])

    # Faces: a box of 3DFACEs, the same as a list of places and faces, a grid, a MESH
    v, t = mk.box(0, 0, 0, 10, 20, 30)
    box = dict(tris=12, volume=6000, closed=True, flat=False, lo=(0, 0, 0), hi=(10, 20, 30))
    quads = [(a, b, c, e) for (a, b, c), (_, _, e) in zip(t[::2], t[1::2])]
    faces = [E('3DFACE', *[x for i, k in enumerate(q) for x in D.at(10 + i, v[k])]) for q in quads]
    expect('dxf/3dface.dxf', drawing(*faces).text(), **box)
    expect('dxf/3dface binary.dxf', drawing(*faces).binary(), **box)
    three = [E('3DFACE', *[x for i, k in enumerate((*f, f[2])) for x in D.at(10 + i, v[k])]) for f in t]
    expect('dxf/3dface three.dxf', drawing(*three).text(), **box)
    poly = [E('POLYLINE', (66, 1), (70, 64), (71, 8), (72, 6), p10=(0, 0, 0))] + [E('VERTEX', (70, 192), p10=p) for p in v]
    poly += [E('VERTEX', (70, 128), *[(71 + i, int(k + 1) * (-1 if i == 1 else 1)) for i, k in enumerate(q)], p10=(0, 0, 0))
             for q in quads] + [E('SEQEND')]
    expect('dxf/polyface.dxf', drawing(*poly).text(), **box)
    tv, tt = mk.torus(nu=24, nv=12)
    grid = [E('POLYLINE', (66, 1), (70, 16 | 1 | 32), (71, 24), (72, 12), p10=(0, 0, 0))] + [
        E('VERTEX', (70, 64), p10=p) for p in tv] + [E('SEQEND')]
    expect('dxf/grid.dxf', drawing(*grid).text(), tris=len(tt), volume=mk.mesh_volume(tv, tt), rel=3e-3, closed=True)
    m = [(71, 2), (72, 0), (91, 0), (92, 8)] + [x for p in v for x in D.at(10, p)] + [(93, 30)] + [
        (90, int(k)) for q in quads for k in (4, *q)] + [(94, 1), (90, 0), (90, 1), (95, 1), (140, 0.0)]
    expect('dxf/mesh.dxf', drawing(E('MESH', *m)).text(), **box)
    lines('thick', drawing(E('LINE', (39, 5.0), p10=(0, 0, 0), p11=(10, 0, 0))), 20, tris=2, area=50, flat=False)

    # Blocks: moved, turned, stretched, mirrored, in rows, in blocks; what "by block" and layer 0 mean there
    d = D()
    d.layer('RED', 1), d.layer('off', -3), d.layer('frozen', 4, flags=1), d.layer('true', 7, rgb=0xd23456)
    d.block('ONE', [E('LINE', (62, 0), p10=(1, 1, 0), p11=(2, 1, 0)), E('LINE', p10=(1, 1, 0), p11=(1, 2, 0)),
                    E('LINE', (62, 256), p10=(2, 1, 0), p11=(2, 2, 0), layer='true')], base=(1, 1, 0))
    d.block('TWO', [E('INSERT', (2, 'one'), (41, 2.0), (42, 2.0), p10=(0, 0, 0)), E('INSERT', (2, 'TWO'), p10=(0, 0, 0))])
    d.add('INSERT', (2, 'ONE'), (62, 5), (50, 90.0), p10=(10, 0, 0), layer='RED')
    d.add('INSERT', (2, 'TWO'), (41, -1.0), p10=(-5, 0, 0), layer='RED')
    d.add('INSERT', (2, 'ONE'), (70, 3), (71, 2), (44, 5.0), (45, 7.0), p10=(20, 0, 0))
    d.add('INSERT', (2, 'ONE'), p10=(99, 99, 0), layer='frozen')
    d.add('INSERT', (2, 'missing'), p10=(99, 99, 0))
    d.add('LINE', p10=(99, 99, 0), p11=(100, 100, 0), layer='OFF')
    d.add('LINE', (60, 1), p10=(99, 99, 0), p11=(100, 100, 0))
    d.add('LINE', (67, 1), p10=(99, 99, 0), p11=(100, 100, 0))
    r = lines('blocks', d, 3 + 6 + 18, lo=(-7, 0, 0), hi=(31, 8, 0), note='')
    got = [tuple(int(x) for x in c) for c in r.l['rgba'][:6]]
    blue, red, own, white = (0, 0, 255, 255), (255, 0, 0, 255), (0xd2, 0x34, 0x56, 255), (255, 255, 255, 255)
    check('dxf/blocks.dxf', got == [blue, red, own, red, red, own], 'colours %s' % got)
    ends = r.l['a'][:1] + r.origin, r.l['b'][:1] + r.origin
    check('dxf/blocks.dxf', near(ends[0], (10, 0, 0), 1e-5) and near(ends[1], (10, 1, 0), 1e-5), 'turned to %s %s' % ends)
    expect('dxf/paper only.dxf', drawing(E('LINE', (67, 1), p10=(1, 1, 0), p11=(2, 2, 0))).text(), lines=1)
    deep = D()
    deep.block('B0', [E('LINE', p10=(0, 0, 0), p11=(1, 0, 0))])
    for i in range(30):
        deep.block('B%d' % (i + 1), [E('INSERT', (2, 'B%d' % i), p10=(x, 0, 0)) for x in (0, 1)])
    deep.add('INSERT', (2, 'B30'), p10=(0, 0, 0))
    refuse('dxf/doubling.dxf', deep.text(), 'too many')
    dim = D()
    dim.block('*D1', [E('LINE', p10=(0, 5, 0), p11=(10, 5, 0)), E('MTEXT', (40, 1.0), (71, 5), (1, '10'), p10=(5, 6, 0))])
    dim.add('DIMENSION', (2, '*D1'), (70, 32), p10=(10, 5, 0), p11=(5, 6, 0), p13=(0, 0, 0), p14=(10, 0, 0))
    r = lines('dimension', dim, 10, lines=1, note='')
    check('dxf/dimension.dxf', len(r.t) > 10, 'no text')

    # Dashes
    d = D(LTSCALE=(40, 2.0))
    d.ltype('DASHED', .5, -.25), d.ltype('DOTS', 0.0, -.25), d.layer('hidden', 3, 'dashed')
    d.add('LINE', p10=(0, 0, 0), p11=(30, 0, 0), layer='hidden')
    lines('dashes', d, 20, lines=20, colors=[])
    d.entities = [E('LINE', (6, 'DOTS'), p10=(0, 0, 0), p11=(10, 0, 0)), E('LINE', (6, 'DASHED'), p10=(0, 1, 0), p11=(1, 1, 0))]
    lines('dots', d, 1, lines=21 + 1)

    # Text: as tall as a capital should be, and where its justification puts it
    def text(s, *tags, **k):
        return E('TEXT', (40, 10.0), (1, s), *tags, **k)

    def box_of(name, d, **k):
        r = expect('dxf/%s.dxf' % name, d if isinstance(d, bytes) else d.text(), **k)
        return (r.lo, r.hi, r) if r.ok else (np.zeros(3), np.zeros(3), r)
    lo, hi, r = box_of('text', drawing(text('HE', p10=(100, 50, 0))), flat=True, lines=0)
    check('dxf/text.dxf', near((lo[1], hi[1]), (50, 60), .05) and 100 < lo[0] < 102 and 116 < hi[0] < 120, 'box %s %s' % (lo, hi))
    width = hi[0] - lo[0]
    lo, hi, r = box_of('text turned', drawing(text('HE', (50, 90.0), p10=(100, 50, 0))))
    check('dxf/text turned.dxf', near((lo[0], hi[0]), (90, 100), .05) and near(hi[1] - lo[1], width, .05), 'box %s %s' % (lo, hi))
    lo, hi, r = box_of('text middle', drawing(text('HIH', (72, 4), p10=(0, 0, 0), p11=(100, 50, 0))))
    check('dxf/text middle.dxf', near((lo + hi) / 2, (100, 50, 0), .05), 'middle %s' % ((lo + hi) / 2))
    lo, hi, r = box_of('text right top', drawing(text('HE', (72, 2), (73, 3), p10=(0, 0, 0), p11=(100, 50, 0))))
    check('dxf/text right top.dxf', near((hi[1], lo[1]), (50, 40), .05) and 98 < hi[0] < 100, 'box %s %s' % (lo, hi))
    lo, hi, r = box_of('text fit', drawing(text('HIH', (72, 5), p10=(0, 0, 0), p11=(60, 0, 0))))
    check('dxf/text fit.dxf', near((hi[1], lo[1]), (10, 0), .05) and 54 < hi[0] - lo[0] < 60, 'box %s %s' % (lo, hi))
    codes = [len(box_of('text codes %d' % i, drawing(text(s, p10=(0, 0, 0)), version=v).text(encoding=e))[2].t) for i, (s, v, e) in enumerate((
        ('90%%d %%c5 %%p1', 'AC1015', 'cp1252'), ('90\xb0 \\U+23005 \xb11', 'AC1015', 'cp1252'),
        ('90\xb0 \u23005 \xb11', 'AC1021', 'utf-8'), ('%%06590', 'AC1015', 'cp1252'), ('A90', 'AC1015', 'cp1252')))]
    check('dxf/text codes', codes[0] == codes[1] == codes[2] and codes[3] == codes[4], 'triangles %s' % codes)
    lo, hi, r = box_of('mtext', drawing(E('MTEXT', (40, 10.0), (41, 0.0), (71, 1), (1, 'H\\P{\\H2x;\\C1;H}'), p10=(100, 50, 0))), colors=[
        (255, 255, 255, 255), (255, 0, 0, 255)])
    check('dxf/mtext.dxf', near(hi[1], 50, .05) and near(lo[1], 50 - 10 - 5 / 3 * 20, .1), 'box %s %s' % (lo, hi))
    words = E('MTEXT', (40, 10.0), (41, 90.0), (71, 5), (3, 'HHHH HH'), (1, 'HH HHHH HHHH'), p10=(0, 0, 0))
    lo, hi, r = box_of('mtext wrapped', drawing(words))
    check('dxf/mtext wrapped.dxf', near(hi[1] - lo[1], 10 + 50 / 3, .1) and hi[0] - lo[0] < 90 and near(hi[1] + lo[1], 0, .1),
          'box %s %s' % (lo, hi))
    lo, hi, r = box_of('mtext along', drawing(E('MTEXT', (40, 10.0), (71, 7), (1, 'HE'), p10=(0, 0, 0), p11=(0, 1, 0))))
    check('dxf/mtext along.dxf', near((lo[0], hi[0]), (-10, 0), .05), 'box %s %s' % (lo, hi))
    box_of('mtext codes', drawing(E('MTEXT', (40, 10.0), (71, 1), (1, '\\A1;\\fTimes New Roman|b1|i0|c0|p18;\\LA\\l \\S1/2; \\S+0.1^-0.2; '
           '\\pxqc;\\T1.2;\\W.8;\\Q15;b^Ic%%d\\~\\\\\\{\\}\\c255;d\\'), p10=(0, 0, 0), p101=())), note='')
    d = D()
    d.style('T', family='Times New Roman', bold=True), d.style('F', 'timesbd.ttf'), d.style('S', 'romans.shx')
    n = []
    for s in 'TFS':
        d.entities = [text('Ag', (7, s), p10=(0, 0, 0))]
        n.append(len(box_of('style ' + s, d)[2].t))
    check('dxf/style', n[0] == n[1] != n[2], 'triangles %s' % n)

    lines('leader', drawing(E('LEADER', (71, 0), (76, 3), *D.at(10, (0, 0, 0)), *D.at(10, (3, 4, 0)), *D.at(10, (6, 4, 0)))), 8)
    ml = [(270, 2), (300, 'CONTEXT_DATA{'), (40, 1.0), *D.at(10, (8, 9, 0)), (41, 2.0), (290, 1), (304, 'NOTE'), *D.at(11, (0, 0, 1)),
          *D.at(12, (8, 9, 0)), *D.at(13, (1, 0, 0)), (45, 1.0), (171, 1), (302, 'LEADER{'), (290, 1), *D.at(10, (7, 8, 0)),
          *D.at(11, (1, 0, 0)), (40, 1.0), (304, 'LEADER_LINE{'), *D.at(10, (4, 4, 0)), (91, 0), (305, '}'), (271, 0), (303, '}'),
          (301, '}'), (140, 0.5)]
    r = lines('multileader', drawing(E('MULTILEADER', *ml)), 5, lines=1, note='')
    check('dxf/multileader.dxf', len(r.t) > 20, 'no text')
    expect('dxf/left out.dxf', drawing(E('LINE', p10=(0, 0, 0), p11=(1, 1, 0)), E('3DSOLID', (70, 1), (1, 'nonsense')), E('XLINE')).text(),
           lines=1, note='not shown: .*3DSOLID')
    refuse('dxf/words.dxf', b'these are just words\nand more\n' * 20, 'not a DXF')
    refuse('dxf/empty.dxf', D().text(), 'nothing in this drawing')
    refuse('dxf/only solid.dxf', drawing(E('3DSOLID', (70, 1))).text(), '3DSOLID')


def step():
    S = mk.Step
    pi, N = np.pi, mk.step_number

    def part(faces, s, closed=True, **k):
        s.product(s.shape([s.solid(faces, closed)], **k))
        return s.text()

    def solid(name, faces, s, volume, rel=2e-3, data=None, curved=.05, **k):
        """Closed, as big as it should be, its normals along its faces"""
        r = expect('step/%s.step' % name, data or part(faces, s), volume=volume, rel=rel, closed=True, note='', by=k.pop('by', .02), **k)
        check('step/%s.step' % name, r.ok and r.normal_error() < curved, 'normals %.3g off at %s' % ((r.normal_error(), r.worst_normal()) if r.ok else (9, '')))
        return r

    def round_one(side, low, high, how='seam', s=None, curve=None):
        """Something turned round the z axis, between two flat ends; (radius, height) each"""
        s = s or S()
        a, b = s.circle((0, 0, low[1]), low[0]), s.circle((0, 0, high[1]), high[0])
        return s, [s.round_side(side(s), a, b, how, curve=curve and curve(s)), s.face(s.plane((0, 0, low[1]), (0, 0, -1)), [(a[0], False)]),
                   s.face(s.plane((0, 0, high[1]), (0, 0, 1)), [(b[0], True)])]
    box = dict(tris=12, lo=(0, 0, 0), hi=(10, 20, 30), lines=12, up='Z', flat=False, curved=1e-6, rel=1e-9)
    s = S()
    solid('box', s.block((0, 0, 0), (10, 20, 30)), s, 6000, unit='mm', colors=[(0, 0, 0, 0)], **box)
    check('step/box.step', 'AP214' in Read(os.path.join(args.out, 'step/box.step')).format, 'not AP214')
    expect('step/box.stp', s.text(spaced=True), volume=6000, **{k: v for k, v in box.items() if k not in ('curved', 'rel')})
    s = S()
    solid('box backwards planes', s.block((0, 0, 0), (10, 20, 30), back=True), s, 6000, **box)
    for unit, name in (('in', 'in'), ('m', 'm'), ('cm', 'cm')):
        s = S('CONFIG_CONTROL_DESIGN', unit=unit, degrees=True)
        solid('box ' + unit, s.block((0, 0, 0), (10, 20, 30)), s, 6000, unit=name, **box)

    # Each surface, its outline with a seam and as two rings by themselves
    cyl = pi * 25 * 12
    for how in ('seam', 'rings'):
        s, f = round_one(lambda s: s.add("CYLINDRICAL_SURFACE('',%s,5.)" % s.place()), (5, 0), (5, 12), how)
        solid('cylinder ' + how, f, s, cyl, lo=(-5, -5, 0), hi=(5, 5, 12), lines=None)
        s, f = round_one(lambda s: s.add("CONICAL_SURFACE('',%s,5.,%s)" % (s.place(), N(np.arctan(-.25)))), (5, 0), (2, 12), how)
        solid('cone ' + how, f, s, pi * 12 / 3 * (25 + 10 + 4))
        s, f = round_one(lambda s: s.add("CONICAL_SURFACE('',%s,3.,30.)" % s.place((0, 0, 2))), (3, 2), (3 + 6 * 3 ** -.5, 8), how,
                         S(degrees=True))
        r = 3 + 6 * 3 ** -.5
        solid('cone degrees ' + how, f, s, pi * 6 / 3 * (9 + 3 * r + r * r))
        # (a hole through a block)
        s = S()
        a, b = s.circle((5, 5, 0), 3), s.circle((5, 5, 8), 3)
        f = s.block((0, 0, 0), (10, 10, 8))[:4] + [
            s.flat([(0, 0, 0), (0, 10, 0), (10, 10, 0), (10, 0, 0)], [(a[0], True)]),
            s.flat([(0, 0, 8), (10, 0, 8), (10, 10, 8), (0, 10, 8)], [(b[0], False)]),
            s.round_side(s.add("CYLINDRICAL_SURFACE('',%s,3.)" % s.place((5, 5, 0))), a, b, how, inside=True)]
        solid('hole ' + how, f, s, 800 - pi * 9 * 8)

    def ball(s, r=10.0, o=(0, 0, 0)):
        return s.add("SPHERICAL_SURFACE('',%s,%s)" % (s.place(o), N(r)))

    def ring(s, big=10.0, small=3.0):
        return s.add("TOROIDAL_SURFACE('',%s,%s,%s)" % (s.place(), N(big), N(small)))
    whole, tube = 4000 * pi / 3, 2 * pi ** 2 * 10 * 9
    s = S()
    solid('sphere bare', [s.add("ADVANCED_FACE('',(),%s,.T.)" % ball(s))], s, whole, rel=5e-3, lo=(-10, -10, -10), hi=(10, 10, 10))
    s = S()
    solid('sphere vertex', [s.face(ball(s), s.add("VERTEX_LOOP('',%s)" % s.vertex((0, 0, 10))))], s, whole, rel=5e-3)
    s = S()
    half = s.arc((0, 0, 0), 10, -90, 90, z=(0, -1, 0))
    solid('sphere seam', [s.face(ball(s), [half, (half[0], False)])], s, whole, rel=5e-3, lines=0)
    s = S()
    e = s.circle((0, 0, 6), 8)
    cut = s.plane((0, 0, 6), (0, 0, 1))
    solid('sphere cut', [s.face(ball(s), [(e[0], True)][::-1] and [(e[0], False)]), s.face(s.add("PLANE('',%s)" % s.place(
        (0, 0, 6), (0, 0, -1))), [(e[0], True)], same=False)], s, whole - pi * 16 / 3 * 26, rel=5e-3, hi=(10, 10, 6), lo=(-10, -10, -10))
    s = S()
    e = s.circle((0, 0, 6), 8)
    solid('sphere cap', [s.face(ball(s), [(e[0], True)]), s.face(s.plane((0, 0, 6), (0, 0, -1)), [(e[0], False)])], s,
          pi * 16 / 3 * 26, rel=8e-3, lo=(-8, -8, 6), hi=(8, 8, 10))
    for name, z in (('side', (1, 0, 0)), ('back', (-1, .2, .3))): # (a flat cut where the outline goes round no pole)
        s = S()
        z = mk.unit_vector(z)
        x = mk.unit_vector(np.cross(z, (0, 0, 1)))
        e = s.circle(z * 8, 6, z=z, x=x)
        solid('sphere flat ' + name, [s.face(ball(s), [(e[0], False)]), s.face(s.plane(z * 8, z), [(e[0], True)])], s,
              whole - pi * 4 / 3 * 28, rel=5e-3)
        s = S()
        e = s.circle(z * 8, 6, z=z, x=x)
        solid('sphere lens ' + name, [s.face(ball(s), [(e[0], True)]), s.face(s.plane(z * 8, -z), [(e[0], False)])], s,
              pi * 4 / 3 * 28, rel=1e-2)
    s = S()  # an eighth, with one corner at a pole
    a, b, c = s.arc((0, 0, 0), 10, 0, 90), s.arc((0, 0, 0), 10, 0, 90, z=(1, 0, 0), x=(0, 1, 0)), s.arc(
        (0, 0, 0), 10, 0, 90, z=(0, 1, 0), x=(0, 0, 1))
    o, px, py, pz = (0., 0., 0.), (10., 0., 0.), (0., 10., 0.), (0., 0., 10.)
    solid('sphere eighth', [s.face(ball(s), [a, b, c]), s.face(s.plane(o, (0, 0, -1)), [s.edge(o, py), (a[0], False), s.edge(px, o)]),
                            s.face(s.plane(o, (-1, 0, 0)), [s.edge(o, pz), (b[0], False), s.edge(py, o)]),
                            s.face(s.plane(o, (0, -1, 0)), [s.edge(o, px), (c[0], False), s.edge(pz, o)])], s, whole / 8, rel=8e-3,
          lo=(0, 0, 0), hi=(10, 10, 10))
    s = S()
    tip = s.circle((0, 0, 0), 5)
    cone = s.add("CONICAL_SURFACE('',%s,5.,%s)" % (s.place(z=(0, 0, -1)), N(np.arctan(.5))))
    solid('cone tip vertex', [s.add("ADVANCED_FACE('',(%s,%s),%s,.T.)" % (s.add("FACE_BOUND('',%s,.T.)" % s.loop(tip)), s.add(
        "FACE_BOUND('',%s,.T.)" % s.add("VERTEX_LOOP('',%s)" % s.vertex((0, 0, 10)))), cone)), s.face(s.plane((0, 0, 0), (0, 0, -1)), [
            (tip[0], False)])], s, pi * 250 / 3, lo=(-5, -5, 0), hi=(5, 5, 10))
    s = S()
    tip = s.circle((0, 0, 0), 5)
    cone = s.add("CONICAL_SURFACE('',%s,0.,%s)" % (s.place((0, 0, 10), (0, 0, -1)), N(np.arctan(.5))))
    up = s.edge((5., 0., 0.), (0., 0., 10.))
    solid('cone tip seam', [s.face(cone, [tip, up, (up[0], False)]), s.face(s.plane((0, 0, 0), (0, 0, -1)), [(tip[0], False)])], s,
          pi * 250 / 3, lo=(-5, -5, 0), hi=(5, 5, 10))
    s = S()
    solid('torus vertex', [s.face(ring(s), s.add("VERTEX_LOOP('',%s)" % s.vertex((13, 0, 0))))], s, tube, rel=8e-3,
          lo=(-13, -13, -3), hi=(13, 13, 3))
    s = S()
    a, b = s.circle((0, 0, 0), 13), s.circle((10, 0, 0), 3, z=(0, -1, 0))
    solid('torus seams', [s.face(ring(s), [a, b, (a[0], False), (b[0], False)])], s, tube, rel=8e-3)
    s = S()  # a quarter of one: rings that go the short way round
    a, b = s.circle((10, 0, 0), 3, z=(0, -1, 0)), s.circle((0, 10, 0), 3, z=(1, 0, 0), x=(0, 1, 0))
    ends = [s.face(s.plane((10, 0, 0), (0, -1, 0)), [(a[0], True)]), s.face(s.plane((0, 10, 0), (-1, 0, 0)), [(b[0], False)])]
    solid('torus quarter', [s.face(ring(s), [(a[0], False)], [(b[0], True)])] + ends, s, tube / 4, rel=8e-3, lo=(0, 0, -3), hi=(13, 13, 3))
    s = S()  # its outer half, and a band inside
    a, b = s.circle((0, 0, 3), 10), s.circle((0, 0, -3), 10)
    inner = s.add("CYLINDRICAL_SURFACE('',%s,10.)" % s.place())
    solid('torus outside', [s.face(ring(s), [(b[0], True)], [(a[0], False)]), s.round_side(inner, b, a, 'rings', inside=True)], s,
          pi * 9 / 2 * 2 * pi * (10 + 4 / pi), rel=1e-2)
    a, b = s.circle((0, 0, 3), 10), s.circle((0, 0, -3), 10)
    s.items = s.items[:]
    s2 = S()
    a, b = s2.circle((0, 0, 3), 10), s2.circle((0, 0, -3), 10)
    inner = s2.add("CYLINDRICAL_SURFACE('',%s,10.)" % s2.place())
    solid('torus inside', [s2.face(ring(s2), [(a[0], True)], [(b[0], False)]), s2.round_side(inner, b, a, 'rings')], s2,
          pi * 9 / 2 * 2 * pi * (10 - 4 / pi), rel=1e-2)

    s = S()  # a ring of three arcs, one of them next to nothing
    a, b = s.circle((0, 0, 0), 5), s.circle((0, 0, 12), 5)
    p, q, r = (5., 0., 12.), (-5., 0., 12.), (-5., -2e-9, 12.)
    b = [s.edge(x, y, s.add("CIRCLE('',%s,5.)" % s.place((0, 0, 12)))) for x, y in ((p, q), (q, r), (r, p))]
    solid('cylinder hair', [s.face(s.add("CYLINDRICAL_SURFACE('',%s,5.)" % s.place()), [a], [(e[0], False) for e in b[::-1]]),
                            s.face(s.plane((0, 0, 0), (0, 0, -1)), [(a[0], False)]), s.face(s.plane((0, 0, 12), (0, 0, 1)), b)], s, cyl)

    # A window in a cylinder's side, wherever it is round it
    for turn in (40, 170, 350):
        s = S()
        a, b = s.circle((0, 0, 0), 5), s.circle((0, 0, 12), 5)
        side = s.add("CYLINDRICAL_SURFACE('',%s,5.)" % s.place())
        low, high = s.arc((0, 0, 4), 5, turn, turn + 40), s.arc((0, 0, 8), 5, turn, turn + 40)
        c = [tuple(np.round([5 * np.cos(np.radians(t)), 5 * np.sin(np.radians(t)), z], 12) + 0.0) for t, z in (
            (turn, 4), (turn + 40, 4), (turn + 40, 8), (turn, 8))]
        d = [tuple(np.round([3 * np.cos(np.radians(t)), 3 * np.sin(np.radians(t)), z], 12) + 0.0) for t, z in (
            (turn, 4), (turn + 40, 4), (turn + 40, 8), (turn, 8))]
        up, dn = s.edge(c[1], c[2]), s.edge(c[3], c[0])
        bound = [(high[0], True), (up[0], False), (low[0], False), (dn[0], False)]
        f = [s.face(side, [a, s.edge((5., 0., 0.), (5., 0., 12.)), (b[0], False), s.edge((5., 0., 12.), (5., 0., 0.))][0:4], bound)]
        if turn == 350:  # (the seam would go through it: two rings then)
            f = [s.face(side, [(a[0], True)], [(b[0], False)], bound)]
        f += [s.face(s.plane((0, 0, 0), (0, 0, -1)), [(a[0], False)]), s.face(s.plane((0, 0, 12), (0, 0, 1)), [(b[0], True)])]
        il, ih = s.arc((0, 0, 4), 3, turn, turn + 40), s.arc((0, 0, 8), 3, turn, turn + 40)
        f += [s.face(s.plane((0, 0, 4), (0, 0, 1)), [low, s.edge(c[1], d[1]), (il[0], False), s.edge(d[0], c[0])]),
              s.face(s.plane((0, 0, 8), (0, 0, -1)), [(high[0], False), s.edge(c[3], d[3]), ih, s.edge(d[2], c[2])]),
              s.flat([c[0], d[0], d[3], c[3]]), s.flat([d[1], c[1], c[2], d[2]]),
              s.face(s.add("CYLINDRICAL_SURFACE('',%s,3.)" % s.place()), [il, s.edge(d[1], d[2]), (ih[0], False), s.edge(d[3], d[0])])]
        solid('window %d' % turn, f, s, cyl - 16 * 4 * pi * 40 / 360)

    # Free-form: a pillow whose height is known; a cylinder and a sphere as splines; pieces without knots of their own
    bump = [[(x * 4, y * 4, 9 if 0 < x < 3 and 0 < y < 3 else 0) for y in range(4)] for x in range(4)]
    for kind in ('B_SPLINE_SURFACE_WITH_KNOTS', 'BEZIER_SURFACE', 'QUASI_UNIFORM_SURFACE'):
        s = S()
        c = [(0., 0., 0.), (12., 0., 0.), (12., 12., 0.), (0., 12., 0.)]
        top = s.spline_surface(bump, [0, 1], [4, 4], [0, 1], [4, 4], kind=kind)
        solid('pillow ' + kind[:6].lower(), [s.face(top, [s.edge(*e) for e in zip(c, c[1:] + c[:1])]), s.flat(c[::-1])], s, 144 * 9 / 4,
              rel=6e-3, lo=(0, 0, 0), hi=(12, 12, 9 * 9 / 16), by=.03)
    w = 2 ** -.5
    around, wr = [(1, 0), (1, 1), (0, 1), (-1, 1), (-1, 0), (-1, -1), (0, -1), (1, -1), (1, 0)], [1, w] * 4 + [1]
    for how in ('seam', 'rings'):
        s, f = round_one(lambda s: s.spline_surface([[(5 * x, 5 * y, z) for z in (0, 12)] for x, y in around], [0, 1, 2, 3, 4], [
            3, 2, 2, 2, 3], [0, 12], [2, 2], 2, 1, [[x, x] for x in wr]), (5, 0), (5, 12), how)
        solid('spline cylinder ' + how, f, s, cyl, lo=(-5, -5, 0), hi=(5, 5, 12))
    # The same with v from 0 to almost nothing, or to a huge number: whole, or left out and said
    for high, fine in (1e-6, True), (1e6, True), (1e-12, False), (1e-30, False), (1e-300, False), (1e30, False), (1e300, False):
        for how in ('seam', 'rings'):
            s, f = round_one(lambda s: s.spline_surface([[(5 * x, 5 * y, z) for z in (0, 12)] for x, y in around], [0, 1, 2, 3, 4], [
                3, 2, 2, 2, 3], [0, high], [2, 2], 2, 1, [[x, x] for x in wr]), (5, 0), (5, 12), how)
            name = 'v to %g %s' % (high, how)
            if fine:
                solid(name, f, s, cyl, lo=(-5, -5, 0), hi=(5, 5, 12))
                continue
            r = Read(put('step/%s.step' % name, part(f, s)))
            check('step/%s.step' % name, r.ok and r.seconds < 5 and (near(r.volume(), cyl, cyl * 2e-3) or 'not shown' in r.note),
                  'exit %s, %s' % (r.code, r.note))
    s = S()
    up, wu = [(0, -1), (1, -1), (1, 0), (1, 1), (0, 1)], [1, w, 1, w, 1]
    f = s.spline_surface([[(10 * x * r, 10 * y * r, 10 * z) for r, z in up] for x, y in around], [0, 1, 2, 3, 4], [3, 2, 2, 2, 3], [0, 1, 2], [
        3, 2, 3], 2, 2, [[a * b for b in wu] for a in wr])
    solid('spline sphere', [s.add("ADVANCED_FACE('',(),%s,.T.)" % f)], s, whole, rel=6e-3, lo=(-10, -10, -10), hi=(10, 10, 10))
    s = S()
    e = s.circle((0, 0, 6), 8)
    f = s.spline_surface([[(10 * x * r, 10 * y * r, 10 * z) for r, z in up] for x, y in around], [0, 1, 2, 3, 4], [3, 2, 2, 2, 3], [0, 1, 2], [
        3, 2, 3], 2, 2, [[a * b for b in wu] for a in wr])
    solid('spline sphere cap', [s.face(f, [(e[0], True)]), s.face(s.plane((0, 0, 6), (0, 0, -1)), [(e[0], False)])], s,
          pi * 16 / 3 * 26, rel=1e-2)

    # Moved and turned curves
    s = S()
    oval = [(8, 0), (8, 4), (-8, 4), (-8, 0), (-8, -4), (8, -4), (8, 0)]
    k, t = [0, .5, 1], [4, 3, 4]
    low, high = (s.spline([(x, y, z) for x, y in oval], k, t, closed=True) for z in (0, 10))
    a, b = s.edge((8., 0., 0.), (8., 0., 0.), low), s.edge((8., 0., 10.), (8., 0., 10.), high)
    s.starts[a[0]], s.starts[b[0]] = (8., 0., 0.), (8., 0., 10.)
    side = s.add("SURFACE_OF_LINEAR_EXTRUSION('',%s,%s)" % (low, s.add("VECTOR('',%s,2.)" % s.direction((0, 0, 1)))))
    t = np.linspace(0, 1, 20001)[:, None]
    bez = [(1 - t) ** 3 * p[0] + 3 * t * (1 - t) ** 2 * p[1] + 3 * t * t * (1 - t) * p[2] + t ** 3 * p[3] for p in (
        np.array(oval[:4], float), np.array(oval[3:], float))]
    flat_area = sum((q[:-1, 0] * q[1:, 1] - q[1:, 0] * q[:-1, 1]).sum() / 2 for q in bez)
    solid('extrusion', [s.round_side(side, a, b), s.face(s.plane((0, 0, 0), (0, 0, -1)), [(a[0], False)]), s.face(s.plane(
        (0, 0, 10), (0, 0, 1)), [b])], s, flat_area * 10, rel=3e-3)
    axis = lambda s: s.add("AXIS1_PLACEMENT('',%s,%s)" % (s.point((0, 0, 0)), s.direction((0, 0, 1))))
    for how in ('seam', 'rings'):
        s, f = round_one(lambda s: s.add("SURFACE_OF_REVOLUTION('',%s,%s)" % (s.line((5, 0, 0), (0, 0, 1)), axis(s))), (5, 0), (5, 12), how)
        solid('turned line ' + how, f, s, cyl)
        wave = lambda s: s.spline([(5, 0, 0), (9, 0, 4), (1, 0, 8), (5, 0, 12)], [0, 1], [4, 4])
        s, f = round_one(lambda s: s.add("SURFACE_OF_REVOLUTION('',%s,%s)" % (wave(s), axis(s))), (5, 0), (5, 12), how, curve=wave)
        # (the integral of pi r^2 dz, r = 5 + 12 t (1 - t)(1 - 2t), z = 12 t)
        u = (np.arange(100000) + .5) / 100000
        solid('turned spline ' + how, f, s, pi * 12 * np.mean((5 + 12 * u * (1 - u) * (1 - 2 * u)) ** 2), rel=4e-3)
    s = S()
    arc = s.add("CIRCLE('',%s,3.)" % s.place((10, 0, 0), (0, -1, 0), (1, 0, 0)))
    solid('turned circle', [s.face(s.add("SURFACE_OF_REVOLUTION('',%s,%s)" % (arc, axis(s))), s.add("VERTEX_LOOP('',%s)" % s.vertex(
        (13, 0, 0))))], s, tube, rel=8e-3)
    s, f = round_one(lambda s: s.add("OFFSET_SURFACE('',%s,2.,.F.)" % s.add("CYLINDRICAL_SURFACE('',%s,3.)" % s.place())), (5, 0), (5, 12))
    solid('offset', f, s, cyl)
    s, f = round_one(lambda s: s.add("RECTANGULAR_TRIMMED_SURFACE('',%s,0.,6.28,0.,12.,.T.,.T.)" % s.add(
        "CYLINDRICAL_SURFACE('',%s,5.)" % s.place())), (5, 0), (5, 12))
    solid('trimmed', f, s, cyl)

    # Edges as other kinds of curve, or given the wrong way round
    s = S()
    q = [(0., 0.), (10., 0.), (10., 10.), (0., 10.)]
    lo, hi = [(*p, 0.) for p in q], [(*p, 5.) for p in q]
    up = lambda p: (p[0], p[1], 5.)

    def odd(i, p, r):
        if i == 0:
            return s.edge(p, r, s.add("SURFACE_CURVE('',%s,(),.CURVE_3D.)" % s.line(p, np.subtract(r, p))))
        if i == 1:
            return s.edge(p, r, s.add("POLYLINE('',%s)" % s.points([p, (p[0], 3., p[2]), r])))
        if i == 2:
            return s.edge(p, r, s.add("TRIMMED_CURVE('',%s,(%s,PARAMETER_VALUE(0.)),(%s,PARAMETER_VALUE(1.)),.T.,.CARTESIAN.)" % (
                s.line(p, np.subtract(r, p)), s.point(p), s.point(r))))
        return s.edge(p, r, s.spline([p, r], [0, 1], [2, 2], 1), same=False)
    el, eh = [[odd(i, l[i], l[(i + 1) % 4]) for i in range(4)] for l in (lo, hi)]
    f = [s.face(s.plane(lo[0], (0, 0, -1)), [(e[0], False) for e in el[::-1]]), s.face(s.plane(hi[0], (0, 0, 1)), eh)]
    for i in range(4):
        j = (i + 1) % 4
        n = np.cross(np.subtract(lo[j], lo[i]), (0, 0, 1))
        f.append(s.face(s.plane(lo[i], n), [el[i], s.edge(lo[j], hi[j]), (eh[i][0], False), s.edge(hi[i], lo[i])]))
    solid('odd edges', f, s, 500, rel=1e-6, lo=(0, 0, 0), hi=(10, 10, 5))

    # Put together from others: loops of places, voids, faces by themselves
    s = S()
    v, t = mk.box(0, 0, 0, 10, 20, 30)
    loops = [s.add("POLY_LOOP('',%s)" % s.points(v[list(x)])) for x in t]
    f = [s.add("FACE('',(%s))" % s.add("FACE_OUTER_BOUND('',%s,.T.)" % l)) for l in loops[:6]]
    f += [s.face(s.plane(v[x[0]], np.cross(v[x[1]] - v[x[0]], v[x[2]] - v[x[0]])), l, kind='FACE_SURFACE') for x, l in zip(t[6:], loops[6:])]
    expect('step/faceted.step', (s.product(s.shape([s.add("FACETED_BREP('',%s)" % s.shell(f))], 'FACETED_BREP_SHAPE_REPRESENTATION')),
                                 s.text())[1], tris=12, volume=6000, closed=True)
    s = S()
    out, void = s.shell(s.block((0, 0, 0), (10, 10, 10))), s.shell(s.block((2, 2, 2), (6, 6, 6)))
    b = s.add("BREP_WITH_VOIDS('',%s,(%s))" % (out, s.add("ORIENTED_CLOSED_SHELL('',*,%s,.F.)" % void)))
    s.product(s.shape([b]))
    expect('step/void.step', s.text(), tris=24, volume=1000 - 64, closed=True)
    s = S()
    s.product(s.shape([s.solid(s.block((0, 0, 0), (10, 20, 30))[:3], False)], 'MANIFOLD_SURFACE_SHAPE_REPRESENTATION'))
    expect('step/open shell.step', s.text(), tris=6, area=600 + 600 + 300)

    # Colours: a solid's, a face's over it, one see-through; hidden ones
    s = S()
    f = s.block((0, 0, 0), (10, 20, 30))
    one, two, gone = s.solid(f), s.solid(s.block((20, 0, 0), (30, 10, 10))), s.solid(s.block((90, 0, 0), (99, 9, 9)))
    base = s.color(one, (1, 0, 0))
    s.color(f[0], (0, 0, 1), over=base), s.color(two, (0, 1, 0), .5)
    s.add("INVISIBILITY((%s))" % s.color(gone, (1, 1, 1)))
    s.product(s.shape([one, two, gone]))
    r = expect('step/colours.step', s.text(), colors=[(255, 0, 0, 255), (0, 0, 255, 255), (0, 255, 0, 128)], lo=(0, 0, 0), hi=(30, 20, 30),
               tris=24, volume=7000)
    check('step/colours.step', [int(g['clear']) for g in r.g] == [0, 1] and r.g['count'][1] == 36, 'groups %s' % r.g)

    # Assemblies: a part put in four places in one way and the other round, through a level between; units that differ
    for swapped in (False, True):
        s = S()
        part_rep = s.shape([s.solid(s.block((0, 0, 0), (1, 2, 3)))])
        mid_rep, top_rep, plain = s.shape([], 'SHAPE_REPRESENTATION'), s.shape([], 'SHAPE_REPRESENTATION'), s.shape([], 'SHAPE_REPRESENTATION')
        s.add("SHAPE_REPRESENTATION_RELATIONSHIP('','',%s,%s)" % (plain, part_rep))
        p, m, t = s.product(plain, 'bolt'), s.product(mid_rep, 'pair'), s.product(top_rep, 'all')
        s.color(part_rep, (1, 1, 0))
        s.put(p, m, plain, mid_rep, (10, 0, 0), swapped=swapped)
        s.put(p, m, plain, mid_rep, (0, 10, 0), (0, 0, 1), (0, 1, 0), swapped=swapped)
        s.put(m, t, mid_rep, top_rep, (0, 0, 0), swapped=swapped)
        s.put(m, t, mid_rep, top_rep, (0, 0, 50), (1, 0, 0), (0, 0, 1), swapped=swapped, start=s.place((1, 1, 1)))
        # the first: 10..11, 0..2 and -2..0, 10..11; the second: z = 50 + (x - 1), y = -(y - 1), x = z - 1
        r = expect('step/assembly%s.step' % (' swapped' * swapped), s.text(), tris=48, volume=24, lo=(-2, -10, 0), hi=(11, 11, 60),
                   colors=[(255, 255, 0, 255)], note='', lines=48)
    s = S(unit='m')
    inch = s.context('in')
    small, big = s.shape([s.solid(s.block((0, 0, 0), (10, 10, 10)))], unit=inch), s.shape([], 'SHAPE_REPRESENTATION')
    s.put(s.product(small), s.product(big), small, big, (1, 0, 0), start=s.once("AXIS2_PLACEMENT_3D('',%s,$,$)" % s.point((10, 0, 0))))
    expect('step/two units.step', s.text(), volume=.254 ** 3, lo=(1 - .254, 0, 0), hi=(1, .254, .254), unit='m', closed=True)
    s = S()
    small, big = s.shape([s.solid(s.block((0, 0, 0), (1, 2, 3)))]), None
    way = s.add("REPRESENTATION_MAP(%s,%s)" % (s.place(), small))
    double = s.add("CARTESIAN_TRANSFORMATION_OPERATOR_3D('','',%s,%s,%s,2.,%s)" % (s.direction((1, 0, 0)), s.direction((0, 1, 0)), s.point(
        (0, 0, 10)), s.direction((0, 0, 1))))
    s.product(s.shape([s.add("MAPPED_ITEM('',%s,%s)" % (way, x)) for x in (s.place((5, 0, 0)), double)], 'SHAPE_REPRESENTATION'))
    expect('step/mapped.step', s.text(), tris=24, volume=6 + 48, lo=(0, 0, 0), hi=(6, 4, 16), closed=True)
    s = S()
    a, b = s.shape([s.solid(s.block((0, 0, 0), (1, 1, 1)))]), s.shape([], 'SHAPE_REPRESENTATION')
    pa, pb = s.product(a), s.product(b)
    s.put(pa, pb, a, b, (2, 0, 0)), s.put(pb, pa, b, a, (2, 0, 0))
    expect('step/in itself.step', s.text())
    s = S()
    last, was = s.shape([s.solid(s.block((0, 0, 0), (1, 1, 1)))]), None
    p = s.product(last)
    for i in range(30):
        r = s.shape([], 'SHAPE_REPRESENTATION')
        q = s.product(r)
        s.put(p, q, last, r, (2. ** i, 0, 0)), s.put(p, q, last, r)
        last, p = r, q
    refuse('step/doubling.step', s.text(), 'too many')

    # Triangles as they are (AP242), and curves by themselves
    s = S('AP242_MANAGED_MODEL_BASED_3D_ENGINEERING_MIM_LF { 1 0 10303 442 1 1 4 }')
    v, t = mk.box(0, 0, 0, 10, 20, 30)
    co = s.add("COORDINATES_LIST('',8,(%s))" % ','.join(s.nums(p) for p in v))
    tl = '(%s)' % ','.join('(%d,%d,%d)' % tuple(x + 1) for x in t)
    s.product(s.shape([s.add("TESSELLATED_SOLID('',(%s),$)" % s.add("TRIANGULATED_FACE('',%s,8,(),$,(),%s)" % (co, tl)))],
                      'TESSELLATED_SHAPE_REPRESENTATION'))
    r = expect('step/triangles.step', s.text(), tris=12, volume=6000, closed=True)
    check('step/triangles.step', 'AP242' in r.format, r.format)
    s = S()
    co = s.add("COORDINATES_LIST('',6,((0.,0.,0.),(1.,0.,0.),(0.,1.,0.),(1.,1.,0.),(0.,2.,0.),(1.,2.,0.)))")
    s.product(s.shape([s.add("COMPLEX_TRIANGULATED_SURFACE_SET('',%s,6,((0.,0.,1.)),(1,2,3,4,5,6),((1,2,3,4,5)),((6,5,4)))" % co)],
                      'TESSELLATED_SHAPE_REPRESENTATION'))
    r = expect('step/strips.step', s.text(), tris=4, area=2)
    check('step/strips.step', r.ok and r.normal_error() < 1e-6, 'normals')
    s = S()
    c = s.add("CIRCLE('',%s,5.)" % s.place())
    half = s.add("TRIMMED_CURVE('',%s,(PARAMETER_VALUE(0.)),(PARAMETER_VALUE(%s)),.T.,.PARAMETER.)" % (c, N(pi)))
    ln = s.add("POLYLINE('',%s)" % s.points([(-5, 0, 0), (-5, -5, 0), (5, -5, 0), (5, 0, 0)]))
    both = s.add("COMPOSITE_CURVE('',(%s,%s),.F.)" % tuple(s.add("COMPOSITE_CURVE_SEGMENT(.CONTINUOUS.,.%s.,%s)" % x) for x in (
        ('T', half), ('T', ln))))
    s.product(s.shape([s.add("GEOMETRIC_CURVE_SET('',(%s))" % both)], 'GEOMETRICALLY_BOUNDED_WIREFRAME_SHAPE_REPRESENTATION'))
    r = expect('step/curves.step', s.text(), tris=0, lo=(-5, -5, 0), hi=(5, 5, 0), by=.01)
    check('step/curves.step', r.ok and near(r.length(), 5 * pi + 20, .01), 'length')

    # What isn't understood is left out, and said
    s = S()
    f = s.block((0, 0, 0), (10, 20, 30))
    f[0] = s.face(s.add("QUADRIC_SURFACE('',%s,1.)" % s.place()), [s.edge(p, q) for p, q in zip(v[[0, 1, 3]], v[[1, 3, 0]])])
    expect('step/left out.step', part(f, s), tris=10, note='1 of 6 faces not shown.*QUADRIC_SURFACE')
    s = S()
    s.product(s.shape([s.add("CSG_SOLID('',%s)" % s.add("BLOCK('',%s,1.,2.,3.)" % s.place()))], 'CSG_SHAPE_REPRESENTATION'))
    refuse('step/csg.step', s.text(), 'CSG_SOLID')
    refuse('step/words.step', b'these are just words\n' * 20, 'not a STEP')
    refuse('step/empty.step', S().text(), 'no solids')
    refuse('step/cut off.step', S().text()[:90], 'nothing in')

    # An arc that starts many turns away is the arc it looks like; one that starts nowhere sensible doesn't keep us
    for start, fine in ('-50.', True), ('1000.', True), ('-1.E20', False), ('1.E20', False), ('-999999999.', False), ('1.E300', False):
        s = S()
        arc = s.add("TRIMMED_CURVE('',%s,(PARAMETER_VALUE(%s)),(PARAMETER_VALUE(1.)),.T.,.PARAMETER.)" % (
            s.add("CIRCLE('',%s,5.)" % s.place()), start))
        s.product(s.shape([s.add("GEOMETRIC_CURVE_SET('',(%s))" % arc)], 'GEOMETRICALLY_BOUNDED_WIREFRAME_SHAPE_REPRESENTATION'))
        name = 'step/arc from %s.step' % start.strip('.')
        r = Read(put(name, s.text()))
        check(name, r.seconds < 5 and (not fine or (r.ok and near(r.length(), (1 - float(start)) % (2 * pi) * 5, .01))),
              'exit %s after %.1f s' % (r.code, r.seconds))


# ---------------------------------------------------------------------------


def unpacked(d):
    """A 3MF file's parts, if it can be read: {name: bytes}"""
    try:
        with zipfile.ZipFile(io.BytesIO(d)) as z:
            return {n: z.read(n) for n in z.namelist() if n != '[Content_Types].xml'}
    except (zipfile.BadZipFile, zlib.error, NotImplementedError, EOFError):
        return {}


def nonsense(scene, rng, text):
    """An FBX file written as it should be, but for a few of its values, or records that are gone, twice or elsewhere"""
    version = 6100 if scene.six else 7400

    def copy(r):
        return [r[0], [v.copy() if isinstance(v, np.ndarray) else v for v in r[1]], None if r[2] is None else [copy(x) for x in r[2]]]
    top = ['', [], [copy(r) for r in scene.records(version)]]
    every = []

    def walk(r):
        for x in r[2] or []:
            every.append((r, x))
            walk(x)
    walk(top)
    odd = [0, 1, -1, 2, 3, 7, 255, 2 ** 31 - 1, -2 ** 31, 2 ** 62, 0.0, -1.0, .5, 1e300, -1e300, 1e-300, 1e38, float('nan'), float('inf'), '', 'AllSame',
           'ByPolygonVertex', 'ByVertice', 'ByPolygon', 'Direct', 'IndexToDirect', 'LodGroup', b'\0\1\2']
    ends = {'f8': (1e300, float('nan'), -1e30, 0, 1e-300, float('inf')), 'f4': (1e38, float('nan'), 0, 1e-38)}
    for _ in range(int(rng.integers(1, 5))):
        parent, r = every[rng.integers(0, len(every))]
        what = rng.integers(0, 8)
        arrays = [i for i, v in enumerate(r[1]) if isinstance(v, np.ndarray)]
        if what == 0:
            parent[2] = [x for x in parent[2] if x is not r]
        elif what == 1:
            parent[2].append(r)
        elif what == 2:
            to = every[rng.integers(0, len(every))][0]
            to[2].insert(0, copy(r))
        elif arrays:
            v = r[1][arrays[0]]
            if what < 6 and len(v):
                for i in rng.integers(0, len(v), int(rng.integers(1, 6))):
                    v[i] = rng.choice(ends.get(v.dtype.str[1:], (-1, 0, 2 ** 31 - 1, -2 ** 31, 1, len(v))))
            elif what == 6:
                r[1][0] = v[:rng.integers(0, len(v) + 1)]
            else:
                with np.errstate(all='ignore'):
                    r[1][0] = v.astype(['<f8', '<f4', '<i4', '<i8', '?'][rng.integers(0, 5)])
        elif r[1]:
            i = rng.integers(0, len(r[1]))
            other = every[rng.integers(0, len(every))][1]
            r[1][i] = other[1][0] if what < 5 and other[1] else odd[rng.integers(0, len(odd))]
    with np.errstate(all='ignore'):
        if text:
            return mk.fbx_text(top[2], version, arrays=not scene.six)
        return mk.fbx_binary(top[2], version, arrays=not scene.six, deflate=bool(rng.integers(0, 2)))


def damage():
    """Every good file, cut short and changed here and there: opened or refused, but neither a crash nor for long"""
    rng = np.random.default_rng(args.seed)
    jobs = []
    for path in good:
        d = open(path, 'rb').read()
        if len(d) > 4 << 20:
            continue
        text = path.endswith(('.obj', '.dxf', '.stp', '.step')) or b'facet' in d[:400] or d[:5] == b'; FBX'
        parts = unpacked(d) if path.endswith('.3mf') else {}  # (every other time what's in it, packed again as it should be)
        models = [n for n in parts if n.lower().endswith('.model')]
        for k in range(args.damaged * (2 if models else 1)):
            inside = models[k % len(models)] if k >= args.damaged else None
            if inside:
                whole, d, text = d, parts[inside], True
            b = bytearray(d)
            kind = k % 5
            if kind == 0:
                b = b[:rng.integers(0, len(b))]
            elif kind == 1 or (kind == 4 and not text):
                for _ in range(int(rng.integers(1, 12))):
                    b[rng.integers(0, len(b))] = rng.integers(0, 256)
            elif kind == 2:
                at = int(rng.integers(0, len(b)))
                b[at:at + 4] = [b'\xff\xff\xff\xff', b'\xff\xff\xff\x7f', b'\0\0\0\x80', b'\0\0\x80\x7f'][rng.integers(0, 4)]
            elif kind == 3:
                a, e = sorted(int(x) for x in rng.integers(0, len(b), 2))
                e = min(e, a + 2000)
                b = b[:a] + b[e:] if rng.integers(0, 2) else b[:e] + b[a:]
            else:  # a number made another
                found = list(re.finditer(rb'-?\d+(\.\d+)?', d))
                for m in sorted((found[i] for i in rng.integers(0, len(found), 4)), key=lambda m: -m.start()):
                    b[m.start():m.end()] = [b'0', b'-1', b'1', b'2', b'999999999', b'-99999999999999999999', b'1e300', b'1e-300',
                                            b'nan', b'65536'][rng.integers(0, 10)]
            if inside:
                b, d = mk.threemf({**parts, inside: bytes(b)}, stored=True, rels='_rels/.rels' not in parts), whole
            base, ext = os.path.splitext(os.path.basename(path))
            jobs.append((os.path.join('damaged', '%s %s %03d%s' % (ext[1:], base, k, ext)), bytes(b)))

    for name, scene in scenes:
        for k in range(args.damaged):
            jobs.append((os.path.join('damaged', 'fbx %s nonsense %03d.fbx' % (name, k)), nonsense(scene, rng, k % 3 == 2)))

    def one(job):
        path = put(*job)
        r = Read(path, dump=False)
        fine = r.code == 0 or (r.code == 1 and r.error)
        if fine and not args.keep:
            os.remove(path)
        return job[0], fine, r
    opened, slowest = 0, (0, '')
    with ThreadPoolExecutor(8) as pool:
        for name, fine, r in pool.map(one, jobs):
            check(name, fine, 'exit %s after %.1f s' % (r.code if isinstance(r.code, str) else hex(r.code & 0xffffffff), r.seconds))
            opened += r.code == 0
            slowest = max(slowest, (r.seconds, name))
    print('damaged files: %d, of which %d still opened; the slowest took %.2f s (%s)' % (len(jobs), opened, *slowest))


for name, section in (('stl', stl), ('obj', obj), ('3mf', threemf), ('fbx', fbx), ('dxf', dxf), ('step', step), ('damage', damage)):
    if name in only:
        before = passed, failed
        section()
        print('%s: %d checks passed, %d failed' % (name, passed - before[0], failed - before[1]))
print('models: %s, %d checks' % ('all pass' if not failed else '%d FAILED' % failed, passed + failed))
sys.exit(1 if failed else 0)
