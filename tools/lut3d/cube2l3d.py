#!/usr/bin/env python3
"""
cube2l3d.py - convert a .cube 3D LUT into the .L3D format used by the CHDK
lut3d.flt module (Canon IXUS 105 / PowerShot SD1300 IS, 12-bit RAW).

Pure Python 3, no extra packages, so it also runs on a phone (e.g. Pydroid).

The module applies the LUT to the RAW buffer *before* the camera makes the
JPEG. RAW data is linear and not white balanced, while a .cube is made for
finished photos (white-balanced, tone-curved sRGB). This tool wraps the .cube
so the module can use it directly on RAW (default, --render canon):

    raw (camera RGB, linear)
      -> the JPEG the camera would make of it: white balance, Canon colour
         matrix, Canon tone curve, Canon saturation (measured on the IXUS 105,
         see CANON_MATRIX), clipped to 0..1 like the JPEG
      -> .cube
      -> the inverse of the same Canon rendering -> raw

so the camera's JPEG shows what the .cube gives on a phone or PC photo:
Canon's processing, which runs after the module, is taken into account.
Clipped highlights get the look as well (a look that darkens white also
darkens blown highlights); the file tells the camera not to fade the look out
near clipping. --render linear gives the v0.2 conversion (DNG colour matrix
and plain sRGB curve, Canon's processing comes on top), whose files keep the
highlight fade.

The camera module reads the white balance the camera uses for each shot and
rescales from the reference multipliers in the file, so the LUT follows any
camera WB setting (Auto included) and neutral stays neutral. With --render
canon the reference is 1/1: the grid is white balanced, grey lies on its
diagonal, which makes the 17^3 grid about a third more accurate (skin, sky,
foliage); --wb / --wb-mult / --wb-dng then only give the WB assumed when the
highlight blend needs the RAW level. With --render linear they pick the
reference the grid is built around. The defaults are fine.

An identity .cube gives a bit-exact identity, and a black & white look really
gives grey for every colour.

Output format "L3D2" (see modules/lut3d_core.h): a 17^3 grid of RAW deltas
(out - in) covering up to 2x the RAW range, a 1D shaper, the reference WB and
flags. Files in the older "L3D1" format (v0.1) must be converted again.

Set My Colors off on the camera (the measured rendering is the one with
My Colors off and contrast/saturation/sharpness at 0).

Examples
    python3 cube2l3d.py look.cube LOOK.L3D
    python3 cube2l3d.py look.cube LOOKB.L3D --ev 0.5
    python3 cube2l3d.py --builtin identity IDENTITY.L3D
    python3 cube2l3d.py --builtin swap-rb SWAPRB.L3D
"""
import argparse
import json
import math
import os
import random
import struct
import sys

# ---------------------------------------------------------------- constants

FORMAT = b'L3D2'
FORMAT3 = b'L3D3'     # several cubes, one per camera WB (base profiles)
MAX_TABLES = 8        # cubes in a version 3 file (LUT3D_MAX_TABLES)
N = 17                # grid points per axis (fixed by the camera module)
SHAPER_LEN = 4096     # shaper index = raw >> SHAPER_SHIFT (raw including black,
SHAPER_SHIFT = 1      # up to 2x the range: the camera scales raw by its WB)
DELTA_SHIFT = 2       # cube deltas are stored in DN * 4
UNREACHABLE_FADE = 0.25  # RAW beyond 0..white (fraction of the range) over which a look's change fades out
DELTA_MAX = (32767 - (1 << (DELTA_SHIFT - 1))) / (1 << DELTA_SHIFT)   # largest delta a file holds, DN
GAMMA = 2.2           # grid spacing over 0..100% of the range (perceptual)
TOP_NODES = (1.4, 2.0)  # the last two grid points, as a fraction of the range
KNEE_256 = 243        # the camera fades the look out from 243/256 (95%) of the
                      # range to the white level (highlight protection) ...
FLAG_NO_FADE = 1      # ... unless this header flag is set: the file maps clipped
                      # highlights itself (render 'canon')
# linear sRGB luminance weights, normalised to sum to exactly 1 (an error of
# 1e-7 would be amplified by the gamut expansion in make_apply)
LUMA = tuple(w / (0.2126729 + 0.7151522 + 0.0721750) for w in (0.2126729, 0.7151522, 0.0721750))

# IXUS 105 defaults (platform/ixus105_sd1300/platform_camera.h)
DEFAULT_BLACK = 127
DEFAULT_WHITE = 4095
# DNG ColorMatrix1 (XYZ -> camera), illuminant: Daylight
CAM_COLORMATRIX1 = [
    [14052, -5229, -1156],
    [-1325,  9420,  2252],
    [-498,   1957,  4116],
]

# linear sRGB (D65) -> XYZ
XYZ_FROM_SRGB = [
    [0.4124564, 0.3575761, 0.1804375],
    [0.2126729, 0.7151522, 0.0721750],
    [0.0193339, 0.1191920, 0.9503041],
]

# Canon WB multipliers (R/G, B/G) measured on the IXUS 105 for a WB preset,
# from the AsShotNeutral tag of a CHDK DNG shot with that preset
# (cube2l3d.py --wb-dng FILE prints them). Used instead of the estimate from
# the colour matrix below when present.
CANON_WB = {
    # average of the camera WB reported with WB = Daylight (3 shots)
    'daylight': (1.483, 1.745),
}

# Canon JPEG rendering of the IXUS 105 (firmware 1.00d, My Colors off,
# contrast/saturation/sharpness 0), measured from 17 DNG + JPEG pairs shot
# with the LUT off (WB Daylight, ISO 100, -1/0/+1 EV, daylight scenes):
#   JPEG = sat(tone(CANON_MATRIX . (WB * raw)))
# Median error of this model on the measured pairs: 0.6 (OKLab x 100,
# about 1 = just visible). Measure again with canon/fit_canon.py.
# white-balanced camera RGB (1.0 = sensor white) -> linear RGB; rows sum to 1
CANON_MATRIX = [
    [  1.11536,  -0.39932,   0.28396],
    [ -0.29602,   1.52720,  -0.23117],
    [ -0.01367,  -0.56500,   1.57868],
]
# rows renormalised to sum to exactly 1 (grey must stay grey through the inverse)
CANON_MATRIX = [[v / sum(r) for v in r] for r in CANON_MATRIX]
# tone curve: linear value 2**CANON_TONE_LOG2[i] -> JPEG code CANON_TONE[i] (0..1),
# applied to each channel; every 1/4 stop from 2**-12 to 2**1 (above 1.0 the
# measured slope is extended, the camera clips there anyway)
CANON_TONE_LOG2 = [-12.0 + 0.25 * i for i in range(53)]
CANON_TONE = [
    0.00156, 0.00186, 0.00221, 0.00262, 0.00312, 0.00371, 0.00441,
    0.00524, 0.00623, 0.00741, 0.00880, 0.01046, 0.01243, 0.01479,
    0.01699, 0.02060, 0.02533, 0.02919, 0.03306, 0.03893, 0.04737,
    0.05664, 0.06583, 0.07659, 0.09004, 0.10763, 0.12620, 0.14664,
    0.16920, 0.19458, 0.22280, 0.25496, 0.29130, 0.33029, 0.37208,
    0.41818, 0.46487, 0.50941, 0.55830, 0.61274, 0.67045, 0.72854,
    0.78381, 0.82971, 0.87166, 0.91582, 0.95360, 0.98054, 1.00033,
    1.02743, 1.05942, 1.09774, 1.14299,
]
# highlights: as the highest RAW channel (0..1 of the range) goes from
# CANON_HL[0] to CANON_HL[1], the colour is blended to white (smoothstep);
# blown highlights are always pure white in the JPEG
CANON_HL = (0.68, 0.98)
# saturation: Cb/Cr (BT.601, on JPEG codes) multiplied by a gain that depends
# on the Cb/Cr hue angle, every 15 degrees from -180. Hues -25..85 (blue to
# magenta) had no saturated samples and use the average gain.
CANON_SAT_GAIN = [
    1.1962, 1.1876, 1.1963, 1.2262, 1.2738, 1.3291, 1.3779, 1.4058,
    1.4019, 1.3621, 1.2904, 1.2152, 1.2402, 1.2402, 1.2402, 1.2402,
    1.2402, 1.1091, 1.0846, 1.1466, 1.1945, 1.2205, 1.2244, 1.2125,
]

