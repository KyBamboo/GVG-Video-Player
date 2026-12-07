# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our TIFF decoder (src\\tiff.c) on the suite tests\\tiff_enc.py writes (build\\tiffcheck): each file's first image as
decoded (gvg --decode, unturned, before colour management) against NAME.rgba or NAME.rgba16, exactly or within
cases.json's tolerance; files cases.json says to refuse, refused; then every file against Windows' decoder (gvg
--compare-image), for the record (tiff_enc.py's report lists where Windows departs from the specification).

Then the files with pages: how many pages we find (the IFDs of the main chain, but a reduced-resolution image,
NewSubfileType 1, isn't a page: pages_reduced.tif has one), and every later page against Windows' decoding of its
IFD (gvg --compare-image logs "NAME (page N)"), or, where Windows refuses the file (BigTIFF, an IFD loop), its size
as tiff_enc.py made it (gvg --decode --page N).

Usage: tiff_check.py [DIR]
"""
import os, re, subprocess, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from bmp_check import run, ROOT, GVG  # noqa: E402

# file: (pages, sizes of the later pages where Windows refuses the file)
PAGES = {'pages2.tif': (2, None), 'pages3_mixed_mm.tif': (3, None), 'pages4_fax.tif': (4, None),
         'pages_reduced.tif': (1, None), 'big_pages2.tif': (2, [(30, 20)]), 'broken_ifd_loop_two.tif': (2, [(30, 20)])}


def pages(folder):
    bad = []
    r = subprocess.run([GVG, '--compare-image'] + list(PAGES), cwd=folder, capture_output=True, text=True,
                       errors='replace', timeout=300)
    found = {f: 1 for f in PAGES}
    for line in r.stderr.splitlines():
        m = re.search(r'image (\S+) \(page (\d+)\): (.*)', line)
        if not m:
            continue
        name, page, what = m.group(1), int(m.group(2)), m.group(3)
        found[name] = max(found[name], page)
        if PAGES[name][1] is None and not what.startswith('identical'):
            bad.append('%s page %d: %s' % (name, page, what))
    for name, (want, sizes) in PAGES.items():
        if found[name] != want:
            bad.append('%s: %d pages, want %d' % (name, found[name], want))
        for k, wh in enumerate(sizes or []):
            out = os.path.join(ROOT, 'build', 'decode_page.bin')
            subprocess.run([GVG, '--decode', os.path.join(folder, name), out, '--page', str(k + 2)], capture_output=True)
            got = tuple(int.from_bytes(open(out, 'rb').read()[i:i + 4], 'little') for i in (0, 4)) if os.path.exists(out) else None
            if got != wh:
                bad.append('%s page %d: %s, want %s' % (name, k + 2, got, wh))
    for b in bad:
        print('FAIL', b)
    print('pages: %d files, %d pages in all, %d failed' % (len(PAGES), sum(found.values()), len(bad)))
    return not bad


if __name__ == '__main__':
    folder = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'tiffcheck')
    run(folder, 'TIFF')
    sys.exit(0 if pages(folder) else 1)
