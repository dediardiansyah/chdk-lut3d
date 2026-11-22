#!/usr/bin/env python3
"""Fit the base profile for cube2l3d.py --profile from reference photos.

usage: python fit_profile.py scenes.json profile.json

The base profile renders the camera's RAW as: white balance at a colour temperature (presets: Daylight
5200 K, Cloudy 6000 K, Tungsten 3200 K, Fluorescent 4000 K) or an Auto white balance that follows the
scene light, a colour matrix to linear sRGB, the DNG standard tone curve (ACR3), then the .cube
(trilinear). It is calibrated against reference photos of the same scenes made with this rendering
(reference JPEG; for Auto also the reference DNG, whose AsShotNeutral is the Auto white balance chosen).
Fitted:

- the camera's colour matrix to linear sRGB (rows sum to 1, so white stays white) and a correction of its
  white point that changes with the colour temperature (cube2l3d.camera_neutral), from every pair whose
  reference white is known: presets (the DNG is rendered at the preset's temperature) and Auto (the
  reference DNG's AsShotNeutral); pairs at warm and cool temperatures calibrate the change;
- the Auto white balance, from pairs shot with Auto: its colour temperature as
  1e6 / K = a + b ln(B/R) of the scene light the camera module estimates (rawio.light_wb), and its
  off-locus tint.

The camera's own WB multipliers per preset (the .L3D grid is white balanced with them) are measured from
the DNGs of pairs where the camera had the same preset, read from the camera's JPEG next to the DNG
(IMG_nnnn.JPG, Canon MakerNote); presets without such pairs are derived from Daylight by temperature.

scenes.json:
  {"look": "Wes.cube",                     the look of the reference photos (a scene may name its own)
   "scenes": [{"dng": "CRW_1428.DNG", "ref": "REF_0001.jpg"}, ...]}
  Paths are relative to scenes.json. The reference's WB setting comes from its EXIF (Auto or manual =
  Daylight) unless a scene gives "wb": "auto" / "daylight" / "cloudy" / "tungsten" / "fluorescent".
  Auto scenes need the reference DNG next to its JPEG (same name, .dng). Shoot each pair with the same
  WB setting on the camera and for the reference.

Matching: SIFT and piecewise homographies, flat areas, the centre of the frame (lens shading differs).
Needs numpy, scipy, opencv-python.
"""
import argparse
import json
import os
import struct
import sys

import cv2
import numpy as np
from PIL import Image
from scipy.optimize import least_squares

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rawio                                    # noqa: E402
from rawio import c, oklab, srgb_decode        # noqa: E402

PRESETS = {'daylight': 5200, 'cloudy': 6000, 'tungsten': 3200, 'fluorescent': 4000}   # colour temperature per WB preset
LIGHTS = (1.25, 1.6, 2.0, 2.8)                  # B/R of the Auto cubes (sun ... warm lamps)


def enc(l):
    return np.where(l <= 0.0031308, 12.92 * l, 1.055 * np.maximum(l, 0) ** (1 / 2.4) - 0.055)


def expose(s, k):
    return np.clip(enc(srgb_decode(np.clip(s, 0, 1)) * k), 0, 1)


TONE_X, TONE_Y = np.array(c.BASE_TONE_X), np.array(c.BASE_TONE_Y)


def tone(x):
    return np.interp(np.clip(x, 0, 1), TONE_X, TONE_Y)


class FastCube:
    """a .cube as an array, applied like rawio.apply_cube (trilinear)"""
    def __init__(self, cube):
        n = self.n = cube.size
        self.t = np.array(cube.table).reshape(n, n, n, 3)
        self.lo, self.hi = np.array(cube.dmin), np.array(cube.dmax)

    def __call__(self, img):
        n, t = self.n, self.t
        x = np.clip((img - self.lo) / (self.hi - self.lo), 0, 1) * (n - 1)
        i = np.minimum(x.astype(int), n - 2)
        f = x - i
        out = 0
        for db in (0, 1):
            for dg in (0, 1):
                for dr in (0, 1):
                    w = ((f[..., 2] if db else 1 - f[..., 2]) * (f[..., 1] if dg else 1 - f[..., 1])
                         * (f[..., 0] if dr else 1 - f[..., 0]))
                    out = out + w[..., None] * t[i[..., 2] + db, i[..., 1] + dg, i[..., 0] + dr]
        return out


