# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What --register, --unregister, --install and --uninstall (src/assoc.c) leave in the registry and on disk, tried with
build\\assoctest.exe on a registry file and a Program Files folder made for it: this PC's own aren't touched.

    py -3.11 tests\\assoc_check.py [--exe EXE]"""
import argparse
import ctypes
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MODELS = {'.stl': 0, '.obj': 1, '.3mf': 2, '.fbx': 3, '.dxf': 4, '.step': 5, '.stp': 5}
PICTURES = dict({e: 6 for e in '.qoi .tga .psd .psb .exr .hdr .pic .dds .pbm .pgm .ppm .pnm .pam'.split()}, **{'.svg': 7, '.svgz': 7})
EXTS = {**MODELS, **PICTURES}
HANDLER = '{E357FCCD-A995-4576-B01F-234630154E96}'
CLASS = '{3D7C506A-5E61-4BE3-8C3D-76CAD01282B%d}'
WINDOWS_3MF = '{E64164EB-1AE0-4C50-BAEF-A413C2B3A4BC}'
WINDOWS_PICTURES = '{C7657C4A-9F68-40fa-A4DF-96BC08EB3551}'
ALL = ['(%d file types)' % len(k) for k in (MODELS, PICTURES)]  # what it logs when it has them all
OTHER = '{11111111-2222-3333-4444-555555555555}'
DLL = 'gvg-thumbnails.dll'

ap = argparse.ArgumentParser()
ap.add_argument('--exe', default=os.path.join(ROOT, 'build', 'assoctest.exe'))
ap.add_argument('--dll', default=os.path.join(ROOT, 'build', 'gvgthumb.dll'))
args = ap.parse_args()
passed = failed = 0
inside = open(args.dll, 'rb').read()


def check(name, ok, what=''):
    global passed, failed
    passed, failed = passed + bool(ok), failed + (not ok)
    if not ok:
        print('FAIL %s %s' % (name, what))


class Box:
    """A registry, a Program Files and a folder with gvg.exe in it"""

    def __init__(self, top):
        self.hive, self.pf, self.here = (os.path.join(top, n) for n in ('registry.dat', 'Program Files', 'a folder'))
        self.installed = os.path.join(self.pf, 'GVG Player')
        os.makedirs(self.pf)
        os.makedirs(self.here)
        self.exe = shutil.copy(args.exe, os.path.join(self.here, 'gvg.exe'))

    def run(self, *a, exe=None):
        r = subprocess.run([exe or self.exe, self.hive, self.pf, *a], capture_output=True, timeout=60)
        return r.returncode, r.stdout.decode(), r.stderr.decode()

    def values(self):
        """{key: {name: value}} with every key there is"""
        out = {}
        for line in self.run('dump')[1].splitlines():
            key, name, value = line.split('|', 2)
            out.setdefault(key, {})
            if name or value:
                out[key][name] = value
        return out

    def handler(self, root, ext):
        return self.values().get('%s\\Software\\Classes\\%s\\ShellEx\\%s' % (root, ext, HANDLER), {}).get('')


def thumbs(box, root, dll, name, left=(), exe=None):
    v = box.values()
    exe = exe or os.path.join(os.path.dirname(dll), 'gvg.exe')
    for ext, digit in EXTS.items():
        key = '%s\\Software\\Classes\\CLSID\\%s\\InprocServer32' % (root, CLASS % digit)
        check(name + ' class', v.get(key) == {'': dll, 'ThreadingModel': 'Both'}, '%s: %s' % (ext, v.get(key)))
        key = key.rpartition('\\')[0]
        check(name + ' player', v.get(key, {}).get('Player') == exe, '%s: %s' % (ext, v.get(key)))
        has = v.get('%s\\Software\\Classes\\%s\\ShellEx\\%s' % (root, ext, HANDLER), {}).get('')
        check(name + (' left' if ext in left else ' handler'), (has == CLASS % digit) == (ext not in left), '%s: %s' % (ext, has))
    check(name + ' DLL', os.path.exists(dll) and open(dll, 'rb').read() == inside, dll)


def bare(values, root):
    """No key or value of GVG's is left under root"""
    return not any(k.startswith(root) and ('GVG' in k + n + d or '3D7C506A' in k + d or HANDLER in k)
                   for k, vs in values.items() for n, d in [('', '')] + list(vs.items()))


