"""Shared helpers for fit_canon.py and simulate.py (PC tools, need numpy).

- CHDK DNG of the IXUS 105 -> 12-bit RAW, WB (AsShotNeutral)
- CHDK in-memory RAW packing (what the module and runcore work on)
- half-resolution camera RGB of the active area
- the Canon JPEG model of cube2l3d.py (CANON_*), vectorised
"""
import os
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import cube2l3d as c  # noqa: E402

W, H = 4104, 3048                 # RAW buffer
AREA = (22, 3028, 8, 4024)        # active area y1, y2, x1, x2 (even origin, G B / R G)
BLACK, RNG = c.DEFAULT_BLACK, float(c.DEFAULT_WHITE - c.DEFAULT_BLACK)
TYPES = {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 7: 1, 9: 4, 10: 8}


def _ifd(f, off, end):
    f.seek(off)
    tags = {}
    for _ in range(struct.unpack(end + 'H', f.read(2))[0]):
        tag, typ, cnt, val = struct.unpack(end + 'HHII', f.read(12))
        size = TYPES.get(typ, 1) * cnt
        pos = f.tell()
        if size > 4:
            f.seek(val)
            data = f.read(size)
        else:
            data = struct.pack(end + 'I', val)[:size]
        f.seek(pos)
        if typ == 3:
            v = list(struct.unpack(end + '%dH' % cnt, data[:2 * cnt]))
        elif typ == 4:
            v = list(struct.unpack(end + '%dI' % cnt, data[:4 * cnt]))
        elif typ in (5, 10):
            r = struct.unpack(end + '%d%s' % (2 * cnt, 'I' if typ == 5 else 'i'), data[:8 * cnt])
            v = [r[i] / r[i + 1] if r[i + 1] else 0 for i in range(0, len(r), 2)]
        else:
            v = data
        tags[tag] = v
    return tags