# white balance presets: CIE xy chromaticity of the light
WB_PRESETS = {
    'daylight':    (0.3324, 0.3474),   # D55, Canon "Daylight"
    'cloudy':      (0.3217, 0.3378),   # D60-ish
    'shade':       (0.2990, 0.3149),   # D75
    'd65':         (0.3127, 0.3290),
    'tungsten':    (0.4476, 0.4074),   # illuminant A
    'fluorescent': (0.3721, 0.3751),   # F2
}

# --------------------------------------------------------------- tiny linalg

def matmul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)] for i in range(3)]


def matvec(m, v):
    return [m[0][0]*v[0] + m[0][1]*v[1] + m[0][2]*v[2],
            m[1][0]*v[0] + m[1][1]*v[1] + m[1][2]*v[2],
            m[2][0]*v[0] + m[2][1]*v[1] + m[2][2]*v[2]]


def inv3(m):
    a, b, c = m[0]
    d, e, f = m[1]
    g, h, i = m[2]
    det = a*(e*i - f*h) - b*(d*i - f*g) + c*(d*h - e*g)
    if abs(det) < 1e-12:
        raise ValueError('singular matrix')
    return [[(e*i - f*h)/det, (c*h - b*i)/det, (b*f - c*e)/det],
            [(f*g - d*i)/det, (a*i - c*g)/det, (c*d - a*f)/det],
            [(d*h - e*g)/det, (b*g - a*h)/det, (a*e - b*d)/det]]

# ------------------------------------------------------------- colour model

def srgb_encode(x):
    if x <= 0.0031308:
        return 12.92 * x
    return 1.055 * x ** (1 / 2.4) - 0.055


def srgb_decode(y):
    if y <= 0.04045:
        return y / 12.92
    return ((y + 0.055) / 1.055) ** 2.4


class ColourModel:
    """camera raw RGB (0..1 of white-black, no WB)  <->  linear sRGB"""

    def __init__(self, wb='daylight', ev=0.0, mult=None):
        cm = [[v / 10000.0 for v in row] for row in CAM_COLORMATRIX1]
        cam_from_srgb = matmul(cm, XYZ_FROM_SRGB)
        # normalise rows so sRGB white -> camera (1,1,1) after white balance
        sums = [sum(r) for r in cam_from_srgb]
        self.cam_from_srgb_n = [[v / s for v in r] for r, s in zip(cam_from_srgb, sums)]
        self.srgb_from_cam_n = inv3(self.cam_from_srgb_n)

        if not mult and wb in CANON_WB:
            mult = CANON_WB[wb]
        if mult:
            r_mult, b_mult = mult
        else:
            x, y = WB_PRESETS[wb]
            xyz_white = [x / y, 1.0, (1 - x - y) / y]
            cam_white = matvec(cm, xyz_white)
            r_mult, b_mult = cam_white[1] / cam_white[0], cam_white[1] / cam_white[2]
        # WB multipliers relative to green: a neutral surface under this light
        # becomes camera (g,g,g), which the normalised matrix maps to sRGB grey.
        # Rounded to 1/1000 because that is what the .L3D header stores (the
        # camera module rescales from these to the WB of each shot).
        self.wbscale = [round(r_mult * 1000) / 1000.0, 1.0, round(b_mult * 1000) / 1000.0]
        self.exposure = 2.0 ** ev

    def cam_to_srgb(self, cam):
        wb = [cam[i] * self.wbscale[i] * self.exposure for i in range(3)]
        return matvec(self.srgb_from_cam_n, wb)

    def srgb_to_cam(self, rgb):
        wb = matvec(self.cam_from_srgb_n, rgb)
        return [wb[i] / (self.wbscale[i] * self.exposure) for i in range(3)]


TONE_STEP = 0.25                                  # stops between CANON_TONE points
TONE_X0 = 2.0 ** CANON_TONE_LOG2[0]
TONE_X1 = 2.0 ** CANON_TONE_LOG2[-1]
TONE_TOP_SLOPE = (CANON_TONE[-1] - CANON_TONE[-2]) / (TONE_X1 - 2.0 ** CANON_TONE_LOG2[-2])


def canon_tone(x):
    """linear (1.0 = sensor white) -> JPEG code 0..1, extended beyond both
    ends (odd and linear below the table, linear above) so it is invertible"""
    if x <= TONE_X0:
        return x * CANON_TONE[0] / TONE_X0
    if x >= TONE_X1:
        return CANON_TONE[-1] + (x - TONE_X1) * TONE_TOP_SLOPE
    t = (math.log2(x) - CANON_TONE_LOG2[0]) / TONE_STEP
    i = min(int(t), len(CANON_TONE) - 2)
    return CANON_TONE[i] + (t - i) * (CANON_TONE[i + 1] - CANON_TONE[i])


def canon_tone_inv(y):
    if y <= CANON_TONE[0]:
        return y * TONE_X0 / CANON_TONE[0]
    if y >= CANON_TONE[-1]:
        return TONE_X1 + (y - CANON_TONE[-1]) / TONE_TOP_SLOPE
    lo, hi = 0, len(CANON_TONE) - 1                # CANON_TONE[lo] <= y < CANON_TONE[hi]
    while hi - lo > 1:
        mid = (lo + hi) // 2
        if CANON_TONE[mid] <= y:
            lo = mid
        else:
            hi = mid
    t = (y - CANON_TONE[lo]) / (CANON_TONE[hi] - CANON_TONE[lo])
    return 2.0 ** (CANON_TONE_LOG2[lo] + t * TONE_STEP)


def canon_sat(e, inverse=False):
    """Canon's saturation step on JPEG codes: Cb/Cr times a hue dependent gain.
    The gain keeps the hue, so dividing by it again is the exact inverse."""
    y = 0.299 * e[0] + 0.587 * e[1] + 0.114 * e[2]
    cb, cr = (e[2] - y) / 1.772, (e[0] - y) / 1.402
    if cb == 0.0 and cr == 0.0:
        return list(e)
    t = (math.degrees(math.atan2(cr, cb)) + 180.0) / 15.0
    i = int(t) % len(CANON_SAT_GAIN)
    f = t - int(t)
    g = CANON_SAT_GAIN[i] + f * (CANON_SAT_GAIN[(i + 1) % len(CANON_SAT_GAIN)] - CANON_SAT_GAIN[i])
    if inverse:
        g = 1.0 / g
    cb, cr = cb * g, cr * g
    r, b = y + 1.402 * cr, y + 1.772 * cb
    return [r, (y - 0.299 * r - 0.114 * b) / 0.587, b]


