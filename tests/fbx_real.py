# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Checks what gvg makes of FBX files from real programs, triangle by triangle.

    py -3.11 -I tests\\fbx_real.py [FILE or FOLDER ...] [--gvg EXE]

Reads each file itself (a plain reader that trusts the file, sharing no code with src/fbx*.c or model_make.py), works out
where every polygon's corners, normals, colours and picture coordinates should be, and looks for the polygon each of gvg's
triangles came from. With no names it takes everything in build\\samples\\fbx. It knows version 7 files that are Y or Z up and
right-handed; a file it can't read itself is only said to be one that gvg opens or refuses.
"""
import argparse
import array
import math
import os
import re
import struct
import subprocess
import tempfile
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VERTEX = struct.Struct('<3f4h4B2f')  # where, normal, colour, picture coordinates


# A record is (name, values, records in it)
def binary(d):
    wide = struct.unpack_from('<I', d, 23)[0] >= 7500
    head = '<QQQB' if wide else '<IIIB'

    def value(p):
        kind = chr(d[p])
        p += 1
        if kind in 'YCBIFDL':
            f = {'Y': '<h', 'C': '<B', 'B': '<B', 'I': '<i', 'F': '<f', 'D': '<d', 'L': '<q'}[kind]
            return struct.unpack_from(f, d, p)[0], p + struct.calcsize(f)
        if kind in 'SR':
            n = struct.unpack_from('<I', d, p)[0]
            raw = d[p + 4:p + 4 + n]
            return raw.decode('utf-8', 'replace') if kind == 'S' else raw, p + 4 + n
        n, packed, size = struct.unpack_from('<III', d, p)
        raw = d[p + 12:p + 12 + size]
        kind = {'f': 'f', 'd': 'd', 'l': 'q', 'i': 'i', 'b': 'B', 'c': 'B'}[kind]
        return array.array(kind, zlib.decompress(raw) if packed else raw)[:n], p + 12 + size

    def records(p, end):
        out = []
        while p < end:
            stop, n, size, length = struct.unpack_from(head, d, p)
            if not stop:
                break
            p += struct.calcsize(head)
            name, p = d[p:p + length].decode(), p + length
            inside, values = p + size, []
            for _ in range(n):
                v, p = value(p)
                values.append(v)
            out.append((name, values, records(inside, stop) if inside < stop else []))
            p = stop
        return out
    return records(27, len(d))


def text(d):
    token = re.compile(r'[ \t\r\n]+|;[^\n]*|("[^"]*")|([A-Za-z_][\w|]*):|([{}])|,|([^\s,{}"]+)')
    stack, now = [[]], None
    for quoted, name, brace, word in (m.groups() for m in token.finditer(d.decode('utf-8', 'replace'))):
        if name is not None:
            now = (name, [], [])
            stack[-1].append(now)
        elif brace == '{':
            stack.append(now[2])
        elif brace == '}':
            stack.pop()
        elif quoted is not None:
            now[1].append(quoted[1:-1])
        elif word is not None:
            for kind in (int, float, str):
                try:
                    now[1].append(kind(word))
                    break
                except ValueError:
                    pass
    return stack[0]


def named(records, name):
    return next((r for r in records if r[0] == name), None)


def numbers(record):
    """A record's numbers: one array in a binary file, "*N { a: … }" in a text one"""
    if record is None:
        return None
    inside = named(record[2], 'a')
    return inside[1] if inside else record[1][0] if record[1] and isinstance(record[1][0], array.array) else None


def properties(record):
    p = named(record[2], 'Properties70')
    return {r[1][0]: r[1][4:] for r in p[2]} if p else {}


# Placements: 4 x 4, by rows
def times(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]


def chain(first, *others):
    for m in others:
        first = times(first, m)
    return first


def scaled(v):
    return [[v[i] if i == j and i < 3 else float(i == j) for j in range(4)] for i in range(4)]


def moved(v, by=1):
    return [[v[i] * by if j == 3 and i < 3 else float(i == j) for j in range(4)] for i in range(4)]


def turned(v, order=0, back=False):
    m = scaled((1, 1, 1))
    for axis in ((0, 1, 2), (0, 2, 1), (1, 2, 0), (1, 0, 2), (2, 0, 1), (2, 1, 0))[order]:
        a, b = (axis + 1) % 3, (axis + 2) % 3
        c, s = math.cos(math.radians(v[axis])), math.sin(math.radians(v[axis]))
        one = scaled((1, 1, 1))
        one[a][a], one[a][b], one[b][a], one[b][b] = c, -s, s, c
        m = times(one, m)
    return [list(row) for row in zip(*m)] if back else m


def cofactors(m):
    """Those of its 3 x 3 part (which turn normals as it turns surfaces), and its determinant"""
    c = [[m[(i + 1) % 3][(j + 1) % 3] * m[(i + 2) % 3][(j + 2) % 3] - m[(i + 1) % 3][(j + 2) % 3] * m[(i + 2) % 3][(j + 1) % 3]
          for j in range(3)] for i in range(3)]
    return c, sum(m[0][j] * c[0][j] for j in range(3))


