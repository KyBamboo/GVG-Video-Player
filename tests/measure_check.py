#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Measuring and cutting 3D models open in the player's window, against a small ray tracer here.

    py -3.11 tests\\measure_check.py [--gvg EXE] [--only NAME,...] [--step PIXELS]

Models whose shape is known are written to build\\measure and opened one after the other. The window is clicked at all over,
in steps, and the player logs each point it takes. The points themselves say where the camera is (nothing is taken over
from the player's code); from there a ray goes through each pixel here, to the first triangle or cut face it meets. A point
on a face must be there, one on an edge or a corner near the mouse, in sight, and on an edge or a corner of the model.
Every corner in sight is then clicked at again, a little beside it: it must be found, and to the last figure. The colours of
the cut faces are read from a screenshot.
"""
import argparse
import ctypes
import itertools
import os
import re
import sys
import time

import numpy as np

import ground_check
import model_make as mm
import svg_check

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'build', 'measure')
W, H = 900, 620
LEFT, TOP, RIGHT, BOTTOM = 10, 95, W - 10, H - 130  # clicked at: clear of the measuring panel, the bar and the cut's panel
user32 = ctypes.windll.user32
wrong = []


def check(name, ok, what=''):
    if not ok:
        wrong.append(name)
    print('%-5s %s%s' % ('ok' if ok else 'WRONG', name, '  (%s)' % what if what else ''), flush=True)


# ---------------------------------------------------------------------------
# The window


class Model:
    """The player with a model open"""

    def __init__(self, exe, path, *options):
        self.p = svg_check.Player(exe, path, '--window-size', '%d,%d' % (W, H), *options)
        self.dpi = user32.GetDpiForWindow(self.p.hwnd) / 96
        self.read = 0
        self.lines('to tell|failed|face-on')
        self.settle()

    def settle(self):
        time.sleep(0.15)
        self.read = len(self.p.text())

    def lines(self, pattern, n=1, limit=20):
        """The next n log lines with `pattern` in them"""
        end = time.perf_counter() + limit
        while True:
            t = self.p.text()[self.read:]
            found = [l for l in t.splitlines(True) if re.search(pattern, l) and l.endswith('\n')]
            if len(found) >= n or time.perf_counter() > end or self.p.p.poll() is not None:
                break
            time.sleep(0.02)
        self.read += sum(len(l) for l in t.splitlines(True) if l.endswith('\n'))
        return found

    def mouse(self, message, x, y, keys=0):
        user32.PostMessageW(self.p.hwnd, message, keys, (int(y) & 0xffff) << 16 | (int(x) & 0xffff))

    def click(self, places):
        """Each of them: (kind, point), or None where nothing is"""
        out = []
        for i in range(0, len(places), 50):
            some = places[i:i + 50]
            for x, y in some:
                self.mouse(0x201, x, y, 1)
                self.mouse(0x202, x, y)
            for line in self.lines(r'model: (point \d|no point)', len(some)):
                m = re.search(r'point \d on an? (\w+): (\S+) (\S+) (\S+)', line)
                out.append((m[1], np.array([float(c) for c in m.groups()[1:]])) if m else None)
        return out

    def drag(self, a, b):
        self.mouse(0x201, *a, 1)
        for k in range(1, 9):
            self.mouse(0x200, a[0] + (b[0] - a[0]) * k / 8, a[1] + (b[1] - a[1]) * k / 8, 1)
        self.mouse(0x202, *b)

    def key(self, k):
        self.p.key(ord(k) if isinstance(k, str) else k)

    def end(self):
        self.p.end()


# ---------------------------------------------------------------------------
# The ray tracer


class Camera:
    """From pixels and the places seen there: the 3 x 4 matrix that takes the one to the other, by least squares"""

    def __init__(self, px, at):
        self.mid, self.size = at.mean(0), np.abs(at - at.mean(0)).max()
        q = np.hstack([(at - self.mid) / self.size, np.ones((len(at), 1))])
        u, v = (px[:, 0] - W / 2) / H, (px[:, 1] - H / 2) / H
        rows = np.vstack([np.hstack([q, 0 * q, -u[:, None] * q]), np.hstack([0 * q, q, -v[:, None] * q])])
        self.m = np.linalg.svd(rows, full_matrices=False)[2][-1].reshape(3, 4)
        if (q @ self.m[2]).mean() < 0:
            self.m = -self.m
        self.sign = 1

    def seen(self, at):
        q = np.hstack([(at - self.mid) / self.size, np.ones((len(at), 1))]) @ self.m.T
        return q[:, :2] / q[:, 2:] * H + [W / 2, H / 2]

    def rays(self, px):
        """A place on each pixel's line of sight and which way it goes (further from the eye)"""
        u, v = (px[:, 0] - W / 2) / H, (px[:, 1] - H / 2) / H
        a, b = self.m[0] - u[:, None] * self.m[2], self.m[1] - v[:, None] * self.m[2]
        d = np.cross(a[:, :3], b[:, :3])
        d /= np.linalg.norm(d, axis=1)[:, None]
        g = np.einsum('ik,ik->i', a[:, :3], a[:, :3]), np.einsum('ik,ik->i', a[:, :3], b[:, :3]), np.einsum('ik,ik->i', b[:, :3], b[:, :3])
        det = g[0] * g[2] - g[1] ** 2
        s, t = (-a[:, 3] * g[2] + b[:, 3] * g[1]) / det, (-b[:, 3] * g[0] + a[:, 3] * g[1]) / det
        o = (s[:, None] * a[:, :3] + t[:, None] * b[:, :3]) * self.size + self.mid
        return o, d * self.sign


class Shape:
    """Triangles of one or more parts; which of them are solids, and which count any way round"""

    def __init__(self, parts, open_parts=(), uneven=(), clear=()):
        self.parts = [(np.asarray(v, float), np.asarray(t)) for v, t in parts]
        self.open, self.uneven, self.clear = set(open_parts), set(uneven), set(clear)
        self.tri = np.concatenate([v[t] for v, t in self.parts])
        self.lo, self.hi = self.tri.reshape(-1, 3).min(0), self.tri.reshape(-1, 3).max(0)
        self.size = np.linalg.norm(self.hi - self.lo)
        self.cut = None  # (axis, where, +1 if what's above is kept)

    def filled(self, q):
        """Which places on the cut are inside a solid: how often each part goes round them"""
        axis, at, _ = self.cut
        i, j = [k for k in range(3) if k != axis]
        total, odd = np.zeros(len(q), int), np.zeros(len(q), int)
        for n, (v, t) in enumerate(self.parts):
            if n in self.open or n in self.clear:
                continue
            p = v[t]
            s = p[:, :, axis] - at
            up = s > 0
            cross = np.nonzero(up.any(1) & ~up.all(1))[0]
            around = np.zeros(len(q), int)
            for k in cross:
                ends = []
                for a, b in ((0, 1), (1, 2), (2, 0)):
                    if up[k, a] != up[k, b]:
                        f = s[k, a] / (s[k, a] - s[k, b])
                        ends.append((up[k, a], p[k, a] + (p[k, b] - p[k, a]) * f))
                (first, a), (_, b) = ends
                if not first:
                    a, b = b, a
                a, b = a[[i, j]], b[[i, j]]
                over = (a[1] > q[:, j]) != (b[1] > q[:, j])  # the ray from q along +i
                if over.any():
                    x = a[0] + (q[over][:, j] - a[1]) / (b[1] - a[1]) * (b[0] - a[0])
                    hit = np.nonzero(over)[0][x > q[over][:, i]]
                    around[hit] += 1 if b[1] > a[1] else -1
                    if n in self.uneven:
                        odd[hit] ^= 1
            if n not in self.uneven:
                total += around
        return (total != 0) | (odd != 0)

    def hit(self, o, d):
        """The first thing on each ray: how far (inf: nothing) and whether it's a cut face"""
        a, b, c = self.tri[:, 0], self.tri[:, 1], self.tri[:, 2]
        e1, e2, slack = b - a, c - a, 1e-9
        best, cut = np.full(len(o), np.inf), np.zeros(len(o), bool)
        for k in range(len(o)):
            h = np.cross(d[k], e2)
            det = np.einsum('ij,ij->i', e1, h)
            with np.errstate(divide='ignore', invalid='ignore'):
                f = 1 / det
                s = o[k] - a
                u = f * np.einsum('ij,ij->i', s, h)
                q = np.cross(s, e1)
                w = f * (q @ d[k])
                t = f * np.einsum('ij,ij->i', e2, q)
            ok = (np.abs(det) > 1e-12) & (u >= -slack) & (w >= -slack) & (u + w <= 1 + slack)
            if self.cut:
                axis, at, keep = self.cut
                ok &= (o[k, axis] + t * d[k, axis] - at) * keep >= -1e-9 * self.size
            if ok.any():
                best[k] = t[ok].min()
        if self.cut:
            axis, at, keep = self.cut
            toward = d[:, axis] * keep > 0  # looking at the cut from the side that's gone
            with np.errstate(divide='ignore', invalid='ignore'):
                t = (at - o[:, axis]) / d[:, axis]
            near = toward & (t < best + 1e-9 * self.size)
            near[near] = self.filled((o + t[:, None] * d)[near])
            best[near], cut[near] = t[near], True
        return best, cut

    def creases(self, degrees=10):
        """The edges where the surface turns by more than that or ends, as pairs of places; the cut's outline with them"""
        ends = {}
        key = lambda p: tuple(np.round((p - self.lo) / self.size * 1e6).astype(int))
        for p in self.tri:
            n = np.cross(p[1] - p[0], p[2] - p[0])
            if np.linalg.norm(n) < 1e-12 * self.size ** 2:
                continue
            n /= np.linalg.norm(n)
            for a, b in ((0, 1), (1, 2), (2, 0)):
                k = frozenset((key(p[a]), key(p[b])))
                ends.setdefault(k, (p[a], p[b], []))[2].append(n)
        out = [(a, b) for a, b, n in ends.values()
               if len(n) == 1 or min(abs(x @ y) for x, y in itertools.combinations(n, 2)) < np.cos(np.radians(degrees))]
        if self.cut:
            axis, at, keep = self.cut
            kept = []
            for a, b in out:
                sa, sb = (a[axis] - at) * keep, (b[axis] - at) * keep
                if max(sa, sb) < 0:
                    continue
                if min(sa, sb) < 0:
                    m = a + (b - a) * sa / (sa - sb)
                    a, b = (m, b) if sa < 0 else (a, m)
                kept.append((a, b))
            out = kept
            s = self.tri[:, :, axis] - at
            for p, u in zip(self.tri, s):
                side = u > 0
                if side.any() and not side.all():
                    m = [p[x] + (p[y] - p[x]) * u[x] / (u[x] - u[y]) for x, y in ((0, 1), (1, 2), (2, 0)) if side[x] != side[y]]
                    out.append((m[0], m[1]))
        return np.array(out).reshape(-1, 2, 3)

    def corners(self, lines, straight=0.985):
        """Where those lines end or turn (by more than the pieces of something round do)"""
        ends = {}
        for a, b in lines:
            if np.linalg.norm(b - a) < 1e-9 * self.size:
                continue
            d = (b - a) / np.linalg.norm(b - a)
            for p, e in ((a, d), (b, -d)):
                ends.setdefault(tuple(np.round((p - self.lo) / self.size * 1e6).astype(int)), (p, []))[1].append(e)
        out = [p for p, ds in ends.values() if not any(x @ y < -straight for x, y in itertools.combinations(ds, 2)) or len(
            [1 for x in ds if not any(x @ y < -straight or x @ y > straight for y in ds if y is not x)])]
        return np.array(out).reshape(-1, 3)


def off_lines(p, lines):
    """How far a place is from the nearest of them"""
    if not len(lines):
        return np.inf
    a, d = lines[:, 0], lines[:, 1] - lines[:, 0]
    n = np.einsum('ij,ij->i', d, d)
    t = np.clip(np.einsum('ij,ij->i', p - a, d) / np.where(n > 0, n, 1), 0, 1)
    return np.linalg.norm(a + d * t[:, None] - p, axis=1).min()


def find_camera(shape, places, points):
    """The camera from the points on faces, the way round that their rays meet the model from in front"""
    on = [k for k, p in enumerate(points) if p and p[0] == 'face']
    if len(on) < 12:
        return None, 'only %d points on faces' % len(on)
    px, at = np.array(places)[on] + 0.5, np.array([points[k][1] for k in on])
    best = None
    c = Camera(px, at)
    off = np.linalg.norm(c.seen(at) - px, axis=1).max()
    for c.sign in (1, -1):
        o, d = c.rays(px)
        t, _ = shape.hit(o, d)
        some = np.isfinite(t)
        far = np.full(len(on), np.inf)
        far[some] = np.linalg.norm(o[some] + t[some, None] * d[some] - at[some], axis=1)
        score = (far < 1e-3 * shape.size).mean()
        if best is None or score > best[0]:
            best = score, c.sign
    c.sign = best[1]
    return c, 'off by %.3f pixels' % off if off > 0.05 else ''


def clicked_all_over(name, m, shape, step, by=2e-5):
    """The grid, then every corner in sight; the camera"""
    places = [(x, y) for y in range(TOP, BOTTOM, step) for x in range(LEFT, RIGHT, step)]
    points = m.click(places)
    if len(points) != len(places):
        check(name, False, '%d answers to %d clicks' % (len(points), len(places)))
        return None
    c, why = find_camera(shape, places, points)
    if why:
        check(name, False, why)
        return None
    px = np.array(places) + 0.5
    lines = shape.creases()
    corners = shape.corners(lines)
    o, d = c.rays(px)
    t, _ = shape.hit(o, d)
    ring = [shape.hit(*c.rays(px + [dx, dy]))[0] for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1))]
    near = sum(np.isfinite(r).astype(int) for r in ring)
    bad, kinds = [], {'face': 0, 'edge': 0, 'corner': 0, None: 0}
    for k, p in enumerate(points):
        kinds[p and p[0]] += 1
        if not p:
            if near[k] == 4 and np.isfinite(t[k]):
                bad.append('nothing at %s' % (places[k],))
            continue
        kind, at = p
        if kind == 'face' and near[k] == 0 and not np.isfinite(t[k]):
            bad.append('a face at %s, where there\'s nothing' % (places[k],))
        elif kind == 'face':
            far = np.linalg.norm(o[k] + t[k] * d[k] - at) if np.isfinite(t[k]) else np.inf
            spread = max([abs(r[k] - t[k]) for r in ring] + [0]) if near[k] == 4 and np.isfinite(t[k]) else np.inf
            if far > 1e-4 * shape.size and spread < 0.02 * shape.size:  # (right at an outline either side may be had)
                bad.append('a face %.4g off at %s' % (far, places[k]))
            continue
        off = np.linalg.norm(c.seen(at[None])[0] - px[k])
        if off > (8 if kind == 'corner' else 5) * m.dpi + 0.1:
            bad.append('%s %.1f pixels away at %s' % (kind, off, places[k]))
        to = off_lines(at, lines) if kind == 'edge' else np.linalg.norm(corners - at, axis=1).min() if len(corners) else np.inf
        if to > by * shape.size:
            # a smooth shape's outline as it's seen is an edge too
            o1, d1 = c.rays(c.seen(at[None]) + [[dx, dy] for dx in (-3, 0, 3) for dy in (-3, 0, 3)])
            t1 = shape.hit(o1, d1)[0]
            if kind == 'corner' or np.isfinite(t1).all() and np.ptp(t1) < 0.05 * shape.size:
                bad.append('%s at %s isn\'t one: %.4g off' % (kind, places[k], to))
        o1, d1 = c.rays(c.seen(at[None]) + [[dx, dy] for dx in (-1, 0, 1) for dy in (-1, 0, 1)])
        if (np.einsum('ij,ij->i', at - o1, d1) > shape.hit(o1, d1)[0] + 0.01 * shape.size).all():
            bad.append('%s behind something at %s' % (kind, places[k]))
    check(name, not bad, '; '.join(bad[:4]) + ' (%d)' % len(bad) if bad else '%d clicks: %d on faces, %d on edges, %d on corners, %d on nothing'
          % (len(points), kinds['face'], kinds['edge'], kinds['corner'], kinds[None]))
    # the corners: those in sight, with no other near them as they're seen
    if not len(corners):
        return c
    s = c.seen(corners)
    want = []
    for k, p in enumerate(corners):
        if not (LEFT < s[k, 0] < RIGHT and TOP < s[k, 1] < BOTTOM) or (np.linalg.norm(np.delete(s, k, 0) - s[k], axis=1) < 16 * m.dpi).any():
            continue
        o1, d1 = c.rays(s[k] + [[dx, dy] for dx in (-1, 0, 1) for dy in (-1, 0, 1)])
        if (np.abs(np.einsum('ij,ij->i', p - o1, d1) - shape.hit(o1, d1)[0]) < 0.005 * shape.size).sum() >= 3:
            want.append(k)
    beside = [(int(s[k, 0] + 2 * m.dpi), int(s[k, 1] - 3 * m.dpi)) for k in want]
    got = m.click(beside)
    bad = ['%s: %s' % (np.round(corners[k], 4), g and (g[0], np.round(g[1], 5))) for k, g in zip(want, got)
           if not g or g[0] != 'corner' or np.linalg.norm(g[1] - corners[k]) > by * shape.size]
    check(name + ': its corners', not bad and len(got) == len(want), '; '.join(bad[:3]) if bad else '%d' % len(want))
    return c