class CanonRender:
    """camera raw RGB (0..1 of white-black, no WB)  <->  the JPEG the camera
    makes of it (codes 0..1, not clipped), see CANON_MATRIX.
    jpeg_to_cam inverts cam_to_jpeg(cam, highlight=False) exactly;
    shown_to_cam also undoes the highlight blend."""

    def __init__(self, wb='daylight', ev=0.0, mult=None):
        ref = ColourModel(wb, ev, mult)            # same reference WB and exposure
        self.wbscale = ref.wbscale
        self.exposure = ref.exposure
        self.inv = inv3(CANON_MATRIX)

    def cam_to_jpeg(self, cam, highlight=True):
        lin = matvec(CANON_MATRIX, [cam[i] * self.wbscale[i] * self.exposure for i in range(3)])
        e = canon_sat([canon_tone(v) for v in lin])
        return self.highlight(e, cam) if highlight else e

    def blend(self, cam):
        """weight of the blend to white, from the highest RAW channel"""
        t = (max(cam) * self.exposure - CANON_HL[0]) / (CANON_HL[1] - CANON_HL[0])
        if t <= 0.0:
            return 0.0
        return 1.0 if t >= 1.0 else t * t * (3.0 - 2.0 * t)

    def highlight(self, e, cam):
        w = self.blend(cam)
        return [v + w * (1.0 - v) for v in e] if w else e

    def jpeg_to_cam(self, e):
        lin = matvec(self.inv, [canon_tone_inv(v) for v in canon_sat(e, inverse=True)])
        return [lin[i] / (self.wbscale[i] * self.exposure) for i in range(3)]

    def shown_to_cam(self, shown, keep=(None, None, None)):
        """RAW that the camera shows as `shown`, highlight blend included.
        keep[i] (not None): use that unblended JPEG value for channel i.
        The blend weight w of the answer satisfies w = blend(RAW of
        (shown - w) / (1 - w)); that function of w falls from >= 0 to 0, so
        the root is found by bisection (only near highlights)."""
        def unblend(w):
            return [keep[i] if keep[i] is not None else (shown[i] - w) / (1.0 - w) for i in range(3)]
        if self.blend(self.jpeg_to_cam(unblend(0.0))) == 0.0:
            return self.jpeg_to_cam(unblend(0.0))
        # w above the lowest blended channel makes that channel negative and
        # the inverse runs off (a bright yellow came back as RAW far out of
        # range: red spots, or the look dropped); stop the search there
        lo = 0.0
        hi = min([0.999] + [shown[i] for i in range(3) if keep[i] is None])
        if hi <= 0.0:
            return self.jpeg_to_cam(unblend(0.0))
        if self.blend(self.jpeg_to_cam(unblend(hi))) >= hi:
            return self.jpeg_to_cam(unblend(hi))       # (nearly) blown: as white as it gets
        for _ in range(40):
            mid = 0.5 * (lo + hi)
            if self.blend(self.jpeg_to_cam(unblend(mid))) > mid:
                lo = mid
            else:
                hi = mid
        return self.jpeg_to_cam(unblend(0.5 * (lo + hi)))

# ------------------------------------------------------------------ .cube IO

class Cube:
    def __init__(self, size, table, dmin=(0.0, 0.0, 0.0), dmax=(1.0, 1.0, 1.0), title=''):
        self.size = size
        self.table = table          # list of (r,g,b), r index fastest
        self.dmin = dmin
        self.dmax = dmax
        self.title = title

    @classmethod
    def load(cls, path):
        size = None
        dmin, dmax = (0.0, 0.0, 0.0), (1.0, 1.0, 1.0)
        title = ''
        table = []
        def numbers(fields, n, lineno):
            try:
                v = tuple(float(x) for x in fields[:n])
            except ValueError:
                v = ()
            if len(v) != n or not all(math.isfinite(x) for x in v):
                raise ValueError('%s:%d: expected %d numbers' % (path, lineno, n))
            return v

        with open(path, 'r', encoding='utf-8-sig', errors='replace') as f:   # -sig: skip a BOM
            for lineno, line in enumerate(f, 1):
                line = line.strip()
                if not line or line.startswith('#'):
                    continue
                fields = line.split()
                key = fields[0].upper()
                if key == 'TITLE':
                    title = line[5:].strip().strip('"')
                elif key == 'LUT_3D_SIZE':
                    size = int(numbers(fields[1:], 1, lineno)[0])
                elif key == 'LUT_1D_SIZE':
                    raise ValueError('%s: 1D LUTs and 1D + 3D files are not supported' % path)
                elif key == 'DOMAIN_MIN':
                    dmin = numbers(fields[1:], 3, lineno)
                elif key == 'DOMAIN_MAX':
                    dmax = numbers(fields[1:], 3, lineno)
                elif key in ('LUT_3D_INPUT_RANGE', 'LUT_1D_INPUT_RANGE'):
                    lo, hi = numbers(fields[1:], 2, lineno)
                    dmin, dmax = (lo, lo, lo), (hi, hi, hi)
                elif key[0].isdigit() or key[0] in '-+.':
                    table.append(numbers(fields, 3, lineno))
                # other keywords are ignored
        if size is None:
            raise ValueError('%s: missing LUT_3D_SIZE' % path)
        if size < 2:
            raise ValueError('%s: LUT_3D_SIZE must be at least 2' % path)
        if len(table) != size ** 3:
            raise ValueError('%s: expected %d entries, found %d' % (path, size ** 3, len(table)))
        if not all(lo < hi for lo, hi in zip(dmin, dmax)):
            raise ValueError('%s: DOMAIN_MIN must be below DOMAIN_MAX' % path)
        return cls(size, table, dmin, dmax, title)

    def lookup(self, rgb):
        """trilinear interpolation, input/output in the cube's encoded domain"""
        n = self.size
        idx = []
        frac = []
        for c in range(3):
            v = (rgb[c] - self.dmin[c]) / (self.dmax[c] - self.dmin[c])
            v = min(max(v, 0.0), 1.0) * (n - 1)
            i = min(int(v), n - 2)
            idx.append(i)
            frac.append(v - i)
        r0, g0, b0 = idx
        fr, fg, fb = frac
        t = self.table
        out = [0.0, 0.0, 0.0]
        for db in (0, 1):
            wb = fb if db else 1 - fb
            for dg in (0, 1):
                wg = fg if dg else 1 - fg
                for dr in (0, 1):
                    w = wb * wg * (fr if dr else 1 - fr)
                    if w == 0.0:
                        continue
                    e = t[(b0 + db) * n * n + (g0 + dg) * n + (r0 + dr)]
                    out[0] += w * e[0]
                    out[1] += w * e[1]
                    out[2] += w * e[2]
        return out


def builtin_look(name):
    """returns f(rgb_encoded) -> rgb_encoded"""
    if name == 'identity':
        return lambda c: list(c)
    if name == 'swap-rb':
        return lambda c: [c[2], c[1], c[0]]
    if name == 'mono':
        return lambda c: [0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]] * 3
    raise ValueError('unknown builtin look: %s' % name)

