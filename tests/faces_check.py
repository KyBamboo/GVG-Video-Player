#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Measuring the faces, edges and holes of 3D models: what each one is, how big, and how far apart or at what angle two are.

    py -3.11 tests\\faces_check.py [--gvg EXE] [--only files,fine,few,kicad,panel,window,step,drawing,cut] [--files N] [--seed N]

The shapes are made here of triangles, each knowing which face it belongs to, so what every answer has to be is known; the
player is only ever given the triangles. `files` asks about every face and edge (gvg --model-forms); `kicad` does so with
real parts, if KiCad is installed, and holds the answers against the sizes written in those STEP files; the others click at
the window, all over, and at one face after another, the distances and angles worked out here from the faces themselves.
"""
import argparse
import collections
import concurrent.futures
import itertools
import os
import random
import re
import subprocess
import sys

import numpy as np

import measure_check as mc
import model_make as mm

KICAD = r'C:\Program Files\KiCad'
check = mc.check


# ---------------------------------------------------------------------------
# Shapes that know their faces


class Face:
    """A face or an edge: its kind, the figures that are said of it, a place on it or its axis, which way it faces or goes"""

    def __init__(self, kind, says, at=(0, 0, 0), way=(0, 0, 1), line=None, smooth=False):
        self.kind, self.says, self.at, self.way = kind, says, np.asarray(at, float), np.asarray(way, float)
        self.line = line      # an edge's places
        self.smooth = smooth  # an edge: where two faces meet without a turn

    def moved(self, turn, by):
        return Face(self.kind, self.says, turn @ self.at + by, turn @ self.way, None if self.line is None else self.line @ turn.T + by, self.smooth)

    def counts_as(self):
        return 'plane' if self.kind == 'Flat face' else 'line' if self.kind in ('Edge', 'Cylinder', 'Hole', 'Cone') else 'place'

    def __repr__(self):
        return '%s %s' % (self.kind, ' '.join('%.6g' % x for x in self.says))


def revolved(profile, n):
    """Round Z: the profile's corners (radius, height), each with what the piece from there to the next is - 'flat', 'round' (a
    cylinder), 'cone', ('ball', r, z), ('ring', big, small, z), ('edge', big, small, z) a quarter of one, None nothing; it goes
    round counter-clockwise, seen with the radius to the right and Z up. The rings of corners, the triangles, the faces"""
    v, t, of, faces, edges = [], [], [], [], []
    a = np.arange(n) * 2 * np.pi / n
    kind = lambda what: what[0] if isinstance(what, tuple) else what
    area = lambda r: n / 2 * np.sin(2 * np.pi / n) * r * r
    last = None
    for i, ((r, z), what) in enumerate(profile):
        ring = np.stack([r * np.cos(a), r * np.sin(a), np.full(n, z)], 1)
        v.append(ring)
        before, j = profile[i - 1][1], (i + 1) % len(profile)
        (r1, z1), k = profile[j][0], kind(what)
        if r and (k in ('flat', 'round', 'cone') or what != before):
            smooth = {k, kind(before)} in ({'edge', 'flat'}, {'edge', 'round'}, {'ball', 'round'})
            edges.append(Face('Circle', [2 * r, r], [0, 0, z], line=np.vstack([ring, ring[:1]]), smooth=smooth))
        if k is None:
            last = None
            continue
        if k in ('flat', 'round', 'cone') or what != last:
            if k == 'flat':
                f = Face('Flat face', [abs(area(r1) - area(r))], [0, 0, z], [0, 0, 1 if r1 < r else -1])
            elif k == 'round':
                f = Face('Cylinder' if z1 > z else 'Hole', [2 * r, r, abs(z1 - z)], [0, 0, (z + z1) / 2])
            elif k == 'cone':
                f = Face('Cone', [np.degrees(2 * np.arctan(abs(r1 - r) / abs(z1 - z))), 2 * max(r, r1)], [0, 0, z])
            elif k == 'ball':
                f = Face('Ball', [2 * what[1], what[1]], [0, 0, what[2]])
            elif k == 'ring':
                f = Face('Ring', [2 * what[2], 2 * what[1]], [0, 0, what[3]])
            else:
                f = Face('Rounded edge', [what[2]], [0, 0, what[3]])
            faces.append(f)
        last = what
        for m in range(n):
            p, q, s, u = i * n + m, i * n + (m + 1) % n, j * n + m, j * n + (m + 1) % n
            t += [(p, q, u)] * int(r > 0) + [(p, u, s)] * int(r1 > 0)
            of += [len(faces) - 1] * (int(r > 0) + int(r1 > 0))
    return np.concatenate(v), np.array(t), np.array(of), faces, edges


def prism(corners, h):
    """Standing on Z = 0, its corners counter-clockwise"""
    c, n = np.array(corners, float), len(corners)
    v = np.vstack([np.hstack([c, np.full((n, 1), z)]) for z in (0, h)])
    x, y = c.T
    flat = abs(x @ np.roll(y, -1) - y @ np.roll(x, -1)) / 2
    t = [(0, i + 1, i) for i in range(1, n - 1)] + [(n, n + i, n + i + 1) for i in range(1, n - 1)]
    of = [0] * (n - 2) + [1] * (n - 2)
    faces, edges = [Face('Flat face', [flat], v[0], [0, 0, -1]), Face('Flat face', [flat], v[n])], []
    for i in range(n):
        j = (i + 1) % n
        d = c[j] - c[i]
        faces.append(Face('Flat face', [np.linalg.norm(d) * h], v[i], np.array([d[1], -d[0], 0]) / np.linalg.norm(d)))
        t += [(i, j, n + j), (i, n + j, n + i)]
        of += [len(faces) - 1] * 2
        for a, b in ((v[i], v[j]), (v[n + i], v[n + j]), (v[i], v[n + i])):
            edges.append(Face('Edge', [np.linalg.norm(b - a)], (a + b) / 2, (b - a) / np.linalg.norm(b - a), np.linspace(a, b, 40)))
    return v, np.array(t), np.array(of), faces, edges


def arc(what, big, small, z, a0, a1, n):
    """Corners on a circle of the profile, the last one left out"""
    return [((big + small * np.cos(x) if abs(big + small * np.cos(x)) > 1e-9 else 0.0, z + small * np.sin(x)), what)
            for x in np.radians(np.linspace(a0, a1, n + 1)[:-1])]


def solids():
    ball = lambda z: ('ball', 5, z)
    return {
        'tube': revolved([((6, 0), 'flat'), ((10, 0), 'round'), ((10, 14), 'flat'), ((6, 14), 'round')], 48),
        'frustum': revolved([((0, 0), 'flat'), ((9, 0), 'cone'), ((4, 10), 'flat'), ((0, 10), None)], 40),
        'capsule': revolved(arc(ball(0), 0, 5, 0, -90, 0, 12) + [((5, 0), 'round')] + arc(ball(12), 0, 5, 12, 0, 90, 12)
                            + [((0, 17), None)], 48),
        'ring': revolved(arc(('ring', 9, 3, 0), 9, 3, 0, 0, 360, 24), 60),
        'rounded': revolved([((0, 0), 'flat'), ((8, 0), 'round')] + arc(('edge', 6, 2, 5), 6, 2, 5, 0, 90, 8)
                            + [((6, 7), 'flat'), ((0, 7), None)], 64),
        'wedge': prism([(0, 0), (20, 0), (0, 20 / np.sqrt(3))], 16),
        'box': prism([(0, 0), (20, 0), (20, 12), (0, 12)], 8),
    }


def turned(*degrees):
    """By so many round X, then Y, then Z"""
    m = np.eye(3)
    for axis, a in enumerate(np.radians(degrees)):
        i, j = (axis + 1) % 3, (axis + 2) % 3
        r = np.eye(3)
        r[i, i] = r[j, j] = np.cos(a)
        r[j, i], r[i, j] = np.sin(a), -np.sin(a)
        m = r @ m
    return m


class Scene:
    def __init__(self, placed):
        self.parts, self.of, self.faces, self.edges = [], [], [], []
        made = solids()
        for name, turn, by in placed:
            v, t, of, faces, edges = made[name]
            by = np.asarray(by, float)
            self.parts.append((v @ turn.T + by, t))
            self.of.append(of + len(self.faces))
            self.faces += [f.moved(turn, by) for f in faces]
            self.edges += [e.moved(turn, by) for e in edges]
        self.of = np.concatenate(self.of)
        self.shape = mc.Shape(self.parts)
        a, b, c = np.moveaxis(self.shape.tri, 1, 0)
        n = np.cross(b - a, c - a)
        self.corner, self.normal = (a, b, c), n / np.linalg.norm(n, axis=1)[:, None]

    def at(self, c, px):
        """The face seen at each pixel (-1: nothing), by the ray tracer"""
        out = np.full(len(px), -1)
        o, d = c.rays(px)
        dist, _ = self.shape.hit(o, d)
        x, y, z = self.corner
        for k in np.nonzero(np.isfinite(dist))[0]:
            p = o[k] + dist[k] * d[k]
            far = np.abs(np.einsum('ij,ij->i', p - x, self.normal))
            side = np.min([np.einsum('ij,ij->i', np.cross(r - q, p - q), self.normal) for q, r in ((x, y), (y, z), (z, x))], 0)
            hit = np.nonzero((far < 1e-7 * self.shape.size) & (side > -1e-6))[0]
            out[k] = self.of[hit[0]] if len(hit) else -1
        return out

    def edges_at(self, c, px, within):
        """The edges within so many pixels, seen or hidden"""
        if not hasattr(self, 'seen'):
            self.seen = [np.stack([c.seen(e.line[:-1]), c.seen(e.line[1:])], 1) for e in self.edges]
        return [i for i, s in enumerate(self.seen) if mc.off_lines(px, s) < within]


def scene():
    """The first four stand the same way round, though not along any axis; the others lie about"""
    a = turned(20, 35, 10)
    return Scene([('tube', a, a @ [0, 0, 0]), ('capsule', a, a @ [30, 4, 1]), ('frustum', a, a @ [60, -3, 2]), ('box', a, a @ [78, -6, 3]),
                  ('ring', turned(60, 10, 0), a @ [0, 32, 4]), ('rounded', turned(-15, 25, 0), a @ [30, 34, 0]),
                  ('wedge', turned(10, -20, 40), a @ [58, 26, 0]), ('tube', turned(75, 0, 30), a @ [92, 36, 2])])


# ---------------------------------------------------------------------------
# What the player says


def parsed(text):
    """(kind, its figures as said)"""
    text = text.split('      Click another')[0]
    for kind in ('Flat face', 'Edge', 'Line', 'Circle', 'Arc', 'Hole', 'Cylinder', 'Round face', 'Cone', 'Ball', 'Ring', 'Rounded edge',
                 "The cut's own face"):
        if text.startswith(kind):
            return kind, [float(x) for x in re.findall(r'-?\d+(?:\.\d+)?', text[len(kind):])]
    return text, []


def same(got, face):
    return got[0] == face.kind and (face.says is ANY or len(got[1]) == len(face.says)
                                    and all(abs(a - b) <= 2e-4 * b + 1e-4 for a, b in zip(got[1], face.says)))


ANY = []


class Window(mc.Model):
    def ask(self, places, after=None):
        """Each click: (how many have been clicked, the text), or None where nothing is. after: a key pressed after each"""
        out = []
        for i in range(0, len(places), 40):
            some = places[i:i + 40]
            for x, y in some:
                self.mouse(0x201, x, y, 1)
                self.mouse(0x202, x, y)
                if after:
                    self.key(after)
            for line in self.lines(r'model: (shape \d|nothing to measure)', len(some), 60):
                m = re.search(r'shape (\d): (.*)', line)
                out.append((int(m[1]), m[2].strip()) if m else None)
        return out

    def one_by_one(self, places):
        """What's at each of them: every click is the first of a measurement (Backspace gives it up again)"""
        return [g and parsed(g[1]) for g in self.ask(places, 0x08)]

    def faces(self):
        self.key('M')
        self.key('M')
        return len(self.lines('measuring faces')) == 1


