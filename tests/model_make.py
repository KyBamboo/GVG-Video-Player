# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Makes 3D models whose shape is known, for tests/model_check.py: meshes (a box, a torus, a ring of cylinders) and
writers for STL, OBJ with its materials, 3MF, FBX, DXF and STEP. Nothing here comes from other programs' files."""
import io, math, struct, zipfile, zlib

import numpy as np

# ---------------------------------------------------------------------------
# Meshes: (vertices n x 3, triangles m x 3), counter-clockwise from outside


def box(x0, y0, z0, x1, y1, z1):
    v = np.array([(x, y, z) for z in (z0, z1) for y in (y0, y1) for x in (x0, x1)], float)
    q = [(0, 2, 3, 1), (4, 5, 7, 6), (0, 1, 5, 4), (2, 6, 7, 3), (0, 4, 6, 2), (1, 3, 7, 5)]
    return v, np.array([t for a, b, c, d in q for t in ((a, b, c), (a, c, d))])


def torus(big=30.0, small=10.0, nu=48, nv=24):
    u, w = np.meshgrid(np.arange(nu) * 2 * np.pi / nu, np.arange(nv) * 2 * np.pi / nv, indexing='ij')
    v = np.stack([(big + small * np.cos(w)) * np.cos(u), (big + small * np.cos(w)) * np.sin(u), small * np.sin(w)], 2)
    t = []
    for i in range(nu):
        for j in range(nv):
            a, b = i * nv + j, (i + 1) % nu * nv + j
            c, d = (i + 1) % nu * nv + (j + 1) % nv, i * nv + (j + 1) % nv
            t += [(a, b, c), (a, c, d)]
    return v.reshape(-1, 3), np.array(t)


def mesh_volume(v, t):
    a, b, c = v[t[:, 0]], v[t[:, 1]], v[t[:, 2]]
    return (a * np.cross(b, c)).sum() / 6


def mesh_area(v, t):
    a, b, c = v[t[:, 0]], v[t[:, 1]], v[t[:, 2]]
    return np.linalg.norm(np.cross(b - a, c - a), axis=1).sum() / 2


# ---------------------------------------------------------------------------
# STL


def stl_binary(v, t, header=b'made by tests/model_make.py', colors=None, count=None):
    out = [header.ljust(80, b'\0')[:80], struct.pack('<I', len(t) if count is None else count)]
    for i, (a, b, c) in enumerate(t):
        out.append(struct.pack('<12fH', 0, 0, 0, *v[a], *v[b], *v[c], 0 if colors is None else colors[i]))
    return b''.join(out)


def stl_text(v, t, name='a model', eol='\n', number='%.9g'):
    out = ['solid ' + name]
    for tri in t:
        out += ['  facet normal 0 0 0', '    outer loop']
        out += ['      vertex ' + ' '.join(number % c for c in v[i]) for i in tri]
        out += ['    endloop', '  endfacet']
    return (eol.join(out + ['endsolid ' + name]) + eol).encode()


# ---------------------------------------------------------------------------
# Pictures


def png(pixels):
    """An RGB or RGBA picture (height x width x 3 or 4, uint8)"""
    h, w, c = pixels.shape
    raw = b''.join(b'\0' + pixels[y].tobytes() for y in range(h))

    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, {3: 2, 4: 6}[c], 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b''))


def tga(pixels):
    """An RGB picture as an uncompressed TGA"""
    h, w, _ = pixels.shape
    return struct.pack('<BBBHHBHHHHBB', 0, 0, 2, 0, 0, 0, 0, 0, w, h, 24, 0x20) + pixels[:, :, ::-1].tobytes()


def quarters(size=64):
    """Red, green / blue, yellow"""
    p = np.zeros((size, size, 3), np.uint8)
    k = size // 2
    p[:k, :k], p[:k, k:], p[k:, :k], p[k:, k:] = (230, 40, 40), (40, 200, 60), (40, 80, 230), (240, 220, 40)
    return p


# ---------------------------------------------------------------------------
# 3MF

CORE = 'http://schemas.microsoft.com/3dmanufacturing/core/2015/02'
MATERIAL = 'http://schemas.microsoft.com/3dmanufacturing/material/2015/02'
PRODUCTION = 'http://schemas.microsoft.com/3dmanufacturing/production/2015/06'
BEAMS = 'http://schemas.microsoft.com/3dmanufacturing/beamlattice/2017/02'


def mesh_xml(v, t, props=None):
    """A <mesh>; props[i]: more attributes for triangle i"""
    return ('<mesh><vertices>' + ''.join('<vertex x="%.9g" y="%.9g" z="%.9g" />' % tuple(p) for p in v) + '</vertices><triangles>'
            + ''.join('<triangle v1="%d" v2="%d" v3="%d"%s/>' % (*f, ' ' + props[i] if props else '') for i, f in enumerate(t))
            + '</triangles></mesh>')


def model_xml(resources, build, unit='millimeter', encoding='utf-8'):
    head = '<?xml version="1.0" encoding="%s"?>\n' % encoding
    return (head + '<model %sxml:lang="en-US" xmlns="%s" xmlns:m="%s" xmlns:p="%s" xmlns:b="%s">\n<!-- <object id="1"> -->'
            '<metadata name="Title">a &lt;test&gt;</metadata>\n<resources>%s</resources>\n<build>%s</build>\n</model>\n' % (
                'unit="%s" ' % unit if unit else '', CORE, MATERIAL, PRODUCTION, BEAMS, resources, build)).encode(encoding)