# --------------------------------------------------------------- L3D writer

def s16(v):
    return max(-32768, min(32767, int(round(v))))


NG = N - 1 - len(TOP_NODES)     # grid index of 100% of the range (14)


def node_value(k, rng):
    """grid index 0..N-1 -> raw - black (DN)"""
    if k > NG:
        return TOP_NODES[k - NG - 1] * rng
    return (k / NG) ** GAMMA * rng


def raw_to_coord(v, rng):
    """raw - black (DN) -> grid coordinate 0..N-1 (inverse of node_value)"""
    v = max(v, 0.0)
    if v <= rng:
        return NG * (v / rng) ** (1.0 / GAMMA)
    lo = 1.0
    for k, top in enumerate(TOP_NODES):
        if v <= top * rng:
            return NG + k + (v - lo * rng) / ((top - lo) * rng)
        lo = top
    return float(N - 1)


def coord_to_raw(x, rng):
    """grid coordinate 0..N-1 -> raw - black (DN), the inverse of raw_to_coord"""
    if x <= NG:
        return (x / NG) ** GAMMA * rng
    lo = 1.0
    for k, top in enumerate(TOP_NODES):
        if x <= NG + k + 1:
            return (lo + (x - NG - k) * (top - lo)) * rng
        lo = top
    return TOP_NODES[-1] * rng


def luma(rgb):
    return LUMA[0] * rgb[0] + LUMA[1] * rgb[1] + LUMA[2] * rgb[2]


RENDERS = ('canon', 'linear')


def make_apply(look, wb='daylight', ev=0.0, mult=None, render='canon'):
    """f(grid point) -> grid point with the look. Grid units: RAW 0..1 of
    white - black, times the reference WB of the file (canon: the shot's WB).

    render 'canon' (default): the look sees what the camera's JPEG would show
    (CanonRender, clipped to 0..1), like a phone or PC app. The result goes
    back to the RAW the camera shows as that result (shown_to_cam: tone
    curve, saturation and highlight blend undone). Blown highlights get the
    look's white; the file asks the module not to fade (FLAG_NO_FADE).
    Unchanged channels keep their value, so identity is exact and mono is
    grey for every colour.

    render 'linear' (v0.2): the look sees the RAW through the DNG colour
    matrix and the plain sRGB curve; Canon's rendering comes on top.
    Out-of-gamut or above-white colours are pulled into the gamut (scaled to
    white, desaturated by k towards grey of the same luminance), the look is
    applied, and the result is expanded back by the same k and scale.

    ev: the look sees the photo [ev] brighter and the result goes back as the
    RAW the camera (at its own exposure) shows as that result, so the JPEG
    comes out [ev] brighter, as with --profile."""
    if render == 'canon':
        # White-balanced grid (header WB 1/1): grey lies on the diagonal, where
        # interpolation is most accurate. wb / mult only give the WB assumed to
        # turn a grid point into a RAW level for the highlight blend.
        r = CanonRender(wb, ev, mult)               # what the look sees
        r0 = CanonRender(wb, 0.0, mult) if ev else r    # what the camera shows
        w = r.wbscale

        def apply(g):
            cam = [g[i] / w[i] for i in range(3)]
            e0 = r.cam_to_jpeg(cam, highlight=False)
            e = r.highlight(e0, cam)
            s_in = [min(max(v, 0.0), 1.0) for v in e]                   # what the JPEG shows
            out = [min(max(v, 0.0), 1.0) for v in look(s_in)]
            same = [abs(out[i] - s_in[i]) < 1e-5 for i in range(3)]      # .cube values are rounded
            if all(same) and not ev:
                return list(g)
            # an unchanged channel outside 0..1, also at the camera's exposure, keeps its value (stays clipped)
            e00 = r0.cam_to_jpeg(cam, highlight=False) if ev else e0
            e_cam = r0.highlight(e00, cam) if ev else e
            keep = [e00[i] if same[i] and not 0.0 < e[i] < 1.0 and not 0.0 < e_cam[i] < 1.0 else None
                    for i in range(3)]
            res = r0.shown_to_cam(out, keep)
            # photosites only go from 0 to white: where the look asks for
            # RAW beyond that (bright saturated colours, mostly where the
            # highlight blend starts), it cannot be reached and the inverted
            # model runs off (deltas of 10^4..10^5 DN, red spots on a bright
            # yellow lid); fade the change out
            over = max(max(-res[i], res[i] - max(1.0, cam[i])) for i in range(3))
            if over > 0.0:
                k = max(0.0, 1.0 - over / UNREACHABLE_FADE)
                res = [cam[i] + k * (res[i] - cam[i]) for i in range(3)]
            return [res[i] * w[i] for i in range(3)]

        return apply
    if render != 'linear':
        raise ValueError('unknown render: %s' % render)
    model = ColourModel(wb, ev, mult)               # what the look sees
    model0 = ColourModel(wb, 0.0, mult)             # back at the camera's exposure

    def look_lin(rgb):
        out = look([srgb_encode(v) for v in rgb])
        return [srgb_decode(min(max(v, 0.0), 1.0)) for v in out]

    def apply(cam):
        s = model.cam_to_srgb(cam)
        y = luma(s)
        # colours at or below black luminance (possible for camera colours
        # outside the spectral locus): lift by a grey offset first, take it
        # off again at the end
        lift = max(0.0, 1e-4 - y)
        s = [v + lift for v in s]
        y += lift
        scale = max(1.0, y / 0.999)
        s1 = [v / scale for v in s]
        y1 = y / scale
        k = 1.0
        for v in s1:
            if v < 0.0:
                k = min(k, y1 / (y1 - v))
            elif v > 1.0:
                k = min(k, (1.0 - y1) / (v - y1))
        s_in = [min(max(y1 + k * (v - y1), 0.0), 1.0) for v in s1]
        out = look_lin(s_in)
        yo = luma(out)
        s2 = [scale * (yo + (o - yo) / k) - lift for o in out]
        return model0.srgb_to_cam(s2)

    return apply


# ---------------------------------------------------- base profile

# A base profile (--profile, made by tools/lut3d/canon/fit_profile.py) is the rendering every look sits
# on: white balance at a colour temperature per preset (Auto: from the scene light), a calibrated colour
# matrix to linear sRGB, then this tone curve (DNG standard rendering: 0.5% black point + ACR3 curve +
# sRGB): linear signal (1 = sensor clipping) -> JPEG code, linear in between.
BASE_TONE_X = (
    0.0, 0.00447377, 0.00562972, 0.00693005, 0.00845483, 0.0101489, 0.0119757, 0.0139375,
    0.0160434, 0.0183007, 0.0207354, 0.0233475, 0.026157, 0.0291725, 0.0324151, 0.0358953,
    0.0396198, 0.0435907, 0.0478145, 0.0522928, 0.0570317, 0.0620364, 0.0673051, 0.0728474,
    0.0786638, 0.0847557, 0.0911265, 0.0977851, 0.104727, 0.111959, 0.119482, 0.127302,
    0.135419, 0.143916, 0.152839, 0.162204, 0.172038, 0.182359, 0.193196, 0.204576,
    0.216533, 0.229102, 0.242319, 0.256236, 0.270901, 0.286378, 0.302731, 0.320042,
    0.338408, 0.357942, 0.37877, 0.401039, 0.424916, 0.450615, 0.478396, 0.50859,
    0.541637, 0.578114, 0.618833, 0.665032, 0.718653, 0.783274, 0.866899, 1.0)