def between(a, b):
    """What has to be said of two of them: ('distance', d, its x y z) or ('angle', the ones it may be, how far apart)"""
    ka, kb = a.counts_as(), b.counts_as()
    if (ka, kb) in (('plane', 'place'), ('plane', 'line'), ('line', 'place')):
        return between(b, a)
    d = b.at - a.at
    turn = np.degrees(np.arctan2(np.linalg.norm(np.cross(a.way, b.way)), a.way @ b.way))
    askew = 0.03 < turn < 179.97
    if ka == 'line' and kb == 'plane' and abs(turn - 90) > 0.03:
        return 'angle', [abs(90 - turn)], 0
    if ka == kb == 'line' and askew:
        n = np.cross(a.way, b.way)
        return 'angle', [turn, 180 - turn], abs(d @ n) / np.linalg.norm(n)
    if ka == kb == 'plane' and askew:
        return 'angle', [180 - turn], 0
    if kb == 'line':
        d = d - b.way * (d @ b.way)
    elif kb == 'plane':
        d = b.way * (d @ b.way)
    return 'distance', np.linalg.norm(d), np.abs(d)


def is_between(text, want, size):
    """Whether the text says that"""
    close = lambda x, y: abs(x - y) <= 2e-6 * size + 1.5e-4 * y
    if want[0] == 'distance':
        n = [float(x) for x in re.findall(r'-?\d+(?:\.\d+)?', text)]
        return ' to ' in text and len(n) == 4 and abs(n[0] - want[1]) < 2e-6 * size + 1e-4 * want[1] and all(
            abs(x - y) < 2e-6 * size + 3e-4 * want[1] for x, y in zip(n[1:], want[2]))
    m = re.fullmatch(r'Angle ([\d.]+)\xb0(?:      the other way ([\d.]+)\xb0)?(?:      ([\d.]+) apart where they\'re closest)?', text)
    if not m or not any(abs(float(m[1]) - w) < 0.011 for w in want[1]):
        return False
    other = m[2] is None if m[1] == '90' else m[2] and abs(float(m[1]) + float(m[2]) - 180) < 0.011
    return bool(other or abs(float(m[1]) - 90) < 0.011) and close(float(m[3] or 0), want[2])


