#!/usr/bin/env python3
"""
fit_canon.py - measure the camera's JPEG rendering from DNG + JPEG pairs and
print the CANON_* constants for cube2l3d.py.

    python3 fit_canon.py FOLDER [--out constants.py]

FOLDER holds CRW_nnnn.DNG + IMG_nnnn.JPG pairs shot with the LUT **off**,
RAW on, WB Daylight (any WB works, the shot's AsShotNeutral is used), My
Colors off, ISO 80-100, several scenes with colour and bright areas at
-1/0/+1 EV. Needs numpy, scipy and Pillow.

Steps (see docs/DEVELOPER.md, "How it works"):
 1. geometry: the JPEG is corrected for lens distortion (barrel); a radial
    model is fitted from matched patches, samples are taken only where it
    holds (centre, r < 0.58 of the half diagonal)
 2. samples: flat 16 x 16 px blocks, camera RGB (DNG) vs JPEG
 3. matrix (rows sum to 1) and per-channel tone curve, alternating
 4. Cb/Cr gain by hue (2 harmonics), optimised on the OKLab error together
    with the matrix; hues with few saturated samples get the average gain
 5. highlights: blend to white as the highest RAW channel goes from HL0 to
    HL1 (smoothstep), from blocks near clipping
Prints the error of the model and a block to paste into cube2l3d.py.
"""
import argparse
import os
import sys

import numpy as np
from PIL import Image
from scipy import ndimage
from scipy.optimize import least_squares

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rawio  # noqa: E402
from rawio import c, oklab, srgb_decode  # noqa: E402

JH, JW = 1500, 2000                          # JPEG at half resolution
R_MAX = 0.58                                 # geometry model holds inside this radius
LUMA = np.array([0.2126, 0.7152, 0.0722])


def load(dng, jpg):
    raw, wb = rawio.load_dng(dng)
    with Image.open(jpg) as im:
        j = np.asarray(im.convert('RGB'), np.float64).reshape(JH, 2, JW, 2, 3).mean((1, 3)) / 255
    return rawio.cam_rgb(raw), j, wb


# ---------------------------------------------------------------- geometry

def match(ym, yj, y0, x0, s=64, r=40):
    J = yj[y0:y0 + s, x0:x0 + s]
    if J.std() < 0.15:
        return None
    Jn = (J - J.mean()) / J.std()
    best = None
    for dy in range(-r, r + 1):
        for dx in range(-r, r + 1):
            yy, xx = y0 + dy, x0 + dx
            if yy < 0 or xx < 0 or yy + s > ym.shape[0] or xx + s > ym.shape[1]:
                continue
            M = ym[yy:yy + s, xx:xx + s]
            q = ((M - M.mean()) * Jn).mean() / (M.std() + 1e-9)
            if best is None or q > best[0]:
                best = (q, dy, dx)
    return best


def fit_geometry(shots):
    """JPEG half-res position -> RAW half-res position: c + (p - c)(a + b r^2 + c r^4) + o"""
    pts = []
    for cam, jpg, _ in shots:
        ym = ndimage.gaussian_filter(np.log(np.maximum(cam @ [0.3, 0.5, 0.2], 1e-4)), 1.0)
        yj = ndimage.gaussian_filter(np.log(np.maximum(srgb_decode(jpg) @ LUMA, 1e-4)), 1.0)
        for y0 in range(20, JH - 84, 130):
            for x0 in range(20, JW - 84, 160):
                b = match(ym, yj, y0, x0)
                if b and b[0] > 0.9:
                    pts.append((x0 + 32, y0 + 32, b[2], b[1]))
    pts = np.array(pts, float)
    cx, cy, R = JW / 2.0, JH / 2.0, np.hypot(JW, JH) / 2.0
    x, y = pts[:, 0] - cx, pts[:, 1] - cy
    r2 = (x * x + y * y) / R ** 2
    tx, ty = x + pts[:, 2], y + pts[:, 3]
    n = len(pts)
    A = np.zeros((2 * n, 5))
    A[:n, 0], A[:n, 1], A[:n, 2], A[:n, 3] = x, x * r2, x * r2 * r2, 1
    A[n:, 0], A[n:, 1], A[n:, 2], A[n:, 4] = y, y * r2, y * r2 * r2, 1
    keep = np.ones(n, bool)
    for _ in range(6):                        # robust: drop mismatched patches
        p, *_ = np.linalg.lstsq(np.concatenate([A[:n][keep], A[n:][keep]]),
                                np.concatenate([tx[keep], ty[keep]]), rcond=None)
        e = np.hypot(A[:n] @ p - tx, A[n:] @ p - ty)
        keep = e < max(2.0, 3 * np.median(e[keep]))
    print('geometry: %d patches, %d used, median error %.2f half-res px, shift at r=0.5: %.1f px' % (
        n, keep.sum(), np.median(e[keep]), 0.5 * R * (p[0] + p[1] * 0.25 + p[2] * 0.0625) - 0.5 * R))
    return cx, cy, R, p