BASE_TONE_Y = (
    0.00000, 0.00404, 0.01016, 0.02088, 0.03643, 0.05152, 0.06608, 0.08087,
    0.09623, 0.11218, 0.12888, 0.14616, 0.16397, 0.18225, 0.20094, 0.21993,
    0.23908, 0.25836, 0.27778, 0.29733, 0.31703, 0.33686, 0.35683, 0.37692,
    0.39716, 0.41753, 0.43803, 0.45866, 0.47943, 0.50034, 0.52113, 0.54134,
    0.56096, 0.58016, 0.59900, 0.61748, 0.63558, 0.65330, 0.67063, 0.68758,
    0.70414, 0.72031, 0.73609, 0.75149, 0.76651, 0.78115, 0.79544, 0.80939,
    0.82303, 0.83638, 0.84945, 0.86226, 0.87481, 0.88712, 0.89920, 0.91105,
    0.92269, 0.93413, 0.94537, 0.95644, 0.96734, 0.97813, 0.98889, 1.00000)


def base_tone(x):
    if x <= 0.0:
        return 0.0
    if x >= 1.0:
        return 1.0
    lo, hi = 0, len(BASE_TONE_X) - 1
    while hi - lo > 1:
        mid = (lo + hi) // 2
        if BASE_TONE_X[mid] < x:
            lo = mid
        else:
            hi = mid
    x0, x1 = BASE_TONE_X[lo], BASE_TONE_X[hi]
    return BASE_TONE_Y[lo] + (BASE_TONE_Y[hi] - BASE_TONE_Y[lo]) * (x - x0) / (x1 - x0)


def kelvin_to_xyz(t):
    """Planckian locus (Kim et al.) -> XYZ with Y = 1"""
    if t <= 4000:
        x = -0.2661239e9 / t ** 3 - 0.2343589e6 / t ** 2 + 0.8776956e3 / t + 0.179910
    else:
        x = -3.0258469e9 / t ** 3 + 2.1070379e6 / t ** 2 + 0.2226347e3 / t + 0.240390
    if t <= 2222:
        y = -1.1063814 * x ** 3 - 1.34811020 * x ** 2 + 2.18555832 * x - 0.20219683
    elif t <= 4000:
        y = -0.9549476 * x ** 3 - 1.37418593 * x ** 2 + 2.09137015 * x - 0.16748867
    else:
        y = 3.0817580 * x ** 3 - 5.87338670 * x ** 2 + 3.75112997 * x - 0.37001483
    return [x / y, 1.0, (1 - x - y) / y]


MIRED_REF = 1e6 / 5200.0      # the calibration's reference temperature (Daylight)


def camera_neutral(kelvin, corr=(1.0, 1.0), tint=1.0, slope=(0.0, 0.0)):
    """the camera RAW (G = 1) the base profile renders as grey at [kelvin]: the response to white light
    of that temperature (CAM_COLORMATRIX1, one matrix, so only right near daylight), times a calibration
    [corr] (R, B) that changes with the temperature as exp([slope] * (mired - MIRED_REF)), and an
    off-locus [tint] factor on R and B (< 1: greener light)"""
    cw = matvec([[v / 10000.0 for v in row] for row in CAM_COLORMATRIX1], kelvin_to_xyz(kelvin))
    dm = 1e6 / kelvin - MIRED_REF
    return [cw[0] / cw[1] * corr[0] * math.exp(slope[0] * dm) * tint, 1.0,
            cw[2] / cw[1] * corr[1] * math.exp(slope[1] * dm) * tint]


class BaseRender:
    """camera RAW (0..1, no WB) -> the base profile's picture: white balance that makes [neutral] grey,
    the calibrated [matrix] to linear sRGB, exposure [ev], the base tone curve"""

    def __init__(self, matrix, neutral, ev=0.0):
        self.matrix = matrix
        self.gains = [2.0 ** ev / v for v in neutral]

    def render(self, cam):
        lin = matvec(self.matrix, [cam[i] * self.gains[i] for i in range(3)])
        return [base_tone(v) for v in lin]


def make_apply_base(look, render, shot_mult, ev=0.0):
    """f(grid point) -> grid point for one cube of a base-profile file: the look sees the base profile's
    picture ([render]) of the RAW exposed by [ev], and the result goes back as the RAW the camera shows
    as that result (so the JPEG comes out [ev] brighter), for a shot taken with WB [shot_mult] (grid:
    white balanced with it)."""
    r = CanonRender(mult=shot_mult)
    w = r.wbscale
    k_ev = 2.0 ** ev

    def apply(g):
        cam = [g[i] / w[i] for i in range(3)]
        s_in = [min(max(v, 0.0), 1.0) for v in render.render([v * k_ev for v in cam])]
        out = [min(max(v, 0.0), 1.0) for v in look(s_in)]
        # a channel the camera already shows clipped, that should stay clipped, keeps its RAW
        e0 = r.cam_to_jpeg(cam, highlight=False)
        keep = [e0[i] if (out[i] >= 1.0 and e0[i] >= 1.0) or (out[i] <= 0.0 and e0[i] <= 0.0) else None
                for i in range(3)]
        res = r.shown_to_cam(out, keep)
        over = max(max(-res[i], res[i] - max(1.0, cam[i])) for i in range(3))
        if over > 0.0:                          # unreachable: fade out (see make_apply)
            k = max(0.0, 1.0 - over / UNREACHABLE_FADE)
            res = [cam[i] + k * (res[i] - cam[i]) for i in range(3)]
        return [res[i] * w[i] for i in range(3)]

    return apply


# anchor sets of a version 3 file: the camera's WB setting (LUT3D_SET_* in lut3d_core.h)
SETS = {'daylight': 0, 'auto': 1, 'cloudy': 2, 'tungsten': 3, 'fluorescent': 4}


