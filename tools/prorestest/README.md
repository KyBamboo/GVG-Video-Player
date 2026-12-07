# 🎬 prorestest: the ProRes decoder as a DLL

`prorestest.c` turns GVG's ProRes decoder (`src/prores.c`) into `build\prorestest.dll`, so a Python check can look
inside it. Besides the decoded picture, it hands back each block's quantized coefficients and each slice's
quantization index (it's built with `-DPRORES_TEST` for that).

## ▶️ Where it's used

`build.bat` makes the DLL. The check that uses it lives in `tests`:

```
py -3.11 tests\prores_check.py
```

It decodes frames that `tests\prores_enc.py` writes from RDD 36 (the ProRes standard) and compares every
coefficient, quantization index and sample. Then it compares with FFmpeg on the same frames and on real files, if
FFmpeg is in `build\ffmpeg\bin` (`--no-ffmpeg` leaves it out). [Testing](../../docs/testing.md) has the details.

## 🗂️ The files

| File | What it does |
| ---- | ------------ |
| `prorestest.c` | `build\prorestest.dll`: the decoder, a frame's header, its planes, coefficients and quantization indices |

---

[🧰 All tools](../README.md) · [🏠 README](../../README.md)
