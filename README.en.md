# CHDK 3D LUT

**Use a LUT right in the camera — Canon IXUS 105 / PowerShot SD1300 IS**

[Bahasa Indonesia](README.md) · **English**

CHDK with an extra module, `lut3d.flt`. Pick a LUT made from a `.cube` file,
and every photo comes out with its colours. No editing needed.

![All included LUTs on one shot](docs/looks.jpg)

| | |
|---|---|
| Camera | Canon IXUS 105 / PowerShot SD1300 IS / IXY 200F |
| Firmware | **1.00d** only |
| Based on | CHDK 1.6.1 |
| Time per shot | about 6 seconds |

## 1. Installation

**You need:**

- A Windows 10/11 PC and a card reader
- An SD card
- One original (unedited) JPG taken with this camera
- Download [CHIMP 0.9.5-fix.1](https://github.com/dediardiansyah/CHIMP/releases/download/v0.9.5-fix.1/CHIMP-0.9.5-fix.1.zip)
- Download the CHDK LUT zip from [Releases](../../releases)

1. **Prepare the card with CHIMP.** This **erases** the card, so back up
   your photos first.
   1. Extract `CHIMP-0.9.5-fix.1.zip`, run `CHIMP.exe` and click **Yes** when
      asked for administrator rights.
   2. **Detect Card:** choose the SD card.
   3. **Detect Camera:** choose a JPG taken with this camera. **Firmware
      Version** must be **1.00D**; if not, stop here, as this zip is for
      1.00d only. If it says *Canon Firmware Revision Not Found*, use another,
      unedited photo.
   4. **Action:** choose **Install CHDK Stable** and accept the format
      warning. If Windows offers to format a disk, click **Cancel**; CHIMP
      formats it.
   5. Wait for **Installation completed**, then close CHIMP.
2. **Copy CHDK LUT to the card.** CHIMP has just installed the regular CHDK
   (without LUT), so now replace it with the LUT version.
   1. If the card does not show in Explorer, unplug the card reader and plug
      it in again.
   2. Extract the CHDK LUT zip from Releases.
   3. Cards over 4 GB show as two drives in Explorer. Copy to each one,
      choosing **Replace** when asked:
      - The **`CANON_LARGE`** drive (the big one): everything in the zip.
      - The **small** drive: only `DISKBOOT.BIN`.

      Cards of 4 GB or less have only one drive: copy everything in the zip
      there.
   4. Delete `PS.FI2` from both drives. It comes from the regular CHDK and
      does not match CHDK LUT.
3. **Lock the card** (lock switch) and switch the camera on. The CHDK logo
   appears briefly.

To update CHDK LUT, just repeat step 2. Do not use CHIMP's update on this
card: it installs the regular CHDK, without the LUT module.

## 2. Usage

CHDK uses the **Playback** button (▶) as its ALT button: a short press
enters or leaves **ALT mode** (the CHDK menus), a longer press shows your
photos as usual.

1. Press **Playback** briefly. `<ALT>` appears at the bottom of the screen.
2. Press **MENU**, then open **Enhanced Photo Operations → 3D LUT (JPEG)**.
3. **LUT file** → choose a file from `CHDK/LUTS/`, for example `WES.L3D`.
4. **Enable 3D LUT → On**.
5. Press **MENU** to close the menu, then press **Playback** briefly again
   until `<ALT>` disappears. Now shoot as usual.

The LUT's name shows at the bottom left. Hide it under **OSD parameters →
Show 3D LUT name**, or move it with the OSD layout editor.

**Recommended settings:**

| Setting | Value |
|---|---|
| My Colors | **Off** |
| White balance | Auto, or the preset for the light |
| EV | +0.3 to +0.7; **−1** against a bright sky |

**Included LUTs:** `WES`, `GLOOMY`, `CLASNEG` (Classic Negative), `MONO`
(black and white).

## 3. Add your own LUT

**Getting a `.cube` file:**

- Download free LUTs, for example from [FreshLUTs](https://freshluts.com).
- Or make one from a photo you have edited:
  - **Photoshop:** edit with adjustment layers, then **File → Export →
    Color Lookup Tables**, choose **CUBE**.
  - **DaVinci Resolve** (free): on the **Color** page, right-click the clip →
    **Generate LUT → 33 Point Cube**.

Choose a 3D LUT for normal photos (sRGB), not for log video (S-Log, V-Log,
C-Log). Many free LUTs may not be shared again, so check their license.

**Converting it to `.L3D`:** you need Python 3, on a PC or a phone (for
example Pydroid).

1. Download `cube2l3d.zip` from [Releases](../../releases) and extract it. It
   holds `cube2l3d.py` and `base.json`.
2. Put the `.cube` file in the same folder and run (on Windows use `python`
   if `python3` is not found):

   ```sh
   python3 cube2l3d.py MyLut.cube MYLUT.L3D --profile base.json
   ```

   It takes about a minute.
3. Copy `MYLUT.L3D` to `CHDK/LUTS/` and choose it in the menu.

- File names: at most 8 characters before `.L3D`.
- Add `--ev 0.5` for a brighter result.

## 4. Error messages

| Message | Fix |
|---|---|
| `LUT: no file selected` | choose a file under **LUT file** |
| `LUT: cannot open file` | the file is not on the card; copy it again |
| `LUT: old .L3D, convert again` | convert the `.cube` again |
| `LUT: bad .L3D file`, `LUT: file truncated` | damaged file; copy it again |
| `LUT: out of memory` | disable other modules or scripts |
| `LUT: WB out of range`, `LUT: camera WB unknown` | try another white balance setting |
| `LUT: busy, shot without look` | shoot again |
| `incorrect module version` | `DISKBOOT.BIN` and the `CHDK` folder must come from the same zip |

## 5. Limitations

- Live view shows no LUT; only the saved photo has it.
- RAW/DNG files are not changed.
- Under yellow household lamps the colours are not yet as accurate as in
  daylight.
- At high ISO, colour noise can show a little more.

## 6. Credits and license

- [CHDK](https://chdk.fandom.com/) and its developers.

This software is provided as is, without warranty; use it at your own risk.
Not affiliated with Canon. GPL, as CHDK (see `COPYING`).

How it works, building and porting to other cameras:
[docs/DEVELOPER.md](docs/DEVELOPER.md).