CANON_WB = {0: 'auto', 1: 'daylight', 2: 'cloudy', 3: 'tungsten', 4: 'fluorescent'}


def canon_wb_mode(jpg):
    """the camera's WB setting from its own JPEG (Canon MakerNote, ShotInfo[7]); None if unknown"""
    try:
        with Image.open(jpg) as im:
            mn = im.getexif().get_ifd(0x8769).get(0x927C)
        with open(jpg, 'rb') as f:
            head = f.read(1 << 17)
        tiff = head.find(b'Exif\x00\x00') + 6
        for i in range(struct.unpack('<H', mn[:2])[0]):
            tag, typ, cnt, val = struct.unpack('<HHII', mn[2 + 12 * i:14 + 12 * i])
            if tag == 4 and typ == 3 and cnt > 7:
                return CANON_WB.get(struct.unpack('<h', head[tiff + val + 14:tiff + val + 16])[0], 'other')
    except Exception:
        pass
    return None


def shot_date(jpg):
    """when a JPEG was taken (EXIF DateTimeOriginal, else DateTime, 'YYYY:MM:DD HH:MM:SS'); '' if unknown"""
    try:
        with Image.open(jpg) as im:
            ex = im.getexif()
            return str(ex.get_ifd(0x8769).get(0x9003) or ex.get(0x0132) or '')
    except Exception:
        return ''


def match(cam_img, ref_path, step=7):
    """(N, 2) pixel positions in cam_img and (N, 3) reference colours (7x7 means)"""
    a = (np.clip(cam_img, 0, 1) * 255).astype(np.uint8)
    a = cv2.resize(a, (1000, int(a.shape[0] * 1000 / a.shape[1])), interpolation=cv2.INTER_AREA)
    B = cv2.cvtColor(cv2.imread(ref_path), cv2.COLOR_BGR2RGB)
    b = cv2.resize(B, (1000, int(B.shape[0] * 1000 / B.shape[1])), interpolation=cv2.INTER_AREA)
    ga = cv2.equalizeHist(cv2.cvtColor(a, cv2.COLOR_RGB2GRAY))
    gb = cv2.equalizeHist(cv2.cvtColor(b, cv2.COLOR_RGB2GRAY))
    sift = cv2.SIFT_create(nfeatures=20000)
    ka, da = sift.detectAndCompute(ga, None)
    kb, db = sift.detectAndCompute(gb, None)
    good = [m[0] for m in cv2.BFMatcher().knnMatch(da, db, k=2) if len(m) == 2 and m[0].distance < 0.8 * m[1].distance]
    pa = np.float32([ka[g.queryIdx].pt for g in good])
    pb = np.float32([kb[g.trainIdx].pt for g in good])
    used = np.zeros(a.shape[:2], bool)
    rem = np.ones(len(pa), bool)
    gaf = cv2.GaussianBlur(cv2.cvtColor(a, cv2.COLOR_RGB2GRAY).astype(np.float32), (0, 0), 2)
    sa = cv2.blur(a.astype(np.float32), (7, 7))
    pos, col = [], []
    for _ in range(5):                          # one homography per plane (table, wall, ...)
        if rem.sum() < 15:
            break
        H, mk = cv2.findHomography(pb[rem], pa[rem], cv2.RANSAC, 4.0)
        if H is None:
            break
        inl = np.zeros(len(pa), bool)
        inl[np.where(rem)[0][mk.ravel() == 1]] = True
        if inl.sum() < 12:
            break
        rem &= ~inl
        w = cv2.warpPerspective(b, H, (a.shape[1], a.shape[0]))
        gw = cv2.GaussianBlur(cv2.cvtColor(w, cv2.COLOR_RGB2GRAY).astype(np.float32), (0, 0), 2)
        k = (15, 15)
        m1, m2 = cv2.blur(gaf, k), cv2.blur(gw, k)
        v1 = cv2.blur(gaf * gaf, k) - m1 ** 2
        v2 = cv2.blur(gw * gw, k) - m2 ** 2
        cv = cv2.blur(gaf * gw, k) - m1 * m2
        ok = (cv / np.sqrt(np.maximum(v1 * v2, 1e-6)) > 0.8) & (v1 > 4) & (w.sum(-1) > 0) & ~used
        near = cv2.dilate(ok.astype(np.uint8), np.ones((21, 21), np.uint8)) > 0
        sw = cv2.blur(w.astype(np.float32), (7, 7))
        calm = (np.abs(a.astype(np.float32) - sa).max(-1) < 6) & (np.abs(w.astype(np.float32) - sw).max(-1) < 6)
        acc = near & calm & (w.sum(-1) > 0) & ~used
        used |= acc
        ys, xs = np.nonzero(acc)
        pos.append(np.stack([ys[::step], xs[::step]], -1) * cam_img.shape[1] / 1000.0)
        col.append(sw[ys[::step], xs[::step]] / 255)
    if not pos:
        return np.zeros((0, 2)), np.zeros((0, 3))
    return np.concatenate(pos), np.concatenate(col)