# ---------------------------------------------------------------------------


def window(exe, step):
    s = scene()
    m = Window(exe, mc.put('faces.stl', mm.stl_binary(*mc.joined(*s.parts))))
    m.key('M')
    m.lines('measuring points')
    places = [(x, y) for y in range(mc.TOP, mc.BOTTOM, 23) for x in range(mc.LEFT, mc.RIGHT, 23)]
    c, why = mc.find_camera(s.shape, places, m.click(places))
    if why:
        check('faces: the camera', False, why)
        return m.end()
    m.key('M')
    places = [(x, y) for y in range(mc.TOP, mc.BOTTOM, step) for x in range(mc.LEFT, mc.RIGHT, step)]
    got = m.one_by_one(places)
    px = np.array(places) + 0.5
    ring = [s.at(c, px + off) for off in ((0, 0), (1.5, 0), (-1.5, 0), (0, 1.5), (0, -1.5))]
    bad, count, plain = [], collections.Counter(), collections.defaultdict(list)
    for k, g in enumerate(got):
        around = {int(r[k]) for r in ring}
        edges = s.edges_at(c, px[k], 5 * m.dpi + 0.6)
        may = [s.faces[i] for i in around if i >= 0] + [s.edges[i] for i in edges]
        if g is None:
            if -1 not in around and not edges:
                bad.append('nothing at %s, not %s' % (places[k], may))
            continue
        if -1 in around and not any(same(g, f) for f in may):  # (with nothing behind it, a few pixels beside something still counts)
            near = np.array([(x, y) for x in range(-6, 7) for y in range(-6, 7) if np.hypot(x, y) < 5 * m.dpi + 1.5])
            may += [s.faces[i] for i in set(s.at(c, px[k] + near)) if i >= 0]
        if not any(same(g, f) for f in may):
            bad.append('%s at %s, not %s' % (g, places[k], may))
        count[g[0]] += 1
        if len(around) == 1 and not s.edges_at(c, px[k], 9 * m.dpi):
            plain[ring[0][k]].append(places[k])
        of = [i for i in edges if same(g, s.edges[i])]
        if len(of) == 1:
            plain[-2 - of[0]].append(places[k])
    check('faces: each one clicked at', len(got) == len(places) and not bad and len(count) >= 9, '; '.join(bad[:4]) + ' (%d)' % len(bad)
          if bad else ', '.join('%s %d' % x for x in count.most_common()))
    # two at a time: those faces, and some edges among them
    r = random.Random(1)
    things = [(s.faces[i], r.choice(p)) for i, p in plain.items() if i >= 0]
    edges = [(s.edges[-2 - i], r.choice(p)) for i, p in plain.items() if i < -1]
    things += r.sample(edges, min(12, len(edges)))
    pairs = [p for p in itertools.permutations(range(len(things)), 2) if repr(things[p[0]][0]) != repr(things[p[1]][0]) or
             np.linalg.norm(things[p[0]][0].at - things[p[1]][0].at) > 1e-6]
    pairs = r.sample(pairs, min(len(pairs), 700))
    said = m.ask([things[i][1] for p in pairs for i in p])
    bad, count = [], collections.Counter()
    for (i, j), first, second in zip(pairs, said[::2], said[1::2]):
        a, b = things[i][0], things[j][0]
        if not first or first[0] != 1 or not second or second[0] != 2 or not same(parsed(first[1]), a):
            bad.append('%s, then %s: %s, %s' % (a, b, first, second))
            continue
        want = between(a, b)
        count['%s to %s, %s' % (*sorted((a.counts_as(), b.counts_as())), want[0])] += 1
        if not is_between(second[1], want, s.shape.size):
            bad.append('%s and %s: "%s", not %s' % (a, b, second[1], want))
    check('faces: two at a time', len(said) == 2 * len(pairs) and not bad and len(count) == 9, '; '.join(bad[:3]) + ' (%d of %d)' % (len(bad), len(pairs))
          if bad else '%d: %s' % (len(pairs), ', '.join('%s %d' % x for x in sorted(count.items()))))
    # the same one twice: the measurement starts again
    twice = m.ask([things[0][1]] * 2)
    check('faces: the same one twice', [x and x[0] for x in twice] == [1, 1], str(twice))
    m.key(0x1b)
    check('faces: Esc stops measuring', len(m.lines('measuring off')) == 1)
    m.end()