class Scene:
    def __init__(self, path):
        with open(path, 'rb') as f:
            d = f.read()
        top = binary(d) if d.startswith(b'Kaydara FBX Binary') else text(d)
        self.settings = properties(named(top, 'GlobalSettings'))
        get = {k: v[0] for k, v in self.settings.items() if v}
        if (get['UpAxis'], get['UpAxisSign'], get['FrontAxisSign'], get['CoordAxis'], get['CoordAxisSign']) not in (
                (1, 1, 1, 0, 1), (2, 1, -1, 0, 1)):
            raise ValueError('axes this check doesn\'t know')
        unit = get['UnitScaleFactor']
        self.by = 1 if unit in (.1, 1, 100, 2.54, 30.48) else unit  # (gvg shows a unit without a name in cm)
        self.objects = {r[1][0]: r for r in named(top, 'Objects')[2]}
        self.links = [r[1] for r in named(top, 'Connections')[2] if r[0] == 'C' and r[1][0] == 'OO']
        self.parent = {a: b for _, a, b in self.links if self.kind(a) == 'Model'}

    def kind(self, key):
        return self.objects[key][0] if key in self.objects else None

    def place(self, key):
        """Where a model is, by the formula in Autodesk's help ("Computing transformation matrices")"""
        p = properties(self.objects[key])

        def get(name, other=(0, 0, 0)):
            return p.get(name, other)
        turn = turned(get('Lcl Rotation'))
        if get('RotationActive', [0])[0]:
            turn = chain(turned(get('PreRotation')), turned(get('Lcl Rotation'), get('RotationOrder', [0])[0]), turned(get('PostRotation'), back=True))
        local = chain(
            moved(get('Lcl Translation')), moved(get('RotationOffset')), moved(get('RotationPivot')), turn, moved(get('RotationPivot'), -1),
            moved(get('ScalingOffset')), moved(get('ScalingPivot')), scaled(get('Lcl Scaling', (1, 1, 1))), moved(get('ScalingPivot'), -1))
        up = self.parent.get(key)
        if self.kind(up) != 'Model':
            return local
        if get('InheritType', [0])[0] != 1 and any(abs(x - 1) > 1e-9 for x in properties(self.objects[up]).get('Lcl Scaling', (1, 1, 1))):
            raise ValueError('a way of taking scaling on this check doesn\'t know')
        return times(self.place(up), local)

    def polygons(self):
        """Each polygon's corners: where, normal, picture coordinates, colour (each None where there's none)"""
        for _, a, b in self.links:
            if self.kind(a) != 'Geometry' or self.kind(b) != 'Model':
                continue
            geometry, p = self.objects[a][2], properties(self.objects[b])
            m = chain(self.place(b), moved(p.get('GeometricTranslation', (0, 0, 0))), turned(p.get('GeometricRotation', (0, 0, 0))),
                      scaled(p.get('GeometricScaling', (1, 1, 1))))
            v = numbers(named(geometry, 'Vertices'))
            points = [[self.by * (row[0] * v[i] + row[1] * v[i + 1] + row[2] * v[i + 2] + row[3]) for row in m[:3]] for i in range(0, len(v), 3)]
            normals, uv, colors = (layer(geometry, *k) for k in (
                ('LayerElementNormal', 'Normals', 'NormalsIndex', 3), ('LayerElementUV', 'UV', 'UVIndex', 2),
                ('LayerElementColor', 'Colors', 'ColorIndex', 4)))
            turn, size = cofactors(m)
            corners, nth = [], 0
            for i, at in enumerate(numbers(named(geometry, 'PolygonVertexIndex'))):
                point, normal = at if at >= 0 else -1 - at, None
                if normals:
                    n = normals(i, point, nth)
                    n = [sum(row[k] * n[k] for k in range(3)) / size for row in turn]
                    normal = [x / math.hypot(*n) for x in n]
                corners.append((points[point], normal, uv and uv(i, point, nth), colors and colors(i, point, nth)))
                if at < 0:
                    yield corners[::-1] if size < 0 else corners
                    corners, nth = [], nth + 1


def layer(geometry, name, values, index, size):
    record = named(geometry, name)
    v = numbers(named(record[2], values)) if record else None
    if v is None:
        return None
    by = named(record[2], 'MappingInformationType')[1][0]
    at = numbers(named(record[2], index)) if named(record[2], 'ReferenceInformationType')[1][0] != 'Direct' else None

    def get(corner, point, face):
        k = {'ByPolygonVertex': corner, 'ByVertice': point, 'ByVertex': point, 'ByPolygon': face, 'AllSame': 0}[by]
        k = k if at is None else at[k]
        return v[k * size:(k + 1) * size]
    return get