# ------------------------------------------------------------- the reference DNG (sensor profile, Auto WB)

ILLUMINANT_K = {1: 5503.0, 9: 5503.0, 20: 5503.0, 2: 4150.0, 14: 4150.0, 3: 2856.0, 17: 2856.0, 4: 5500.0,
                10: 6504.0, 21: 6504.0, 11: 7504.0, 22: 7504.0, 12: 6430.0, 13: 5000.0, 15: 3450.0,
                18: 4874.0, 19: 6774.0, 23: 5003.0, 24: 3200.0}


class RefDng:
    """ColorMatrix1/2, illuminants and AsShotNeutral of the reference DNG; its neutral for a temperature"""
    def __init__(self, path):
        d = open(path, 'rb').read(1 << 16)
        end = '<' if d[:2] == b'II' else '>'
        off = struct.unpack(end + 'I', d[4:8])[0]
        t = {}
        for i in range(struct.unpack(end + 'H', d[off:off + 2])[0]):
            tag, typ, cnt, val = struct.unpack(end + 'HHII', d[off + 2 + 12 * i:off + 14 + 12 * i])
            if typ in (5, 10):
                v = struct.unpack(end + '%d%s' % (2 * cnt, 'I' if typ == 5 else 'i'), d[val:val + 8 * cnt])
                t[tag] = [v[2 * k] / v[2 * k + 1] for k in range(cnt)]
            elif typ == 3:
                t[tag] = struct.unpack(end + 'H', d[off + 2 + 12 * i + 8:off + 2 + 12 * i + 10])
        self.cm1, self.cm2 = np.array(t[0xC621]).reshape(3, 3), np.array(t[0xC622]).reshape(3, 3)
        self.t1, self.t2 = ILLUMINANT_K.get(t[0xC65A][0], 2856.0), ILLUMINANT_K.get(t[0xC65B][0], 6504.0)
        n = np.array(t[0xC628])
        self.as_shot = n / n[1]

    def neutral_at(self, k):
        g = 1.0 if self.t1 == self.t2 else float(np.clip((1 / k - 1 / self.t2) / (1 / self.t1 - 1 / self.t2), 0, 1))
        n = (g * self.cm1 + (1 - g) * self.cm2) @ np.array(c.kelvin_to_xyz(k))
        return n / n[1]

    def auto_wb(self):
        """(K, tint) of the reference's Auto WB: the temperature with the same R/B, and
        the common factor on R and B left over (< 1: its white is greener than the locus)"""
        n = self.as_shot
        k = min(range(2000, 12001, 25), key=lambda k: abs(np.log(self.neutral_at(k)[0] / self.neutral_at(k)[2])
                                                          - np.log(n[0] / n[2])))
        nk = self.neutral_at(k)
        return k, float(np.sqrt((n[0] / nk[0]) * (n[2] / nk[2])))


