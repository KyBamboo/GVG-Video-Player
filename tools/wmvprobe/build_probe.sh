#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
# Builds build/vc1test.dll as build.bat does (its comparison scripts' version of src/vc1.c), for working on the decoder.
cd "$(dirname "$0")/../.." || exit 1
CF="-std=gnu11 -O3 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -fno-stack-protector -fno-math-errno -fno-tree-loop-distribute-patterns -fno-ident -ffunction-sections"
gcc $CF -DVC1_PROBES -shared tools/wmvprobe/vc1test.c src/vc1.c src/rt.c -o build/vc1test.dll -nostdlib -nostartfiles -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32