def threemf(files, stored=False, root='/3D/3dmodel.model', rels=True, zip64=False):
    """A package: {name: bytes}, its model part named by the relationships"""
    out = io.BytesIO()
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_STORED if stored else zipfile.ZIP_DEFLATED) as z:
        z.writestr('[Content_Types].xml', '<Types/>')
        if rels:
            z.writestr('_rels/.rels', '<?xml version="1.0"?><Relationships xmlns="r"><Relationship Target="/x.png" Id="a" Type="t/thumbnail"/>'
                       '<Relationship Target="%s" Id="rel0" Type="http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel"/>'
                       '</Relationships>' % root)
        for name, data in files.items():
            with z.open(zipfile.ZipInfo(name) if stored else name, 'w', force_zip64=zip64) as f:
                f.write(data)
    return out.getvalue()


# ---------------------------------------------------------------------------
# FBX: records (name, values, records inside), written as either kind of file


class Word(str):
    """Text without quotes in a text file (Shading: Y)"""


class Named(tuple):
    """An object's name and what it is: Cube, a Model"""


def fbx_binary(records, version=7400, deflate=True, arrays=True):
    """arrays: lists of numbers as one value (version 7); else a value for each number (version 6)"""
    wide = version >= 7500
    head, size = ('<QQQB', 25) if wide else ('<IIIB', 13)

    def value(v):
        if isinstance(v, bool):
            return [b'C' + bytes([v])]
        if isinstance(v, (int, np.integer)):
            return [struct.pack('<ci', b'I', v) if -2 ** 31 <= v < 2 ** 31 else struct.pack('<cq', b'L', v)]
        if isinstance(v, float):
            return [struct.pack('<cd', b'D', v)]
        if isinstance(v, np.ndarray):
            if not arrays:
                return [x for i in v for x in value(i.item())]
            code = {'f8': b'd', 'f4': b'f', 'i4': b'i', 'i8': b'l', 'b1': b'b'}[v.dtype.str[1:]]
            d = v.tobytes()
            packed = zlib.compress(d) if deflate else d
            return [code + struct.pack('<III', len(v), int(deflate), len(packed)) + packed]
        if isinstance(v, Named):
            v = v[0].encode() + b'\0\1' + v[1].encode()
            return [b'S' + struct.pack('<I', len(v)) + v]
        if isinstance(v, str):
            v = v.encode()
            return [b'S' + struct.pack('<I', len(v)) + v]
        return [b'R' + struct.pack('<I', len(v)) + v]

    def record(r, at):
        name, values, inside = r
        v = [x for i in values for x in value(i)]
        body = b''.join(v)
        d = at + size + len(name) + len(body)
        kids = b''
        for k in inside or []:
            kids += record(k, d + len(kids))
        if inside is not None:
            kids += b'\0' * size
        return struct.pack(head, d + len(kids), len(v), len(body), len(name)) + name.encode() + body + kids
    out = b'Kaydara FBX Binary  \0\x1a\0' + struct.pack('<I', version)
    for r in records:
        out += record(r, len(out))
    return out + b'\0' * size + b'\xfa\xbc\xab' + b'\0' * 20 + struct.pack('<I', version) + b'\0' * 120


