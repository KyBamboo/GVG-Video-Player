# 🗜️ inflatetest: our DEFLATE decoder, checked against zlib

PNG, TIFF and PSD pictures, SVGZ files and zlib-compressed Matroska tracks are packed with DEFLATE. GVG unpacks
it with a decoder of its own (`src/inflate.c`). This check compares it with Python's own `zlib`.

## 🧰 What you need

- `build\inflatetest.dll`, which `build.bat` makes.
- Python 3 (no extra packages).

## ▶️ Run it

From the top folder of the project:

```
py -3.11 tools\inflatetest\check.py [COUNT]
```

It packs data of every kind (empty, short, text, random, long runs, repeats far back, every level and strategy,
stored blocks, raw DEFLATE and zlib-wrapped) and checks that ours unpacks each to the same bytes. Then it
damages and cuts short the streams: each must be refused, or come out short, without a crash.

When all is well it ends with a line like this:

```
1536 inflated, 0 differ; 300 damaged streams survived
```

## 🗂️ The files

| File | What it does |
| ---- | ------------ |
| `check.py` | the check itself (above) |
| `inflatetest.c` | `build\inflatetest.dll`: our DEFLATE decoder with one function to call from Python |

---

[🧰 All tools](../README.md) · [🏠 README](../../README.md)