def check(path, gvg):
    """What's wrong with gvg's triangles (nothing: an empty list), and a line about them"""
    with tempfile.TemporaryDirectory() as folder:
        dump = os.path.join(folder, 'model.bin')
        r = subprocess.run([gvg, '--model-info', path, '--dump', dump], capture_output=True, timeout=60)
        said = (r.stdout + r.stderr).decode('utf-8', 'replace')
        refused = re.search(r'model: failed: (.*)', said)
        if r.returncode not in (0, 1):
            return ['gvg stopped with %#x' % (r.returncode & 0xffffffff)], ''
        try:
            scene = Scene(path)
            polygons = list(scene.polygons())
        except (struct.error, ValueError, KeyError, TypeError, IndexError, zlib.error) as e:
            return [], 'not checked (%s); gvg %s' % (type(e).__name__, 'says: ' + refused.group(1).strip() if refused else 'opens it')
        if refused:
            return ['refused: ' + refused.group(1).strip()], ''
        with open(dump, 'rb') as f:
            d = f.read()
    nv, nt = struct.unpack_from('<4xII', d)
    origin = struct.unpack_from('<3d', d, 20)
    v = [VERTEX.unpack_from(d, 44 + i * VERTEX.size) for i in range(nv)]
    p = [[k[i] + origin[i] for i in range(3)] for k in v]
    triangles = struct.iter_unpack('<3I', d[44 + nv * VERTEX.size:][:nt * 12])
    pictures = 'textures 0' not in said

    # Corners near each other are found by the cell they're in, the next one over too
    cell = max(max(axis) - min(axis) for axis in zip(*p)) * 2e-5
    where = {}

    def cells(q):
        x, y, z = (math.floor(k / cell) for k in q)
        return [(x + a, y + b, z + c) for a in (0, 1) for b in (0, 1) for c in (0, 1)]

    def apart(a, b):
        return max(abs(x - y) for x, y in zip(a, b))
    for i, corners in enumerate(polygons):
        for c in corners:
            for k in cells(c[0]):
                where.setdefault(k, set()).add(i)
    lost = turned_round = 0
    worst = [0, 0, 0]
    for t in triangles:
        best = None
        for i in set.intersection(*(set().union(*(where.get(k, ()) for k in cells(p[at]))) for at in t)):
            corners = polygons[i]
            like = [[j for j, c in enumerate(corners) if apart(c[0], p[k]) < cell] for k in t]
            for js in ((a, b, c) for a in like[0] for b in like[1] for c in like[2] if len({a, b, c}) == 3):
                off = [0, 0, 0]
                for j, k in zip(js, (v[k] for k in t)):
                    _, normal, uv, color = corners[j]
                    if normal is not None:
                        off[0] = max(off[0], apart(normal, [x / 32767 for x in k[3:6]]))
                    if pictures and uv is not None:
                        off[1] = max(off[1], apart((uv[0], 1 - uv[1]), k[11:13]))
                    if not pictures and color is not None:
                        off[2] = max(off[2], apart([x * 255 for x in color], k[7:11]))
                against = (js[1] - js[0]) % len(corners) > (js[2] - js[0]) % len(corners)
                if best is None or (against, sum(off)) < (best[0], sum(best[1])):
                    best = against, off
        if best is None:
            lost += 1
        else:
            turned_round += best[0]
            worst = [max(x, y) for x, y in zip(worst, best[1])]
    wrong = []
    expected = sum(len(c) - 2 for c in polygons)
    if nt != expected:
        wrong.append('%d triangles, not %d' % (nt, expected))
    if lost:
        wrong.append('%d triangles from no polygon' % lost)
    if turned_round:
        wrong.append('%d the wrong way round' % turned_round)
    for off, most, what in zip(worst, (1e-3, 1e-4, 1), ('normals', 'picture coordinates', 'colours')):
        if off > most:
            wrong.append('%s off by %g' % (what, off))
    return wrong, '%d triangles of %d polygons%s' % (nt, len(polygons), ', with a picture' if pictures else '')


def main():
    a = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    a.add_argument('names', nargs='*', default=[os.path.join(ROOT, 'build', 'samples', 'fbx')])
    a.add_argument('--gvg', default=os.path.join(ROOT, 'build', 'gvg.exe'))
    a = a.parse_args()
    files = []
    for name in a.names:
        files += [os.path.join(d, f) for d, _, fs in os.walk(name) for f in sorted(fs) if f.lower().endswith('.fbx')] or [name]
    failed = 0
    for path in files:
        wrong, says = check(os.path.abspath(path), os.path.abspath(a.gvg))
        failed += bool(wrong)
        print('%-4s %-38s %s' % ('FAIL' if wrong else 'ok', os.path.basename(path), '; '.join(wrong) or says))
    print('%d files, %d wrong' % (len(files), failed))
    return bool(failed)


if __name__ == '__main__':
    raise SystemExit(main())