def panel(exe):
    """The two ways of measuring at the top left, the ruler, and the keys"""
    m = Window(exe, mc.put('box.stl', mm.stl_binary(*mm.box(0, 0, 0, 60, 40, 30))))
    s = m.dpi
    modes = lambda: [l.split('measuring ')[1].strip() for l in m.lines('model: (measuring|shape|point)', 1, 1.5)]
    said = []
    for act in ('M', 'M', 'M', 'M', (42, 36), (130, 36), (42, 36), (130, 36), 0x1b):
        if isinstance(act, tuple):
            m.mouse(0x201, act[0] * s, act[1] * s, 1)
            m.mouse(0x202, act[0] * s, act[1] * s)
        else:
            m.key(act)
        said += modes() or ['-']
    # (the one that's on already: nothing)
    check('M, the two buttons and Esc', said == ['points', 'faces', 'off', 'points', '-', 'faces', 'points', 'faces', 'off'], ' '.join(said))
    m.key('M')
    modes()
    m.mouse(0x201, 60 * s, 62 * s, 1)
    m.mouse(0x202, 60 * s, 62 * s)
    check('a click on the panel isn\'t one on the model', not m.lines('model: ', 1, 1))
    m.end()


def said_of(name, m, step, must, may=()):
    """Clicked at all over: only these answers, and each of `must` at least once"""
    places = [(x, y) for y in range(mc.TOP, mc.BOTTOM, step) for x in range(mc.LEFT, mc.RIGHT, step)]
    got = m.one_by_one(places)
    count, bad = collections.Counter(), []
    for g, at in zip(got, places):
        hit = g and [f for f in list(must) + list(may) if same(g, f)]
        if hit:
            count[str(hit[0])] += 1
        elif g:
            bad.append('%s at %s' % (g, at))
    missing = [str(f) for f in must if not count[str(f)]]
    check(name, len(got) == len(places) and not bad and not missing,
          '; '.join(bad[:4]) + ' (%d); never: %s' % (len(bad), missing) if bad or missing else ', '.join('%s: %d' % x for x in count.most_common()))