# ---------------------------------------------------------------------------
# The models


def joined(*meshes):
    n = np.cumsum([0] + [len(v) for v, _ in meshes])
    return np.concatenate([v for v, _ in meshes]), np.concatenate([t + k for (_, t), k in zip(meshes, n)])


def inside_out(m):
    return m[0], m[1][:, ::-1]


def without(m, *gone):
    return m[0], np.delete(m[1], gone, 0)


def turned_round(m, *which):
    t = m[1].copy()
    t[list(which)] = t[list(which)][:, ::-1]
    return m[0], t


def loose(m):
    """Every triangle with corners of its own, some a hair's breadth off (as rounded by other programs)"""
    v = m[0][m[1]].reshape(-1, 3)
    rng = np.random.default_rng(3)
    return v + rng.integers(-1, 2, v.shape) * 2e-5, np.arange(len(v)).reshape(-1, 3)


def shapes():
    outer, inner = mm.box(0, 0, 0, 60, 40, 30), mm.box(5, 5, 5, 55, 35, 25)
    smooth = mm.torus(30., 10., 96, 48)
    far = np.array([500000., 200000., 100.])
    return {
        'box': (Shape([outer]), [('x', 50), ('y', 30), ('z', 80)]),
        'hollow': (Shape([outer, inside_out(inner)]), [('x', 50), ('y', 50), ('z', 25)]),
        'ring': (Shape([smooth]), [('y', 50), ('z', 50), ('x', 20)]),
        'inside out': (Shape([inside_out(outer)]), [('x', 40)]),
        'overlapping': (Shape([outer, mm.box(30, 10, 10, 80, 30, 50)]), [('y', 50), ('x', 50)]),
        'some the wrong way round': (Shape([turned_round(outer, 2, 7)], uneven=[0]), [('x', 50), ('z', 50)]),
        'rounded': (Shape([loose(outer)]), [('x', 50), ('y', 50)]),
        'no lid': (Shape([without(outer, 2, 3)], open_parts=[0]), [('x', 50), ('y', 50)]),
        'a triangle missing': (Shape([without(outer, 5)], open_parts=[0]), [('z', 50)]),
        'a solid in an open one': (Shape([without(outer, 2, 3), inner], open_parts=[0]), [('x', 50), ('y', 50)]),
        'far away': (Shape([(outer[0] + far, outer[1])]), [('x', 50)]),
        'small': (Shape([(outer[0] * 1e-2, outer[1])]), [('y', 50)]),
    }