# ----------------------------------------------------------------- samples

def samples(shots, geo, B=8):
    cx, cy, R, (a, b, c4, ox, oy) = geo
    out = []
    for cam, jpg, wb in shots:
        H, W = JH // B, JW // B
        jb = jpg[:H * B, :W * B].reshape(H, B, W, B, 3)
        jm, js = jb.mean((1, 3)), jb.std((1, 3)).max(-1)
        yy, xx = np.mgrid[0:H, 0:W]
        px, py = xx * B + B / 2 - 0.5 - cx, yy * B + B / 2 - 0.5 - cy
        r2 = (px * px + py * py) / R ** 2
        f = a + b * r2 + c4 * r2 * r2
        rx, ry = px * f + ox + cx, py * f + oy + cy
        mean = [ndimage.uniform_filter(cam[..., k], B) for k in range(3)]
        cm = np.stack([ndimage.map_coordinates(m, [ry, rx], order=1) for m in mean], -1)
        cs = np.stack([ndimage.map_coordinates(np.sqrt(np.maximum(ndimage.uniform_filter(cam[..., k] ** 2, B) - mean[k] ** 2, 0)),
                                               [ry, rx], order=1) for k in range(3)], -1)
        ok = (np.sqrt(r2) < R_MAX) & (js < 0.025) & (cs.max(-1) < 0.02 + 0.08 * cm.max(-1)) & (cm.min(-1) > 0.0005)
        out.append(np.concatenate([cm[ok], jm[ok], np.tile(wb, (ok.sum(), 1))], 1))
    s = np.concatenate(out)
    print('samples: %d flat blocks' % len(s))
    return s[:, 0:3], s[:, 3:6], s[:, 6:8]


# --------------------------------------------------------------- the model

KNOTS = np.linspace(-13, 1, 141)


def tone_fit(x, y):
    lx = np.log2(np.maximum(x, 1e-5))
    idx = np.clip(np.round((lx + 13) / 0.1).astype(int), 0, 140)
    v = np.full(141, np.nan)
    for k in range(141):
        m = idx == k
        if m.sum() >= 30:
            v[k] = np.median(y[m])
    good = ~np.isnan(v)
    v = np.interp(KNOTS, KNOTS[good], v[good])
    first = np.flatnonzero(good)[0]
    v[:first] = v[first] * 2 ** (KNOTS[:first] - KNOTS[first])
    return np.minimum(np.maximum.accumulate(v), 1.0)


def tone(x, vals):
    return np.interp(np.log2(np.maximum(x, 1e-5)), KNOTS, vals)


def tone_inv(y, vals):
    vv = np.maximum.accumulate(vals + np.arange(len(vals)) * 1e-9)
    return 2 ** np.interp(y, vv, KNOTS)


def sat(e, p):
    y = e @ [0.299, 0.587, 0.114]
    cb, cr = (e[:, 2] - y) / 1.772, (e[:, 0] - y) / 1.402
    h = np.arctan2(cr, cb)
    g = p[0] + p[1] * np.cos(h) + p[2] * np.sin(h) + p[3] * np.cos(2 * h) + p[4] * np.sin(2 * h)
    r, b = y + 1.402 * cr * g, y + 1.772 * cb * g
    return np.clip(np.stack([r, (y - 0.299 * r - 0.114 * b) / 0.587, b], -1), 0, 1)


def matrix(p):
    return np.array([[p[0], 1 - p[0] - p[1], p[1]], [p[2], 1 - p[2] - p[3], p[3]], [p[4], 1 - p[4] - p[5], p[5]]])