def F(kind, *says):
    return Face(kind, says)


def step_file(exe):
    """The sample part: its edges are lines, the one along a cylinder (where it closes up) not among them"""
    data = mm.sample_step()
    m = Window(exe, mc.put('plate.step', data if isinstance(data, bytes) else data.encode('latin-1')))
    check('a STEP part: measuring', m.faces())
    must = [F('Hole', 18, 9, 8), F('Cylinder', 10, 5, 20), F('Ball', 10, 5), F('Circle', 18, 9), F('Circle', 10, 5), F('Edge', 60),
            F('Edge', 30), F('Edge', 8), F('Flat face', 480), F('Flat face', 240)]
    top = [F('Flat face', a) for a in np.linspace(1800 - 81 * np.pi, 1547, 8)]  # (its hole is many-sided)
    said_of('a STEP part, all over', m, 11, must, top)
    m.end()


def drawing(exe):
    d = mm.Drawing()
    d.add('LINE', p10=(0, 0, 0), p11=(180, 0, 0))
    d.add('LINE', p10=(0, 60, 0), p11=(180, 80, 0))
    d.add('CIRCLE', (40, 14.0), p10=(25, 30, 0))
    d.add('ARC', (40, 16.0), (50, 20.0), (51, 140.0), p10=(70, 30, 0))
    m = Window(exe, mc.put('lines.dxf', d.text()))
    check('a drawing: measuring', m.faces())
    said_of('a drawing, all over', m, 7, [F('Line', 180), F('Line', np.hypot(180, 20)), F('Circle', 28, 14), F('Arc', 16, 32, 120)])
    m.end()
    # its centre lines are drawn in dashes: as long as if they weren't. (The hatching and the letters: any lines)
    m = Window(exe, mc.put('dashed.dxf', mm.sample_dxf()))
    m.faces()
    said_of('a drawing with dashes', m, 7, [F('Line', 70), F('Line', 140), F('Line', 60), F('Circle', 44, 22), F('Circle', 28, 14),
                                           F('Circle', 10, 5), F('Circle', 6, 3), F('Arc', 10, 20, 90)],
            [Face(k, ANY) for k in ('Line', 'Arc', 'Circle')])
    m.end()