def put(name, data):
    """In a folder of its own, so that there are no arrows to the next file to be clicked at"""
    path = os.path.join(OUT, os.path.splitext(name)[0], name)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as f:
        f.write(data)
    return path


def write(name, shape):
    v, t = joined(*shape.parts)
    if name == 'far away':  # (more figures than an STL's floats have)
        data = ''.join(['v %.6f %.6f %.6f\n' % tuple(p) for p in v] + ['f %d %d %d\n' % tuple(f + 1) for f in t]).encode()
    else:
        data = mm.stl_binary(v, t)
    return put(name + ('.obj' if name == 'far away' else '.stl'), data)


def colours(name, exe, path, shape, camera, cut, paint, step=5):
    """A screenshot: a cut face is hatched in the solid's colour, unlit, and nothing else is"""
    shot = os.path.join(OUT, name.replace(':', '') + '.png')
    if os.path.exists(shot):
        os.remove(shot)
    p = svg_check.Player(exe, path, '--window-size', '%d,%d' % (W, H), '--cut', cut, '--shot', '1', shot, '--quit-after', '1.3')
    p.p.wait(20)
    w, h, data = ground_check.read_png(shot)
    px = np.frombuffer(bytes(data), np.uint8).reshape(h, w, -1)[..., :3] / 255
    lin = lambda c: np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)
    xy = np.array([(x, y) for y in range(TOP, BOTTOM, step) for x in range(130, RIGHT, step)])
    inside = [shape.hit(*camera.rays(xy + 0.5 + o))[1] for o in ((0, 0), (4, 0), (-4, 0), (0, 4), (0, -4))]
    face, none = np.all(inside, 0), ~np.any(inside, 0)
    lines = shape.creases()
    lines = lines[(np.abs(lines[:, :, shape.cut[0]] - shape.cut[1]) < 1e-9 * shape.size).all(1)]
    ends = np.stack([camera.seen(lines[:, 0]), camera.seen(lines[:, 1])], 1)
    face &= np.array([off_lines(p, ends) > 3.5 for p in xy + 0.5])  # (solids in each other: their outlines go through it)
    c = lin(px[xy[:, 1], xy[:, 0]])
    full = lin(np.array(paint) / 255) * 0.92
    f = (c @ full) / (full @ full)  # how bright, of the whole, and how far off that line
    off = np.abs(c - f[:, None] * full).max(1)
    right = (off < 0.02) & (f > 0.45 / 0.92 - 0.03) & (f < 1.02)
    plain, lines = (right & (f > 0.97))[face].mean(), (right & (f < 0.9))[face].mean()
    flat = np.abs(c - full).max(1) < 0.006
    ok = face.sum() > 20 and right[face].all() and plain > 0.4 and lines > 0.1 and flat[none].mean() < 0.04
    check(name, ok, '%d places on it, %d not right; %.0f%% plain, %.0f%% lines; %.1f%% of the rest the same'
          % (face.sum(), (~right[face]).sum(), plain * 100, lines * 100, flat[none].mean() * 100))


