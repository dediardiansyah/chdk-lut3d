#!/usr/bin/env python3
"""Unit tests for cube2l3d.py:  python3 -m unittest test_cube2l3d"""
import contextlib
import io
import json
import math
import os
import struct
import tempfile
import unittest

import cube2l3d as c

N = c.N
CUBE_LEN = 3 * N ** 3
BLACK = c.DEFAULT_BLACK
RNG = c.DEFAULT_WHITE - BLACK
HDR = 24


def write_cube(path, size, fn, header=''):
    with open(path, 'w') as f:
        f.write('TITLE "test"\n# comment\n' + header)
        f.write('LUT_3D_SIZE %d\n' % size)
        for b in range(size):
            for g in range(size):
                for r in range(size):
                    v = fn((r / (size - 1), g / (size - 1), b / (size - 1)))
                    f.write('%.6f %.6f %.6f\n' % tuple(v))


def parse(d):
    shaper = struct.unpack('<%dH' % c.SHAPER_LEN, d[HDR:HDR + 2 * c.SHAPER_LEN])
    cube = struct.unpack('<%dh' % CUBE_LEN, d[HDR + 2 * c.SHAPER_LEN:])
    return shaper, cube


class Cube2L3D(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.identity = c.build_l3d(c.builtin_look('identity'))
        cls.swap = c.build_l3d(c.builtin_look('swap-rb'))

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()

    def tearDown(self):
        self.tmp.cleanup()

    def p(self, name):
        return os.path.join(self.tmp.name, name)

    def test_header(self):
        d = self.identity
        self.assertEqual(d[:4], b'L3D2')
        fields = struct.unpack('<8HI', d[4:HDR])
        self.assertEqual(fields[:6], (N, c.FLAG_NO_FADE, c.SHAPER_LEN, c.DELTA_SHIFT, RNG, BLACK))
        self.assertEqual(fields[6:], (1000, 1000, 0))                  # white-balanced grid
        self.assertEqual(len(d), HDR + 2 * (c.SHAPER_LEN + CUBE_LEN))
        lin = c.build_l3d(c.builtin_look('identity'), render='linear')
        self.assertEqual(struct.unpack('<H', lin[6:8])[0], 0)          # v0.2 files keep the fade
        m = c.ColourModel('daylight')
        self.assertEqual(struct.unpack('<2H', lin[16:20]), (round(m.wbscale[0] * 1000), round(m.wbscale[2] * 1000)))

    def test_wb_mult(self):
        out = self.p('W.L3D')
        self.assertEqual(c.main(['--builtin', 'mono', '--render', 'linear', '--wb-mult', '1.6,1.76', out]), 0)
        with open(out, 'rb') as f:
            d = f.read()
        self.assertEqual(struct.unpack('<2H', d[16:20]), (1600, 1760))
        with self.assertRaises(SystemExit):
            c.main(['--builtin', 'mono', '--wb-mult', '1.6', out])

    def test_identity_is_all_zero_deltas(self):
        _, cube = parse(self.identity)
        self.assertEqual(set(cube), {1 << (c.DELTA_SHIFT - 1)})   # only the rounding bias

    def test_identity_cube_matches_builtin(self):
        for size in (2, 17):
            write_cube(self.p('id.cube'), size, lambda v: v)
            look = c.Cube.load(self.p('id.cube')).lookup
            self.assertEqual(c.build_l3d(look), self.identity)

    def test_swap_cube_matches_builtin(self):
        write_cube(self.p('swap.cube'), 2, lambda v: (v[2], v[1], v[0]))
        look = c.Cube.load(self.p('swap.cube')).lookup
        self.assertEqual(c.build_l3d(look), self.swap)

    def test_grid_covers_twice_the_range(self):
        self.assertAlmostEqual(c.node_value(c.NG, RNG), RNG)
        self.assertAlmostEqual(c.node_value(N - 1, RNG), 2.0 * RNG)
        bias = 1 << (c.DELTA_SHIFT - 1)
        # no baked fade: the top nodes carry deltas (v0.2 swap; canon: a look
        # that darkens white also darkens blown highlights)
        for data in (c.build_l3d(c.builtin_look('swap-rb'), render='linear'),
                     c.build_l3d(lambda v: [0.8 * x for x in v])):
            _, cube = parse(data)
            top = [cube[3 * ((b * N + g) * N + r):3 * ((b * N + g) * N + r) + 3]
                   for b in range(N) for g in range(N) for r in range(N) if max(r, g, b) == N - 1]
            self.assertTrue(any(t != (bias, bias, bias) for t in top))

    def test_shaper(self):
        shaper, _ = parse(self.identity)
        self.assertEqual(list(shaper), sorted(shaper))                 # monotonic
        self.assertEqual(shaper[(BLACK - 1) >> c.SHAPER_SHIFT], 0)            # below black
        self.assertEqual(shaper[(RNG + BLACK) >> c.SHAPER_SHIFT], c.NG * 256)  # 100%
        self.assertEqual(shaper[-1], (N - 1) * 256 - 1)                       # 2x, top
        self.assertTrue(all((v >> 8) <= N - 2 for v in shaper))
    def test_mono_is_grey_for_every_node(self):
        # every grid node must come out neutral grey, including out-of-gamut
        # colours such as saturated purple: in the RAW for the linear render,
        # in the camera's JPEG (Canon model, clipped) for the canon render
        nodes = [c.node_value(k, RNG) / RNG for k in range(N)]
        model = c.ColourModel('daylight')
        canon = c.CanonRender('daylight')
        for render in c.RENDERS:
            deltas = c.node_deltas(c.make_apply(c.builtin_look('mono'), render=render), float(RNG))
            worst = 0.0
            for b in range(N):
                for g in range(N):
                    for r in range(N):
                        i = 3 * ((b * N + g) * N + r)
                        out = [(nodes[r], nodes[g], nodes[b])[k] + deltas[i + k] / RNG for k in range(3)]
                        if render == 'linear':
                            s = model.cam_to_srgb(out)
                        else:                                   # grid units: white balanced RAW
                            s = [min(max(v, 0.0), 1.0) for v in
                                 canon.cam_to_jpeg([out[k] / canon.wbscale[k] for k in range(3)])]
                        if c.luma(s) > 1e-6:
                            worst = max(worst, (max(s) - min(s)) / c.luma(s))
            self.assertLess(worst, 1e-6, render)

    def test_out_of_gamut_purple(self):
        model = c.ColourModel('daylight')
        purple = model.srgb_to_cam([0.30, -0.04, 0.65])       # outside sRGB
        bright = model.srgb_to_cam([1.4, 0.9, 1.2])            # above white
        s = model.cam_to_srgb(c.make_apply(c.builtin_look('mono'), render='linear')(purple))
        self.assertAlmostEqual(max(s) - min(s), 0.0, places=9)
        w = c.CanonRender('daylight').wbscale
        for render in c.RENDERS:
            for col in (purple, bright):
                if render == 'canon':                          # grid units: white balanced
                    col = [col[k] * w[k] for k in range(3)]
                same = c.make_apply(c.builtin_look('identity'), render=render)(col)
                for a, b in zip(same, col):
                    self.assertAlmostEqual(a, b, places=10)

    def test_canon_tone_is_invertible(self):
        prev = -1e9
        for k in range(-400, 400):
            x = k / 200.0 if abs(k) < 50 else 2.0 ** (k / 40.0) * (1 if k > 0 else -1)
            y = c.canon_tone(x)
            self.assertAlmostEqual(c.canon_tone_inv(y), x, delta=1e-9 * max(1.0, abs(x)))
        for k in range(1, 3000):
            y = c.canon_tone(k / 1000.0)
            self.assertGreater(y, prev)                                # strictly increasing
            prev = y
        self.assertAlmostEqual(c.canon_tone(1.0), 1.0, delta=0.01)     # sensor white ~ JPEG 255

    def test_canon_sat_is_invertible(self):
        rnd = __import__('random').Random(3)
        for _ in range(500):
            e = [rnd.uniform(-0.2, 1.2) for _ in range(3)]
            back = c.canon_sat(c.canon_sat(e), inverse=True)
            for a, b in zip(back, e):
                self.assertAlmostEqual(a, b, places=12)
        self.assertEqual(c.canon_sat([0.4, 0.4, 0.4]), [0.4, 0.4, 0.4])

    def test_canon_darkening_look_reaches_clipped_highlights(self):
        # a look that darkens white must also darken blown highlights
        canon = c.CanonRender('daylight')
        w = canon.wbscale
        apply = c.make_apply(lambda v: [0.8 * x for x in v])
        for cam in ([1.0, 1.0, 1.0], [0.75, 1.0, 0.62], [1.0, 0.9, 0.7]):
            shown = [min(max(v, 0.0), 1.0) for v in canon.cam_to_jpeg(cam)]
            out = apply([cam[k] * w[k] for k in range(3)])               # grid units: white balanced
            for v, s in zip(canon.cam_to_jpeg([out[k] / w[k] for k in range(3)]), shown):
                self.assertAlmostEqual(v, 0.8 * s, places=9)
        self.assertEqual([min(v, 1.0) for v in canon.cam_to_jpeg([1.0, 1.0, 1.0])], [1.0] * 3)  # blown = white

    def test_canon_highlight_blend_is_undone(self):
        # colours between 68% and 98% of the range are blended to white by the
        # camera; a slight look there must come out as the look, not paler
        canon = c.CanonRender('daylight')
        w = canon.wbscale
        looks = (lambda v: [v[0] + 0.01, v[1], v[2] - 0.01],
                 lambda v: [0.99 * v[0], v[1], v[2]],
                 lambda v: [round(x * 31) / 31.0 for x in v])         # a 32-point identity
        for look in looks:
            apply = c.make_apply(look)
            for cam in ([0.58, 0.73, 0.15], [0.8 / w[0], 0.8, 0.8 / w[2]], [0.3, 0.86, 0.4]):
                shown = [min(max(v, 0.0), 1.0) for v in canon.cam_to_jpeg(cam)]
                want = [min(max(v, 0.0), 1.0) for v in look(shown)]
                out = apply([cam[k] * w[k] for k in range(3)])
                got = [min(max(v, 0.0), 1.0) for v in canon.cam_to_jpeg([out[k] / w[k] for k in range(3)])]
                for a, b in zip(got, want):
                    self.assertAlmostEqual(a, b, delta=1e-6)

    def test_coord_to_raw_inverts_raw_to_coord(self):
        for k in range(161):
            x = k / 10.0
            self.assertAlmostEqual(c.raw_to_coord(c.coord_to_raw(x, RNG), RNG), x, places=9)

    def test_tet_corners_match_gen_vectors(self):
        # same corners and weights as gen_vectors.interp_delta, whose walk
        # test_core.c checks against the camera code
        import gen_vectors as gv
        rnd = __import__('random').Random(4)
        deltas = [rnd.uniform(-500, 500) for _ in range(CUBE_LEN)]
        shaper = c.build_shaper(float(RNG), BLACK)
        for _ in range(300):
            rgb = [rnd.randrange(0, int(RNG * 0.9)) for _ in range(3)]    # below the highlight fade
            want = gv.interp_delta(deltas, shaper, rgb, BLACK)
            co = [shaper[(v + BLACK) >> c.SHAPER_SHIFT] for v in rgb]
            x = [(v >> 8) + ((v & 255) >> 1) / 128.0 for v in co]
            idx, w = c.tet_corners(x)
            got = [sum(wk * deltas[3 * n + ch] for n, wk in zip(idx, w)) for ch in range(3)]
            for a, b in zip(got, want):
                self.assertAlmostEqual(a, b, places=6)

    def test_fit_identity_is_zero_and_fit_is_closer(self):
        apply = c.make_apply(c.builtin_look('identity'))
        self.assertEqual(set(c.fit_node_deltas(apply, float(RNG), per_cell=1, iters=5)), {0.0})
        # a strongly curved look: inside the cells the fitted grid is closer to
        # the look, both limited to what a file holds (the camera's view)
        look = lambda v: [x ** 2.5 for x in v[:2]] + [0.6 * v[2] ** 0.5]
        apply = c.make_apply(look)
        lim = lambda d: max(-c.DELTA_MAX, min(c.DELTA_MAX, d))
        exact = [lim(d) for d in c.node_deltas(apply, float(RNG))]
        fitted = [lim(d) for d in c.fit_node_deltas(apply, float(RNG))]
        rnd = __import__('random').Random(6)
        err = [0.0, 0.0]
        for _ in range(3000):                       # independent points over the whole range
            x = [rnd.uniform(0, c.NG) for _ in range(3)]
            raw = [c.coord_to_raw(v, RNG) for v in x]
            want = [lim(o * RNG - r) for o, r in zip(apply([r / RNG for r in raw]), raw)]
            idx, w = c.tet_corners(x)
            for k, d in enumerate((exact, fitted)):
                got = [sum(wk * d[3 * n + ch] for n, wk in zip(idx, w)) for ch in range(3)]
                err[k] += sum((a - b) ** 2 for a, b in zip(got, want))
        # (0.82: parts of this extreme look are out of the sensor's reach and fade out)
        self.assertLess(err[1], 0.85 * err[0])

    def test_skin_coords_are_skin_in_the_jpeg(self):
        canon = c.CanonRender('daylight')
        pts = c.skin_coords(canon, float(RNG), count=300)
        self.assertGreater(len(pts), 150)
        for x in pts[:50]:
            g = [c.coord_to_raw(v, RNG) / RNG for v in x]
            e = canon.cam_to_jpeg([g[k] / canon.wbscale[k] for k in range(3)])
            self.assertTrue(e[0] > e[1] > e[2] > 0.0)                   # warm: R > G > B

    def test_node_coord_roundtrip(self):
        for k in range(N):
            self.assertAlmostEqual(c.raw_to_coord(c.node_value(k, RNG), RNG), k, places=9)

    def test_domain(self):
        write_cube(self.p('dom.cube'), 2, lambda v: [x * 2 for x in v],
                   header='DOMAIN_MIN 0 0 0\nDOMAIN_MAX 2 2 2\n')
        cube = c.Cube.load(self.p('dom.cube'))
        self.assertEqual(cube.dmax, (2.0, 2.0, 2.0))
        out = cube.lookup((1.0, 0.5, 2.0))
        for a, b in zip(out, (1.0, 0.5, 2.0)):
            self.assertAlmostEqual(a, b)

    def test_bom_and_bad_values(self):
        path = self.p('bom.cube')
        with open(path, 'w', encoding='utf-8-sig') as f:
            f.write('LUT_3D_SIZE 2\n' + '0 0 0\n' * 8)
        self.assertEqual(c.Cube.load(path).size, 2)
        for body in ('LUT_3D_SIZE 2\n' + '0 0 0\n' * 7 + '-nan 0 0\n',
                     'DOMAIN_MAX 0 0 0\nLUT_3D_SIZE 2\n' + '0 0 0\n' * 8,
                     'DOMAIN_MIN 0\nLUT_3D_SIZE 2\n' + '0 0 0\n' * 8):
            with open(path, 'w') as f:
                f.write(body)
            with self.assertRaises(ValueError):
                c.Cube.load(path)

    def test_clamped_deltas_are_counted(self):
        report = {}
        c.build_l3d(lambda v: [0.0, 0.0, 1.0], render='linear', report=report)   # everything to blue
        self.assertGreater(report['clamped'], 0)
        c.build_l3d(c.builtin_look('identity'), report=report)
        self.assertEqual(report['clamped'], 0)

    def test_rejects_1d(self):
        with open(self.p('1d.cube'), 'w') as f:
            f.write('LUT_1D_SIZE 2\n0 0 0\n1 1 1\n')
        with self.assertRaises(ValueError):
            c.Cube.load(self.p('1d.cube'))

    def test_rejects_size_1(self):
        with open(self.p('s1.cube'), 'w') as f:
            f.write('LUT_3D_SIZE 1\n0.5 0.5 0.5\n')
        with self.assertRaises(ValueError):
            c.Cube.load(self.p('s1.cube'))

    def test_rejects_wrong_count(self):
        with open(self.p('bad.cube'), 'w') as f:
            f.write('LUT_3D_SIZE 2\n0 0 0\n1 1 1\n')
        with self.assertRaises(ValueError):
            c.Cube.load(self.p('bad.cube'))

    def test_wb_presets_keep_grey_neutral(self):
        for wb in c.WB_PRESETS:
            m = c.ColourModel(wb)
            cam = [0.2 / m.wbscale[0], 0.2, 0.2 / m.wbscale[2]]
            for v in m.cam_to_srgb(cam):
                self.assertAlmostEqual(v, 0.2, places=6)

    def test_wb_from_dng(self):
        # minimal little endian TIFF with AsShotNeutral = (0.62, 1.05, 0.5)
        path = self.p('T.DNG')
        ifd = struct.pack('<H', 1) + struct.pack('<HHII', 0xC628, 5, 3, 26) + struct.pack('<I', 0)
        data = b'II*\0' + struct.pack('<I', 8) + ifd + struct.pack('<6I', 620, 1000, 1050, 1000, 500, 1000)
        with open(path, 'wb') as f:
            f.write(data)
        r, b = c.wb_from_dng(path)
        self.assertAlmostEqual(r, 1.05 / 0.62)
        self.assertAlmostEqual(b, 1.05 / 0.5)
        out = self.p('D.L3D')
        self.assertEqual(c.main(['--builtin', 'mono', '--render', 'linear', '--wb-dng', path, out]), 0)
        with open(out, 'rb') as f:
            self.assertEqual(struct.unpack('<2H', f.read(24)[16:20]), (1694, 2100))

    def test_wb_from_dng_rejects_unset_wb(self):
        path = self.p('Z.DNG')
        ifd = struct.pack('<H', 1) + struct.pack('<HHII', 0xC628, 5, 3, 26) + struct.pack('<I', 0)
        with open(path, 'wb') as f:
            f.write(b'II*\0' + struct.pack('<I', 8) + ifd + struct.pack('<6I', 1000, 0, 1000, 0, 1000, 0))
        with self.assertRaises(ValueError):
            c.wb_from_dng(path)
        with self.assertRaises(SystemExit):
            c.main(['--builtin', 'mono', '--wb-dng', path, self.p('Z.L3D')])

    def test_cli(self):
        out = self.p('ID.L3D')
        self.assertEqual(c.main(['--builtin', 'identity', out]), 0)
        with open(out, 'rb') as f:
            self.assertEqual(f.read(), self.identity)

    def profile(self, **over):
        p = {'model': 'base', 'camera_matrix': [[1.5, -0.3, -0.2], [-0.1, 1.4, -0.3], [-0.1, -0.4, 1.5]],
             'camera_neutral': [1.07, 1.16], 'ev': 0.0,
             'presets': {'daylight': {'kelvin': 5200, 'wb': [1.46, 1.78]}, 'tungsten': {'kelvin': 3200}},
             'auto': {'mired': [165.0, 78.0], 'tint': 0.89, 'lights': [2.8, 1.25, 1.9],
                      'camera_wb': [[0.47, -0.35], [0.56, 0.39]], 'light_wb': [[0.48, -0.44], [0.48, 0.56]]}}
        p.update(over)
        p = {k: v for k, v in p.items() if v is not None}     # None: leave the key out
        path = self.p('P.json')
        with open(path, 'w') as f:
            json.dump(p, f)
        return path

    def test_base_tone(self):
        self.assertEqual(c.base_tone(0.0), 0.0)
        self.assertEqual(c.base_tone(1.0), 1.0)
        for x, y in zip(c.BASE_TONE_X, c.BASE_TONE_Y):
            self.assertAlmostEqual(c.base_tone(x), y, places=9)
        v = [c.base_tone(i / 1000.0) for i in range(1001)]
        self.assertTrue(all(b >= a for a, b in zip(v, v[1:])))
        self.assertTrue(0.6 < c.base_tone(0.18) < 0.7)          # 18% of clipping: brighter than plain sRGB (0.46)

    def test_camera_neutral(self):
        warm, cool = c.camera_neutral(3200), c.camera_neutral(6500)
        self.assertGreater(warm[0], cool[0])                  # warm light: more red, less blue in the RAW
        self.assertLess(warm[2], cool[2])
        t = c.camera_neutral(5200, (1.1, 0.9), 0.8)
        n = c.camera_neutral(5200)
        self.assertAlmostEqual(t[0], n[0] * 1.1 * 0.8)
        self.assertAlmostEqual(t[2], n[2] * 0.9 * 0.8)
        # the calibration changes with the temperature: none at the reference, exp(slope * mired) away
        s = (0.0025, -0.002)
        self.assertEqual(c.camera_neutral(5200, (1.1, 0.9), 1.0, s), c.camera_neutral(5200, (1.1, 0.9)))
        w, w0 = c.camera_neutral(3200, (1.1, 0.9), 1.0, s), c.camera_neutral(3200, (1.1, 0.9))
        dm = 1e6 / 3200 - 1e6 / 5200
        self.assertAlmostEqual(w[0], w0[0] * math.exp(0.0025 * dm))
        self.assertAlmostEqual(w[2], w0[2] * math.exp(-0.002 * dm))

    def test_profile_preset_tint(self):
        # every preset gets the tint (less green: smaller R and B in the neutral), Auto keeps its own
        flat = c.load_profile(self.profile())[0]
        tinted = c.load_profile(self.profile(preset_tint=0.889))[0]
        for a, b in zip(flat, tinted):
            self.assertEqual(a[:3], b[:3])
            if a[0] == c.SETS['auto']:
                self.assertEqual(a[3].gains, b[3].gains)
            else:
                self.assertAlmostEqual(b[3].gains[0], a[3].gains[0] / 0.889)
                self.assertAlmostEqual(b[3].gains[1], a[3].gains[1])
                self.assertAlmostEqual(b[3].gains[2], a[3].gains[2] / 0.889)
        with self.assertRaises(ValueError):
            c.load_profile(self.profile(preset_tint=0.2))

    def test_profile_slope(self):
        # the slope changes the warm presets' render, not the camera WB assumed for them (physical)
        flat = c.load_profile(self.profile())[0]
        sl = c.load_profile(self.profile(camera_neutral_mired=[0.0025, -0.002]))[0]
        for a, b in zip(flat, sl):
            self.assertEqual(a[:3], b[:3])
        t0, t1 = [a[3].gains for a in flat if a[0] == c.SETS['tungsten']][0], [a[3].gains for a in sl if a[0] == 3][0]
        self.assertLess(t1[0], t0[0])                                     # 3200 K: less red gain
        self.assertGreater(t1[2], t0[2])
        d0, d1 = flat[0][3].gains, sl[0][3].gains                         # daylight: unchanged
        for a, b in zip(d0, d1):
            self.assertAlmostEqual(a, b)
        with self.assertRaises(ValueError):
            c.load_profile(self.profile(camera_neutral_mired=[0.1]))

    def test_base_render_keeps_grey(self):
        m = [[1.5, -0.3, -0.2], [-0.1, 1.4, -0.3], [-0.1, -0.4, 1.5]]      # rows sum to 1
        n = c.camera_neutral(5200)
        out = c.BaseRender(m, n).render([0.18 * v for v in n])
        for v in out:
            self.assertAlmostEqual(v, c.base_tone(0.18), places=9)

    def test_profile_shows_the_base_render(self):
        # identity look: the RAW the module makes, shown by the camera, is the base render
        m = [[1.5, -0.3, -0.2], [-0.1, 1.4, -0.3], [-0.1, -0.4, 1.5]]
        render = c.BaseRender(m, c.camera_neutral(5200))
        wb = (1.46, 1.78)
        apply = c.make_apply_base(c.builtin_look('identity'), render, wb)
        r = c.CanonRender(mult=wb)
        for cam in ([0.10, 0.12, 0.05], [0.30, 0.25, 0.10], [0.05, 0.08, 0.10]):
            res = apply([cam[i] * r.wbscale[i] for i in range(3)])
            shown = r.cam_to_jpeg([res[i] / r.wbscale[i] for i in range(3)])
            for a, b in zip(shown, render.render(cam)):
                self.assertAlmostEqual(a, b, places=5)
        # --ev exposes before the look: the camera shows the base render of the brighter RAW
        apply = c.make_apply_base(c.builtin_look('identity'), render, wb, 1.0)
        for cam in ([0.10, 0.12, 0.05], [0.05, 0.08, 0.10]):
            res = apply([cam[i] * r.wbscale[i] for i in range(3)])
            shown = r.cam_to_jpeg([res[i] / r.wbscale[i] for i in range(3)])
            for a, b in zip(shown, render.render([2.0 * v for v in cam])):
                self.assertAlmostEqual(a, b, places=5)

    def test_profile_file_layout(self):
        out = self.p('M.L3D')
        self.assertEqual(c.main(['--builtin', 'identity', '--no-fit', '--profile', self.profile(), out]), 0)
        with open(out, 'rb') as f:
            data = f.read()
        self.assertEqual(data[:4], b'L3D3')
        n, flags, sl, ds, rng, black, wr, wb, k, dflt = struct.unpack('<10H', data[4:24])
        self.assertEqual((n, flags, sl, ds, wr, wb, k, dflt), (N, c.FLAG_NO_FADE, c.SHAPER_LEN, c.DELTA_SHIFT, 1000, 1000, 5, 0))
        anchors = [struct.unpack('<4H', data[24 + 8 * i:32 + 8 * i]) for i in range(5)]
        self.assertEqual([a[0] for a in anchors], [0, 1, 1, 1, 3])       # daylight, 3 x auto, tungsten
        q = [a[2] / a[1] for a in anchors[1:4]]
        self.assertTrue(q[0] < q[1] < q[2])                               # auto lights by B/R
        self.assertEqual(anchors[0][1:3], (1460, 1780))
        self.assertEqual(len(data), 24 + 8 * 5 + 2 * c.SHAPER_LEN + 5 * 2 * CUBE_LEN)
        self.assertEqual(data[64:64 + 2 * c.SHAPER_LEN], self.identity[24:24 + 2 * c.SHAPER_LEN])

    def test_profile_rejects(self):
        bad = ({'model': 'other'},
               {'presets': {'cloudy': {'kelvin': 6000}}},                 # no daylight
               {'auto': {'mired': [165.0, 78.0], 'lights': [1.2, 1.4, 1.6, 1.8, 2.0, 2.2, 2.4],
                         'camera_wb': [[0.47, -0.35], [0.56, 0.39]], 'light_wb': [[0.48, -0.44], [0.48, 0.56]]}},
               {'auto': {'mired': [165.0, 78.0], 'lights': [1.5, 1.5],
                         'camera_wb': [[0.47, -0.35], [0.56, 0.39]], 'light_wb': [[0.48, -0.44], [0.48, 0.56]]}},
               {'presets': {'daylight': {'kelvin': 5200, 'wb': [1.46, 1.78]}}, 'auto': None},   # one cube only
               {'presets': {'daylight': {'kelvin': 5200, 'wb': [1460, 1.78]}}},                 # typo in wb
               {'presets': {'daylight': {'kelvin': 5200, 'wb': [1.46, 1.78]}, 'shade': {'kelvin': 7000}}},
               {'presets': {'daylight': {'kelvin': 520, 'wb': [1.46, 1.78]}}},                  # kelvin typo
               {'camera_matrix': [[1.0, 0.0], [0.0, 1.0]]},
               {'auto': {'mired': [165.0, 78.0], 'lights': [1.25], 'camera_wb': [[0.47, -0.35], [0.56, 0.39]],
                         'light_wb': [[9.0, -0.44], [0.48, 0.56]]}})                         # light out of range
        for over in bad:
            with self.assertRaises(ValueError):
                c.load_profile(self.profile(**over))

    def test_profile_rejects_anchor_overflow(self):
        # two Auto lights with B/R above 16 are one anchor for the module (lut3d_wb_q stops at 65535)
        s = math.log(6 / 5) / math.log(2.0 / 1.5)
        au = {'mired': [165.0, 78.0], 'lights': [1.5, 2.0], 'camera_wb': [[0.47, -0.35], [0.56, 0.39]],
              'light_wb': [[math.log(0.25), 0.0], [math.log(5) - s * math.log(1.5), s]]}     # B/R 20 and 24
        with self.assertRaises(ValueError):
            c.load_profile(self.profile(auto=au))
        for bad in ('[1, 2]', '{"model": "base", "presets": []}'):                         # not objects
            path = self.p('B.json')
            with open(path, 'w') as f:
                f.write(bad)
            with self.assertRaises(ValueError):
                c.load_profile(path)

    def test_ev_brightens_without_profile(self):
        # --ev without --profile: the look sees the photo brighter and the JPEG comes out brighter (as with --profile)
        lin0 = c.make_apply(c.builtin_look('identity'), 'daylight', 0.0, None, 'linear')
        lin1 = c.make_apply(c.builtin_look('identity'), 'daylight', 1.0, None, 'linear')
        self.assertAlmostEqual(lin0([0.1, 0.1, 0.1])[1], 0.1, places=6)
        self.assertAlmostEqual(lin1([0.1, 0.1, 0.1])[1], 0.2, places=6)
        r = c.CanonRender('daylight')
        g = [0.05 * w for w in r.wbscale]
        res = c.make_apply(c.builtin_look('identity'), 'daylight', 1.0, None, 'canon')(g)
        shown = r.cam_to_jpeg([res[i] / r.wbscale[i] for i in range(3)])
        for a, b in zip(shown, r.cam_to_jpeg([0.1, 0.1, 0.1])):
            self.assertAlmostEqual(a, b, places=4)

    def test_profile_cli_conflicts(self):
        # --wb, --wb-mult, --wb-dng and --render would be ignored with --profile: refused instead
        out = self.p('X.L3D')
        for extra in (['--wb', 'tungsten'], ['--wb-mult', '1.5,1.8'], ['--render', 'linear']):
            with self.assertRaises(SystemExit):
                with contextlib.redirect_stderr(io.StringIO()):
                    c.main(['--builtin', 'identity', '--profile', self.profile(), out] + extra)


if __name__ == '__main__':
    unittest.main()