def cut(exe):
    m = Window(exe, mc.put('cut.stl', mm.stl_binary(*mm.box(0, 0, 0, 60, 40, 30))), '--cut', 'y,50')
    check('cut open: measuring', m.faces())
    grid = [(x, y) for y in range(mc.TOP, mc.BOTTOM, 17) for x in range(mc.LEFT, mc.RIGHT, 17)]
    got = m.one_by_one(grid)
    on = [p for p, g in zip(grid, got) if g and g[0] == "The cut's own face"]
    sides = [p for p, g in zip(grid, got) if g and g[0] == 'Flat face'][:60]
    said = m.ask([q for p in sides for q in (on[len(on) // 2], p)]) if on else []
    texts = [b and b[1] for b in said[1::2]]
    # (the box's sides beside the cut are at right angles to it)
    check('cut open: the cut\'s own face counts', len(on) > 20 and len(sides) > 5 and texts == ['Angle 90\xb0'] * len(sides),
          '%d clicks on it, %d beside; %s' % (len(on), len(sides), collections.Counter(texts).most_common(3)))
    m.end()


# ---------------------------------------------------------------------------
# Without a window


Form = collections.namedtuple('Form', 'kind at way r size angle arc hollow of')


def forms(exe, path, limit=240, most=None):
    """Each of a file's faces and edges; or so many faces"""
    r = subprocess.run([exe, '--model-forms', path] + ([str(most)] if most else []), capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=limit)
    out = []
    for m in re.finditer(r'form: (\w+) at (\S+) (\S+) (\S+) dir (\S+) (\S+) (\S+) r (\S+) size (\S+) angle (\S+) arc (\S+) (\w+) of (\d+)', r.stderr):
        n = [float(x) for x in m.groups()[1:11]]
        out.append(Form(m[1], np.array(n[:3]), np.array(n[3:6]), *n[6:10], m[12] == 'hollow', int(m[13])))
    return out


def is_it(g, f, by, size):
    """Whether that answer is this face, with places off by no more than `by` of the whole"""
    off, says = 3 * by * size, f.says
    kind = {'Flat face': 'flat', 'Hole': 'cylinder', 'Ring': 'rounding', 'Rounded edge': 'rounding'}.get(f.kind, f.kind.lower())
    d = g.at - f.at
    if g.kind != kind or f.kind != 'Ball' and np.linalg.norm(np.cross(g.way, f.way)) > 30 * by:
        return False
    if kind == 'flat':
        return abs(d @ f.way) < off and abs(g.size - says[0]) < 60 * by * says[0] and g.way @ f.way > 0
    if kind == 'cylinder':
        return (np.linalg.norm(d - f.way * (d @ f.way)) < off and abs(g.r - says[1]) < off and abs(g.size - says[2]) < 2 * off
                and g.hollow == (f.kind == 'Hole'))
    if kind == 'cone':
        return np.linalg.norm(d - f.way * (d @ f.way)) < off and abs(np.radians(g.angle - says[0])) < 60 * by and abs(2 * g.r - says[1]) < 4 * off
    r = says[1] if kind in ('ball', 'circle') else says[0] / 2 if f.kind == 'Ring' else says[0]
    return np.linalg.norm(d) < off and (abs(g.size - says[0]) < off if kind == 'edge' else abs(g.r - r) < off) and (
        f.kind != 'Ring' or abs(2 * g.size - says[1]) < 2 * off)


def files(exe):
    """Every face and edge of the scene: in binary, and as text with eight figures and with six"""
    s = scene()
    v, t = mc.joined(*s.parts)
    for name, data, by in (('whole floats', mm.stl_binary(v, t), 1e-6), ('eight figures', mm.stl_text(v, t, number='%.8g'), 1e-6),
                           ('six figures', mm.stl_text(v, t, number='%.6g'), 1e-5)):
        left, missing = forms(exe, mc.put('faces %s.stl' % name, data)), []
        for f in s.faces + s.edges:
            hit = [k for k, g in enumerate(left) if is_it(g, f, by, s.shape.size)]
            for k in hit[::-1]:
                del left[k]
            if not hit and not f.smooth:
                missing.append(f)
        left = [g for g in left if g.kind != 'none']
        check('in a file, with %s' % name, not missing and not left, 'not found: %s; what isn\'t there: %s' % (
            missing[:5], [(g.kind, round(g.r, 4), round(g.size, 4), g.of) for g in left[:5]]) if missing or left
              else '%d faces and %d edges' % (len(s.faces), sum(not e.smooth for e in s.edges)))


def grid(nu, nv, place):
    """A surface that closes both ways round"""
    u, w = np.meshgrid(np.arange(nu) * 2 * np.pi / nu, np.arange(nv) * 2 * np.pi / nv, indexing='ij')
    i, j = (x.ravel() for x in np.meshgrid(np.arange(nu), np.arange(nv), indexing='ij'))
    a, b, c, d = i * nv + j, (i + 1) % nu * nv + j, (i + 1) % nu * nv + (j + 1) % nv, i * nv + (j + 1) % nv
    return np.stack(place(u, w), -1).reshape(-1, 3), np.concatenate([np.stack([a, b, c], 1), np.stack([a, c, d], 1)])


def fine(exe):
    """Rings cut into more and more pieces, and something curved that's none of the shapes there are"""
    def ring(big, small):
        return lambda u, w: ((big + small * np.cos(w)) * np.cos(u), (big + small * np.cos(w)) * np.sin(u), small * np.sin(w))

    def wavy(u, w):
        thick = 10 + np.sin(7 * u) + np.cos(5 * w)
        return (30 + thick * np.cos(w)) * np.cos(u), (30 + 10 * np.cos(w)) * np.sin(u), (10 + 2 * np.sin(3 * u)) * np.sin(w)
    for n in (48, 96, 180, 360):
        said = []
        for name, place in (('thick', ring(30, 10)), ('thin', ring(30, 2)), ('wavy', wavy)):
            got = forms(exe, mc.put('%s %d.stl' % (name, n), mm.stl_binary(*grid(n, n // 2, place))), most=300)
            said.append(collections.Counter('%s %.4g %.4g' % (g.kind, g.r, g.size) if g.kind == 'rounding' else g.kind for g in got))
        # (a wave's crest may go straight for a little)
        ok = said[0] == {'rounding 10 30': 1} and said[1] == {'rounding 2 30': 1} and said[2]['curved'] >= 0.97 * sum(said[2].values())
        check('in %d pieces round' % n, ok, '; '.join(str(dict(c.most_common(4))) for c in said))


def few(exe):
    """A groove of three pieces from side to side, straight and round a ring, whichever way it's turned; and a straight side
    with a bit of a rounded corner at each end, which all lie on one big circle by chance (as on a real part)"""
    r, wrong = np.random.default_rng(1), []
    for k in range(48):
        w = np.radians(7.5 * k) + np.radians(17.4) * np.arange(4)
        turn = np.linalg.qr(r.normal(size=(3, 3)))[0]
        for name, n, want in (('cylinder', 2, ('cylinder', 5.0)), ('rounding', 64, ('rounding', 5.0))):
            u = np.arange(n) * 2 * np.pi / n
            a, b = (x.ravel() for x in np.meshgrid(np.arange(n if n > 2 else 1), np.arange(3), indexing='ij'))
            i = np.stack([a * 4 + b, (a + 1) % n * 4 + b, (a + 1) % n * 4 + b + 1, a * 4 + b + 1], 1)
            U, W = np.meshgrid(u, w, indexing='ij')
            off = 46 + 5 * np.cos(W)
            p = np.stack([5 * np.cos(W), 5 * np.sin(W), 4 * U], -1) if n == 2 else np.stack([off * np.cos(U), off * np.sin(U), 5 * np.sin(W)], -1)
            got = forms(exe, mc.put('few %s.stl' % name, mm.stl_binary(p.reshape(-1, 3) @ turn.T, np.concatenate([i[:, :3], i[:, [0, 2, 3]]]))))
            got = [(g.kind, round(g.r, 4)) for g in got if g.kind not in ('edge', 'circle')]
            if got != [want]:
                wrong.append((name, 7.5 * k, got[:3]))
    check('three pieces, turned all ways', not wrong, wrong[:4] if wrong else '96 grooves')
    c = [(3, -2), (3, 2), (2, 3), (-2, 3), (-3, 2), (-3, -2), (-2, -3), (2, -3)]  # a square pin with a bevelled tip
    rows = [np.c_[np.array(c, float) * k - np.sign(c) * d, np.full(8, z)] for k, d, z in ((1, 0, 0.), (1, 0, 9.), (1, 1, 10.))]
    i, j = np.arange(8), (np.arange(8) + 1) % 8
    t = [np.concatenate([np.stack([i, j, j + 8], 1), np.stack([i, j + 8, i + 8], 1)]) + 8 * k for k in (0, 1)]
    t += [np.array([(0, m + 1, m) for m in range(1, 7)]), np.array([(16, 16 + m, 17 + m) for m in range(1, 7)])]
    got = [g.kind for g in forms(exe, mc.put('few pin.stl', mm.stl_binary(np.concatenate(rows), np.concatenate(t))))]
    check('a square pin\'s bevel', not {'cone', 'cylinder', 'circle'} & set(got), collections.Counter(got))
    w = np.radians([-22.37, -22.21, -22.07, 22.07, 22.21, 22.37])
    side = np.stack([76 * np.sin(w), -76 * np.cos(w)], 1)
    top = np.array([[side[-1, 0] + .02, 0], [side[0, 0] - .02, 0]])
    c = np.concatenate([side, top])
    v = np.concatenate([np.c_[c, np.zeros(len(c))], np.c_[c, np.full(len(c), 5.)]])
    n, i = len(c), np.arange(len(c))
    t = np.concatenate([np.stack([i, (i + 1) % n, (i + 1) % n + n], 1), np.stack([i, (i + 1) % n + n, i + n], 1),
                        np.stack([np.zeros(n - 2, int), i[2:], i[1:-1]], 1), np.stack([np.zeros(n - 2, int), i[1:-1], i[2:]], 1) + n])
    got = forms(exe, mc.put('few side.stl', mm.stl_binary(v, t)))
    long = [g for g in got if g.kind == 'edge' and abs(g.size - 2 * side[3, 0]) < 1e-3]
    check('a straight side between two corners', len(long) == 2 and not any(g.kind == 'circle' for g in got),
          [(g.kind, round(g.r, 3), round(g.size, 3)) for g in got if g.kind in ('circle', 'edge')][:6])


NUMBER = r'([-+0-9.Ee]+)'


def written(path):
    """The sizes in a STEP file, and whether it has surfaces of any other kind"""
    with open(path, encoding='latin-1') as f:
        t = re.sub(r'\s+', '', f.read())
    each = lambda name, n: {float(m[n]) for m in re.finditer(name + r"\('[^']*',#\d+" + (',' + NUMBER) * n + r'\)', t)}
    return {'cylinder': each('CYLINDRICAL_SURFACE', 1), 'cone': each('CONICAL_SURFACE', 2), 'ball': each('SPHERICAL_SURFACE', 1),
            'rounding': each('TOROIDAL_SURFACE', 2), 'circle': each('CIRCLE', 1)}, 'B_SPLINE_SURFACE' in t or 'SURFACE_OF' in t


def kicad(exe, n, seed):
    if not os.path.isdir(KICAD):
        print('skip  real parts: KiCad isn\'t installed')
        return
    every = sorted(os.path.join(d, f) for d, _, fs in os.walk(KICAD) for f in fs if f.lower().endswith(('.step', '.stp')))
    some = random.Random(seed).sample(every, min(n, len(every)))
    right, off = collections.Counter(), []
    there, found, looked, slow = collections.Counter(), collections.Counter(), 0, []

    def one(path):
        sizes, other = written(path)
        if other:  # (what its faces are isn't written as such then)
            return path, None, sizes
        try:
            return path, forms(exe, path), sizes
        except subprocess.TimeoutExpired:
            slow.append(os.path.basename(path))
            return path, None, sizes
    with concurrent.futures.ThreadPoolExecutor(max(2, (os.cpu_count() or 4) // 2)) as pool:
        for path, got, sizes in pool.map(one, some):
            if got is None:
                continue
            looked += 1
            has = collections.defaultdict(set)
            for g in got:
                if g.kind not in sizes:
                    continue
                may = sizes[g.kind] | (sizes['circle'] if g.kind == 'cylinder' else sizes['cylinder'] if g.kind == 'circle' else set())
                if g.kind == 'cone':  # (half the angle, in degrees or radians)
                    d = min([(min(abs(g.angle / 2 - a), abs(g.angle / 2 - np.degrees(a))) / 45, a) for a in may], default=(9, 0))
                else:
                    d = min([(abs(g.r - a) / a, a) for a in may if a], default=(9, 0))
                if d[0] < 2e-4:
                    right[g.kind] += 1
                    has[g.kind].add(d[1])
                else:
                    off.append('%s: %s r %.5g angle %.5g' % (os.path.basename(path), g.kind, g.r, g.angle))
            for k in ('cylinder', 'cone', 'ball', 'rounding'):
                there[k] += len(sizes[k])
                found[k] += len(has[k] & sizes[k])
    ok = looked and not slow and len(off) <= 2e-3 * sum(right.values()) and sum(found.values()) >= 0.95 * sum(there.values())
    check('real parts', ok, '%d files: %s right; %d of a size that isn\'t in the file%s; of the sizes there, found: %s%s' % (
        looked, ', '.join('%s %d' % x for x in right.most_common()), len(off), ' (%s)' % '; '.join(off[:4]) if off else '',
        ', '.join('%s %d of %d' % (k, found[k], there[k]) for k in there), '; too slow: %s' % slow if slow else ''))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gvg', default=os.path.join(mc.ROOT, 'build', 'gvg.exe'))
    ap.add_argument('--only', default='')
    ap.add_argument('--step', type=int, default=9)
    ap.add_argument('--files', type=int, default=60)
    ap.add_argument('--seed', type=int, default=1)
    a = ap.parse_args()
    exe, only = os.path.abspath(a.gvg), [n for n in a.only.split(',') if n]
    os.makedirs(mc.OUT, exist_ok=True)
    for name, run in (('files', lambda: files(exe)), ('fine', lambda: fine(exe)), ('few', lambda: few(exe)),
                      ('kicad', lambda: kicad(exe, a.files, a.seed)),
                      ('panel', lambda: panel(exe)), ('window', lambda: window(exe, a.step)),
                      ('step', lambda: step_file(exe)), ('drawing', lambda: drawing(exe)), ('cut', lambda: cut(exe))):
        if not only or name in only:
            run()
    print('%d wrong' % len(mc.wrong))
    return 1 if mc.wrong else 0


if __name__ == '__main__':
    sys.exit(main())
