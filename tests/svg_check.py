#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""SVGs that Direct2D would draw for minutes or hours, in the player: its window has to go on answering while the process
that draws one works, the drawing has to be given up after 15 seconds, and no such process may be left behind, however the
player is left.

    py -3.11 tests\\svg_check.py [--gvg EXE] [--only NAME,...]
    py -3.11 tests\\svg_check.py --make DIR     only write the drawings (tests\\run_tests.ps1 uses them)
"""
import argparse
import atexit
import base64
import ctypes
import os
import re
import subprocess
import sys
import tempfile
import time
from ctypes import wintypes

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HEAD = ('<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="100" height="100" '
        'viewBox="0 0 100 100">')
LIMIT = 15.0  # svgproc.h's SVGPROC_MS
ANSWER = 0.5  # the longest the window may take to answer (opening waits 0.25 s for a drawing)


def copies(levels, each=10, link='xlink:href'):
    """Copies of copies of ... one square: each to the power of levels of them"""
    s = HEAD + '<defs><rect id="a0" width="9" height="9" fill="red"/>'
    for i in range(1, levels + 1):
        s += '<g id="a%d">%s</g>' % (i, ''.join('<use %s="#a%d" x="%d"/>' % (link, i - 1, j) for j in range(each)))
    return s + '</defs><use %s="#a%d"/></svg>' % (link, levels)


def symbols(levels, each=10):
    """The same with symbols"""
    s = HEAD + '<symbol id="a0" viewBox="0 0 9 9"><rect width="9" height="9" fill="red"/></symbol>'
    for i in range(1, levels + 1):
        s += ('<symbol id="a%d" viewBox="0 0 100 100">%s</symbol>'
              % (i, ''.join('<use href="#a%d" x="%d" width="90" height="90"/>' % (i - 1, j) for j in range(each))))
    return s + '<use href="#a%d"/></svg>' % levels


def clips(levels):
    s = HEAD + '<defs><clipPath id="c0"><rect width="90" height="90"/></clipPath>'
    for i in range(1, levels + 1):
        s += ('<clipPath id="c%d"><rect width="90" height="90" clip-path="url(#c%d)"/><rect x="1" width="90" height="90" '
              'clip-path="url(#c%d)"/></clipPath>' % (i, i - 1, i - 1))
    return s + '</defs><rect width="100" height="100" fill="red" clip-path="url(#c%d)"/></svg>' % levels


def dashes():
    return HEAD + ''.join('<circle cx="50" cy="50" r="%g" fill="none" stroke="red" stroke-width="3" '
                          'stroke-dasharray="0.00001 0.00001"/>' % (10 + i / 100) for i in range(3000)) + '</svg>'


def layers():
    """See-through groups within each other, each with a picture of its own: 64 MB apiece"""
    n = 200  # (Windows refuses XML much deeper than that)
    return (HEAD.replace('width="100" height="100"', 'width="4096" height="4096"')
            + '<g opacity=".9"><rect width="100" height="100" fill="red"/>' * n + '</g>' * n + '</svg>')


def words():
    """400,000 letters, whose outlines come to some hundred megabytes"""
    return HEAD + ('<text y="50" font-family="Arial" font-size="4">%s</text>' % ('Some words here ' * 5000)) * 5 + '</svg>'


def packed():
    """One with a font and another drawing in it"""
    with open(os.path.join(os.environ.get('SystemRoot', r'C:\Windows'), 'Fonts', 'impact.ttf'), 'rb') as f:
        font = base64.b64encode(f.read()).decode()
    inner = '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 10 10"><circle cx="5" cy="5" r="5" fill="#06c"/></svg>'
    return (HEAD + '<style>@font-face{font-family:Packed;src:url(data:font/ttf;base64,%s)}</style>'
            '<rect width="100" height="100" fill="#fff"/>'
            '<image x="10" y="10" width="80" height="50" xlink:href="data:image/svg+xml;base64,%s"/>'
            '<text x="50" y="85" text-anchor="middle" font-family="Packed" font-size="24">Packed</text></svg>'
            % (font, base64.b64encode(inner.encode()).decode()))


DRAWINGS = {
    'a styled.svg': HEAD + '<style>.b{fill:#2060c0}</style><rect class="b" x="10" y="10" width="80" height="80"/></svg>',
    'b copies.svg': copies(8),
    'c plain.svg': HEAD + '<circle cx="50" cy="50" r="40" fill="green"/></svg>',
    'd broken.svg': HEAD + '<rect width="10"height="10"/></svg>',
    'e text.svg': HEAD + '<rect width="100" height="100" fill="#fff"/><text x="50" y="45" text-anchor="middle" '
                         'font-family="Arial" font-size="20">Text <tspan fill="red">in</tspan><tspan x="50" dy="1.2em" '
                         'font-weight="bold">an SVG</tspan></text></svg>',
    'f effects.svg': HEAD + '<pattern id="p" width="10" height="10" patternUnits="userSpaceOnUse"><rect width="5" height="5" '
                            'fill="teal"/></pattern><mask id="m"><circle cx="50" cy="50" r="45" fill="white"/></mask><marker '
                            'id="k" markerWidth="4" markerHeight="4" refX="2" refY="2" orient="auto"><path d="M0 0L4 2L0 4z"/>'
                            '</marker><rect width="100" height="100" fill="url(#p)" mask="url(#m)"/><path d="M15 80L50 30L85 '
                            '80" fill="none" stroke="#c60" stroke-width="4" marker-end="url(#k)"/></svg>',
    'g filters.svg': HEAD + '<filter id="t" x="0" y="0" width="1" height="1"><feTurbulence baseFrequency=".05" numOctaves="3"/>'
                            '<feColorMatrix type="saturate" values="0"/></filter><filter id="s"><feDropShadow dx="3" dy="3" '
                            'stdDeviation="2"/></filter><rect width="100" height="100" filter="url(#t)"/><circle cx="50" cy="50" '
                            'r="30" fill="#c60" filter="url(#s)" style="filter:url(#s) hue-rotate(90deg)"/></svg>',
    'h packed.svg': packed(),
    'i half clear.svg': HEAD + '<rect width="33" height="100" fill="#fff" fill-opacity=".5"/><rect x="33" width="33" height="100" '
                               'fill="#c83c14" fill-opacity=".25"/><rect x="66" width="30" height="96" fill="#0a141e"/></svg>',
}
NASTY = {'copies': copies(8), 'plainlinks': copies(8, link='href'), 'symbols': symbols(8), 'clips': clips(25),
         'dashes': dashes(), 'layers': layers()}
SLOW = {'slow': clips(18), 'words': words()}  # take some seconds, but end


def make(folder, drawings):
    os.makedirs(folder, exist_ok=True)
    for name, text in drawings.items():
        with open(os.path.join(folder, name), 'w', encoding='utf-8', newline='\n') as f:
            f.write(text)


user32 = ctypes.WinDLL('user32', use_last_error=True)
kernel32 = ctypes.WinDLL('kernel32', use_last_error=True)
user32.SendMessageTimeoutW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM, wintypes.UINT,
                                       wintypes.UINT, ctypes.POINTER(ctypes.c_size_t)]
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
WNDENUM = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
kernel32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE


class Entry(ctypes.Structure):
    _fields_ = [('size', wintypes.DWORD), ('usage', wintypes.DWORD), ('pid', wintypes.DWORD), ('heap', ctypes.c_size_t),
                ('module', wintypes.DWORD), ('threads', wintypes.DWORD), ('parent', wintypes.DWORD),
                ('priority', wintypes.LONG), ('flags', wintypes.DWORD), ('name', wintypes.WCHAR * 260)]


def children(pid):
    """The gvg.exe processes this one started that still run"""
    snap, e, found = kernel32.CreateToolhelp32Snapshot(2, 0), Entry(), []
    e.size = ctypes.sizeof(e)
    more = kernel32.Process32FirstW(wintypes.HANDLE(snap), ctypes.byref(e))
    while more:
        if e.parent == pid and e.name.lower().startswith('gvg'):
            found.append(e.pid)
        more = kernel32.Process32NextW(wintypes.HANDLE(snap), ctypes.byref(e))
    kernel32.CloseHandle(wintypes.HANDLE(snap))
    return found


class Memory(ctypes.Structure):
    _fields_ = [('size', wintypes.DWORD), ('faults', wintypes.DWORD)] + [(n, ctypes.c_size_t) for n in (
        'peak_set', 'set', 'peak_paged', 'paged', 'peak_nonpaged', 'nonpaged', 'commit', 'peak_commit')]


def taken(pid):
    """The most memory a process has had so far, bytes"""
    m, h = Memory(), kernel32.OpenProcess(0x1000, False, pid)
    if h:
        kernel32.K32GetProcessMemoryInfo(wintypes.HANDLE(h), ctypes.byref(m), ctypes.sizeof(m))
        kernel32.CloseHandle(wintypes.HANDLE(h))
    return m.peak_commit


def window_of(pid):
    found = []

    def each(hwnd, _):
        p = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(p))
        if p.value == pid and user32.IsWindowVisible(hwnd):
            found.append(hwnd)
        return True
    user32.EnumWindows(WNDENUM(each), 0)
    return found[0] if found else None


class Player:
    def __init__(self, exe, path, *options):
        # (read through a handle of its own: the player's would go back to the start with it, and write there)
        log, self.log = tempfile.mkstemp('.log', 'gvg ')
        self.start = time.perf_counter()
        self.p = subprocess.Popen([exe, '--volume', '0', *options, path], stderr=log)
        os.close(log)
        atexit.register(self.forget)
        self.slowest = 0
        self.seen = 0  # the most drawing processes at once
        self.memory = 0  # the most one of them took
        self.hwnd = None
        while not self.hwnd and self.p.poll() is None and time.perf_counter() - self.start < 10:
            self.hwnd = window_of(self.p.pid)
            time.sleep(0.02)

    def text(self):
        with open(self.log, 'rb') as f:
            return f.read().decode('utf-8', 'replace')

    def forget(self):
        if self.p.poll() is None:
            self.p.kill()
            self.p.wait()
        try:
            os.remove(self.log)
        except OSError:
            pass

    def watch(self, until, limit):
        """The window asked for an answer again and again till the log has `until` (or the player ends); seconds, or None"""
        t = time.perf_counter()
        while time.perf_counter() - t < limit:
            a, r = time.perf_counter(), ctypes.c_size_t()
            user32.SendMessageTimeoutW(self.hwnd, 0, 0, 0, 0, 20000, ctypes.byref(r))
            self.slowest = max(self.slowest, time.perf_counter() - a)
            kids = children(self.p.pid)
            self.seen = max(self.seen, len(kids))
            self.memory = max([self.memory] + [taken(k) for k in kids])
            if until and until in self.text():
                return time.perf_counter() - t
            if self.p.poll() is not None:
                return None
            time.sleep(0.02)
        return None

    def key(self, vk):
        user32.PostMessageW(self.hwnd, 0x100, vk, 0)

    def end(self):
        """Closed as by its close button: how long that took"""
        t, kids = time.perf_counter(), children(self.p.pid)
        user32.PostMessageW(self.hwnd, 0x10, 0, 0)
        try:
            self.p.wait(10)
        except subprocess.TimeoutExpired:
            self.p.kill()
            self.p.wait()
        return time.perf_counter() - t, kids


def left(pids):
    """Those still running shortly after"""
    for _ in range(50):
        alive = []
        for pid in pids:
            h = kernel32.OpenProcess(0x100000, False, pid)
            if h and kernel32.WaitForSingleObject(wintypes.HANDLE(h), 0) == 0x102:
                alive.append(pid)
            if h:
                kernel32.CloseHandle(wintypes.HANDLE(h))
        if not alive:
            return []
        time.sleep(0.02)
    return alive


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gvg', default=os.path.join(ROOT, 'build', 'gvg.exe'))
    ap.add_argument('--only', default='')
    ap.add_argument('--make')
    a = ap.parse_args()
    if a.make:
        make(a.make, DRAWINGS)
        return 0
    exe, only = os.path.abspath(a.gvg), [n for n in a.only.split(',') if n]
    folder = os.path.join(ROOT, 'build', 'svgcheck')
    make(folder, DRAWINGS)
    nasty = os.path.join(folder, 'nasty')
    make(nasty, {n + '.svg': t for n, t in NASTY.items()})
    make(nasty, {n + '.svg': t for n, t in SLOW.items()})
    bad = 0

    def report(name, problems, said):
        nonlocal bad
        bad += bool(problems)
        print('%-4s %-10s %s' % ('BAD' if problems else 'ok', name, '; '.join(problems) if problems else said), flush=True)

    def wanted(name):
        return not only or name in only

    def common(pl, problems):
        if pl.slowest > ANSWER:
            problems.append('the window took %.2f s to answer' % pl.slowest)

    # one drawn at once, one refused
    for name, file, text in (('plain', 'a styled.svg', 'via Direct2D'), ('text', 'e text.svg', 'via Direct2D'),
                             ('effects', 'f effects.svg', 'via Direct2D'), ('filters', 'g filters.svg', 'via Direct2D'),
                             ('packed', 'h packed.svg', 'via Direct2D'),
                             ('broken', 'd broken.svg', 'open failed: the drawing')):
        if not wanted(name):
            continue
        pl, problems = Player(exe, os.path.join(folder, file)), []
        if pl.watch(text, 5) is None:
            problems.append("the log lacks '%s'" % text)
        common(pl, problems)
        ms = re.search(r'([\d.]+) ms to decode', pl.text())
        _, kids = pl.end()
        if left(kids):
            problems.append('a drawing process is left')
        report(name, problems, 'window answers within %.0f ms%s' % (pl.slowest * 1000, ', drawn in %s ms' % ms[1] if ms else ''))

    # those that take a while, but not too long: shown when they're done
    for name in SLOW:
        if not wanted(name):
            continue
        pl, problems = Player(exe, os.path.join(nasty, name + '.svg')), []
        if pl.watch('via Direct2D', LIMIT) is None:
            problems.append('not shown')
        if 'loading goes on behind the window' not in pl.text():
            problems.append("the window was held up for it, or it didn't take long")
        common(pl, problems)
        ms = re.search(r'([\d.]+) ms to decode', pl.text())
        _, kids = pl.end()
        if left(kids):
            problems.append('a drawing process is left')
        report(name, problems, 'shown after %s ms; window answers within %.0f ms' % (ms and ms[1], pl.slowest * 1000))

    # the nasty ones: given up in time, the window answering all the while; resized meanwhile
    for name in NASTY:
        if not wanted(name):
            continue
        pl, problems = Player(exe, os.path.join(nasty, name + '.svg')), []
        pl.watch('loading goes on behind the window', 3)
        user32.SetWindowPos(pl.hwnd, None, 0, 0, 900, 500, 0x16)  # (no move, no activation, no z order)
        pl.watch('open failed: ', LIMIT + 10)
        took = time.perf_counter() - pl.start
        if name == 'layers':  # (stopped by how much memory it may have, not by the time)
            if "open failed: Direct2D couldn't draw it" not in pl.text():
                problems.append('not given up as it should be')
            if not 1 < pl.memory / 2**30 < 4.1:
                problems.append('it took %.1f GB' % (pl.memory / 2**30))
        elif 'open failed: it would take too long to draw' not in pl.text():
            problems.append('not given up as it should be')
        elif not LIMIT - 1 < took < LIMIT + 3:
            problems.append('given up after %.1f s' % took)
        common(pl, problems)
        if pl.seen != 1:
            problems.append('%d drawing processes at once' % pl.seen)
        if left(children(pl.p.pid)):
            problems.append('a drawing process is left')
        pl.end()
        report(name, problems, 'given up after %.1f s, %.1f GB; window answers within %.0f ms'
               % (took, pl.memory / 2**30, pl.slowest * 1000))

    # on to the next file while one is drawn: shown at once
    if wanted('next'):
        pl, problems = Player(exe, os.path.join(folder, 'b copies.svg')), []
        pl.watch('loading goes on behind the window', 3)
        pl.watch(None, 1)
        kids = children(pl.p.pid)
        pl.key(ord('N'))
        took = pl.watch('via Direct2D', 5)
        if took is None:
            problems.append("the next file didn't show")
        if not kids or left(kids):
            problems.append('its drawing process is left' if kids else 'it had no drawing process')
        common(pl, problems)
        pl.end()
        report('next', problems, 'the next one shown after %.0f ms' % ((took or 0) * 1000))

    # a 3D model with a nasty one for its texture: left for the next file at once, or shown without it in the end
    if wanted('texture'):
        models = os.path.join(folder, 'model')
        make(models, {'nasty.svg': NASTY['copies'], 'z plain.svg': DRAWINGS['c plain.svg'],
                      'm.mtl': 'newmtl a\nKd 1 1 1\nmap_Kd nasty.svg\n',
                      'm.obj': 'mtllib m.mtl\nusemtl a\nv 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nf 1/1 2/2 3/3\n'})
        pl, problems = Player(exe, os.path.join(models, 'm.obj')), []
        pl.watch(None, 1.5)
        kids = children(pl.p.pid)
        if not kids:
            problems.append('it had no drawing process')
        pl.key(ord('P'))  # (there's none before it: it goes on)
        shown = pl.watch('model: shown: OBJ', LIMIT + 5)
        if shown is None:
            problems.append('the model never showed')
        common(pl, problems)
        pl.end()
        pl = Player(exe, os.path.join(models, 'm.obj'))
        pl.watch(None, 1.5)
        kids += children(pl.p.pid)
        pl.key(ord('N'))
        took = pl.watch('open: ' + os.path.join(models, 'nasty.svg'), 5)
        if took is None or took > ANSWER:
            problems.append('the next file took %s s' % took)
        common(pl, problems)
        _, more = pl.end()
        if left(kids + more):
            problems.append('a drawing process is left')
        report('texture', problems, 'shown without it after %.1f s; left for the next file after %.0f ms'
               % ((shown or 0) + 1.5, (took or 0) * 1000))

    # back and forth quickly, through nasty and plain ones
    if wanted('flick'):
        pl, problems, all_kids = Player(exe, os.path.join(folder, 'a styled.svg')), [], set()
        pl.watch('via Direct2D', 5)
        for i in range(40):
            pl.key(ord('N' if i % 4 < 2 else 'P'))
            pl.watch(None, 0.02 + (i * 37 % 11) / 25)
            all_kids.update(children(pl.p.pid))
        common(pl, problems)
        if pl.p.poll() is not None:
            problems.append('the player ended (%#x)' % (pl.p.returncode & 0xffffffff))
        took, kids = pl.end()
        if left(all_kids | set(kids)):
            problems.append('a drawing process is left')
        if 'bye' not in pl.text():
            problems.append('no clean shutdown')
        report('flick', problems, '40 times; window answers within %.0f ms' % (pl.slowest * 1000))

    # the player closed, or ended from outside, while one is drawn
    for name in ('close', 'killed'):
        if not wanted(name):
            continue
        pl, problems = Player(exe, os.path.join(folder, 'b copies.svg')), []
        pl.watch('loading goes on behind the window', 3)
        pl.watch(None, 0.5)
        if name == 'close':
            took, kids = pl.end()
            if took > 2 or 'bye' not in pl.text():
                problems.append('closing took %.1f s' % took)
        else:
            took, kids = 0, children(pl.p.pid)
            pl.p.kill()
            pl.p.wait()
        if not kids or left(kids):
            problems.append('the drawing process is left' if kids else 'there was no drawing process')
        common(pl, problems)
        report(name, problems, 'nothing left running' + (', closed in %.0f ms' % (took * 1000) if took else ''))

    print('%d wrong' % bad)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