def load_profile(path):
    """Base profile (JSON, from canon/fit_profile.py):
      {"model": "base", "camera_matrix": 3x3, "camera_neutral": [R, B], "camera_neutral_mired": [R, B],
       "ev": 0,
       "presets": {"daylight": {"kelvin": 5200, "wb": [R/G, B/G]}, "cloudy": {"kelvin": 6000}, ...},
       "auto": {"mired": [a, b], "tint": t, "lights": [B/R, ...],
                "camera_wb": [[a, b], [a, b]], "light_wb": [[a, b], [a, b]]}}
    camera_neutral, camera_neutral_mired: the white point calibration of camera_neutral (corr, slope).
    preset_tint (optional, default 1): the off-locus tint of every preset (camera_neutral [tint]; < 1
    removes green), the same for all presets.
    presets: the colour temperature per WB setting; "wb" the camera's own multipliers for it
    (the module's grid is white balanced with the shot's multipliers, so the cube must assume the same;
    scaled from Daylight's by the temperature's physical neutral when missing). auto: the Auto white balance
    as 1e6 / K = a + b ln(B/R) of the scene light, plus an off-locus tint factor; one cube per light in
    "lights"; the camera's Auto WB and the light estimate's R/G, B/G as exp(a + b ln(B/R)).
    Returns ([(set, light (R/G, B/G), shot WB, BaseRender), ...], default index)."""
    with open(path) as f:
        p = json.load(f)
    try:
        if not isinstance(p, dict) or not isinstance(p.get('presets'), dict) or \
                not isinstance(p.get('auto', {}), dict):
            raise ValueError('a base profile is a JSON object with a "presets" object')
        if p.get('model') != 'base':
            raise ValueError('model must be "base"')

        def pair(v, what):                  # R/G, B/G multipliers or light: what the anchors can hold
            v = tuple(float(x) for x in v)
            if len(v) != 2 or not all(0.2 <= x <= 8.0 for x in v):
                raise ValueError('%s must be two values within 0.2..8, got %s' % (what, list(v)))
            return v

        def kelvin(k, what):
            if not 1500.0 <= k <= 15000.0:
                raise ValueError('%s: %.0f K is outside 1500..15000 K' % (what, k))
            return k
        m = [[float(v) for v in row] for row in p['camera_matrix']]
        if len(m) != 3 or any(len(row) != 3 for row in m):
            raise ValueError('camera_matrix must be 3x3')
        corr = tuple(float(v) for v in p.get('camera_neutral', (1.0, 1.0)))
        slope = tuple(float(v) for v in p.get('camera_neutral_mired', (0.0, 0.0)))
        if len(corr) != 2 or len(slope) != 2:
            raise ValueError('camera_neutral and camera_neutral_mired need [R, B]')
        ev = float(p.get('ev', 0.0))
        ptint = float(p.get('preset_tint', 1.0))
        if not 0.5 < ptint < 2.0:
            raise ValueError('preset_tint must be within 0.5..2')
        presets = p['presets']
        day = presets['daylight']
        day_wb = pair(day['wb'], 'presets.daylight.wb')
        n_day = camera_neutral(kelvin(float(day['kelvin']), 'presets.daylight'))
        out = []
        for name, pr in presets.items():
            if name not in SETS or name == 'auto':
                raise ValueError('unknown preset "%s"' % name)
            k = kelvin(float(pr['kelvin']), 'presets.%s' % name)
            n = camera_neutral(k, corr, ptint, slope)
            if 'wb' in pr:
                wb = pair(pr['wb'], 'presets.%s.wb' % name)
            else:                               # the camera's preset: physical neutral, no calibration
                nk = camera_neutral(k)
                wb = pair((day_wb[0] * n_day[0] / nk[0], day_wb[1] * n_day[2] / nk[2]), 'presets.%s (derived wb)' % name)
            out.append((SETS[name], wb, wb, BaseRender(m, n, ev)))
        if 'auto' in p:
            au = p['auto']
            a, b = (float(v) for v in au['mired'])
            tint = float(au.get('tint', 1.0))
            if not 0.5 < tint < 2.0:
                raise ValueError('auto.tint must be within 0.5..2')
            cw = [[float(v) for v in row] for row in au['camera_wb']]
            lw = [[float(v) for v in row] for row in au['light_wb']]
            for q in au['lights']:
                lq = math.log(float(q))
                light = pair((math.exp(lw[0][0] + lw[0][1] * lq), math.exp(lw[1][0] + lw[1][1] * lq)),
                             'auto light at B/R %s' % q)
                wb = pair((math.exp(cw[0][0] + cw[0][1] * lq), math.exp(cw[1][0] + cw[1][1] * lq)),
                          'auto camera wb at B/R %s' % q)
                n = camera_neutral(kelvin(1e6 / (a + b * lq), 'auto at B/R %s' % q), corr, tint, slope)
                out.append((SETS['auto'], light, wb, BaseRender(m, n, ev)))
    except (KeyError, TypeError, ValueError, ZeroDivisionError, OverflowError, AttributeError) as e:
        raise ValueError('%s: bad base profile (%s)' % (path, e))

    def anchor_q(light):                        # lut3d_wb_q of the stored anchor (B/R, Q12, at most 65535)
        r, b = int(round(light[0] * 1000)), int(round(light[1] * 1000))
        return min(65535, (b * 4096 + r // 2) // r)
    out.sort(key=lambda a: (a[0], anchor_q(a[1])))
    if not out or out[0][0] != SETS['daylight'] or len(out) > MAX_TABLES:
        raise ValueError('%s: need the daylight preset and at most %d cubes' % (path, MAX_TABLES))
    if len(out) < 2:                            # the module reads a version 3 file only with 2 or more
        raise ValueError('%s: need at least two cubes (Daylight and another preset or Auto)' % path)
    for a, b in zip(out, out[1:]):                  # the module's lut3d_anchors_ok: B/R rising within a set
        if a[0] == b[0] and (a[0] != SETS['auto'] or anchor_q(b[1]) <= anchor_q(a[1])):
            raise ValueError('%s: two cubes for one WB setting and light (Auto lights need different B/R, '
                             'below 16)' % path)
    return out, 0


def build_l3d_profile(look, profile, ev=0.0, black=DEFAULT_BLACK, white=DEFAULT_WHITE, fit=True, report=None):
    """version 3 file: one cube per preset WB and per Auto WB light of a base profile
    (load_profile, make_apply_base)"""
    anchors, default = profile
    rng = white - black
    if not 0 <= black < white <= 0xFFFF or rng < 64:
        raise ValueError('need 0 <= black, white <= 65535 and white - black >= 64')
    shaper = build_shaper(float(rng), black)
    cubes, clamped = [], 0
    for si, light, wb, render in anchors:
        apply = make_apply_base(look, render, wb, ev)
        if fit:
            # skin weight where the look sees skin (RAW exposed by ev), as build_l3d
            deltas = fit_node_deltas(apply, float(rng), skin_coords(CanonRender(mult=wb, ev=ev), float(rng)))
        else:
            deltas = node_deltas(apply, float(rng))
        cube, c = build_cube(deltas)
        cubes.append(cube)
        clamped += c
    if report is not None:
        report['clamped'] = clamped
    header = FORMAT3 + struct.pack('<10H', N, FLAG_NO_FADE, SHAPER_LEN, DELTA_SHIFT, rng, black, 1000, 1000,
                                   len(anchors), default)
    data = b''.join(struct.pack('<4H', si, int(round(light[0] * 1000)), int(round(light[1] * 1000)), 0)
                    for si, light, _, _ in anchors)
    data += struct.pack('<%dH' % len(shaper), *shaper)
    for cube in cubes:
        data += struct.pack('<%dh' % len(cube), *cube)
    return header + data


def build_shaper(rng, black):
    """raw >> SHAPER_SHIFT (raw including black) -> (grid cell << 8) | 8-bit fraction"""
    top = (N - 1) * 256 - 1                  # cell N-2, fraction 255
    half = ((1 << SHAPER_SHIFT) - 1) / 2.0   # centre of each bucket
    return [min(int(round(raw_to_coord((i << SHAPER_SHIFT) + half - black, rng) * 256)), top)
            for i in range(SHAPER_LEN)]


def node_deltas(apply, rng):
    """float delta (out - in, DN) at every grid node, R index fastest"""
    nodes = [node_value(k, rng) for k in range(N)]
    out = []
    for b in range(N):
        for g in range(N):
            for r in range(N):
                cam = [nodes[r] / rng, nodes[g] / rng, nodes[b] / rng]
                res = apply(cam)
                out.extend((res[c] - cam[c]) * rng for c in range(3))
    return out


def tet_corners(x):
    """grid coordinates (floats) -> the 4 node indices and weights of the
    camera's tetrahedral interpolation (walk from the lower corner along the
    axes in order of decreasing fraction)"""
    i = [min(int(v), N - 2) for v in x]
    f = [x[k] - i[k] for k in range(3)]
    o = sorted(range(3), key=lambda a: -f[a])
    n = (i[2] * N + i[1]) * N + i[0]
    step = (1, N, N * N)
    n1 = n + step[o[0]]
    n2 = n1 + step[o[1]]
    return ((n, n1, n2, n2 + step[o[2]]),
            (1.0 - f[o[0]], f[o[0]] - f[o[1]], f[o[1]] - f[o[2]], f[o[2]]))


# skin tones as a JPEG shows them (OKLab): the node fit weights these extra,
# so the colour people look at first comes out closest to the .cube
SKIN_L, SKIN_C, SKIN_H = (0.25, 0.9), (0.03, 0.12), (35.0, 85.0)


def skin_coords(render, rng, count=6000, seed=2):
    """grid coordinates of skin tones for a render 'canon' file (white-balanced grid)"""
    rnd = random.Random(seed)
    out = []
    for _ in range(count):
        L = rnd.uniform(*SKIN_L)
        C = rnd.uniform(*SKIN_C)
        h = math.radians(rnd.uniform(*SKIN_H))
        a, b = C * math.cos(h), C * math.sin(h)
        l_ = (L + 0.3963377774 * a + 0.2158037573 * b) ** 3
        m_ = (L - 0.1055613458 * a - 0.0638541728 * b) ** 3
        s_ = (L - 0.0894841775 * a - 1.2914855480 * b) ** 3
        lin = (4.0767416621 * l_ - 3.3077115913 * m_ + 0.2309699292 * s_,
               -1.2684380046 * l_ + 2.6097574011 * m_ - 0.3413193965 * s_,
               -0.0041960863 * l_ - 0.7034186147 * m_ + 1.7076147010 * s_)
        if min(lin) <= 0.002 or max(lin) >= 0.95:
            continue
        cam = render.jpeg_to_cam([srgb_encode(v) for v in lin])
        g = [cam[k] * render.wbscale[k] for k in range(3)]       # grid units: white balanced
        if min(g) > 0.0 and max(g) < 0.6:
            out.append([raw_to_coord(v * rng, rng) for v in g])
    return out


def fit_node_deltas(apply, rng, extra=(), per_cell=8, iters=40, lam=1.0, seed=1):
    """node deltas that make the camera's interpolation closest to the look
    inside the cells, not only at the nodes: least squares over random points
    in every cell (plus `extra` points, e.g. skin tones), pulled towards the
    exact node values (lam; 1.0 keeps the rare extreme colours as good as
    exact nodes while colours a JPEG can show get closer: median error 0.2-0.4
    instead of 0.3-0.5, OKLab x 100, skin tones 0.2-0.3 instead of up to 1.5).
    Targets and exact values are limited to what the file holds (DELTA_MAX):
    otherwise the fit bends neighbouring nodes towards deltas that are cut
    off later (a warm film look: yellow patches in cream highlights). Solved per
    channel with conjugate gradients, starting from the exact values. An
    identity look stays exactly zero."""
    def limit(d):
        return max(-DELTA_MAX, min(DELTA_MAX, d))
    exact = [limit(v) for v in node_deltas(apply, rng)]
    rnd = random.Random(seed)
    pts = [[r + rnd.random(), g + rnd.random(), b + rnd.random()]
           for b in range(N - 1) for g in range(N - 1) for r in range(N - 1) for _ in range(per_cell)]
    pts += [list(p) for p in extra]
    corners, target = [], ([], [], [])
    for x in pts:
        raw = [coord_to_raw(v, rng) for v in x]
        res = apply([v / rng for v in raw])
        corners.append(tet_corners([raw_to_coord(v, rng) for v in raw]))
        for c in range(3):
            target[c].append(limit(res[c] * rng - raw[c]))
    if not any(exact) and not any(v for t in target for v in t):
        return exact
    m, lam2 = N ** 3, lam * lam
    out = []
    for c in range(3):
        x0 = exact[c::3]
        tc = target[c]

        def normal(x):                          # (A^T A + lam^2 I) x
            y = [lam2 * v for v in x]
            for (i0, i1, i2, i3), (w0, w1, w2, w3) in corners:
                v = w0 * x[i0] + w1 * x[i1] + w2 * x[i2] + w3 * x[i3]
                y[i0] += w0 * v
                y[i1] += w1 * v
                y[i2] += w2 * v
                y[i3] += w3 * v
            return y
        rhs = [lam2 * v for v in x0]            # A^T t + lam^2 exact
        for ((i0, i1, i2, i3), (w0, w1, w2, w3)), t in zip(corners, tc):
            rhs[i0] += w0 * t
            rhs[i1] += w1 * t
            rhs[i2] += w2 * t
            rhs[i3] += w3 * t
        x = list(x0)
        hx = normal(x)
        r = [rhs[k] - hx[k] for k in range(m)]
        p = list(r)
        rr = sum(v * v for v in r)
        for _ in range(iters):
            if rr < 1e-12:
                break
            hp = normal(p)
            a = rr / sum(p[k] * hp[k] for k in range(m))
            for k in range(m):
                x[k] += a * p[k]
                r[k] -= a * hp[k]
            rr2 = sum(v * v for v in r)
            beta = rr2 / rr
            p = [r[k] + beta * p[k] for k in range(m)]
            rr = rr2
        out.append(x)
    return [out[c][k] for k in range(m) for c in range(3)]


def build_cube(deltas):
    """node deltas in DN << DELTA_SHIFT, plus a rounding bias (the camera's
    weights sum to 128 and it shifts by 7 + DELTA_SHIFT: bias * 128 is half
    of that). Returns the values and how many had to be clamped to s16."""
    bias = 1 << (DELTA_SHIFT - 1)
    raw = [d * (1 << DELTA_SHIFT) + bias for d in deltas]
    return [s16(v) for v in raw], sum(1 for v in raw if not -32768 <= v <= 32767)


def build_l3d(look, wb='daylight', ev=0.0, black=DEFAULT_BLACK, white=DEFAULT_WHITE, mult=None, render='canon',
              fit=False, report=None):
    """fit (render canon): least-squares node values with skin tones weighted
    in (fit_node_deltas), for .cube looks; the default exact node values are
    kept for the built-in test looks. report (dict): gets 'clamped', the
    number of node deltas beyond what the file can hold (+-8191 DN)."""
    rng = white - black
    if not 0 <= black < white <= 0xFFFF or rng < 64:
        raise ValueError('need 0 <= black, white <= 65535 and white - black >= 64')
    model = ColourModel(wb, ev, mult)
    shaper = build_shaper(float(rng), black)
    apply = make_apply(look, wb, ev, mult, render)
    if fit and render == 'canon':
        deltas = fit_node_deltas(apply, float(rng), skin_coords(CanonRender(wb, ev, mult), float(rng)))
    else:
        deltas = node_deltas(apply, float(rng))
    cube, clamped = build_cube(deltas)
    if report is not None:
        report['clamped'] = clamped

    ref_r, ref_b = (int(round(model.wbscale[i] * 1000)) for i in (0, 2))
    if render == 'canon':
        ref_r = ref_b = 1000                    # white-balanced grid (see make_apply)
    flags = FLAG_NO_FADE if render == 'canon' else 0
    header = FORMAT + struct.pack('<8HI', N, flags, SHAPER_LEN, DELTA_SHIFT, rng, black, ref_r, ref_b, 0)
    data = struct.pack('<%dH' % len(shaper), *shaper)
    data += struct.pack('<%dh' % len(cube), *cube)
    return header + data


def wb_from_dng(path):
    """WB multipliers (R/G, B/G) from the AsShotNeutral tag of a DNG"""
    with open(path, 'rb') as f:
        order = f.read(2)
        if order not in (b'II', b'MM'):
            raise ValueError('%s: not a DNG/TIFF file' % path)
        end = '<' if order == b'II' else '>'
        f.read(2)
        f.seek(struct.unpack(end + 'I', f.read(4))[0])
        for _ in range(struct.unpack(end + 'H', f.read(2))[0]):
            tag, typ, cnt, val = struct.unpack(end + 'HHII', f.read(12))
            if tag == 0xC628 and typ == 5 and cnt == 3:
                f.seek(val)
                v = struct.unpack(end + '6I', f.read(24))
                if 0 in v:
                    raise ValueError('%s: AsShotNeutral is not set (camera WB was unknown)' % path)
                n = [v[i] / v[i + 1] for i in (0, 2, 4)]
                mult = (n[1] / n[0], n[1] / n[2])
                if not all(0.2 < m < 8 for m in mult):
                    raise ValueError('%s: implausible WB multipliers %.3f, %.3f' % (path, mult[0], mult[1]))
                return mult
    raise ValueError('%s: no AsShotNeutral tag' % path)


def main(argv=None):
    p = argparse.ArgumentParser(description='Convert .cube to CHDK .L3D (IXUS 105 / SD1300 IS)')
    p.add_argument('input', nargs='?', help='input .cube file')
    p.add_argument('output', nargs='?', help='output .L3D file (8.3 name, e.g. FILM1.L3D)')
    p.add_argument('--builtin', choices=['identity', 'swap-rb', 'mono'],
                   help='use a built-in test look instead of a .cube file')
    p.add_argument('--wb', default='daylight', choices=sorted(WB_PRESETS),
                   help='WB assumed (default: daylight). The camera adapts the LUT to the WB of '
                        'every shot; render canon uses this only for highlight levels')
    p.add_argument('--wb-mult', metavar='R,B',
                   help='WB multipliers R/G,B/G instead of a --wb preset (e.g. a DNG AsShotNeutral)')
    p.add_argument('--wb-dng', metavar='FILE',
                   help='take the WB from a CHDK DNG (alone: only print it)')
    p.add_argument('--ev', type=float, default=0.0,
                   help='exposure offset in EV applied before the look (default 0)')
    p.add_argument('--render', default='canon', choices=RENDERS,
                   help='what the look is applied to: canon = the JPEG the camera would make '
                        '(default, a .cube looks as on a phone/PC photo); linear = the v0.2 model '
                        '(plain sRGB of the RAW, Canon processing comes on top)')
    p.add_argument('--no-fit', action='store_true',
                   help='exact look values at the grid nodes instead of the least-squares fit '
                        '(render canon; the fit is more accurate between nodes and for skin)')
    p.add_argument('--profile', metavar='PROFILE.json',
                   help='apply the look on a base profile (white balance by colour temperature per WB '
                        'setting, colour matrix, tone curve; tools/lut3d/canon/base.json): a version 3 '
                        'file with one cube per WB setting and per light for Auto')
    p.add_argument('--black', type=int, default=DEFAULT_BLACK, help='RAW black level (default 127)')
    p.add_argument('--white', type=int, default=DEFAULT_WHITE, help='RAW white level (default 4095)')
    a = p.parse_args(argv)

    if a.profile and (a.wb != 'daylight' or a.wb_mult or a.wb_dng or a.render != 'canon'):
        p.error('--wb, --wb-mult, --wb-dng and --render do not apply with --profile '
                '(the profile sets the white balance and the rendering)')
    if a.input and not a.output and (a.builtin or a.wb_dng):
        a.input, a.output = None, a.input           # "--builtin X OUT", "--wb-dng D OUT"
    mult = None
    if a.wb_dng:
        try:
            mult = wb_from_dng(a.wb_dng)
        except (OSError, ValueError, struct.error) as e:
            p.error(str(e))
        print('%s: WB multipliers R/G %.3f  B/G %.3f' % (a.wb_dng, mult[0], mult[1]))
        if not a.builtin and not a.input and not a.output:
            return 0                                # only print the multipliers
    if a.wb_mult:
        try:
            mult = tuple(float(v) for v in a.wb_mult.split(','))
        except ValueError:
            mult = ()
        if len(mult) != 2 or not all(0.2 < v < 8 for v in mult):
            p.error('--wb-mult needs two multipliers like 1.6,1.8')
    if not math.isfinite(a.ev) or abs(a.ev) > 8:
        p.error('--ev must be within -8..8')
    if not 0 <= a.black < a.white <= 0xFFFF or a.white - a.black < 64:
        p.error('need 0 <= --black < --white <= 65535, white - black >= 64')
    if not a.output:
        p.error('need an output .L3D file')
    if a.builtin:
        look = builtin_look(a.builtin)
    elif a.input:
        try:
            look = Cube.load(a.input).lookup
        except (OSError, ValueError) as e:
            p.error(str(e))
    else:
        p.error('need an input .cube or --builtin')
    report = {}
    if a.profile:
        try:
            profile = load_profile(a.profile)
        except (OSError, ValueError) as e:
            p.error(str(e))
        data = build_l3d_profile(look, profile, a.ev, a.black, a.white, fit=not a.builtin and not a.no_fit,
                               report=report)
    else:
        data = build_l3d(look, a.wb, a.ev, a.black, a.white, mult, a.render,
                         fit=not a.builtin and not a.no_fit, report=report)
    with open(a.output, 'wb') as f:
        f.write(data)

    name, ext = os.path.splitext(os.path.basename(a.output))
    if len(name) > 8 or len(ext) > 4:
        print('note: CHDK file browser works best with 8.3 names, e.g. FILM1.L3D', file=sys.stderr)
    if report['clamped']:
        print('warning: %d node deltas exceed +-8191 DN and were clamped: the look asks for colours '
              'far outside what the camera can render' % report['clamped'], file=sys.stderr)
    if a.profile:
        names = {v: k for k, v in SETS.items()}
        print('%s: %d bytes, %d cubes: %s, ev %+.2f' % (a.output, len(data), len(profile[0]), ', '.join(
            names[si] + (' (light B/R %.2f)' % (light[1] / light[0]) if si == SETS['auto'] else '')
            for si, light, _, _ in profile[0]), a.ev))
        return 0
    wbs = ColourModel(a.wb, a.ev, mult).wbscale
    print('%s: %d bytes, WB R/G %.3f B/G %.3f, ev %+.2f, render %s' % (
        a.output, len(data), wbs[0], wbs[2], a.ev, a.render))
    return 0


if __name__ == '__main__':
    sys.exit(main())