GREY = (0xb3, 0xbd, 0xcc)  # shells.h's SHELL_COLOURLESS


def solids(exe, only, step):
    for name, (shape, cuts) in shapes().items():
        if only and name not in only:
            continue
        path = write(name, shape)
        m = Model(exe, path)
        m.key('M')
        m.lines('measuring points')
        whole = clicked_all_over(name, m, shape, step)
        for axis, percent in cuts:
            k = 'xyz'.index(axis)
            for flip in (False, True):
                what = '%s, cut across %s at %d%%%s' % (name, axis.upper(), percent, ', the other half' if flip else '')
                m.end()
                m = Model(exe, path, '--cut', '%s,%d' % (axis, percent))
                m.key('M')
                m.lines('measuring points')
                shape.cut = k, shape.lo[k] + (shape.hi[k] - shape.lo[k]) * percent / 100, 0
                if flip:
                    m.key(axis.upper())
                    m.lines('cut across')
                # the half that's kept: the one away from the eye, until it's turned round
                for keep in (-1, 1):
                    shape.cut = shape.cut[:2] + (keep,)
                    if whole is None or (eye_side(whole, shape) == keep) == flip:
                        break
                c = clicked_all_over(what, m, shape, step)
                if c and not flip and shape.filled(inside_of(shape)).any():
                    colours(what + ': its colour', exe, path, shape, c, '%s,%d' % (axis, percent), GREY)
            shape.cut = None
        m.end()


