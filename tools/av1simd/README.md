# ⚡ av1simd: the AV1 decoder's SIMD, checked against its C

The AV1 decoder's hottest functions have SIMD versions of our own (`src/av1/x86_*.c`, SSE4.1 and AVX2). This
folder checks every one of them against the C function it stands in for. Each pair runs on the same random input,
and the outputs must match exactly, as dav1d's checkasm does it.

## 🧰 What you need

- `build\av1simdtest.dll`, which `build.bat` makes.
- Python 3 (no extra packages).

## ▶️ Run it

From the top folder of the project:

```
py -3.11 tools\av1simd\check.py
```

| Option | What it does |
| ------ | ------------ |
| `N` (a number) | random cases for each function (2000 if left out) |
| `--seed S` | another set of random cases |
| `--only GROUP` | one group: `itx`, `cdef`, `mc`, `lf`, `lr`, `ipred`, `comp` or `fg` |
| `--no-avx2` | hides AVX2, to check the SSE4.1 versions of the functions that have both |
| `--bench` | times the C and the SIMD instead of checking them |

To check Visual Studio's build instead, set `AV1SIMDTEST_DLL` to its DLL
(`build\msvc\x64\Release\av1simdtest.dll`).

## 📊 What it covers

747 functions in all, each at 8, 10 and 12 bits:

| Group | What's in it |
| ----- | ------------ |
| `itx` | the inverse transforms, every size and type |
| `cdef` | the three block filters and the direction search |
| `mc` | motion compensation: put and prep, every filter, size and fraction; scaled, bilinear, warped; edge extension; super-resolution |
| `lf` | the deblocking filter |
| `lr` | loop restoration: the Wiener filter and the self-guided filters |
| `ipred` | intra prediction: every predictor and angle, chroma from luma, palette |
| `comp` | compound prediction, masks, inter-intra and OBMC blends |
| `fg` | film grain: the grain templates and their application |

The inputs include the extremes the C clips or wraps. [Testing](../../docs/testing.md) has the full list.

## 🗂️ The files

| File | What it does |
| ---- | ------------ |
| `check.py` | the check itself (above) |
| `av1simdtest.c` | `build\av1simdtest.dll`: each function in C and in our SIMD, side by side |
| `dsp8.c`, `dsp16.c` | build the decoder's C functions at 8 bits and at 10/12 bits for the DLL |
| `gen_itx_1d.py` | writes `src/av1/x86_itx_1d.h` from `src/av1/itx_1d.c`: the same 1-D transforms on eight rows at once. Run it again if `itx_1d.c` changes |
| `gen_sgr_drivers.py` | writes the self-guided filter's drivers into `src/av1/x86_lr.c` from the C's. Run it again if the C's drivers change |

---

[🧰 All tools](../README.md) · [🏠 README](../../README.md)
