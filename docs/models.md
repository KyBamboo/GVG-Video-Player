# 🧊 3D models and drawings

[🏠 README](../README.md) · [📚 All docs](README.md)

How GVG shows 3D models and drawings, what it reads of each format, and how that was checked.

File paths here are from the repository's top folder (`src/…`, `tests/…`, `tools/…`).

![A STEP assembly in GVG Player: a grey plate with an orange hole and two blue pins, its edges drawn in black, its size and triangle count at the bottom left](images/model.png)

## 👀 Looking at a model

Open an STL, STEP, OBJ, FBX, 3MF or DXF file like any other: double-click it, drop it on the window or press **O**.

| Key or mouse | What it does |
|---|---|
| Drag | Turn the model (a flat drawing moves instead) |
| Right-drag, middle-drag or **Shift** + drag | Move it |
| Mouse wheel, **+** / **-** | Zoom (the wheel goes towards the pointer) |
| **0** or **Home**, or the Fit button | Fit it to the window again |
| **1** to **7** | Front, back, left, right, top, bottom, corner |
| **W** | Shaded, shaded with the mesh, wireframe |
| **V** | With perspective or without (orthographic) |
| **U** | Which way is up: Y or Z |
| **M**, or the ruler button | [Measure](#-measuring): between points; once more: faces, edges and holes |
| **C**, or the scissors button | [Cut it open](#-cutting-it-open), or make it whole again |
| Right-click, or the eye button | All of these in a menu |
| **←** / **→** or **P** / **N** | Previous / next file in the folder |
| **S** | Save what you see as a PNG |

- The bottom bar says the format, how many triangles there are and the size, in the file's own unit where it has one
  (STL and OBJ have none).
- A flat DXF drawing opens face-on, on a dark background. Everything else opens from a corner.
- OBJ files start with Y up, as most programs write them. FBX files say which way is up. The others start with Z up.
- Files load on a thread of their own (`src/modelview.c`), so the window stays alive, with a percentage for big ones.
- If something in a file can't be shown, a line at the top says what was left out.
- A broken file gets a message, or shows what could be read. The counts and numbers in it are checked first, with limits
  of 60 million triangles and 3 GB.

## 📏 Measuring

Press **M** to measure between two points, and **M** again to measure whole faces, edges and holes. The two buttons at the
top left switch between them, and the ruler button brings back the one you used last.

### Between two points

Click two points: the distance is written beside the line between them, and again at the top left with how much of it goes
along X, Y and Z. The next click starts over.

- **The mouse catches on what's near**: a square means a corner, a round dot an edge, a small dot a place on a face. Caught
  points are the file's own, not where the mouse happened to be, so a corner to a corner is exact.
- It works on cut faces too (below), which is how you measure the thickness of a wall.
- Round things are drawn as short straight pieces. Their ends don't count as corners unless they turn by more than ten
  degrees, so the mark glides along a hole's rim instead of hopping.
- On a flat drawing you can click anywhere on the paper, and it catches on lines and their ends.
- Distances are in the file's own unit, and points on round things lie on the triangles they're drawn with: for STEP files
  those are within 0.03% of the solid's size.

### Faces, edges and holes

Point at something and it turns blue, with its size beside it. Click it, and it turns orange. Point at a second one for the
distance between the two, or the angle.

![The plate's hole in orange, a pin in blue, a line from the axis of one to the axis of the other, and 20 mm beside it](images/model-measure.png)

| What you click | What it says |
|---|---|
| A hole, a pin, a cylinder | Its diameter, radius and length |
| A circle or an arc | Its diameter and radius, and how far round an arc goes |
| A flat face | Its area |
| A straight edge or a line | Its length |
| A cone, a ball, a ring, a rounded edge | A cone's angle and widest diameter; a ball's diameter; a ring's two; a rounding's radius |

- **Which distance it is** is said too: "axis to axis", "face to face", "edge to centre". Holes, pins and cones are measured
  from their axis, circles, balls and rings from their centre, flat faces and straight edges at a right angle. An edge counts
  as going on past its ends, and a face past its rim.
- Two things that aren't parallel have an **angle** instead. Edges and axes that pass each other also say how far apart they
  are where they're closest.
- **STL works as well as STEP.** An STL only has triangles, so GVG works out from those which ones make up a hole, a ball or
  a flat face. Diameters, lengths and angles are those of the shape itself, not of its flat pieces. (Areas are the
  triangles', so a face with a round hole in it comes out a little too big.)
- Something curved in any other way says so and can't be measured like this. Its points still can.
- A hole only counts as one if it's round to about a fifty-thousandth of its radius, or to as many figures as the file has.
  So a hand-drawn or scanned model's holes usually don't.
- Dashed lines in a drawing are as long as they'd be without the gaps.
- Models of more than 8 million triangles can only be measured between points.

In both, dragging still turns the model, **Backspace** takes the last click back, and **Esc** stops measuring.

## 🪚 Cutting it open

Press **C** to take away the half nearest you and look inside. A small panel over the bottom bar has the rest.

| Key or mouse | What it does |
|---|---|
| **X**, **Y**, **Z** | Cut across that axis; the same key again shows the other half |
| The panel's slider, **Page Up** / **Page Down**, **Ctrl** + wheel | Move the cut. The number beside it is where it is, in the file's coordinates |
| **C**, or the panel's × | Whole again |

![The plate cut open across X in the middle of its hole: the cut faces hatched, and the wall beside the hole measured as 6 mm](images/model-cut.png)

- **Solid parts are filled in** where they're cut, in their own colour with hatching, as in a technical drawing. Hollow ones
  show how thick their walls are.
- **Not filled in**: parts whose surface isn't closed, because there's no telling what's inside, see-through parts,
  and everything in the wireframe look. They look hollow. A part with a few triangles facing the wrong way still counts as
  closed, and so does one whose corners don't quite meet.
- Nothing is cut in the file itself, and a flat drawing can't be cut.

## 🔎 Thumbnails in File Explorer

Once GVG is installed (`gvg --install`) or registered (`gvg --register`), Windows shows STL, STEP, OBJ, FBX, 3MF and DXF
files as what they are instead of an icon.

![Thumbnails of six test models on a light and a dark window: a ring, a cube, boxes in a see-through box, a cube with a picture on it, a drawing of a plate and a plate with two pins](images/thumbnails.png)

- It's the same picture the player opens with. A model has nothing behind it, so it fits light and dark windows; very dark and
  very light ones get a thin grey outline. A drawing keeps its dark background.
- **Not shown in thumbnails**: an OBJ's colours and any pictures kept in files beside the model. Windows gives the thumbnail
  maker what's in the one file, and nothing around it.
- **Files that keep their icon**: broken ones, those over 256 MB, and those that take more than 15 seconds to read.
- Another program's thumbnails for one of these types are left alone, with one exception: Windows' own for 3MF, which only
  show a picture saved inside the file. `gvg --uninstall` puts those back.
- Still seeing icons? In a folder, choose a view with medium icons or larger, and see that "Always show icons, never
  thumbnails" is off in File Explorer's options.
- Some kinds of pictures get them too: see [Pictures](pictures.md#-thumbnails-in-file-explorer).

## 📄 What it reads

| Format | What's read | What isn't |
|---|---|---|
| **STL** | Binary and text, also binary files that begin with "solid"; the colours that VisCAM, SolidView and Materialise Magics add | |
| **OBJ** | Polygons of any shape, numbers counted from the start or back from the end, normals, lines, colours at corners; materials (`.mtl`) and their pictures, when they're beside it | Free-form curves and surfaces |
| **FBX** | Binary and text, versions 6 and 7: meshes with polygons of any shape, where each object is, copies, units, normals, colours, see-through parts, and pictures inside the file or beside it | Movement, bones, curved surfaces, cameras and lights: see below |
| **3MF** | Objects, components, build items, transforms and units; materials, colours, pictures and mixtures of them; objects in parts of their own, as slicers write them | Slices, encrypted parts. Beam lattices show as lines |
| **DXF** | Text and binary. Lines, arcs, circles, ellipses, polylines with bulges, splines, text, hatches, blocks, dimensions, leaders, tables, 3D faces and meshes; layers, colours, line types and widths | 3D solids (a DXF keeps those in a closed format), pictures, and the paper layouts unless there's nothing else |
| **STEP** | AP203, AP214 and AP242: solids, shells and surfaces, assemblies, units, colours, see-through parts, hidden items, and AP242's ready-made triangles | See below |

### FBX in detail

Autodesk has never published how FBX files are laid out. GVG's reader (`src/fbx_tree.c`, `src/fbx.c`) is written from
public descriptions of the files and from Autodesk's help pages about what the values mean, not from anyone's code.
It has been tried on 14 files from real programs, all of them version 7. **Version 6 has only been tried on files our own
test script wrote**, so a real one may hold something it doesn't expect.

- **Objects** go where the whole chain of moves, turns, pivots and sizes puts them, parents included. Hidden ones are left
  out, and of an object's levels of detail the first is shown.
- **Pictures** are looked for inside the file, then by name beside it. Only a material's colour picture is used, not its
  bump, shine or separate see-through pictures, nor a picture's own turn.
- **Not shown**: movement (you see the pose the objects were saved in), bones and the bending they do, blend shapes,
  NURBS and other curved surfaces, curves, cameras and lights. A line at the top says so when there's movement or a
  curved surface.
- **Version 5 and older** files get a message that says so.

### STEP in detail

STEP files hold exact shapes, not triangles, so GVG works the triangles out itself.

- **Surfaces it knows**: planes, cylinders, cones, spheres, tori, surfaces made by moving or turning a curve, and free-form
  ones (B-spline, NURBS and Bézier), also as trimmed, bounded or offset pieces of each other.
- **Not handled**: faces on quadric, replica and composite surfaces, solids kept as building steps (CSG), and
  the dimensions and notes of AP242 (PMI). A file with faces that were left out says so when it opens.
- Round shapes are cut finely enough that the triangles stay within 0.03% of the solid's size.

## ⚙️ How it works

- Every reader is our own. All but FBX's are from the published formats: ISO 10303-21 and -42 (STEP), the 3MF
  Consortium's specifications, Autodesk's DXF Reference, and the plain descriptions of STL and OBJ. FBX has none to
  follow: [more above](#fbx-in-detail).
- 3MF is a zip of XML, so there is a small zip reader (`src/zip.c`, on the player's own inflate) and an XML one
  (`src/xml.c`).
- Polygons, hatches, letters and STEP's faces are filled by a constrained Delaunay triangulation (`src/cdt.c`) that works on whole
  numbers, so rounding can't send it wrong.
- Each STEP edge is cut into points once, and both faces beside it use the same points, so there are no cracks between
  them. Real files sometimes contradict themselves about which side of an outline is the face; then the neighbouring faces
  decide.
- Thumbnails come from a small DLL (`src/thumbs.c`) made of the same readers and the same drawing code. Windows runs it in a
  process of its own, so a bad file can't take File Explorer down, and it draws with Windows' software Direct3D, so the
  graphics card isn't needed. `gvg.exe` carries the DLL inside it and writes it out as `gvg-thumbnails.dll` when it
  registers.
- A cut is made by the graphics card, which leaves out what's on the wrong side. What to fill in is found by counting: going
  through a closed surface from the front, every way in has a way out, so a pixel that meets more ways out than in, or the
  other way round, is looking at the inside of a solid (`src/modelcut.c`). Which parts are closed is worked out from their
  edges after the model is already on screen (`src/shells.c`).
- For measuring, the few pixels round the mouse are drawn once more with the corners of each triangle in place of its
  colour. The point is then worked out from those in double precision, not read off the picture (`src/modelmeasure.c`).
- What a face or an edge is gets worked out from the triangles alone, for STEP files too, when you point at one
  (`src/forms.c`). From the triangle there it grows over the neighbours that lie in the same plane. If that stops at sides
  where the surface goes on with only a little turn, it tries a ball, a cylinder, a cone and a ring through the corners round
  about: a first guess, then least squares, then every triangle that fits. The shape only counts if the corners lie on it
  exactly, if it goes round far enough and in small enough pieces, and if allowing ten times the error doesn't let it grow.
  That last test keeps a piece of something else curved from passing as a cylinder.
- Direct3D 11 draws it with four samples a pixel (eight for drawings), reversed depth in 32-bit floats, and lights that
  stay with the viewer.

## ✅ How it was checked

`tests\model_check.py` writes models whose shape is known (`tests\model_make.py`) and compares what GVG read:
triangles, size, area, volume, whether the surface is closed, which way its normals point, and colours. Then it damages
every one of those files and opens them all again.

```
py -3.11 tests\model_check.py
```

FBX files are written as binary and as text, as versions 6 and 7. Where each object should be is worked out a second time
in the script, from the formula in Autodesk's help, and compared. The same understanding of the format is on both sides,
so this can't show where that understanding is wrong. Real files can:

- 🎯 **14 FBX files from Blender, Maya, 3ds Max and others**, the test files of two open projects (Assimp and three.js).
  `tests\fbx_real.py` reads each one a second time with code of its own and looks for the polygon every triangle came
  from. 13 match in every triangle: places, the corners' order, normals, colours and where pictures lie. The 14th is
  broken (its zero bytes have all become spaces), and GVG says so.
- 5,600 damaged copies of those files opened or were refused, and none crashed it.

Real STEP and STL files came from KiCad 10's own library and demos, and nothing was downloaded:

- 🎯 **7,256 STEP parts**: every one opens with no face left out. 43 have small gaps, 0.3% of the surface at most in
  the 15 measured: a file that is open itself, and coils whose surface crosses itself.
- 🎯 **Whole boards**: four demo boards exported by KiCad as both STEP and STL have the same size in GVG, and volumes
  within 0.13% of each other.

Measuring and cutting are checked by `tests\measure_check.py`, in the player's window. It clicks all over models of known
shape, whole and cut, works out from the answers where the camera is, and follows each click into the model with a small ray
tracer of its own:

- 🎯 **25,172 clicks on 12 shapes**, whole and cut open with either half showing, and every answer was right:
  11,541 points, and nothing where there was nothing. Among the shapes are a hollow box, a ring, solids inside each other,
  a box without its lid, one with triangles facing the wrong way and one half a million units from the origin.
- 🎯 **260 corners**, clicked a little beside them, were all caught, to within a fifty-thousandth of the model's size.
- 🎯 The same few places clicked 6,000 times gave the same answer every time. (On an earlier version they didn't: the graphics
  card missed a small block of a cut face about once in a thousand times. GVG now draws cut faces in a way that avoids it.)
- 🎯 The cut faces' colour was right at all 46,822 places looked at in screenshots.
- 🎯 **Faces and holes** (`tests\faces_check.py`): on shapes whose every face is known, as STL files with whole numbers and
  with rounded ones, all 30 faces and 32 edges had the right kind, size and place. In the window, each was clicked at, and so
  were 420 pairs of them, and every size, distance and angle was right.
- 🎯 **461,478 round faces and circles in 5,836 of KiCad's STEP parts** (those made of simple surfaces only) had a size that's
  written in the file. GVG doesn't look at that size, only at the triangles.
- **Where it goes wrong**: 359 more, about one in 1,300, had a size that isn't in the file. They're in 51 of the parts. A few
  are right all the same, because the part's author drew something round with straight lines. Most of the others are small:
  strips of a coil's wire, or a short bit of some other curve that passes for an arc, and such a size can be far off.
  GVG also missed 108 of the 11,218 different cylinder sizes and 41 of the 484 cones. So a size that matters is worth a
  second look, on the face beside it or between two points.
- Of KiCad's 7,256 STEP parts, 7,250 count as closed all through, so they're filled in when cut. The other six have an open
  surface in the file.

Thumbnails are asked for the way Windows does it, by `tests\thumb_check.py`:

- 🎯 **7,288 of KiCad's STEP files** each gave one, 0.3 seconds each with six at a time.
- The models above and 13 of the 14 FBX files gave one whenever the player opens the file, at sizes from 16 to 2,560 pixels.
- 5,445 damaged files gave one or none, and none crashed it.
- A 5-million-triangle STL (259 MB) took 2.6 seconds.

`gvg --model-info FILE` prints what a file holds: see [Checking the decoders](compare.md).

---

[🏠 README](../README.md) · [📚 All docs](README.md)
