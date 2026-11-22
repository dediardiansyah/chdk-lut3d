#!/usr/bin/env python3
"""
simulate.py - what the camera makes of .L3D files, simulated on the PC from
CHDK DNGs, next to the .cube applied to the camera's JPEG (as a phone or PC
app does it).

    python3 simulate.py OUT_DIR DNG_FOLDER --look NAME LOOK.cube LOOK.L3D [--look ...]
        [--shots 1281 1284] [--old NAME OLD.L3D] [--iso 100]

For every DNG and look:
  LUT off  = cube2l3d's Canon model of the RAW (the camera's JPEG, see
             CANON_* in cube2l3d.py; the lens correction of the real JPEG is
             left out, all columns share the same geometry)
  target   = the .cube applied to that JPEG
  camera   = the Canon model of the RAW after the module (runcore.c: the
             same code as the camera, lut3d_core.h)
Writes OUT_DIR/frames/<NAME>/IMG_nnnn-{target,camera}.jpg, a sheet per look
(OUT_DIR/<name>.jpg: LUT off | target | camera [| old]), OUT_DIR/overview.jpg, and prints the median / p90 difference (OKLab x 100; ~1 = just
visible). Needs numpy, Pillow and a C compiler (CC, default cc; clang on
Windows).
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile

import numpy as np
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rawio  # noqa: E402
from rawio import c, oklab  # noqa: E402

REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..'))


def font(size, bold=False):
    for name in (('arialbd.ttf', 'DejaVuSans-Bold.ttf') if bold else ('arial.ttf', 'DejaVuSans.ttf')):
        try:
            return ImageFont.truetype(name, size)
        except OSError:
            pass
    return ImageFont.load_default()


def to_img(a):
    return Image.fromarray((np.clip(a, 0, 1) * 255 + 0.5).astype(np.uint8))


def sheet(rows, cols, title, path, tw, th):
    pad, head = 6, 70
    f, fb = font(20), font(24, True)
    im = Image.new('RGB', (len(cols) * (tw + pad) + pad, head + len(rows) * (th + pad + 28) + pad), (245, 245, 245))
    d = ImageDraw.Draw(im)
    d.text((pad + 4, 8), title, fill=(20, 20, 20), font=fb)
    for k, name in enumerate(cols):
        d.text((pad + k * (tw + pad) + 4, 40), name, fill=(40, 40, 40), font=f)
    for r, (label, tiles) in enumerate(rows):
        y = head + r * (th + pad + 28)
        d.text((pad + 4, y), label, fill=(90, 90, 90), font=f)
        for k, t in enumerate(tiles):
            with Image.open(t) as src:
                im.paste(src.resize((tw, th), Image.LANCZOS), (pad + k * (tw + pad), y + 26))
    im.save(path, quality=88)
    print('wrote', path)


def build_runcore(tmp):
    exe = os.path.join(tmp, 'runcore.exe' if os.name == 'nt' else 'runcore')
    cc = os.environ.get('CC') or ('clang' if os.name == 'nt' else 'cc')
    subprocess.check_call([cc, '-O2', '-w', '-I', os.path.join(REPO, 'modules'), '-o', exe, os.path.join(HERE, 'runcore.c')])
    return exe


def main():
    ap = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
    ap.add_argument('out')
    ap.add_argument('dngs', help='folder with CRW_nnnn.DNG')
    ap.add_argument('--look', nargs=3, action='append', required=True, metavar=('NAME', 'CUBE', 'L3D'))
    ap.add_argument('--shots', nargs='*', help='only these numbers (nnnn)')
    ap.add_argument('--old', nargs=2, action='append', default=[], metavar=('NAME', 'L3D'),
                    help='an older .L3D of a look to show next to it')
    ap.add_argument('--iso', type=int, default=100)
    a = ap.parse_args()
    looks = {name: (c.Cube.load(cube), os.path.abspath(l3d)) for name, cube, l3d in a.look}
    old = {name: l3d for name, l3d in a.old}
    dngs = sorted(n for n in os.listdir(a.dngs) if n.upper().startswith('CRW_') and n.upper().endswith('.DNG'))
    if a.shots:
        dngs = [n for n in dngs if n[4:8] in a.shots]
    if not dngs:
        ap.error('no DNGs')
    base_dir = os.path.join(a.out, 'frames')
    tmp = tempfile.mkdtemp()
    stats = {}
    try:
        run = build_runcore(tmp)
        for fn in dngs:
            n = fn[4:8]
            raw, wb = rawio.load_dng(os.path.join(a.dngs, fn))
            rf = os.path.join(tmp, 'in.raw')
            with open(rf, 'wb') as f:
                f.write(rawio.pack_chdk(raw))
            wbx = [str(int(round(v * 1000))) for v in wb]

            def camera(l3d):
                subprocess.check_call([run, l3d, rf, rf + '.out'] + wbx + [str(a.iso)])
                with open(rf + '.out', 'rb') as f:
                    return rawio.canon_jpeg(rawio.cam_rgb(rawio.unpack_chdk(f.read())), wb)
            base = rawio.canon_jpeg(rawio.cam_rgb(raw), wb)
            os.makedirs(os.path.join(base_dir, '0-LUT-off'), exist_ok=True)
            to_img(base).save(os.path.join(base_dir, '0-LUT-off', 'IMG_%s.jpg' % n), quality=92)
            line = []
            for name, (cube, l3d) in looks.items():
                d = os.path.join(base_dir, name)
                os.makedirs(d, exist_ok=True)
                tgt = rawio.apply_cube(cube, base)
                cam = camera(l3d)
                to_img(tgt).save(os.path.join(d, 'IMG_%s-target.jpg' % n), quality=92)
                to_img(cam).save(os.path.join(d, 'IMG_%s-camera.jpg' % n), quality=92)
                if name in old:
                    to_img(camera(os.path.abspath(old[name]))).save(os.path.join(d, 'IMG_%s-camera-old.jpg' % n), quality=92)
                de = np.linalg.norm(oklab(cam) - oklab(tgt), axis=-1) * 100
                stats[(n, name)] = (np.median(de), np.percentile(de, 90))
                line.append('%s %.2f / %.2f' % (name, *stats[(n, name)]))
            print('IMG_%s  %s' % (n, '   '.join(line)))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    shots = [fn[4:8] for fn in dngs]
    print('average of the medians: ' + '   '.join('%s %.2f' % (k, np.mean([stats[(s, k)][0] for s in shots])) for k in looks))
    for name in looks:
        cols = ['LUT off (camera JPEG)', 'Target: %s on the JPEG' % name, 'Camera (simulated)']
        if name in old:
            cols.append('Camera (old file)')
        rows = []
        for s in shots:
            files = [os.path.join(base_dir, '0-LUT-off', 'IMG_%s.jpg' % s),
                     os.path.join(base_dir, name, 'IMG_%s-target.jpg' % s), os.path.join(base_dir, name, 'IMG_%s-camera.jpg' % s)]
            if name in old:
                files.append(os.path.join(base_dir, name, 'IMG_%s-camera-old.jpg' % s))
            rows.append(('IMG_%s   (median difference %.1f)' % (s, stats[(s, name)][0]), files))
        sheet(rows, cols, '%s: target vs camera' % name, os.path.join(a.out, '%s.jpg' % name.lower()), 500, 374)
    rows = [('IMG_%s' % s, [os.path.join(base_dir, '0-LUT-off', 'IMG_%s.jpg' % s)]
             + [os.path.join(base_dir, k, 'IMG_%s-camera.jpg' % s) for k in looks]) for s in shots]
    sheet(rows, ['LUT off'] + ['%s (camera)' % k for k in looks], 'Camera results (simulated)',
          os.path.join(a.out, 'overview.jpg'), 400, 300)


if __name__ == '__main__':
    main()