def one(box):
    beside = os.path.join(box.here, DLL)
    there = os.path.join(box.installed, DLL)
    exe = os.path.join(box.installed, 'gvg.exe')

    # for this user
    code, _, log = box.run('register')
    check('register', code == 0 and all(a in log for a in ALL), log)
    thumbs(box, 'HKCU', beside, 'register')
    check('register leaves the machine alone', bare(box.values(), 'HKLM'))
    check('register opens Settings', 'registeredAppUser' in log)
    check('register twice', box.run('register')[0] == 0)
    thumbs(box, 'HKCU', beside, 'register twice')
    check('unregister', box.run('unregister')[0] == 0 and bare(box.values(), 'HKCU') and not os.path.exists(beside))

    # for everyone, this user's own going
    box.run('register')
    code, _, log = box.run('install')
    check('install', code == 0 and all(a in log for a in ALL), log)
    thumbs(box, 'HKLM', there, 'install')
    check("install takes the user's own away", bare(box.values(), 'HKCU') and not os.path.exists(beside))
    size = int(box.values()['HKLM\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\GVG Player']['EstimatedSize'])
    check('its size', abs(size * 1024 - os.path.getsize(exe) - len(inside)) < 4096, size)

    # the installed copy registered for this user, then not: its DLL stays, the machine needs it
    check('register the installed copy', box.run('register', exe=exe)[0] == 0)
    check('unregister it', box.run('unregister', exe=exe)[0] == 0 and bare(box.values(), 'HKCU'))
    thumbs(box, 'HKLM', there, 'after that')
    check('install over itself', box.run('install', exe=exe)[0] == 0)
    thumbs(box, 'HKLM', there, 'install over itself')

    # an older DLL, in use: out of the way, the new one in its place
    with open(there, 'wb') as f:
        f.write(inside + b'older')
    load, free = ctypes.windll.kernel32.LoadLibraryW, ctypes.windll.kernel32.FreeLibrary
    load.restype, free.argtypes = ctypes.c_void_p, [ctypes.c_void_p]
    held = load(there)
    check('the DLL loads', held)
    code, _, log = box.run('install')
    check('install with the DLL in use', code == 0 and 'at the next restart' in log, log)
    thumbs(box, 'HKLM', there, 'install with the DLL in use')
    check('the old one waits', os.path.exists(there + '.old0'))
    free(held)
    with open(there, 'wb') as f:
        f.write(b'not the DLL')
    check('install again', box.run('install')[0] == 0 and not os.path.exists(there + '.old0'))
    thumbs(box, 'HKLM', there, 'install again')

    check('uninstall', box.run('uninstall')[0] == 0 and bare(box.values(), 'HKLM') and not os.path.exists(box.installed),
          os.path.exists(box.installed) and os.listdir(box.installed))
    check('uninstall with nothing there', box.run('uninstall')[0] == 0)


def others(box):
    """Thumbnails that were there before"""
    key = 'HKLM\\Software\\Classes\\%s\\ShellEx\\' + HANDLER
    later = 'HKLM\\Software\\Classes\\SystemFileAssociations\\%s\\ShellEx\\' + HANDLER  # (where Windows looks last)
    box.run('set', key % '.step', OTHER)
    box.run('set', key % '.psd', OTHER)
    box.run('set', later % '.tga', OTHER)
    box.run('set', later % '.dds', WINDOWS_PICTURES)
    box.run('set', key % '.3mf', WINDOWS_3MF)
    box.run('set', 'HKLM\\Software\\Classes\\CLSID\\' + WINDOWS_3MF, 'Microsoft 3MF Shell Thumbnail and Preview Handler')
    before = box.values()
    left = ('.step', '.psd', '.tga')
    some = ('%d of the %d' % (len(MODELS) - 1, len(MODELS)), '%d of the %d' % (len(PICTURES) - 2, len(PICTURES)))
    code, _, log = box.run('register')
    check('register beside others', code == 0 and all(s in log for s in some), log)
    thumbs(box, 'HKCU', os.path.join(box.here, DLL), 'register beside others', left=left)
    check('unregister beside others', box.run('unregister')[0] == 0 and bare(box.values(), 'HKCU'))
    code, _, log = box.run('install')
    check('install beside others', code == 0 and all(s in log for s in some), log)
    thumbs(box, 'HKLM', os.path.join(box.installed, DLL), 'install beside others', left=left)
    check("another program's stays", box.handler('HKLM', '.step') == box.handler('HKLM', '.psd') == OTHER)
    check('uninstall beside others', box.run('uninstall')[0] == 0)
    check("another program's is still there", box.handler('HKLM', '.step') == box.handler('HKLM', '.psd') == OTHER)
    check("Windows' is back", box.handler('HKLM', '.3mf') == WINDOWS_3MF, box.handler('HKLM', '.3mf'))
    after = box.values()
    check('every key as it was', {k: v for k, v in after.items() if v} == {k: v for k, v in before.items() if v})


def main():
    for part in (one, others):
        top = tempfile.mkdtemp(prefix='gvg assoc ')
        try:
            part(Box(top))
        finally:
            shutil.rmtree(top, ignore_errors=True)
    print('registering: %s, %d checks' % ('all pass' if not failed else '%d FAILED' % failed, passed + failed))
    sys.exit(1 if failed else 0)


main()
