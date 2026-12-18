# 🎮 Using GVG Player

[🏠 README](../README.md) · [📚 All docs](README.md)

Every command-line option, installing and registering, every key, and the log. The [README](../README.md) has the short version.

File paths here are from the repository's top folder (`src/…`, `tests/…`, `tools/…`).

## Command line

```
gvg [options] [file]
  --no-hwdec              decode on the CPU
  --no-deinterlace        show interlaced MPEG-2, H.264 and VC-1 frames as they are (both fields woven)
  --mf-interlaced-vc1     leave interlaced VC-1 to Media Foundation, as before GVG decoded it
  --threads N             CPU decoding threads (default: one per core)
  --volume N              start volume, 0-100
  --start SEC             start at SEC seconds
  --fullscreen            start fullscreen
  --repeat                start with repeat on
  --screenshot-dir DIR    where S saves screenshots (default: Pictures)
  --quit-after SEC        exit after SEC seconds         (for tests)
  --shot SEC FILE.png     save the window at SEC seconds (for tests, repeatable)
  --audio-outage SEC LEN  act as if the audio device were gone for a while (for tests)
  --audio-track N         start with the file's N'th audio track
  --sub FILE              show the subtitles in FILE (.srt, .ass, .ssa, .vtt, .idx/.sub, .sup)
  --sub-track N           show the file's N'th subtitle track (0: none)
  --cycle-audio SEC       switch to the next audio track at SEC seconds (for tests)
  --title N               a DVD-Video folder's N'th title (default: the longest)
  --next-chapter SEC      go to the next chapter at SEC seconds (for tests)
  --next-file SEC         go to the next file in the folder at SEC seconds, as its arrow does (for tests)
  --page N                a TIFF with pages: start at its N'th
  --next-page SEC         turn to the next page at SEC seconds, as Page Down does (for tests)
  --path-box SEC          open the path box at SEC seconds, as clicking the name does (for tests)
  --copy-path SEC         press its Copy at SEC seconds: the path goes to the clipboard (for tests)
  --window-size W,H       start with the window's inside W x H pixels, kept for the first file (for tests)
  --video-pattern T,P,N   instead of a file, a test frame in transfer T, primaries P (H.273's codes), peak N
                          cd/m2 (for tests: tests/hdrvideo_check.py); --shot FILE.half then saves the scRGB
                          swap chain as it is (half floats) in wide colour
  --display-profile F     show pictures for the display profile F (or "srgb"), whatever the monitor (for tests)
  --display-wide W[,H]    show pictures as for a display in wide colour: SDR white W (scRGB: 1 is 80 cd/m2),
                          headroom H (HDR's peak over SDR white; 1, the default: no HDR) (for tests)
  --switch-title SEC N    play the DVD's N'th title from SEC seconds (for tests)
  --view NAME             start a 3D model from the front, back, left, right, top, bottom or corner
  --look NAME             start a 3D model shaded, mesh (its triangles' edges over it) or wires
  --cut AXIS[,PERCENT]    start a 3D model cut open across x, y or z, that far along it (50, the middle)
  --orbit SEC DX,DY       turn the model at SEC seconds, as dragging it DX, DY pixels does (for tests)
  --zoom SEC F,X,Y        zoom the model by F at SEC seconds, the pointer at X, Y (for tests)
gvg --install             copy gvg.exe to Program Files and register it for every user, with its thumbnails
gvg --uninstall           remove that copy and its registration
gvg --register            list this gvg.exe in Windows' Open with and Default apps, with its thumbnails (this user)
gvg --unregister          take it out again
```

The developer checks (`gvg --compare`, `--compare-image`, `--decode` and the rest) are on
[Checking the decoders](compare.md).

## Installing and registering

