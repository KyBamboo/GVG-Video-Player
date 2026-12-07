# 🎬 vc3test: the VC-3 decoder as a DLL

`vc3test.c` turns GVG's VC-3 decoder (`src/vc3.c`, for DNxHD and DNxHR) into `build\vc3test.dll`, so a Python check
can look inside it. Besides the decoded picture, it hands back the coefficients each block's inverse transform
takes, in the same form as the SMPTE reference decoder's diagnostic output (it's built with `-DVC3_TEST` for that).

## ▶️ Where it's used

`build.bat` makes the DLL. The checks that use it live in `tests`:

```
py -3.11 tests\vc3_conformance.py
py -3.11 tests\vc3_samples.py
```

- `vc3_conformance.py` compares ours with SMPTE RP 2019-2's conformance streams and with what SMPTE's reference
  decoder makes of them (neither is kept here).
- `vc3_samples.py` does the same with frames cut out of real files, then plays each file through the player.

[Testing](../../docs/testing.md) has the details.

## 🗂️ The files

| File | What it does |
| ---- | ------------ |
| `vc3test.c` | `build\vc3test.dll`: the decoder, a frame's header, its planes and every block's coefficients |

---

[🧰 All tools](../README.md) · [🏠 README](../../README.md)
