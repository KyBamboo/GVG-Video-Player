// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// inflatetest.c - build\inflatetest.dll: our DEFLATE decoder (src\inflate.c) for tools\inflatetest\check.py, which
// compares it with Python's zlib on data of every kind. Built by build.bat, loaded with ctypes.
#include "../../src/inflate.h"

// in (n bytes, zlib-wrapped when zlib) inflated into out (at most cap): the length, or -1 if refused.
__declspec(dllexport) int it_inflate(const uint8_t *in, int n, int zlib, uint8_t *out, int cap)
{
    uint8_t *buf = NULL;
    size_t bcap = 0, len = 0;
    if (!inflate_data(in, (size_t)n, zlib != 0, &buf, &bcap, &len, (size_t)cap)) {
        rt_free(buf);
        return -1;
    }
    memcpy(out, buf, len);
    rt_free(buf);
    return (int)len;
}

BOOL WINAPI DllEntry(HINSTANCE h, DWORD reason, LPVOID reserved)
{
    (void)h, (void)reason, (void)reserved;
    return TRUE;
}