`gvg --install` (`src/assoc.c`) copies the running `gvg.exe` (it needs no
other files) to `%ProgramFiles%\GVG Player` and registers that copy for
every user under HKEY_LOCAL_MACHINE, with an entry in Settings' list of
installed apps whose uninstaller is `gvg --uninstall`. It asks for
administrator rights (Windows' UAC prompt: unanswered, it lapses after about
two minutes and nothing changes). A registration is three file types,
`GVGPlayer.Media` ("GVG Player media"), `GVGPlayer.Picture` ("GVG Player
picture") and `GVGPlayer.Model` ("GVG Player model"), that open files with that
`gvg.exe`, GVG Player's capabilities (the Open dialog's media extensions but
`.ts` and `.ifo`, 53 of them, and all 57 of its picture and 7 of its 3D model
extensions) listed under RegisteredApplications, and the type in each
extension's OpenWithProgids. It changes no default: Windows leaves that to each user,
so it then opens Settings at Default apps (GVG Player's own page on Windows
11). Once installed it removes the installing user's own `--register`
entries, which would win over the machine's. Run `--install` again from a
new build to update the installed copy (not while that copy is playing).
`--register` does the same for the current user alone, with this
executable's path and no administrator rights.

Both also set up thumbnails of [3D models](models.md#-thumbnails-in-file-explorer)
and of [pictures Windows has none for](pictures.md#-thumbnails-in-file-explorer)
in File Explorer. They write `gvg-thumbnails.dll`, which `gvg.exe` has inside it,
beside that `gvg.exe`, and name it as the thumbnail handler of `.stl`, `.obj`,
`.3mf`, `.fbx`, `.dxf`, `.step` and `.stp` (a COM class for each format), of
`.psd`, `.psb`, `.dds`, `.tga`, `.qoi`, `.hdr`, `.pic`, `.exr`, `.pbm`, `.pgm`,
`.ppm`, `.pnm` and `.pam` (one class for all) and of `.svg` and `.svgz` (another).
A type that another program has a handler for is left to it, but for Windows' own
`.3mf` one. `--uninstall` and `--unregister` take all of it away again, and
`--uninstall` puts Windows' own back. If Windows has the DLL loaded just
then, it is renamed and goes at the next restart.

## Keys and mouse

| Key / mouse                    | Action                                          |
|--------------------------------|-------------------------------------------------|
| Play/pause button, Space, K, right click | pause / play (at the end: play again) |
| Skip buttons                   | seek -10 / +30 s                                |
| Left / Right                   | seek -5 / +5 s (with Ctrl: 60 s); on a picture: previous / next file |
| Arrows at the window's edges, P / N | previous / next file in the folder (pictures and media) |
| Page Up / Page Down            | next / previous chapter (without chapters: seek +60 / -60 s); on a TIFF with pages: previous / next page (Home, End: first, last) |
| Home                           | back to the start                               |
| Up / Down, mouse wheel         | volume (on a picture, the wheel zooms)          |
| +, -, 0, 1; drag (pictures)    | zoom in, out, fit to the window, own pixels; move a zoomed picture |
| B                              | on a see-through picture: light or dark squares behind it |
| On a 3D model                  | drag turns it, right-drag moves it, the wheel zooms, 1 to 7 are the standard views, W its look, M measures (again: faces and holes), C cuts it open; all of them are on [its page](models.md) |
| Volume button, M               | mute                                            |
| Repeat button, L               | repeat: play the file again when it ends        |
| Fullscreen button, F, Enter, Alt+Enter, dbl-click | fullscreen (Esc leaves)      |
| Click / drag the seek bar      | seek                                            |
| Click the name (bottom bar)    | a box with the file's full path and a Copy button (Ctrl+C copies too; Esc, the X or a click outside closes it) |
| O                              | open a file (or drop one, or a DVD folder, on the window) |
| Tracks button (CC)             | a menu: a DVD's titles, audio tracks, subtitles, a subtitle file |
| A                              | next audio track                                |
| C                              | next subtitles (after the last: off)            |
| Drop an .srt/.ass/.ssa/.vtt/.idx/.sub/.sup    | show those subtitles                            |
| S                              | save a screenshot of the video (PNG)            |
| Q                              | quit                                            |

## The log

Logs go to the debugger (`OutputDebugString`) and to stderr when redirected:

```
gvg.exe file.mp4 2> log.txt
```

---

[🏠 README](../README.md) · [📚 All docs](README.md)