def fit_model(cam, jpg, wb):
    v = cam * np.stack([wb[:, 0], np.ones(len(cam)), wb[:, 1]], -1)
    unclipped = cam.max(-1) < 0.97
    # 3. matrix + tone, alternating (start: the DNG colour matrix)
    M = np.array(c.ColourModel(mult=(1.45, 1.75)).srgb_from_cam_n)
    for _ in range(4):
        vals = tone_fit((v[unclipped] @ M.T).ravel(), jpg[unclipped].ravel())
        t = tone_inv(jpg, vals)
        ok = unclipped & (jpg.min(-1) > 0.03) & (jpg.max(-1) < 0.95)
        A = np.stack([v[ok, 0] - v[ok, 1], v[ok, 2] - v[ok, 1]], -1)
        w = 1 / np.maximum(t[ok].mean(-1), 0.01)
        for ch in range(3):
            co, *_ = np.linalg.lstsq(A * w[:, None], (t[ok, ch] - v[ok, 1]) * w, rcond=None)
            M[ch] = [co[0], 1 - co[0] - co[1], co[1]]
    # 4. saturation by hue + matrix on the OKLab error (saturated blocks weighted up)
    oj = oklab(jpg)
    C = np.hypot(oj[:, 1], oj[:, 2])
    rs = np.random.default_rng(1)
    idx = np.flatnonzero(unclipped)
    pick = idx[rs.random(len(idx)) < np.where(C[idx] > 0.05, 1.0, 0.12)]
    p = np.array([1.0, 0, 0, 0, 0, M[0, 0], M[0, 2], M[1, 0], M[1, 2], M[2, 0], M[2, 2]])
    for _ in range(3):
        f = lambda q: (oklab(sat(tone(v[pick] @ matrix(q[5:]).T, vals), q[:5])) - oj[pick]).ravel() * 100  # noqa: E731
        p = least_squares(f, p, loss='soft_l1', f_scale=2.0, max_nfev=200).x
        vals = tone_fit((v[unclipped] @ matrix(p[5:]).T).ravel(), jpg[unclipped].ravel())
    M = matrix(p[5:])
    pred = sat(tone(v @ M.T, vals), p[:5])
    de = np.linalg.norm(oklab(pred) - oj, axis=-1)[unclipped] * 100
    print('model error (OKLab x 100): median %.2f, p90 %.2f, saturated blocks median %.2f' % (
        np.median(de), np.percentile(de, 90), np.median(de[C[unclipped] > 0.05])))
    # hue coverage of the saturated samples (YCbCr hue of the JPEG)
    y = jpg @ [0.299, 0.587, 0.114]
    hj = np.degrees(np.arctan2((jpg[:, 0] - y) / 1.402, (jpg[:, 2] - y) / 1.772))
    cj = np.hypot((jpg[:, 0] - y) / 1.402, (jpg[:, 2] - y) / 1.772)
    return M, vals, p[:5], hj[cj > 0.04]


def fit_highlights(cam, jpg, wb, M, vals, sp):
    """blend weight to white by the highest RAW channel; fit smoothstep(HL0, HL1)"""
    v = cam * np.stack([wb[:, 0], np.ones(len(cam)), wb[:, 1]], -1)
    e0 = sat(tone(v @ M.T, vals), sp)
    m = cam.max(-1)
    xs, ws = [], []
    for lo in np.arange(0.30, 1.0, 0.05):
        k = (m >= lo) & (m < lo + 0.05)
        if k.sum() < 20:
            continue
        d = 1 - e0[k]
        xs.append(lo + 0.025)
        ws.append(np.clip(((jpg[k] - e0[k]) * d).sum() / max((d * d).sum(), 1e-9), 0, 1))
    xs, ws = np.array(xs), np.array(ws)

    def smooth(q, x):
        t = np.clip((x - q[0]) / max(q[1] - q[0], 1e-3), 0, 1)
        return t * t * (3 - 2 * t)
    q = least_squares(lambda q: smooth(q, xs) - ws, [0.7, 0.98], bounds=([0.3, 0.75], [0.95, 1.2])).x
    print('highlights: blend to white from %.2f to %.2f of the RAW range' % tuple(q))
    for x, w in zip(xs, ws):
        print('   RAW max %.3f: measured %.2f, model %.2f' % (x, w, smooth(q, np.array([x]))[0]))
    return q


