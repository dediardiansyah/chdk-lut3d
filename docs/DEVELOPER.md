# CHDK 3D LUT: developer guide

How the module works, how to build and change it, and how to port it. For installing and using it see the README: [English](../README.md) · [Bahasa Indonesia](../README.id.md).

## Contents

1. [How it works](#1-how-it-works)
   - [1.1 Why a `.cube` becomes an `.L3D`](#11-why-a-cube-becomes-an-l3d)
   - [1.2 Conversion (on the PC)](#12-conversion-on-the-pc)
   - [1.3 Base profile](#13-base-profile)
   - [1.4 On the camera](#14-on-the-camera)
2. [Development](#2-development)
   - [2.1 Prerequisites](#21-prerequisites)
   - [2.2 First build](#22-first-build)
   - [2.3 Project structure](#23-project-structure)
   - [2.4 How the module fits into CHDK](#24-how-the-module-fits-into-chdk)
   - [2.5 Development workflow](#25-development-workflow)
   - [2.6 Debugging](#26-debugging)
   - [2.7 Calibration and simulation tools](#27-calibration-and-simulation-tools)
   - [2.8 Reference](#28-reference)
   - [2.9 Releasing](#29-releasing)
   - [2.10 Contributing](#210-contributing)
3. [Porting](#3-porting)
   - [3.1 Another firmware of the IXUS 105](#31-another-firmware-of-the-ixus-105)
   - [3.2 Another camera](#32-another-camera)

---

## 1. How it works

### 1.1 Why a `.cube` becomes an `.L3D`

A `.cube` file is a 3D lookup table: for a grid of input colours it lists the
output colour, and apps interpolate between grid points. It is written for a
**finished photo**: its input is a JPEG's colours.

The camera cannot use it directly:

1. The module runs **before** the JPEG exists. It sees RAW sensor values,
   which the camera's processing (white balance, colour matrix, tone curve,
   saturation, highlight roll-off) has not touched yet.
2. The camera's processor (ARM946E-S, 138 MHz) has no floating point, and
   parsing text is slow. The LUT must be a compact integer table.

So the converter translates the LUT into **what to change in the RAW**, so
that the camera's own processing then produces the LUT's colours. The result
is the binary `.L3D` file.

### 1.2 Conversion (on the PC)

```mermaid
flowchart LR
    A[RAW colour<br/>grid point] --> C[Base profile:<br/>white balance, colour,<br/>tone curve]
    C --> D[.cube LUT]
    D --> E[Inverse camera model:<br/>RAW that shows<br/>this result]
    E --> F[RAW change<br/>for the grid point]
    F --> G[(.L3D file)]
```

- **Base profile.** The picture the LUT is applied to: see
  [1.3](#13-base-profile). Without `--profile`, the camera model's own JPEG
  takes its place.
- **Camera model.** `cube2l3d.py` contains a model of how this camera renders
  JPEGs (colour matrix, tone curve, hue-dependent saturation, highlight
  blend), measured from pairs of DNG and JPEG shot with the LUT off. It runs
  both ways: forward to see what the JPEG would show, backward to find the RAW
  that the camera renders as a given colour.
- **Grid.** The `.L3D` holds a 17×17×17 table of RAW changes over a
  white-balanced grid. Values are fitted by least squares over whole cells,
  not only at the grid points, with extra weight on skin tones, because 17
  points per axis are coarse for strong LUTs.
- **Highlights.** Colours the sensor cannot reach are faded out instead of
  forced, so bright saturated colours stay clean.

### 1.3 Base profile

A `.cube` is made for a particular kind of picture: a neutral rendering with a
known white balance, colours and tone curve. The camera's own JPEG is not that
picture (it has Canon's colours, saturation and contrast), so `--profile`
first renders the RAW with the project's **base profile** and applies the
LUT to that:

| Step | Base profile |
|---|---|
| White balance | a colour temperature per setting: Daylight 5200 K, Cloudy 6000 K, Tungsten 3200 K, Fluorescent 4000 K; Auto follows the scene light the module measures |
| Colour | a colour matrix fitted for this camera's sensor |
| Tone | one fixed film-like curve (the DNG standard curve), no local tone mapping |
| LUT | the `.cube` at full strength |

The profile file (`tools/lut3d/canon/base.json`) holds what was measured for
this camera: its colour matrix, its white point (calibrated across colour
temperatures, since the camera's built-in colour data is only right near
daylight), its own white balance multipliers per preset, and how Auto picks a
colour temperature from the light (from the light's blue/red ratio, with a
slight correction towards magenta). The presets get the same small correction
(`preset_tint`), so whites come out neutral with every setting instead of a
little green. `fit_profile.py` fitted it from 55 test photo pairs
(camera DNG + reference photo of the same scene with the same LUT). The
profile does not depend on a LUT, so any `.cube` can be converted with it
without new photos.

Accuracy, as the median colour difference to the reference photos in the
centre of the frame (OKLab ×100; about 1 is barely visible), with exposure
matched, on scenes the fit did not see: **Daylight 2.2**, **Auto 2.8**,
**Tungsten 2.0** (two scenes so far).

With `--profile` the `.L3D` (format version 3) holds eight tables: one per
preset and four for Auto, from daylight to warm lamps. The camera picks the
table for its white balance setting; for Auto it measures the scene light and
blends the two tables around it.

### 1.4 On the camera

```mermaid
flowchart TD
    S[Shutter pressed] --> R[Sensor RAW in memory]
    R --> D{DNG/CRW saving on?}
    D -- yes --> W[CHDK saves the RAW file<br/>untouched]
    D -- no --> M
    W --> M[lut3d module]
    M --> L[Estimate the scene light<br/>from the brightest areas]
    L --> T[Pick the two tables around<br/>that light for the WB setting<br/>and blend them]
    T --> P[Per 2×2 sensor block:<br/>colour → table lookup →<br/>add change to the 4 photosites]
    P --> J[Canon firmware builds<br/>the JPEG as usual]
    J --> O[JPEG with the LUT]
```

Per 2×2 block of the sensor (R, G, G, B), in integer arithmetic:

1. Read the block's colour; a hot or dead photosite that stands out from its
   neighbours is replaced by a neighbour's value for this step.
2. Turn the colour into grid coordinates (1D tables, scaled by the shot's
   white balance).
3. Smooth colour noise over 3×3 blocks without crossing edges.
4. Interpolate the RAW change in the 17³ table (tetrahedral interpolation).
5. Add the change to the block's photosites. Zero photosites (the firmware's
   defect map) stay at zero, so the firmware still repairs them.

The hot loops are hand-written ARM assembly, checked bit for bit against the
C code. Files with several tables are read from the card only when the light
or the white balance setting changes, so they need no extra memory.

---

## 2. Development

### 2.1 Prerequisites

| Tool | Used for | Notes |
|---|---|---|
| Git | getting the code | |
| Docker | building CHDK and the module | Docker Desktop on Windows and macOS |
| Python 3 | converter, tests, tools | converter: no packages; tools: numpy, scipy, Pillow, opencv-python |
| C compiler | PC tests and simulation | clang on Windows; gcc or clang on Linux and macOS |
| Bash | `build.sh` | Git Bash on Windows |

### 2.2 First build

```sh
git clone https://github.com/dediardiansyah/chdk-lut3d.git
cd chdk-lut3d

# 1. run the PC tests
tools/lut3d/run_tests.sh      # Windows: powershell -ExecutionPolicy Bypass -File tools\lut3d\run_tests.ps1

# 2. build the camera files (a few minutes; Docker must be running; the first
#    build also downloads the toolchain into the local image chdk-lut3d-build)
./build.sh
```

`build.sh` builds the last commit plus your changes to tracked files (`git
add` new files first) in Ubuntu 22.04 with gcc-arm-none-eabi 10.3. Output in
`bin/`:

| File | Use |
|---|---|
| `ixus105_sd1300-100d-1.6.1-6355-full.zip` | everything for the card (`DISKBOOT.BIN` + `CHDK/`) |
| `lut3d.flt` | the module alone |
| `build.log` | the compiler output |

Another firmware or camera: `PLATFORMSUB=100c ./build.sh` or
`PLATFORM=ixus95_sd1200 PLATFORMSUB=100c ./build.sh` (names as in
`platform/<camera>/sub/<firmware>/`).

### 2.3 Project structure

The data flow: `.cube` → `cube2l3d.py` (PC) → `.L3D` → `lut3d.c` loads it →
`lut3d_core.h` processes the RAW → Canon firmware makes the JPEG.

| Path | Contents |
|---|---|
| `modules/lut3d_core.h` | algorithm and `.L3D` format: portable C plus ARM assembly, tested on a PC |
| `modules/lut3d.c`, `modules/lut3d.h` | the CHDK module: loading, white balance, light estimate, table reading |
| `core/raw.c` | calls the module in `raw_process()`, after the RAW file is saved |
| `core/modules.c` | loads `lut3d.flt` on demand |
| `core/gui.c`, `core/gui_osd.c`, `modules/gui_osd_edit.c` | menu and on-screen name |
| `core/conf.c`, `include/conf.h` | settings |
| `CHDK/LUTS/` | the included LUTs |
| `tools/lut3d/cube2l3d.py` | converter with the camera model and the base profile |
| `tools/lut3d/canon/` | calibration and simulation tools, base profile (`base.json`) |
| `tools/lut3d/armcheck/` | checks the ARM build against the C code |
| `tools/lut3d/test_*.{c,py}`, `run_tests.*` | tests |
| `docs/` | this guide and the README picture |
| everything else | stock CHDK 1.6.1 |

Where to start for a given task:

| Task | Start in |
|---|---|
| understand the algorithm and file format | the comment at the top of `modules/lut3d_core.h` |
| change how a LUT is converted | `tools/lut3d/cube2l3d.py` (`make_apply`, `build_l3d`, `BaseRender`, `build_l3d_profile`) |
| change loading, white balance or table choice | `modules/lut3d.c` (`lut_load`, `lut_select_cube`, `lut_run`) |
| change the menu or settings | `core/gui.c`, `core/conf.c`, `include/conf.h` |
| change when the module runs | `core/raw.c` (`raw_process`) |
| try a change without the camera | `tools/lut3d/canon/simulate.py` |
| recalibrate the base profile | `tools/lut3d/canon/fit_profile.py` |

### 2.4 How the module fits into CHDK

| Piece | Where | Notes |
|---|---|---|
| Loading | `core/modules.c` (`h_lut3d`) | CHDK loads `lut3d.flt` from `CHDK/MODULES/` when a LUT is enabled |
| Interface | `modules/lut3d.h` (`liblut3d_sym`, `LUT3D_VERSION`) | three functions: init, apply, set file. Changing them means bumping `LUT3D_VERSION` and shipping a new `DISKBOOT.BIN` with the module |
| Call site | `core/raw.c` (`raw_process`) | `liblut3d->lut_apply()` runs after CHDK has saved the DNG/CRW and before the firmware makes the JPEG; also in CHDK's RAW develop |
| Settings | `include/conf.h`, `core/conf.c` | `conf_info` IDs 260–262 (`lut3d_file`, `lut3d_enable`, `lut3d_osd`); the name's position and scale in `osd_conf_info` 299, 300 (moved from 263, 264, which stay reserved and are only read once to carry an old position over); new settings take the next free ID of their table |
| Core functions | `modules/module_exportlist.c` | a module can only call functions listed there; adding one is a core change |

**What to ship after a change:**

| Changed | Ship |
|---|---|
| only `modules/lut3d*` | `lut3d.flt` |
| anything in `core/`, `include/` or `platform/` | the whole zip (`DISKBOOT.BIN` and all modules) |
| LUTs or the converter | the `.L3D` files |

Memory on the camera is tight: allocate only while needed and free it again
(see `lut_run`).

### 2.5 Development workflow

1. **Change** the code.
2. **Test on the PC:** `tools/lut3d/run_tests.sh` (or `.ps1`). The tests cover
   the converter (file format, camera model, least-squares fit, base
   profile) and the module core (bit-exact against a plain reference
   implementation for all Bayer orders, defect handling, white balance, table
   choice by light).
3. **Check the assembly** after any change to `modules/lut3d_core.h`, from
   the repository root:

   ```sh
   docker run --rm -v "$PWD:/src" ubuntu:22.04 sh /src/tools/lut3d/armcheck/build.sh
   cd tools/lut3d/armcheck && python3 armcheck.py [--raw FILE.raw ...]
   ```

   It runs the camera build in an ARM emulator and compares it byte by byte
   with the C build; `--cycles` estimates cycles per function.
4. **Simulate** with DNGs from the camera: `simulate.py` or `runcore`.
5. **Build:** `./build.sh`.
6. **Try on the camera:** copy what [2.4](#24-how-the-module-fits-into-chdk)
   says to ship, shoot with DNG on, compare the JPEG with the simulation.

### 2.6 Debugging

| Where | How |
|---|---|
| Camera console | `lut_msg()` in `modules/lut3d.c` |
| Timing per pass | build with `#define LUT3D_PROFILE 1` above `#include "lut3d.h"` in `modules/lut3d.c`; each shot appends a line to `A/LUTPROF.TXT` |
| Without the camera | shoot with DNG on, run `runcore` / `simulate.py` on the DNG, compare with the camera's JPEG |

### 2.7 Calibration and simulation tools

In `tools/lut3d/canon/`. They need numpy, scipy and Pillow; `fit_profile.py`
also needs opencv-python, and the simulation a C compiler.

| Tool | Purpose |
|---|---|
| `fit_canon.py FOLDER` | measures the camera's JPEG rendering from DNG + JPEG pairs (RAW on, LUT off, Daylight, My Colors off, low ISO, colourful scenes) and prints the `CANON_*` model for `cube2l3d.py` |
| `simulate.py` | runs the module code (`runcore.c`) on DNGs and renders the result with the model, to compare LUTs without the camera |
| `fit_profile.py scenes.json profile.json` | fits the base profile from camera DNG + reference photo pairs of the same scenes, shot with the same white balance setting on both (at least 6 with a preset, 3 or more with Auto from daylight to lamps; Auto pairs also need the reference DNG). Keep the camera's JPEG next to its DNG: its white balance setting is read from it. The `scenes.json` format is described at the top of the script |
| `runcore.c` | applies an `.L3D` to a RAW file exactly like the camera (used by the other tools; prints the light estimate and table choice) |

Examples (from `tools/lut3d/canon/`):

```sh
# camera model from DNG + JPEG pairs (CRW_nnnn.DNG + IMG_nnnn.JPG in FOLDER)
python3 fit_canon.py FOLDER --out canon.py

# a LUT on a folder of DNGs: sheets and frames in OUT
python3 simulate.py OUT FOLDER --look GLOOMY Gloomy.cube ../../../CHDK/LUTS/GLOOMY.L3D

# the base profile
python3 fit_profile.py scenes.json base.json
```

`runcore` works on CHDK-packed RAW buffers, not on DNG files directly; the
Python tools convert DNGs for it (`rawio.load_dng`, `rawio.pack_chdk`).

The picture at the top of the README was made this way: `runcore` applies
each `.L3D` to one DNG, and the camera model renders the result.

### 2.8 Reference

**Converter options** (`tools/lut3d/cube2l3d.py`):

| Option | Effect |
|---|---|
| `--profile PROFILE.json` | the LUT on a base profile (format version 3) |
| `--ev EV` | the LUT sees the photo [EV] brighter, and the JPEG comes out [EV] brighter |
| `--no-fit` | exact table values instead of the least-squares fit |
| `--render linear` | the old v0.2 conversion without the camera model |
| `--wb`, `--wb-mult R,B`, `--wb-dng FILE` | white balance assumed for highlight levels (the default is fine); `--wb-dng` alone prints a DNG's white balance. Not with `--profile` |
| `--black`, `--white` | RAW black and white level (default 127 and 4095) |
| `--builtin identity\|swap-rb\|mono` | test LUTs |

**`.L3D` format** (little-endian, described in detail at the top of
`modules/lut3d_core.h`):

| Version | Content |
|---|---|
| `L3D1` | first version; no longer accepted |
| `L3D2` | 24-byte header, 1D shaper (4096 entries), one 17³ table of RAW changes |
| `L3D3` | as `L3D2`, plus a list of anchors (white balance set, scene light) and one table per anchor |

### 2.9 Releasing

1. Run the tests (and `armcheck` after changes to `lut3d_core.h`).
2. Build: `./build.sh`, once per firmware if you ship several.
3. Try the zip on a camera: install, shoot a few LUTs with DNG on, compare
   with the simulation.
4. Tag the commit and attach the `…-full.zip` to a GitHub release, with short
   install notes. One zip per camera and firmware. Also attach `cube2l3d.zip`
   (`tools/lut3d/cube2l3d.py` and `tools/lut3d/canon/base.json`, side by side):
   the README tells users to convert their LUTs with it.

### 2.10 Contributing

- Keep the C and assembly paths bit-exact: run the tests and `armcheck` after
  any change to `lut3d_core.h`.
- New LUTs: convert with `--profile tools/lut3d/canon/base.json`, add them
  to `CHDK/LUTS/` and to the list of included LUTs in both READMEs, with
  their source and licence.
- New camera or firmware: see [3. Porting](#3-porting). A new camera needs
  its own base profile (`fit_profile.py`); a different rendering (other tone
  curve or presets) is changed in `cube2l3d.py` (`BaseRender`).

---

## 3. Porting

### 3.1 Another firmware of the IXUS 105

CHDK supports firmware 1.00b, 1.00c and 1.00d of this camera
(`platform/ixus105_sd1300/sub/`). The sensor and image processing are the
same, so the module, the converter and the LUTs stay as they are.

1. Build: `PLATFORMSUB=100b ./build.sh` (or `100c`).
2. On a camera with that firmware: install, check that CHDK starts and the
   3D LUT menu is there.
3. Shoot 3–5 DNG + JPEG pairs with the LUT off, and check with `fit_canon.py`
   or `simulate.py` that the camera model still fits (a median error around 1
   or less, OKLab × 100). If it does, the existing `.L3D` files work
   unchanged.
4. Release a separate zip for that firmware.

### 3.2 Another camera

The CHDK side (menu, settings, the hook in `core/raw.c`) is camera
independent, and the C code handles all four Bayer orders. Everything else
was made and measured for the IXUS 105, so a port is real work.

The easiest ports are cameras whose CHDK port already uses **12-bit RAW**
(`CAM_SENSOR_BITS_PER_PIXEL 12` in `platform/<camera>/platform_camera.h`;
unset means 10-bit). Among the IXUS models these include the IXUS 85, 90, 95,
100, 110, 120, 130, 200, 300, 870, 970, 980, 990 and 1000, and many later
ELPH models; for them steps 2 and 7 below are small.

Steps, with the IXUS 70 / SD1000 (10-bit) as the harder example:

| Step | What | IXUS 70 example |
|---|---|---|
| 1. CHDK port | the camera and firmware need a working CHDK port in `platform/`; build with `PLATFORM=… PLATFORMSUB=… ./build.sh` | `platform/ixus70_sd1000/` exists |
| 2. RAW bit depth | the module reads and writes **12-bit** packed RAW only (`lut3d_unpack4`/`lut3d_pack4`, the assembly loops) and refuses other sensors | 10-bit: needs 10-bit read/write in `lut3d_core.h` and new tests; the biggest job |
| 3. Bayer order and size | from `platform_camera.h` (`cam_CFAPattern`, active area); other orders use the C path, slower than the IXUS 105's assembly | R G / G B, 7 MP: C path; measure the time per shot |
| 4. Black and white level | converter `--black` / `--white`; the module reads the camera's levels per shot | 31 / 1023 |
| 5. Camera model | 15–20 DNG + JPEG pairs (LUT off, Daylight, My Colors off, low ISO, colourful scenes), `fit_canon.py`, then the `CANON_*` block in the converter. Today it is one set of constants in `cube2l3d.py`; a second camera should make it a selectable model file | new model |
| 6. Noise model | the guard and smoothing thresholds in `lut3d_set_noise` are fitted on IXUS 105 DNGs at ISO 75 and 654 | refit |
| 7. PC tools | `tools/lut3d/canon/rawio.py` (`AREA`) and `runcore.c` (`W`, `H`, area, CFA) hold the IXUS 105 sensor layout | make them parameters |
| 8. Base profile | `fit_profile.py` with reference pairs from the new camera; `base.json` is for the IXUS 105 | new profile |
| 9. Check | tests, `armcheck` (if assembly is added), `simulate.py` against real JPEGs | |

Steps 2, 5 and 6 decide whether the colours are right; do them before working
on speed.

---