def eye_side(camera, shape):
    """Which side of the cut the eye is on (from far enough away: against the rays in the middle)"""
    _, d = camera.rays(np.array([[W / 2, H / 2]]))
    return 1 if d[0, shape.cut[0]] < 0 else -1


def inside_of(shape):
    axis, at, _ = shape.cut
    q = np.random.default_rng(1).uniform(shape.lo, shape.hi, (500, 3))
    q[:, axis] = at
    return q


def controls(exe):
    """Keys, the slider, the wheel, taking a point back"""
    path = write('box', shapes()['box'][0])
    m = Model(exe, path)
    said = lambda n=1: [l.split('at ')[-1].strip() for l in m.lines('cut across', n)]
    m.key('X')
    got = said()
    m.key(0x21)  # page up, twice, and down
    m.key(0x21)
    m.key(0x22)
    got += said(3)
    check('the cut moves by keys', got == ['30.00', '31.20', '32.40', '31.20'], ' '.join(got))
    m.key('Z')
    got = said()
    for d in (120, 120, -120):
        user32.PostMessageW(m.p.hwnd, 0x20a, (d & 0xffff) << 16 | 8, 0)
        got += said()
    check('the cut moves by the wheel with Ctrl', got == ['15.00', '15.30', '15.60', '15.30'], ' '.join(got))
    m.key('C')
    whole = m.lines('model: whole')
    m.key('C')
    got = [l.split('cut ')[1].strip() for l in m.lines('cut across')]
    check('C: whole, and cut again', len(whole) == 1 and len(got) == 1, ' '.join(got))
    m.mouse(0x200, W // 2, H // 2)
    time.sleep(0.2)
    s = m.dpi
    y = H - 56 * s - 10 * s - 22 * s
    ends = []
    for x in (0.42, 0.55):  # (somewhere on the track)
        m.drag((W * 0.5, y), (W * x, y))
        ends += [float(v) for v in said()]
    check('the slider', len(ends) == 2 and ends[0] < ends[1], str(ends))
    m.key('M')
    m.lines('measuring points')
    m.key('C')
    m.lines('model: whole')
    a = m.click([(W // 2, H // 2)] * 3)
    m.settle()
    m.key(0x08)
    m.mouse(0x201, W // 2, H // 2, 1)
    m.mouse(0x202, W // 2, H // 2)
    line = m.lines('model: point')
    check('Backspace takes the last point back', len(a) == 3 and len(line) == 1 and 'point 1' in line[0], ''.join(line).strip()[-60:])
    m.drag((W // 2, H // 2), (W // 2 + 60, H // 2))
    m.mouse(0x201, W // 2, H // 2, 1)
    m.mouse(0x202, W // 2, H // 2)
    line = m.lines('model: point')
    check('a drag takes no point', len(line) == 1 and 'point 2' in line[0], ''.join(line).strip()[-60:])
    m.key(0x1b)
    check('Esc stops measuring', len(m.lines('measuring off')) == 1)
    check('and leaves the player open', m.p.p.poll() is None)
    m.end()


def again(exe):
    """One place on a cut face, over and over: the same answer every time (a graphics card that reads its stencil buffer too
    soon gave another about once in a thousand)"""
    for name, cut in (('box', 'y,30'), ('some the wrong way round', 'x,50')):
        m = Model(exe, write(name, shapes()[name][0]), '--cut', cut)
        m.key('M')
        m.lines('measuring points')
        places = [(W // 2 - 50 + k % 3 * 9, H // 2 + 10) for k in range(3000)]
        got = m.click(places)
        first = [p[1] if p else np.full(3, np.inf) for p in got[:3]]
        off = sum(not p or np.abs(p[1] - first[k % 3]).max() > 1e-6 for k, p in enumerate(got))
        axis = 'xyz'.index(cut[0])
        flat = len({round(f[axis], 4) for f in first}) == 1 and np.isfinite(first).all()
        check('%s: the same places 3000 times' % name, len(got) == len(places) and flat and not off, '%d unlike the first' % off)
        m.end()


def drawing(exe):
    """A flat drawing: anywhere on its paper, ends of lines, and no cut"""
    d = mm.Drawing()
    corners = np.array([(0, 0), (100, 0), (100, 60), (40, 60), (0, 30)], float)
    for a, b in zip(corners, np.roll(corners, -1, 0)):
        d.add('LINE', (10, a[0]), (20, a[1]), (11, b[0]), (21, b[1]))
    path = put('drawing.dxf', d.text())
    m = Model(exe, path)
    m.key('X')
    m.key('M')
    cut = m.lines('cut across|measuring points')
    places = [(x, y) for y in range(TOP, BOTTOM, 23) for x in range(LEFT, RIGHT, 23)]
    points = m.click(places)
    on = [k for k, p in enumerate(points) if p and p[0] == 'face']
    px, at = np.array(places)[on] + 0.5, np.array([points[k][1] for k in on])
    q = np.hstack([px, np.ones((len(on), 1))])
    fit, _, _, _ = np.linalg.lstsq(q, at[:, :2], rcond=None)
    off = np.abs(q @ fit - at[:, :2]).max()
    size = np.linalg.norm(corners.max(0) - corners.min(0))
    check('a drawing: anywhere on the paper', len(points) == len(places) and off < 1e-4 * size and np.abs(at[:, 2]).max() < 1e-6 * size,
          '%d places, %.2g off' % (len(on), off))
    back = np.linalg.inv(fit[:2].T)
    s = (corners - fit[2]) @ back.T
    got = m.click([(int(x + 2), int(y - 3)) for x, y in s])
    check('a drawing: the corners', [g and g[0] for g in got] == ['corner'] * 5
          and all(np.linalg.norm(g[1][:2] - c) < 1e-5 * size for g, c in zip(got, corners)), str([g and g[0] for g in got]))
    check('a drawing can\'t be cut', len(cut) == 1 and 'measuring' in cut[0])
    m.end()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gvg', default=os.path.join(ROOT, 'build', 'gvg.exe'))
    ap.add_argument('--only', default='')
    ap.add_argument('--step', type=int, default=29)
    a = ap.parse_args()
    exe, only = os.path.abspath(a.gvg), [n for n in a.only.split(',') if n]
    os.makedirs(OUT, exist_ok=True)
    if not only or 'controls' in only:
        controls(exe)
    if not only or 'again' in only:
        again(exe)
    if not only or 'drawing' in only:
        drawing(exe)
    solids(exe, only, a.step)
    print('%d wrong' % len(wrong))
    return 1 if wrong else 0


if __name__ == '__main__':
    sys.exit(main())
