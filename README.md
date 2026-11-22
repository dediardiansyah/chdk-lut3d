# CHDK 3D LUT

**English** · [Bahasa Indonesia](README.id.md)

A custom CHDK module for the Canon IXUS 105 / PowerShot SD1300 IS. Pick a
LUT and every photo is saved with its colours, no editing needed.

Included LUTs: `WES`, `GLOOMY`, `CLASNEG` (Classic Negative) and `MONO`
(black and white). You can also make your own from a `.cube` file.

![All included LUTs on one shot](docs/looks.jpg)

**Supported camera:** Canon IXUS 105 / PowerShot SD1300 IS / IXY 200F,
firmware **1.00D** only. Other cameras are not supported yet.

## 1. Install CHDK with CHIMP

You need:

- A Windows 10/11 PC and a card reader
- An SD card (it will be erased, so back it up first)
- One original, unedited JPG taken with the camera
- [CHIMP 0.9.5-fix.1](https://github.com/dediardiansyah/CHIMP/releases/download/v0.9.5-fix.1/CHIMP-0.9.5-fix.1.zip)

1. Extract the CHIMP zip, run `CHIMP.exe` and click **Yes** when asked for
   administrator rights.
2. **Detect Card:** choose the SD card.
3. **Detect Camera:** choose the JPG. **Firmware Version** must be **1.00D**.
   If it says *Canon Firmware Revision Not Found*, use another unedited photo.
4. **Action:** choose **Install CHDK Stable** and accept the format warning.
5. If Windows offers to format a disk, click **Cancel**. CHIMP formats it.
6. Wait for **Installation completed**.

Cards over 4 GB are split by CHIMP into two partitions, which show as two
drives: a small one and `CANON_LARGE`.

## 2. Install CHDK LUT

CHIMP installs the regular CHDK, without LUT. Now replace it with the LUT
version.

1. Download the `-full.zip` from the [latest release](../../releases/latest)
   and extract it.
2. Plug the card into the PC. It must be unlocked (lock switch up).
3. Copy to the card:
   - **Card over 4 GB** (two drives):
     - `CANON_LARGE` drive (the big one): everything in the zip
     - the small drive: only `DISKBOOT.BIN`
   - **Card of 4 GB or less** (one drive): everything in the zip

   If Windows shows *Replace or Skip Files*, choose **Replace the files in the destination**.
4. Delete `PS.FI2` (from both drives, if there are two).
5. Lock the card: slide the switch on its left side down, towards **LOCK**.
   CHDK only starts from a locked card; the camera still saves photos as
   usual.
6. Put the card in the camera and switch it on. The CHDK logo appears briefly.

To update, repeat this section with the new zip. Do not use CHIMP's update on
this card: it installs the regular CHDK, without the LUT module.

## 3. Usage

CHDK uses the **Playback** button as its ALT button: a short press enters or
leaves ALT mode (the CHDK menus), a longer press shows your photos as usual.

1. Press **Playback** briefly until `<ALT>` appears on the screen.
2. Press **MENU** and open **Enhanced Photo Operations > 3D LUT (JPEG)**.
3. Under **LUT file**, choose a LUT, for example `WES.L3D`.
4. Set **Enable 3D LUT** to **On**.
5. Press **MENU** to close the menu, then **Playback** briefly until `<ALT>`
   disappears. Now shoot as usual.

For the best results, set **My Colors** to **Off** and EV to +0.3 to +0.7
(−1 against a bright sky).

The LUT name shows at the bottom left of the screen. Hide it under
**OSD parameters > Show 3D LUT name**.

## 4. Make your own LUT

1. Get a `.cube` file. Download free LUTs (for example from
   [FreshLUTs](https://freshluts.com)), or export one from Photoshop
   (**File > Export > Color Lookup Tables**, format **CUBE**) or DaVinci
   Resolve (on the **Color** page, right-click the clip > **Generate LUT >
   33 Point Cube**). Choose a LUT for normal photos, not for log video.
2. Download `cube2l3d.zip` from the [latest release](../../releases/latest),
   extract it and put the `.cube` file in the same folder.
3. Run it with Python 3, on a PC or on a phone with Pydroid:

   ```sh
   python3 cube2l3d.py FILENAME.cube LUTNAME.L3D --profile base.json
   ```

   Replace `FILENAME` with your `.cube` file and `LUTNAME` with the name to
   show in the camera (up to 8 characters). On Windows, use `python` if
   `python3` is not found. It takes about a minute.
4. Copy the `.L3D` file to `CHDK/LUTS` on the `CANON_LARGE` drive and choose
   it under **LUT file**.

Add `--ev 0.5` to the command for a brighter result. Many free LUTs may not
be shared again, so check their license.

## 5. Error messages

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

## 6. Good to know

- Each photo takes about 6 seconds to process.
- The screen does not show the LUT; only the saved photo has it.
- RAW/DNG files are not changed.
- Under yellow household lamps the colours are not yet as accurate as in
  daylight.
- At high ISO, colour noise can show a little more.

## 7. Credits and license

Built on [CHDK](https://chdk.fandom.com/) by the CHDK developers. GPL, as
CHDK (see `COPYING`). Provided as is, without warranty; use it at your own
risk. Not affiliated with Canon.

How it works, building and porting to other cameras:
[docs/DEVELOPER.md](docs/DEVELOPER.md).