def export(M, vals, sp, hues, hl, cam, wb):
    v = cam * np.stack([wb[:, 0], np.ones(len(cam)), wb[:, 1]], -1)
    lx = np.log2(np.maximum((v[cam.max(-1) < 0.97] @ M.T).ravel(), 1e-6))
    lo, hi = np.percentile(lx, 0.2), np.log2(0.97)
    good = (KNOTS >= lo) & (KNOTS <= hi)
    y = vals.copy()
    y[good] = ndimage.gaussian_filter1d(y[good], 1.5, mode='nearest')
    k0, k1 = np.flatnonzero(good)[0], np.flatnonzero(good)[-1]
    y[:k0] = y[k0] * 2 ** (KNOTS[:k0] - KNOTS[k0])
    slope = (y[k1] - y[k1 - 3]) / (2 ** KNOTS[k1] - 2 ** KNOTS[k1 - 3])
    y[k1 + 1:] = y[k1] + slope * (2 ** KNOTS[k1 + 1:] - 2 ** KNOTS[k1])
    y = np.maximum.accumulate(y + np.arange(len(y)) * 1e-6)
    L = np.arange(-12, 1.001, 0.25)
    tone_tab = np.interp(L, KNOTS, y)
    # saturation table every 15 degrees; hues with few saturated samples -> average gain
    d = np.arange(-180, 180, 15.0)
    h = np.radians(d)
    g = sp[0] + sp[1] * np.cos(h) + sp[2] * np.sin(h) + sp[3] * np.cos(2 * h) + sp[4] * np.sin(2 * h)
    cnt = np.array([(((hues - x + 180) % 360 - 180) ** 2 < 15 ** 2).sum() for x in d])
    w = np.clip(cnt / 200.0, 0, 1)
    mean = g[w >= 1].mean() if (w >= 1).any() else g.mean()
    g = w * g + (1 - w) * mean
    rows = lambda vs, per, fmt: '\n'.join('    ' + ', '.join(fmt % x for x in vs[i:i + per]) + ','  # noqa: E731
                                          for i in range(0, len(vs), per))
    return '''CANON_MATRIX = [
    [%9.5f, %9.5f, %9.5f],
    [%9.5f, %9.5f, %9.5f],
    [%9.5f, %9.5f, %9.5f],
]
CANON_TONE = [
%s
]
CANON_HL = (%.2f, %.2f)
CANON_SAT_GAIN = [
%s
]
# hues (degrees, from -180) with fewer than 200 saturated samples, set towards the average gain:
#   %s
''' % (tuple(M.ravel()) + (rows(tone_tab, 7, '%.5f'), hl[0], hl[1], rows(g, 8, '%.4f'),
       ', '.join('%d (%d)' % (x, n) for x, n in zip(d, cnt) if n < 200) or 'none'))


def main():
    ap = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
    ap.add_argument('folder')
    ap.add_argument('--out', help='also write the constants to this file')
    ap.add_argument('--geometry-shots', type=int, default=6, help='pairs used to fit the lens geometry')
    a = ap.parse_args()
    found = rawio.pairs(a.folder)
    if not found:
        ap.error('no CRW_nnnn.DNG + IMG_nnnn.JPG pairs in %s' % a.folder)
    print('%d pairs: %s' % (len(found), ' '.join(n for n, _, _ in found)))
    shots = [load(d, j) for _, d, j in found]
    geo = fit_geometry(shots[:a.geometry_shots])
    cam, jpg, wb = samples(shots, geo)
    M, vals, sp, hues = fit_model(cam, jpg, wb)
    hl = fit_highlights(cam, jpg, wb, M, vals, sp)
    block = export(M, vals, sp, hues, hl, cam, wb)
    print('\n# ---- paste into cube2l3d.py (CANON_TONE_LOG2: every 1/4 stop from 2**-12) ----\n' + block)
    old = np.array(c.CANON_MATRIX)
    print('largest change from the current cube2l3d.py: matrix %.4f' % np.abs(M - old).max())
    if a.out:
        with open(a.out, 'w') as f:
            f.write(block)


if __name__ == '__main__':
    main()