def load_dng(path):
    """CHDK DNG (12-bit packed, uncompressed) -> (raw H x W uint16, (wb_r, wb_b))"""
    with open(path, 'rb') as f:
        end = '<' if f.read(2) == b'II' else '>'
        f.read(2)
        ifd0 = _ifd(f, struct.unpack(end + 'I', f.read(4))[0], end)
        sub = _ifd(f, ifd0[0x14A][0], end)
        w, h = sub[0x100][0], sub[0x101][0]
        f.seek(sub[0x111][0])
        b = np.frombuffer(f.read(w * h * 3 // 2), dtype=np.uint8).astype(np.uint16).reshape(-1, 3)
    px = np.empty(b.shape[0] * 2, np.uint16)
    px[0::2] = (b[:, 0] << 4) | (b[:, 1] >> 4)
    px[1::2] = ((b[:, 1] & 15) << 8) | b[:, 2]
    n = ifd0[0xC628]
    return px.reshape(h, w), (n[1] / n[0], n[1] / n[2])


def pack_chdk(img):
    """12-bit RAW (H x W) -> CHDK in-memory packing (lut3d_pack4 order)"""
    p = img.reshape(-1, 4).astype(np.uint16)
    out = np.empty((p.shape[0], 6), np.uint8)
    out[:, 0] = ((p[:, 0] << 4) & 0xF0) | ((p[:, 1] >> 8) & 0xF)
    out[:, 1] = (p[:, 0] >> 4) & 0xFF
    out[:, 2] = (p[:, 2] >> 4) & 0xFF
    out[:, 3] = p[:, 1] & 0xFF
    out[:, 4] = p[:, 3] & 0xFF
    out[:, 5] = ((p[:, 2] << 4) & 0xF0) | ((p[:, 3] >> 8) & 0xF)
    return out.tobytes()


def unpack_chdk(data):
    a = np.frombuffer(data, dtype=np.uint8).astype(np.uint16).reshape(-1, 6)
    p = np.empty((a.shape[0], 4), np.uint16)
    p[:, 0] = (a[:, 1] << 4) | (a[:, 0] >> 4)
    p[:, 1] = ((a[:, 0] & 15) << 8) | a[:, 3]
    p[:, 2] = (a[:, 2] << 4) | (a[:, 5] >> 4)
    p[:, 3] = ((a[:, 5] & 15) << 8) | a[:, 4]
    return p.reshape(H, W)


def fill_zeros(a):
    """zeroed photosites (the firmware's defect map, filled in when it makes
    the JPEG) -> mean of the same-colour neighbours 2 px left and right"""
    z = a == 0
    if not z.any():
        return a
    a = a.astype(np.float64)
    left, right = np.roll(a, 2, axis=1), np.roll(a, -2, axis=1)
    nb = np.where((left > 0) & (right > 0), (left + right) / 2, np.maximum(left, right))
    a[z] = nb[z]
    return a


def light_wb(raw, black=c.DEFAULT_BLACK, white=c.DEFAULT_WHITE, step=16):
    """scene light as the WB that makes it grey (R/G, B/G * 1000, ints), or
    (0, 0): exactly lut3d_light_wb (modules/lut3d_core.h), keep them together.
    Mean colour of the brightest 30% (by G) of every 8th block in x and y,
    without blocks that have a clipped, zero or black photosite."""
    y1, y2, x1, x2 = AREA
    rng = white - black
    if rng < 64:
        return 0, 0
    inv = (64 << 16) // rng
    hi = black + ((rng * 15) >> 4)
    ys, xs = np.arange(y1, y2 - 1, step), np.arange(x1, x2 - 1, step)
    p = raw.astype(np.int64)
    g1, b, r, g2 = (p[np.ix_(ys + dy, xs + dx)].ravel() for dy, dx in ((0, 0), (0, 1), (1, 0), (1, 1)))
    bad = np.zeros(g1.shape, bool)
    for v in (g1, b, r, g2):
        bad |= (v == 0) | (v >= hi)
    g = ((g1 + g2) >> 1) - black
    r, b = r - black, b - black
    ok = ~bad & (g >= 16) & (r > 0) & (b > 0)
    if ok.sum() < 64:
        return 0, 0
    g, r, b = g[ok], r[ok], b[ok]
    bins = np.minimum((g * inv) >> 16, 63)
    hist = np.bincount(bins, minlength=64)
    n, thr, acc = len(g), 63, hist[63]
    while thr > 0 and acc * 10 < n * 3:
        thr -= 1
        acc += hist[thr]
    sel = bins >= thr
    sr, sg, sb = (int(v[sel].sum()) for v in (r, g, b))
    while sg >= 1 << 22 or sr >= 1 << 22 or sb >= 1 << 22:
        sr, sg, sb = sr >> 1, sg >> 1, sb >> 1
    if not sr or not sb:
        return 0, 0
    return (sg * 1000 + sr // 2) // sr, (sg * 1000 + sb // 2) // sb


def cam_rgb(raw):
    """RAW -> half-resolution camera RGB of the active area, 0..1 of the range, no WB"""
    y1, y2, x1, x2 = AREA
    a = fill_zeros(raw[y1:y2, x1:x2]).astype(np.float64) - BLACK
    return np.stack([a[1::2, 0::2], (a[0::2, 0::2] + a[1::2, 1::2]) / 2, a[0::2, 1::2]], -1) / RNG


def srgb_decode(e):
    return np.where(e <= 0.04045, e / 12.92, ((e + 0.055) / 1.055) ** 2.4)


def oklab(e):
    """sRGB-encoded (..., 3) -> OKLab"""
    lin = srgb_decode(np.clip(e, 0, 1))
    lms = np.cbrt(lin @ np.array([[0.4122214708, 0.5363325363, 0.0514459929],
                                  [0.2119034982, 0.6806995451, 0.1073969566],
                                  [0.0883024619, 0.2817188376, 0.6299787005]]).T)
    return lms @ np.array([[0.2104542553, 0.7936177850, -0.0040720468],
                           [1.9779984951, -2.4285922050, 0.4505937099],
                           [0.0259040371, 0.7827717662, -0.8086757660]]).T


def canon_jpeg(cam, wb):
    """camera RGB (0..1, no WB) -> the camera's JPEG (0..1) by the cube2l3d model"""
    lin = (cam * np.array([wb[0], 1.0, wb[1]])) @ np.array(c.CANON_MATRIX).T
    tl, tv = np.array(c.CANON_TONE_LOG2), np.array(c.CANON_TONE)
    t = np.interp(np.log2(np.maximum(lin, 1e-12)), tl, tv)
    lo, hi = lin <= c.TONE_X0, lin >= c.TONE_X1
    t[lo] = lin[lo] * tv[0] / c.TONE_X0
    t[hi] = tv[-1] + (lin[hi] - c.TONE_X1) * c.TONE_TOP_SLOPE
    y = t @ [0.299, 0.587, 0.114]
    cb, cr = (t[..., 2] - y) / 1.772, (t[..., 0] - y) / 1.402
    g_tab = np.array(c.CANON_SAT_GAIN)
    h = (np.degrees(np.arctan2(cr, cb)) + 180.0) / 15.0
    i = h.astype(int) % len(g_tab)
    g = g_tab[i] + (h - np.floor(h)) * (g_tab[(i + 1) % len(g_tab)] - g_tab[i])
    r, b = y + 1.402 * cr * g, y + 1.772 * cb * g
    e = np.stack([r, (y - 0.299 * r - 0.114 * b) / 0.587, b], -1)
    s = np.clip((cam.max(-1) - c.CANON_HL[0]) / (c.CANON_HL[1] - c.CANON_HL[0]), 0, 1)
    w = s * s * (3 - 2 * s)
    return np.clip(e + w[..., None] * (1 - e), 0, 1)


def apply_cube(cube, img):
    """a cube2l3d.Cube applied to an image (trilinear, like phone/PC apps)"""
    n = cube.size
    t = np.array(cube.table).reshape(n, n, n, 3)
    lo, hi = np.array(cube.dmin), np.array(cube.dmax)
    x = np.clip((img - lo) / (hi - lo), 0, 1) * (n - 1)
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


def pairs(folder):
    """(number, DNG path, JPEG path) for every CRW_nnnn.DNG with an IMG_nnnn.JPG in folder"""
    out = []
    for name in sorted(os.listdir(folder)):
        if name.upper().startswith('CRW_') and name.upper().endswith('.DNG'):
            n = name[4:8]
            for j in ('IMG_%s.JPG' % n, 'IMG_%s.jpg' % n):
                if os.path.exists(os.path.join(folder, j)):
                    out.append((n, os.path.join(folder, name), os.path.join(folder, j)))
                    break
    return out