# ------------------------------------------------------------- the model on this camera

CM = np.array(c.CAM_COLORMATRIX1) / 10000.0
M0 = np.array(c.ColourModel(mult=(1.0, 1.0)).srgb_from_cam_n)


def matrix(p):
    return np.array([[p[2 * r], p[2 * r + 1], 1 - p[2 * r] - p[2 * r + 1]] for r in range(3)])


NP = 10                                         # 6 matrix, 2 white point (ln R, B), 2 per mired


def neutral(p, k, tint=1.0):
    return np.array(c.camera_neutral(k, (np.exp(p[6]), np.exp(p[7])), tint, (p[8], p[9])))


def predict(p, d, ev, src=None):
    lin = ((d['src'] if src is None else src) / neutral(p, d['k'], d['tint']) * 2 ** ev) @ matrix(p).T
    return d['lut'](tone(lin))


def scene_error(p, d):
    """median dE (OKLab x 100) with the best exposure (the devices meter differently), mean (dL, da, db)"""
    best = None
    for ev in np.linspace(-1.5, 1.5, 61):
        pr = predict(p, d, ev)
        e = np.median(np.linalg.norm(oklab(pr) - oklab(d['rc']), axis=-1) * 100)
        if best is None or e < best[0]:
            best = (e, ev, (oklab(pr) - oklab(d['rc'])).mean(0) * 100)
    return best


