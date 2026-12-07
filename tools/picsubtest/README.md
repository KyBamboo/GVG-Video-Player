# 🖼️ picsubtest: the picture subtitle decoders, under fire

DVD and Blu-ray subtitles are pictures, not text. GVG decodes them itself (`src/picsub.c`): DVD subpicture units
(in DVD folders, VobSub files and Matroska) and Blu-ray's PGS. This check makes sure good subtitles come out right
and damaged ones can't crash the player.

## 🧰 What you need

- `build\picsubtest.dll`, which `build.bat` makes.
- Python 3 with Pillow (`py -3.11 -m pip install pillow`): the test subtitles come from `tests\picsubs.py`, which
  draws them with it.

## ▶️ Run it

From the top folder of the project:

```
py -3.11 tools\picsubtest\fuzz.py [ROUNDS]
```

1. ✅ First, every subtitle `tests\picsubs.py` makes must decode to the place, size and times it was given.
2. 💥 Then each one is damaged ROUNDS times (300 if left out): bytes changed, cut short, grown, zeroed, sizes and
   offsets pointed anywhere. None of them may crash the decoders. The `.sup` file gets the same treatment.

## 🗂️ The files

| File | What it does |
| ---- | ------------ |
| `fuzz.py` | the check itself (above) |
| `picsubtest.c` | `build\picsubtest.dll`: the decoders with two functions to call from Python, one for DVD units and one for PGS |

---

[🧰 All tools](../README.md) · [🏠 README](../../README.md)