def fbx_text(records, version=7400, eol='\n', arrays=True, wrap=0):
    """wrap: how many numbers to a line of a long list, the next line then beginning with the comma (version 6)"""
    import base64

    def value(v):
        if isinstance(v, Named):
            return '"%s::%s"' % (v[1], v[0])
        if isinstance(v, Word):
            return str(v)
        if isinstance(v, str):
            return '"%s"' % v
        if isinstance(v, np.ndarray):
            return ','.join(value(x.item()) for x in v)
        if isinstance(v, bytes):
            b = base64.b64encode(v).decode()
            return '\n, ' + ',\n'.join('"%s"' % b[i:i + 400] for i in range(0, len(b), 400))
        return '%d' % v if isinstance(v, (bool, int, np.integer, np.bool_)) else '%.17g' % v

    def record(r, tabs):
        name, values, inside = r
        one = len(values) == 1 and isinstance(values[0], np.ndarray)
        if one and arrays:
            v = values[0]
            return tabs + '%s: *%d {\n%s\ta: ' % (name, len(v), tabs) + ','.join(value(x.item()) for x in v) + '\n' + tabs + '} \n'
        if one:
            v = [value(x.item()) for x in values[0]]
            values = (',\n' if not wrap else '\n' + tabs + ',').join(','.join(v[i:i + (wrap or 8)]) for i in range(0, len(v), wrap or 8))
        else:
            values = ', '.join(value(v) for v in values)
        s = '%s%s: %s' % (tabs, name, values)
        if inside is not None:
            s += ' {\n' + ''.join(record(k, tabs + '\t') for k in inside) + tabs + '}'
        return s + '\n'
    head = '; FBX %d.%d.0 project file\n; ----------------------------------------------------\n\n' % (version // 1000, version // 100 % 10)
    return (head + ''.join(record(r, '') for r in records)).replace('\n', eol).encode()


class Scene:
    """An FBX file's objects and what belongs to what. six: as version 6 has them, known by their names"""
    KINDS = {'Model': 'Model', 'Geometry': 'Geometry', 'Material': 'Material', 'Texture': 'Texture', 'Video': 'Video',
             'LayeredTexture': 'LayeredTexture', 'AnimationCurve': 'AnimCurve'}

    def __init__(self, six=False, **settings):
        """settings: UpAxis and so on"""
        self.six, self.objects, self.links, self.count = six, [], [], 0
        self.settings = {**dict(UpAxis=1, UpAxisSign=1, FrontAxis=2, FrontAxisSign=1, CoordAxis=0, CoordAxisSign=1, UnitScaleFactor=1.0),
                         **settings}

    def properties(self, given):
        """{name: a number or three, or text}"""
        out = []
        for k, v in given.items():
            v = list(v) if isinstance(v, (tuple, list)) else [v]
            kind = 'KString' if isinstance(v[0], str) else k if k.startswith('Lcl ') else 'Vector3D' if len(v) == 3 else (
                'Number' if isinstance(v[0], float) else 'enum')
            out.append(('Property', [k, kind, 'A', *v], None) if self.six else ('P', [k, kind, '', 'A', *v], None))
        return ('Properties60' if self.six else 'Properties70', [], out)

    def add(self, kind, sort, records=(), to=None, slot=None, name=None, **properties):
        """An object, and what it belongs to (None: the scene); spaces in properties' names are written as __"""
        self.count += 1
        name = Named((name or '%s %d' % (sort or 'a', self.count), self.KINDS[kind]))
        me = name if self.six else 0x7f00000000000000 + self.count * 8 if self.count % 2 else 1000 + self.count
        props = {k.replace('__', ' '): v for k, v in properties.items()}
        self.objects.append((kind, ([me] if not self.six else []) + [name, sort],
                             [('Version', [232], None), *records] + ([self.properties(props)] if props else [])))
        for t in to if isinstance(to, list) else [to]:
            if t is not None or kind == 'Model':
                self.link(me, t, slot)
        return me

    def link(self, me, to, slot=None):
        root = Named(('Scene', 'Model')) if self.six else 0
        self.links.append(('Connect' if self.six else 'C', ['OP' if slot else 'OO', me, root if to is None else to] + (
            [slot] if slot else []), None))

    def model(self, to=None, sort='Mesh', records=(), **properties):
        return self.add('Model', sort, records, to, **properties)

    @staticmethod
    def mesh_records(points, faces, *layers):
        corners = np.array([i if k + 1 < len(f) else -1 - i for f in faces for k, i in enumerate(f)], '<i4')
        return [('Vertices', [np.asarray(points, '<f8').ravel()], None), ('PolygonVertexIndex', [corners], None),
                ('GeometryVersion', [124], None), *layers]

    @staticmethod
    def layer(kind, values, by='ByPolygonVertex', index=None, name='', nth=0, reference=None):
        """kind: Normal, UV, Color; or Material, Texture, whose numbers are the values"""
        names = {'Normal': ('Normals', 'NormalsIndex'), 'UV': ('UV', 'UVIndex'), 'Color': ('Colors', 'ColorIndex'),
                 'Material': ('Materials', None), 'Texture': ('TextureId', None)}[kind]
        plain = names[1] is None
        rows = [('Version', [101], None), ('Name', [name], None), ('MappingInformationType', [by], None),
                ('ReferenceInformationType', [reference or ('IndexToDirect' if index is not None or plain else 'Direct')], None),
                (names[0], [np.asarray(values, '<i4' if plain else '<f8').ravel()], None)]
        if index is not None:
            rows.append((names[1], [np.asarray(index, '<i4').ravel()], None))
        return ('LayerElement' + kind, [nth], rows)

    def mesh(self, points, faces, *layers, to=None, **properties):
        """A model with a mesh; its geometry's id too in version 7"""
        r = self.mesh_records(points, faces, *layers)
        if self.six:
            return self.model(to, records=r, **properties)
        m = self.model(to, **properties)
        self.last_geometry = self.add('Geometry', 'Mesh', r, m)
        return m

    def picture(self, to, slot='DiffuseColor', content=None, file='C:\\work\\somebody\\nowhere.png', relative='nowhere.png', **properties):
        uv = properties.pop('uv', None)
        t = self.add('Texture', '' if not self.six else 'TextureVideoClip', [('FileName', [file], None), ('RelativeFilename', [relative], None)]
                     + ([('ModelUVTranslation', [float(x) for x in uv[:2]], None), ('ModelUVScaling', [float(x) for x in uv[2:]], None)] if uv else []),
                     to, slot, **properties)
        if content is not None:
            self.add('Video', 'Clip', [('RelativeFilename', [relative], None), ('Content', [content], None)], t)
        return t

    def records(self, version):
        settings = ('GlobalSettings', [], [('Version', [1000], None), self.properties(self.settings)])
        templates = [('ObjectType', [k], [('Count', [1], None), ('PropertyTemplate', ['Fbx' + k], [self.properties(v)])]) for k, v in (
            ('Model', {'RotationActive': 0, 'InheritType': 0, 'Visibility': 1.0, 'Show': 1, 'Lcl Scaling': (1.0, 1.0, 1.0)}),
            ('Material', {'DiffuseColor': (0.8, 0.8, 0.8), 'DiffuseFactor': 1.0, 'TransparentColor': (0.0, 0.0, 0.0), 'TransparencyFactor': 1.0}))]
        head = ('FBXHeaderExtension', [], [('FBXHeaderVersion', [1003], None), ('FBXVersion', [version], None), ('Creator', ['made: here, {for} tests; yes'], None)])
        return [head] + ([] if self.six else [settings]) + [
            ('Definitions', [], [('Version', [100], None), ('Count', [len(self.objects)], None)] + ([] if self.six else templates)),
            ('Objects', [], self.objects + ([settings] if self.six else [])), ('Connections', [], self.links),
            ('Takes', [], [('Current', [''], None)])]

    def binary(self, version=None, **k):
        version = version or (6100 if self.six else 7400)
        return fbx_binary(self.records(version), version, arrays=not self.six, **k)

    def text(self, version=None, **k):
        version = version or (6100 if self.six else 7400)
        return fbx_text(self.records(version), version, arrays=not self.six, **k)


BOX_FACES = [(0, 2, 3, 1), (4, 5, 7, 6), (0, 1, 5, 4), (2, 6, 7, 3), (0, 4, 6, 2), (1, 3, 7, 5)]


# ---------------------------------------------------------------------------
# DXF


def dxf_kind(c):
    if 10 <= c < 60 or 110 <= c < 150 or 210 <= c < 240 or 460 <= c < 470 or 1010 <= c < 1060:
        return 'd'
    if 290 <= c < 300:
        return 'B'
    if 90 <= c < 100 or 420 <= c < 430 or 440 <= c < 460 or c == 1071:
        return 'i'
    if 60 <= c < 80 or 170 <= c < 180 or 270 <= c < 290 or 370 <= c < 390 or 400 <= c < 410 or 1060 <= c < 1071:
        return 'h'
    return 's'


class Drawing:
    """A DXF drawing: entities as lists of (number, value)"""

    def __init__(self, version='AC1015', units=4, **header):
        self.header = [('$ACADVER', 1, version), ('$INSUNITS', 70, units)] + [('$' + k, *v) for k, v in header.items()]
        self.layers, self.ltypes, self.styles, self.blocks, self.entities = [], [], [], [], []

    def layer(self, name, color=7, ltype='CONTINUOUS', flags=0, rgb=None):
        self.layers.append([(0, 'LAYER'), (2, name), (70, flags), (62, color), (6, ltype)] + ([(420, rgb)] if rgb is not None else []))

    def ltype(self, name, *dashes):
        self.ltypes.append([(0, 'LTYPE'), (2, name), (70, 0), (3, ''), (72, 65), (73, len(dashes)), (40, sum(map(abs, dashes)))]
                           + [t for x in dashes for t in ((49, x), (74, 0))])

    def style(self, name, font='txt.shx', width=1.0, family=None, bold=False):
        self.styles.append([(0, 'STYLE'), (2, name), (70, 0), (40, 0.0), (41, width), (50, 0.0), (71, 0), (3, font), (4, '')]
                           + ([(1001, 'ACAD'), (1000, family), (1071, 34 | (bold << 25))] if family else []))

    def block(self, name, entities, base=(0, 0, 0)):
        self.blocks.append([(0, 'BLOCK'), (8, '0'), (2, name), (70, 0), *self.at(10, base), (3, name), (1, '')]
                           + [t for e in entities for t in e] + [(0, 'ENDBLK'), (8, '0')])

    @staticmethod
    def at(code, p):
        return [(code + 10 * i, float(c)) for i, c in enumerate(p)]

    @classmethod
    def entity(cls, kind, *tags, layer='0', **points):
        """points: p10=(x, y, z)"""
        out = [(0, kind), (5, 'FF'), (100, 'AcDbEntity'), (8, layer)]
        for k, v in points.items():
            out += cls.at(int(k[1:]), v)
        for t in tags:
            out += t if isinstance(t, list) else [t]
        return out

    def add(self, kind, *tags, **k):
        self.entities.append(self.entity(kind, *tags, **k))

    def tags(self):
        def section(name, parts):
            return [(0, 'SECTION'), (2, name)] + [t for p in parts for t in p] + [(0, 'ENDSEC')]

        def table(name, rows):
            return [(0, 'TABLE'), (2, name), (70, len(rows))] + [t for r in rows for t in r] + [(0, 'ENDTAB')]
        return (section('HEADER', [[(9, n), (c, v)] for n, c, v in self.header]) + section('CLASSES', [])
                + section('TABLES', [table('LTYPE', self.ltypes), table('LAYER', self.layers), table('STYLE', self.styles)])
                + section('BLOCKS', self.blocks) + section('ENTITIES', self.entities)
                + section('OBJECTS', [[(0, 'DICTIONARY'), (5, 'C'), (100, 'AcDbDictionary')]]) + [(0, 'EOF')])

    def text(self, eol='\r\n', encoding='cp1252', tags=None):
        out = []
        for c, v in tags or self.tags():
            out += ['%3d' % c, ('%.12g' if dxf_kind(c) == 'd' else '%s') % v]
        return (eol.join(out) + eol).encode(encoding)

    def binary(self, two=True, encoding='cp1252'):
        """two: codes of two bytes (release 13 on), else one"""
        out = [b'AutoCAD Binary DXF\r\n\x1a\0']
        for c, v in self.tags():
            out.append(struct.pack('<H', c) if two else bytes([c]) if c < 255 else struct.pack('<BH', 255, c))
            k = dxf_kind(c)
            out.append(struct.pack('<' + k, v) if k in 'dih' else bytes([v]) if k == 'B' else str(v).encode(encoding) + b'\0')
        return b''.join(out)


# ---------------------------------------------------------------------------
# STEP


def step_number(v):
    s = '%.14G' % v
    m, e, x = s.partition('E')
    return (m if '.' in m else m + '.') + e + x


def unit_vector(v):
    v = np.asarray(v, float)
    return v / np.linalg.norm(v)


class Step:
    """A STEP file: items as text, each one's '#number' given back when it's added. Solids are put together from edges
    and faces as CAD programs write them: a face's outlines have it on their left, seen from outside."""

    def __init__(self, schema='AUTOMOTIVE_DESIGN { 1 0 10303 214 1 1 1 1 }', unit='mm', degrees=False):
        self.items, self.had, self.edges, self.starts = [], {}, {}, {}
        self.schema = schema
        self.unit = self.context(unit, degrees)

    def add(self, text):
        self.items.append(text)
        return '#%d' % (len(self.items) * 10)

    def once(self, text):
        if text not in self.had:
            self.had[text] = self.add(text)
        return self.had[text]

    def context(self, unit='mm', degrees=False):
        si = {'mm': '.MILLI.,.METRE.', 'cm': '.CENTI.,.METRE.', 'm': '$,.METRE.', 'in': '.MILLI.,.METRE.'}[unit]
        length = self.add('(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT(%s))' % si)
        angle = self.add('(NAMED_UNIT(*)PLANE_ANGLE_UNIT()SI_UNIT($,.RADIAN.))')
        if unit == 'in':
            m = self.add('LENGTH_MEASURE_WITH_UNIT(LENGTH_MEASURE(25.4),%s)' % length)
            length = self.add("(CONVERSION_BASED_UNIT('INCH',%s)LENGTH_UNIT()NAMED_UNIT(*))" % m)
        if degrees:
            m = self.add('PLANE_ANGLE_MEASURE_WITH_UNIT(PLANE_ANGLE_MEASURE(0.0174532925199433),%s)' % angle)
            angle = self.add("(CONVERSION_BASED_UNIT('DEGREE',%s)NAMED_UNIT(*)PLANE_ANGLE_UNIT())" % m)
        solid = self.add('(NAMED_UNIT(*)SI_UNIT($,.STERADIAN.)SOLID_ANGLE_UNIT())')
        near = self.add("UNCERTAINTY_MEASURE_WITH_UNIT(LENGTH_MEASURE(1.E-05),%s,'distance_accuracy_value','')" % length)
        return self.add("(GEOMETRIC_REPRESENTATION_CONTEXT(3)GLOBAL_UNCERTAINTY_ASSIGNED_CONTEXT((%s))"
                        "GLOBAL_UNIT_ASSIGNED_CONTEXT((%s,%s,%s))REPRESENTATION_CONTEXT('',''))" % (near, length, angle, solid))

    @staticmethod
    def nums(v):
        return '(%s)' % ','.join(step_number(x) for x in v)

    def point(self, p):
        return self.once("CARTESIAN_POINT('',%s)" % self.nums(p))

    def points(self, p):
        return '(%s)' % ','.join(self.point(x) for x in p)

    def direction(self, d):
        return self.once("DIRECTION('',%s)" % self.nums(unit_vector(d)))

    def place(self, o=(0, 0, 0), z=(0, 0, 1), x=None):
        if x is None:
            x = (1, 0, 0) if abs(unit_vector(z)[0]) < .9 else (0, 1, 0)
        x = np.asarray(x, float) - np.dot(x, unit_vector(z)) * unit_vector(z)
        return self.once("AXIS2_PLACEMENT_3D('',%s,%s,%s)" % (self.point(o), self.direction(z), self.direction(x)))

    def vertex(self, p):
        return self.once("VERTEX_POINT('',%s)" % self.point(p))

    def line(self, p, d, size=1.0):
        return self.once("LINE('',%s,%s)" % (self.point(p), self.once("VECTOR('',%s,%s)" % (self.direction(d), step_number(size)))))

    def edge(self, p, q, curve=None, same=True):
        """from p to q; straight without a curve: then the same one for both directions"""
        if curve is None:
            key = (tuple(q), tuple(p))
            if key in self.edges:
                return self.edges[key], False
            curve = self.line(p, np.subtract(q, p))
            self.edges[tuple(p), tuple(q)] = e = self.once("EDGE_CURVE('',%s,%s,%s,.T.)" % (self.vertex(p), self.vertex(q), curve))
            return e, True
        return self.add("EDGE_CURVE('',%s,%s,%s,.%s.)" % (self.vertex(p), self.vertex(q), curve, 'FT'[same])), True

    def circle(self, o, r, z=(0, 0, 1), x=(1, 0, 0)):
        """The whole of one, as an edge"""
        p = tuple(np.add(o, r * unit_vector(x)))
        e = self.edge(p, p, self.add("CIRCLE('',%s,%s)" % (self.place(o, z, x), step_number(r))))
        self.starts[e[0]] = p
        return e

    def arc(self, o, r, a, b, z=(0, 0, 1), x=(1, 0, 0)):
        """Degrees a to b of one"""
        x, z = unit_vector(x), unit_vector(z)
        y = np.cross(z, x)
        p, q = (np.round(np.add(o, r * (np.cos(np.radians(t)) * x + np.sin(np.radians(t)) * y)), 12) + 0.0 for t in (a, b))
        return self.edge(p, q, self.once("CIRCLE('',%s,%s)" % (self.place(o, z, x), step_number(r))))

    def loop(self, *edges):
        """(edge, whether along it): the other way round with back()"""
        return self.add("EDGE_LOOP('',(%s))" % ','.join(self.add("ORIENTED_EDGE('',*,*,%s,.%s.)" % (e, 'FT'[a])) for e, a in edges))

    def face(self, surface, *loops, same=True, kind='ADVANCED_FACE'):
        """loops: lists of edges, or a loop's number"""
        bounds = []
        for i, l in enumerate(loops):
            l = l if isinstance(l, str) else self.loop(*l)
            bounds.append(self.add("FACE_%sBOUND('',%s,.T.)" % ('' if i else 'OUTER_', l)))
        return self.add("%s('',(%s),%s,.%s.)" % (kind, ','.join(bounds), surface, 'FT'[same]))

    def flat(self, *loops, back=False):
        """A flat face: loops of places, or of edges; the first one's corners say which way it faces. back: its plane
        written facing the other way"""
        normal = np.zeros(3)
        first = np.asarray(loops[0], float)
        for i in range(1, len(first) - 1):
            normal += np.cross(first[i] - first[0], first[i + 1] - first[0])
        edges = [[self.edge(p, q) for p, q in zip(l, list(l[1:]) + [l[0]])] if not isinstance(l[0][0], str) else l for l in loops]
        return self.face(self.plane(first[0], -normal if back else normal), *edges, same=not back)

    def plane(self, o, z):
        return self.add("PLANE('',%s)" % self.place(o, z))

    def shell(self, faces, closed=True):
        return self.add("%s_SHELL('',(%s))" % ('CLOSED' if closed else 'OPEN', ','.join(faces)))

    def solid(self, faces, closed=True):
        s = self.shell(faces, closed)
        return self.add("MANIFOLD_SOLID_BREP('',%s)" % s if closed else "SHELL_BASED_SURFACE_MODEL('',(%s))" % s)

    def color(self, item, rgb, alpha=None, over=None):
        c = self.add("COLOUR_RGB('',%s)" % ','.join(step_number(x) for x in rgb))
        area = self.add("SURFACE_STYLE_FILL_AREA(%s)" % self.add("FILL_AREA_STYLE('',(%s))" % self.add("FILL_AREA_STYLE_COLOUR('',%s)" % c)))
        if alpha is not None:
            area += ',' + self.add("SURFACE_STYLE_RENDERING_WITH_PROPERTIES(.NORMAL_SHADING.,%s,(%s))" % (
                c, self.add('SURFACE_STYLE_TRANSPARENT(%s)' % step_number(1 - alpha))))
        line = self.add("CURVE_STYLE('',%s,POSITIVE_LENGTH_MEASURE(0.1),%s)" % (
            self.once("DRAUGHTING_PRE_DEFINED_CURVE_FONT('continuous')"), self.once("DRAUGHTING_PRE_DEFINED_COLOUR('green')")))
        use = self.add("SURFACE_STYLE_USAGE(.BOTH.,%s)" % self.add("SURFACE_SIDE_STYLE('',(%s))" % area))
        style = self.add("PRESENTATION_STYLE_ASSIGNMENT((%s,%s))" % (line, use))
        if over:
            return self.add("OVER_RIDING_STYLED_ITEM('',(%s),%s,%s)" % (style, item, over))
        return self.add("STYLED_ITEM('',(%s),%s)" % (style, item))

    def shape(self, items, kind='ADVANCED_BREP_SHAPE_REPRESENTATION', unit=None):
        return self.add("%s('',(%s),%s)" % (kind, ','.join([self.place()] + list(items)), unit or self.unit))

    def product(self, rep, name='part'):
        """A product whose shape rep is; its definition"""
        p = self.add("PRODUCT('%s','%s','',())" % (name, name))
        d = self.add("PRODUCT_DEFINITION('design','',%s,$)" % self.add("PRODUCT_DEFINITION_FORMATION('','',%s)" % p))
        self.add("SHAPE_DEFINITION_REPRESENTATION(%s,%s)" % (self.add("PRODUCT_DEFINITION_SHAPE('','',%s)" % d), rep))
        return d

    def put(self, part, whole, part_rep, whole_rep, o=(0, 0, 0), z=(0, 0, 1), x=None, swapped=False, start=None):
        """A part placed in an assembly: products, and their shapes"""
        use = self.add("NEXT_ASSEMBLY_USAGE_OCCURRENCE('1','','',%s,%s,$)" % (whole, part))
        a, b = start or self.place(), self.place(o, z, x)
        reps = (part_rep, whole_rep)
        if swapped:
            reps, a, b = reps[::-1], b, a
        how = self.add("ITEM_DEFINED_TRANSFORMATION('','',%s,%s)" % (a, b))
        rel = self.add("(REPRESENTATION_RELATIONSHIP('','',%s,%s)REPRESENTATION_RELATIONSHIP_WITH_TRANSFORMATION(%s)"
                       "SHAPE_REPRESENTATION_RELATIONSHIP())" % (*reps, how))
        self.add("CONTEXT_DEPENDENT_SHAPE_REPRESENTATION(%s,%s)" % (rel, self.add("PRODUCT_DEFINITION_SHAPE('','',%s)" % use)))

    def spline(self, p, knots, times, degree=3, weights=None, closed=False):
        """A curve: rational ones are written as several names together"""
        head = "%d,%s,.UNSPECIFIED.,.%s.,.F." % (degree, self.points(p), 'FT'[closed])
        tail = "(%s),%s,.UNSPECIFIED." % (','.join(map(str, times)), self.nums(knots))
        if weights is None:
            return self.add("B_SPLINE_CURVE_WITH_KNOTS('',%s,%s)" % (head, tail))
        return self.add("(BOUNDED_CURVE()B_SPLINE_CURVE(%s)B_SPLINE_CURVE_WITH_KNOTS(%s)CURVE()GEOMETRIC_REPRESENTATION_ITEM()"
                        "RATIONAL_B_SPLINE_CURVE(%s)REPRESENTATION_ITEM(''))" % (head, tail, self.nums(weights)))

    def spline_surface(self, p, ku, tu, kv, tv, du=3, dv=3, weights=None, kind='B_SPLINE_SURFACE_WITH_KNOTS'):
        """p: rows along u, of places along v"""
        head = "%d,%d,(%s),.UNSPECIFIED.,.F.,.F.,.F." % (du, dv, ','.join(self.points(r) for r in p))
        tail = "(%s),(%s),%s,%s,.UNSPECIFIED." % (','.join(map(str, tu)), ','.join(map(str, tv)), self.nums(ku), self.nums(kv))
        if kind != 'B_SPLINE_SURFACE_WITH_KNOTS':
            return self.add("%s('',%s)" % (kind, head))
        if weights is None:
            return self.add("%s('',%s,%s)" % (kind, head, tail))
        return self.add("(BOUNDED_SURFACE()B_SPLINE_SURFACE(%s)B_SPLINE_SURFACE_WITH_KNOTS(%s)GEOMETRIC_REPRESENTATION_ITEM()"
                        "RATIONAL_B_SPLINE_SURFACE((%s))REPRESENTATION_ITEM('')SURFACE())" % (
                            head, tail, ','.join(self.nums(r) for r in weights)))

    def block(self, lo, hi, back=False):
        """A box's faces"""
        v = [(x, y, z) for x in (lo[0], hi[0]) for y in (lo[1], hi[1]) for z in (lo[2], hi[2])]
        return [self.flat([v[i] for i in f], back=back) for f in (
            (0, 1, 3, 2), (4, 6, 7, 5), (0, 4, 5, 1), (2, 3, 7, 6), (0, 2, 6, 4), (1, 5, 7, 3))]

    def round_side(self, surface, low, high, how='seam', inside=False, curve=None):
        """A cylinder's, cone's... between two whole circles (edges round +z): with a seam between them, or just the two"""
        if how == 'rings':
            return self.face(surface, [(low[0], not inside)], [(high[0], inside)], same=not inside)
        seam = self.edge(self.starts[low[0]], self.starts[high[0]], curve)
        loop = [(low[0], True), seam, (high[0], False), (seam[0], not seam[1])]
        return self.face(surface, [(e, not a) for e, a in loop[::-1]] if inside else loop, same=not inside)

    def text(self, eol='\n', spaced=False):
        head = ["ISO-10303-21;", "HEADER;", "FILE_DESCRIPTION(('a test; it''s made here'),'2;1');",
                "FILE_NAME('a.stp','2026-01-01T00:00:00',(''),(''),'','','');", "FILE_SCHEMA(('%s'));" % self.schema, "ENDSEC;", "DATA;"]
        body = ['#%d%s%s;' % (i * 10 + 10, ' = ' if spaced else '=', t) for i, t in enumerate(self.items)]
        if spaced:
            body = [t.replace(',', ' ,\r\n   ').replace('(', ' ( /* a comment; #1=X(); */ ', 1) for t in body][::-1]
        return (eol.join(head + body + ['ENDSEC;', 'END-ISO-10303-21;']) + eol).encode()


# ---------------------------------------------------------------------------
# One of each to look at, for tests/run_tests.ps1: py -3.11 tests\model_make.py FOLDER


def sample_obj():
    """A cube with a picture on each side; its materials and picture"""
    v, q = box(0, 0, 0, 40, 40, 40)[0], [(0, 2, 3, 1), (4, 5, 7, 6), (0, 1, 5, 4), (2, 6, 7, 3), (0, 4, 6, 2), (1, 3, 7, 5)]
    text = 'mtllib b cube.mtl\n' + ''.join('v %g %g %g\n' % tuple(p) for p in v) + 'vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nusemtl picture\n'
    text += ''.join('f ' + ' '.join('%d/%d' % (i + 1, k + 1) for k, i in enumerate(f)) + '\n' for f in q)
    return text.encode(), b'newmtl picture\nKd 1 1 1\nmap_Kd tex/quarters.png\n', png(quarters())


def sample_3mf():
    """A red box, a blue one and a see-through one over them, put together from two parts"""
    mats = ('<basematerials id="1"><base name="red" displaycolor="#D04030"/><base name="blue" displaycolor="#3070D0"/>'
            '<base name="glass" displaycolor="#80D0C060"/></basematerials>')
    small, big = box(0, 0, 0, 20, 20, 20), box(-4, -4, 0, 54, 24, 30)
    objects = ''.join('<object id="%d" pid="1" pindex="%d">%s</object>' % (i + 2, i, mesh_xml(*m)) for i, m in enumerate((small, small, big)))
    objects += ('<object id="5"><components><component objectid="2"/><component objectid="3" transform="1 0 0 0 1 0 0 0 1 30 0 0"/>'
                '<component objectid="4"/></components></object>')
    return threemf({'3D/3dmodel.model': model_xml(mats + objects, '<item objectid="5"/>')})


def sample_fbx():
    """A cube with a picture kept in the file, a ring leaning on it (its place in the cube's, turned before its own turn) and
    a see-through box over both"""
    s = Scene()
    L = Scene.layer
    v = box(-20, 0, -20, 20, 40, 20)[0]
    cube = s.mesh(v, BOX_FACES, L('UV', [(0, 0), (1, 0), (1, 1), (0, 1)], index=[0, 1, 2, 3] * 6, name='map1'), Lcl__Rotation=(0., 30., 0.))
    s.picture(s.add('Material', '', to=cube), content=png(quarters()), UVSet='map1')
    ring = s.mesh(*torus(18., 5.), to=cube, RotationActive=1, PreRotation=(0., 90., 0.), Lcl__Rotation=(20., 0., 0.), Lcl__Translation=(34., 20., 0.))
    s.add('Material', '', to=ring, DiffuseColor=(.95, .55, .1))
    glass = s.mesh(box(-38, 0, -38, 54, 46, 38)[0], BOX_FACES)
    s.add('Material', '', to=glass, DiffuseColor=(.5, .8, .75), TransparentColor=(1., 1., 1.), TransparencyFactor=.7)
    return s.binary()


def sample_dxf():
    """A plate's drawing: layers, colours, dashes, a block put in four times, a hatch, writing"""
    d = Drawing()
    d.ltype('CENTER', 12., -2., 2., -2.)
    d.layer('Outline', 7), d.layer('Centre', 1, 'CENTER'), d.layer('Hatch', 8), d.layer('Text', 2)
    d.style('Standard', 'arial.ttf')
    d.block('BOLT', [d.entity('CIRCLE', (40, 5.0), p10=(0, 0, 0)), d.entity('CIRCLE', (40, 3.0), (62, 3), p10=(0, 0, 0))])
    k, outline = math.tan(math.pi / 8), [(90, 8), (70, 1)]
    for x, y, b in ((10, 0, 0), (150, 0, k), (160, 10, 0), (160, 70, k), (150, 80, 0), (10, 80, k), (0, 70, 0), (0, 10, k)):
        outline += [(10, float(x)), (20, float(y)), (42, b + 0.0)]
    d.add('LWPOLYLINE', outline, layer='Outline')
    for at in ((15, 15, 0), (145, 15, 0), (15, 65, 0), (145, 65, 0)):
        d.add('INSERT', (2, 'BOLT'), p10=at, layer='Outline')
    for r in (14.0, 22.0):
        d.add('CIRCLE', (40, r), p10=(80, 40, 0), layer='Outline')
    d.add('LINE', p10=(45, 40, 0), p11=(115, 40, 0), layer='Centre')
    d.add('LINE', p10=(80, 5, 0), p11=(80, 75, 0), layer='Centre')
    ring = [t for r in (22.0, 14.0) for t in ((92, 1), (93, 1), (72, 2), (10, 80.0), (20, 40.0), (40, r), (50, 0.0), (51, 360.0), (73, 1), (97, 0))]
    d.add('HATCH', *d.at(10, (0, 0, 0)), (2, 'ANSI31'), (70, 0), (71, 0), (91, 2), *ring, (75, 0), (76, 1), (52, 0.0), (41, 1.0), (77, 0),
          (78, 1), (53, 45.0), (43, 0.0), (44, 0.0), (45, -1.4), (46, 1.4), (79, 0), (98, 0), layer='Hatch')
    d.add('TEXT', (40, 6.0), (1, 'PLATE 160 x 80'), p10=(0, -14, 0), layer='Text')
    return d.text(encoding='utf-8')


def sample_step():
    """A plate with a hole, and two pins with round ends standing in it: an assembly in three colours"""
    s = Step()
    f = s.block((0, 0, 0), (60, 30, 8))
    low, high = s.circle((30, 15, 0), 9), s.circle((30, 15, 8), 9)
    f[4] = s.face(s.plane((0, 0, 0), (0, 0, -1)), [s.edge(p, q) for p, q in (((0, 0, 0), (0, 30, 0)), ((0, 30, 0), (60, 30, 0)), (
        (60, 30, 0), (60, 0, 0)), ((60, 0, 0), (0, 0, 0)))], [(low[0], True)])
    f[5] = s.face(s.plane((0, 0, 8), (0, 0, 1)), [s.edge(p, q) for p, q in (((0, 0, 8), (60, 0, 8)), ((60, 0, 8), (60, 30, 8)), (
        (60, 30, 8), (0, 30, 8)), ((0, 30, 8), (0, 0, 8)))], [(high[0], False)])
    f.append(s.round_side(s.add("CYLINDRICAL_SURFACE('',%s,9.)" % s.place((30, 15, 0))), low, high, 'seam', inside=True))
    plate = s.solid(f)
    s.color(plate, (.75, .77, .8))
    s.color(f[-1], (.9, .5, .1))
    a, b = s.circle((0, 0, 0), 5), s.circle((0, 0, 20), 5)
    pin = s.solid([s.round_side(s.add("CYLINDRICAL_SURFACE('',%s,5.)" % s.place()), a, b),
                   s.face(s.plane((0, 0, 0), (0, 0, -1)), [(a[0], False)]),
                   s.face(s.add("SPHERICAL_SURFACE('',%s,5.)" % s.place((0, 0, 20))), [(b[0], True)])])
    s.color(pin, (.2, .45, .85))
    reps = [s.shape([plate]), s.shape([pin]), s.shape([], 'SHAPE_REPRESENTATION')]
    parts = [s.product(r, n) for r, n in zip(reps, ('plate', 'pin', 'whole'))]
    s.put(parts[0], parts[2], reps[0], reps[2])
    for x in (10, 50):
        s.put(parts[1], parts[2], reps[1], reps[2], o=(x, 15, 8))
    return s.text()


def samples(folder):
    import os
    os.makedirs(os.path.join(folder, 'tex'), exist_ok=True)
    cube, materials, picture = sample_obj()
    for name, data in (('a ring.stl', stl_binary(*torus())), ('b cube.mtl', materials), ('tex/quarters.png', picture), ('b cube.obj', cube),
                       ('c boxes.3mf', sample_3mf()), ('c toys.fbx', sample_fbx()), ('d plate.dxf', sample_dxf()), ('e plate.step', sample_step()),
                       ('f cut short.stp', sample_step()[:700]), ('g picture.png', picture)):
        with open(os.path.join(folder, name), 'wb') as f:
            f.write(data)


if __name__ == '__main__':
    import sys
    samples(sys.argv[1])