def fit_matrix(scenes, p0, sub=600):
    def res(q):
        out = []
        for i, d in enumerate(scenes):
            out.append(((oklab(predict(q[:NP], d, q[NP + i], d['fs'])) - oklab(d['fp'])) * 100).ravel())
        return np.concatenate(out)
    for d in scenes:
        sel = np.random.default_rng(len(d['src'])).choice(len(d['src']), min(sub, len(d['src'])), replace=False)
        d['fs'], d['fp'] = d['src'][sel], d['rc'][sel]
    return least_squares(res, np.concatenate([p0, np.zeros(len(scenes))]), loss='soft_l1', f_scale=2.0,
                         max_nfev=200).x[:NP]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('scenes')
    ap.add_argument('profile')
    ap.add_argument('--per-scene', type=int, default=3000, help='colour pairs kept per scene')
    ap.add_argument('--preset-tint', type=float, default=None,
                    help='off-locus tint the reference applies to its presets from now on, written to the profile '
                         '(e.g. 0.889 for a +17 sensor tint fix); default: the tint in the reference DNG of the '
                         'newest preset pair, 1 without one')
    a = ap.parse_args(argv)
    base = os.path.dirname(os.path.abspath(a.scenes))
    with open(a.scenes) as f:
        cfg = json.load(f)
    luts = {}
    p0 = np.concatenate([[M0[r, 0], M0[r, 1]] for r in range(3)] + [[0.0, 0.0, 0.0, 0.0]])
    data = []
    for s in cfg['scenes']:
        jpg = os.path.join(base, s['ref'])
        lp = os.path.join(base, s.get('look', cfg['look']))
        if lp not in luts:
            luts[lp] = FastCube(c.Cube.load(lp))
        wbmode = s.get('wb')
        if wbmode is None:
            with Image.open(jpg) as im:
                wbmode = 'auto' if (im._getexif() or {}).get(41987) == 0 else 'daylight'
        k, tint = PRESETS.get(wbmode, 5200), 1.0
        dng = os.path.splitext(jpg)[0] + '.dng'
        if wbmode == 'auto':
            if not os.path.exists(dng):
                print('%s: Auto WB needs the reference DNG, skipped' % s['ref'])
                continue
            k, tint = RefDng(dng).auto_wb()
        ref_tint = None
        if wbmode != 'auto' and os.path.exists(dng):   # a preset: the tint the reference used (its tint fix)
            tint = ref_tint = RefDng(dng).auto_wb()[1]
        dng_path = os.path.join(base, s['dng'])
        raw, wb = rawio.load_dng(dng_path)
        cam = rawio.cam_rgb(raw)
        light = np.array(rawio.light_wb(raw)) / 1000.0
        if light.min() <= 0:                    # too dark or clipped for a light estimate: only Auto needs it
            if wbmode == 'auto':
                print('%s: no light estimate (too dark or clipped), skipped' % os.path.basename(s['dng']))
                continue
            light = np.array([np.nan, np.nan])
        cam_jpg = os.path.join(os.path.dirname(dng_path), os.path.basename(dng_path).replace('CRW_', 'IMG_')[:-4] + '.JPG')
        cam_mode = canon_wb_mode(cam_jpg) if os.path.exists(cam_jpg) else None
        d = dict(name=os.path.basename(s['dng']), mode=wbmode, cam_mode=cam_mode, k=k, tint=tint, light=light,
                 wb=np.array(wb), lut=luts[lp], ref_tint=ref_tint, ref_date=shot_date(jpg) if ref_tint is not None else '')
        d['src'] = cam
        pos, rc = match(predict(p0, d, 0.0), jpg)
        H, W = cam.shape[:2]
        yx = np.clip(np.round(pos).astype(int), 0, np.array([H, W]) - 1)
        r = np.hypot((yx[:, 0] - H / 2) / (H / 2), (yx[:, 1] - W / 2) / (W / 2)) / np.sqrt(2)
        keep = r < 0.55
        if keep.sum() < 400:
            print('%s: too few matched points, skipped' % d['name'])
            continue
        yx, rc = yx[keep], rc[keep]
        sel = np.random.default_rng(len(rc)).choice(len(rc), min(a.per_scene, len(rc)), replace=False)
        d['src'] = cv2.blur(cam.astype(np.float32), (7, 7))[yx[sel, 0], yx[sel, 1]].astype(np.float64)
        d['rc'] = rc[sel]
        print('%-14s %-11s camera %-11s light B/R %.2f  ref WB %5d K tint %.3f  %d pairs' % (
            d['name'], wbmode, cam_mode or '?', light[1] / light[0], k, tint, len(sel)))
        data.append(d)

    day = [d for d in data if d['mode'] in PRESETS]
    if len(day) < 6:
        ap.error('need at least 6 pairs shot with a WB preset (Daylight, ...)')
    # matrix and white point from every pair whose reference white is known (presets; Auto: its DNG),
    # so the white point is calibrated over the range of temperatures the pairs cover
    p = fit_matrix(data, p0)
    held = {}
    for f in range(6):                          # each scene checked by a fit that did not see it
        fold = data[f::6]
        pf = fit_matrix([d for d in data if all(d is not x for x in fold)], p)
        for d in fold:
            held[id(d)] = pf
    print('\ncamera matrix (WB-balanced camera RGB -> linear sRGB):\n%s\nwhite point correction R %.3f B %.3f,'
          ' per mired from %d K: R %+.5f B %+.5f' % (np.round(matrix(p), 4), np.exp(p[6]), np.exp(p[7]),
                                                     round(1e6 / c.MIRED_REF), p[8], p[9]))
    print('\n%-14s %-11s %5s %6s | %7s %7s (held out)' % ('scene', 'WB', 'K', 'B/R', 'start', 'fit'))
    errs = {}
    for d in data:
        e0, e1, eh = scene_error(p0, d)[0], scene_error(p, d)[0], scene_error(held[id(d)], d)
        errs.setdefault(d['mode'], []).append((e0, e1, eh[0]))
        print('%-14s %-11s %5d %6.2f | %7.2f %7.2f (%.2f, da %+.1f db %+.1f)' % (
            d['name'], d['mode'], d['k'], d['light'][1] / d['light'][0], e0, e1, eh[0], eh[2][1], eh[2][2]))
    for mode, e in errs.items():
        print('mean %-11s n %2d: start %.2f  fit %.2f  held out %.2f' % (mode, len(e), *np.mean(e, 0)))

    ptint = a.preset_tint
    if ptint is None:                           # what the reference does now: its newest preset pair used
        known = [(d['ref_date'], i, d) for i, d in enumerate(data) if d['ref_tint'] is not None]
        if known:                               # newest by date; same or unknown date: the later in scenes.json
            date, _, newest = max(known, key=lambda x: (x[0], x[1]))
            ptint = newest['ref_tint']
            print('\npreset tint %.3f from the newest preset pair, %s (%s)' % (ptint, newest['name'], date or 'no date'))
        else:
            ptint = 1.0
            print('\npreset tint 1 (no preset pair with a reference DNG)')
    prof = {'model': 'base',
            'camera_matrix': [[round(float(v), 5) for v in row] for row in matrix(p)],
            'camera_neutral': [round(float(np.exp(p[6])), 4), round(float(np.exp(p[7])), 4)],
            'camera_neutral_mired': [round(float(p[8]), 6), round(float(p[9]), 6)], 'ev': 0.0,
            'preset_tint': round(float(ptint), 4),
            'presets': {name: {'kelvin': k} for name, k in PRESETS.items()}}
    # the camera's own multipliers per preset: DNGs whose camera JPEG says the same preset (the camera
    # varies them a little per scene); without the JPEG, Daylight near the usual value is trusted
    for name in PRESETS:
        ws = [d['wb'] for d in day if d['mode'] == name and d['cam_mode'] == name]
        if name == 'daylight' and not ws:
            ws = [d['wb'] for d in day if d['mode'] == name and d['cam_mode'] is None
                  and abs(d['wb'][0] - 1.46) < 0.15 and abs(d['wb'][1] - 1.85) < 0.2] or [np.array([1.46, 1.85])]
        if ws:
            prof['presets'][name]['wb'] = [round(float(v), 3) for v in np.exp(np.mean(np.log(ws), 0))]
            print('camera WB %-11s R %.3f B %.3f (%d DNGs)' % (name, *prof['presets'][name]['wb'], len(ws)))

    auto = [d for d in data if d['mode'] == 'auto' and d['cam_mode'] in (None, 'auto')]
    if len(auto) >= 3:
        x = np.array([np.log(d['light'][1] / d['light'][0]) for d in auto])
        mired = np.polyfit(x, [1e6 / d['k'] for d in auto], 1)[::-1]
        tint = float(np.exp(np.mean([np.log(d['tint']) for d in auto])))
        reg = lambda key, i: [round(float(v), 4) for v in np.polyfit(x, [np.log(d[key][i]) for d in auto], 1)[::-1]]
        prof['auto'] = {'mired': [round(float(v), 2) for v in mired], 'tint': round(tint, 4), 'lights': list(LIGHTS),
                        'camera_wb': [reg('wb', 0), reg('wb', 1)], 'light_wb': [reg('light', 0), reg('light', 1)]}
        print('\nAuto WB: 1e6/K = %.1f + %.1f ln(B/R), tint %.3f' % (mired[0], mired[1], tint))
        errs = []
        for d in auto:
            kp = 1e6 / (mired[0] + mired[1] * np.log(d['light'][1] / d['light'][0]))
            e1 = scene_error(p, d)[0]
            d2 = dict(d, k=kp, tint=tint)
            e2 = scene_error(p, d2)
            errs.append((e1, e2[0]))
            print('%-14s light B/R %.2f  ref %5d K, model %5.0f K | dE with the reference WB %.2f, with the model %.2f'
                  ' (da %+.1f db %+.1f)' % (d['name'], d['light'][1] / d['light'][0], d['k'], kp, e1, e2[0], e2[2][1], e2[2][2]))
        print('mean: reference WB %.2f  model %.2f' % tuple(np.mean(errs, 0)))
    else:
        print('\nfewer than 3 Auto pairs: no Auto WB model (Auto shots use the Daylight cube)')
    with open(a.profile, 'w') as f:
        json.dump(prof, f, indent=1)
    print('\nwrote %s' % a.profile)
    return 0


if __name__ == '__main__':
    sys.exit(main())
