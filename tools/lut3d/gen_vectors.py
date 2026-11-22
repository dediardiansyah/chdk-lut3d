#!/usr/bin/env python3
"""
gen_vectors.py - reference vectors for test_core.c.

Each line: r g b  ir ig ib  mr mg mb
  r g b       camera RAW sample, black subtracted (DN)
  ir ig ib    expected delta from floating point tetrahedral interpolation
              of the same 17^3 grid and the same shaper coordinates the .L3D
              file holds (checks the fixed point camera code)
  mr mg mb    expected delta from the full colour model in cube2l3d.py
              (shows how well a 17^3 grid approximates the look)

    python3 gen_vectors.py --builtin mono MONO.TXT
"""
import argparse
import random
import sys

import cube2l3d as c

N = c.N
WHITE = c.DEFAULT_WHITE
FADE_TAB = [int(round((31 - f) * 256 / 31.0)) for f in range(32)]   # = lut3d_fade_tab


def knee_span(black):
    knee = black + (((WHITE - black) * c.KNEE_256) >> 8)
    return knee, WHITE - knee


def fade_level(raw, black):
    """5-bit fade level of a runtime shaper entry (lut3d_build_runtime)"""
    knee, span = knee_span(black)
    f = 2 * (raw >> 1) + 1 - knee
    return 0 if f <= 0 else min((f * 31 + span // 2) // span, 31)


def model_delta(apply, rgb, rng, black):
    cam = [v / rng for v in rgb]
    out = apply(cam)
    d = [(out[i] - cam[i]) * rng for i in range(3)]
    knee, span = knee_span(black)
    m = max(rgb) + black
    if m > knee:
        f = max(0.0, 1.0 - (m - knee) / float(span))
        d = [x * f for x in d]
    return d


def interp_delta(deltas, shaper, rgb, black):
    """what the camera computes for WB scale 1, in floating point"""
    co = [shaper[(v + black) >> c.SHAPER_SHIFT] for v in rgb]     # (cell << 8) | fraction
    idx = [x >> 8 for x in co]
    f = [((x & 255) >> 1) / 128.0 for x in co]                       # 7-bit fraction at runtime
    order = sorted(range(3), key=lambda a: -f[a])       # walk c000 -> c111
    weights = [1.0 - f[order[0]], f[order[0]] - f[order[1]], f[order[1]] - f[order[2]], f[order[2]]]
    pos = list(idx)
    out = [0.0, 0.0, 0.0]
    for step in range(4):
        if step:
            pos[order[step - 1]] += 1
        base = 3 * ((pos[2] * N + pos[1]) * N + pos[0])
        for k in range(3):
            out[k] += weights[step] * deltas[base + k]
    fl = fade_level(max(rgb) + black, black)          # highest photosite of the block
    if fl:
        out = [float(fscale(int(round(x)), FADE_TAB[fl])) for x in out]
    return out


def fscale(d, sc):
    """lut3d_fscale: fade scaling with symmetric rounding"""
    return (d * sc + 128) >> 8 if d >= 0 else -((-d * sc + 128) >> 8)


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
    p.add_argument('output')
    p.add_argument('--builtin', required=True, choices=['identity', 'swap-rb', 'mono'])
    p.add_argument('--wb', default='daylight', choices=sorted(c.WB_PRESETS))
    p.add_argument('--wb-mult', metavar='R,B', help='WB multipliers R/G,B/G instead of --wb')
    p.add_argument('--count', type=int, default=3000)
    p.add_argument('--seed', type=int, default=1)
    a = p.parse_args(argv)

    black = c.DEFAULT_BLACK
    rng = float(c.DEFAULT_WHITE - black)
    mult = tuple(float(v) for v in a.wb_mult.split(',')) if a.wb_mult else None
    # render 'linear': the vectors model the module's highlight fade, which
    # 'canon' files switch off
    apply = c.make_apply(c.builtin_look(a.builtin), a.wb, mult=mult, render='linear')
    deltas = c.node_deltas(apply, rng)
    shaper = c.build_shaper(rng, black)
    rnd = random.Random(a.seed)
    with open(a.output, 'w') as f:
        for _ in range(a.count):
            # perceptual distribution: plenty of shadows and highlights
            rgb = [int(rnd.random() ** c.GAMMA * rng) for _ in range(3)]
            i = interp_delta(deltas, shaper, rgb, black)
            m = model_delta(apply, rgb, rng, black)
            f.write('%d %d %d %.3f %.3f %.3f %.3f %.3f %.3f\n' % tuple(rgb + i + m))
    return 0


if __name__ == '__main__':
    sys.exit(main())
