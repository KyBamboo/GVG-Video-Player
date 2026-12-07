# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Which of the Windows SDK's CODECAPI settings Windows' MPEG-4 Part 2 decoder (MP4V) answers to.

Usage: codecapi_scan.py PATH\\TO\\codecapi.h"""
import ctypes, re, sys
import mp4vlib

wmvlib = mp4vlib.wmvlib
text = open(sys.argv[1], encoding='utf-8', errors='replace').read()
names = re.findall(r'DEFINE_CODECAPI_GUID\(\s*(\w+)\s*,\s*"([0-9a-fA-F-]{36})"', text)
d = wmvlib.oracle()
keys = b''.join(wmvlib.guid_bytes(g) for _, g in names)
flags = (ctypes.c_int32 * len(names))()
r = d.wv_codecapi_dec(wmvlib.fourcc(sys.argv[2] if len(sys.argv) > 2 else 'MP4V'), keys, len(names), flags)
print('%d CODECAPI GUIDs, result %d' % (len(names), r))
for (name, g), f in zip(names, flags):
    if f:
        print('  supported:', name, g)
