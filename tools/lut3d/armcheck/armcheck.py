"""Check that the camera build of lut3d_process (ARM, with the hand-written
loops of lut3d_core.h) gives exactly the result of the C code, and count
its instructions per 2x2 block.

  1. build the ARM binaries:  see build.sh (Docker)
  2. python armcheck.py [--raw FILE.raw ...]

Needs Python 3 with numpy and unicorn (pip install unicorn numpy) and a C
compiler for the host reference (CC, default: cc, or clang on Windows).
Strips: 32 rows of the IXUS 105 RAW layout (6156 bytes per row, G B / R G):
synthetic ones (random bytes, highlights, saturated colours, a noisy scene
with edges, lines, zeroed and hot photosites, deep shadows, zeroed G in
neighbouring blocks) and 32-row slices of full CHDK-packed RAW files given
with --raw. Each strip runs with the test LUTs, built here with cube2l3d.py,
at three WB / ISO settings: MONO and SWAPRB (render linear, with the
highlight fade) and DARK (render canon: no fade, a look that darkens white,
so clipped photosites change)."""
import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile

import numpy as np
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_BLOCK
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_SP, UC_ARM_REG_LR

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
ROWLEN, ROWS, W = 6156, 32, 4104
CODE, LUT, JOB, RAW, STACK, RET, WORK = 0x10000, 0x100000, 0x80000, 0x200000, 0x800000, 0x0F000, 0x600000
SETTINGS = [None, (1310, 2378, 315), (895, 3049, 1600)]     # camera WB R/G B/G x1000, ISO


def read(path, mode='rb'):
    with open(path, mode) as f:
        return f.read()


def write(path, data):
    with open(path, 'wb') as f:
        f.write(data)


def pack(img):
    """12-bit values (ROWS x W) -> CHDK packing"""
    p = img.astype(np.uint32).reshape(-1, 4)
    out = np.empty((p.shape[0], 6), np.uint8)
    out[:, 0] = ((p[:, 0] << 4) & 0xF0) | ((p[:, 1] >> 8) & 0xF)
    out[:, 1] = (p[:, 0] >> 4) & 0xFF
    out[:, 2] = (p[:, 2] >> 4) & 0xFF
    out[:, 3] = p[:, 1] & 0xFF
    out[:, 4] = p[:, 3] & 0xFF
    out[:, 5] = ((p[:, 2] << 4) & 0xF0) | ((p[:, 3] >> 8) & 0xF)
    return out.tobytes()


def synthetic():
    rng = np.random.default_rng(1)
    yy, xx = np.mgrid[0:ROWS, 0:W]
    colour = np.where((yy % 2 == 0) & (xx % 2 == 1), 2, np.where((yy % 2 == 1) & (xx % 2 == 0), 0, 1))  # G B / R G
    s = [('random bytes', rng.integers(0, 256, ROWS * ROWLEN, dtype=np.uint8).tobytes())]
    hi = 3700 + 400 * np.sin(xx / 23.0) + rng.normal(0, 40, (ROWS, W))
    s.append(('highlights', pack(np.clip(hi, 0, 4095))))
    levels = np.array([[3900, 150, 140], [130, 160, 3500], [2600, 3800, 120], [140, 3000, 3600],
                       [4095, 4095, 4095], [127, 127, 127]])
    sat = levels[(xx // 40) % 6, colour] + rng.normal(0, 25, (ROWS, W))
    s.append(('saturated', pack(np.clip(sat, 0, 4095))))
    # scene: smooth colour fields, sharp edges, 1-block lines, noise (ISO 400), defects
    base = np.stack([600 + 400 * np.sin(xx / 97.0), 900 + 300 * np.cos(xx / 61.0), 500 + 250 * np.sin(xx / 41.0)], -1)
    base[:, (xx[0] // 300) % 2 == 1] *= [1.8, 0.6, 0.5]
    base[:, ((xx[0] // 2) % 57) == 3] = [300, 1500, 2200]
    base[(yy[:, 0] // 2) % 9 == 4] = [2000, 400, 300]
    v = base[yy, xx, colour] + 127
    v = v + rng.normal(0, 1, v.shape) * np.sqrt(30 ** 2 + 3.1 * np.maximum(v - 127, 0))
    v[rng.random(v.shape) < 0.001] = 0
    hot = rng.random(v.shape) < 0.0005
    v[hot] += 1500
    s.append(('scene', pack(np.clip(v, 0, 4095))))
    dark = 127 + 20 + rng.normal(0, 60, (ROWS, W))
    s.append(('deep shadows', pack(np.clip(dark, 0, 4095))))
    # zeroed G photosites in two neighbouring blocks (both G of each)
    zg = 127 + 700 + 300 * np.sin(xx / 50.0) + rng.normal(0, 20, (ROWS, W))
    blk = (xx // 2) % 37
    zg[((blk == 5) | (blk == 6)) & (colour == 1)] = 0
    s.append(('zeroed G pairs', pack(np.clip(zg, 0, 4095))))
    return s


def raw_slices(paths):
    s = []
    for p in paths:
        data = read(p)
        rows = len(data) // ROWLEN
        for y in range(22, rows - ROWS, max(2, ((rows - 22) // 4) & ~1)):
            s.append(('%s@%d' % (os.path.basename(p), y), data[y * ROWLEN:(y + ROWS) * ROWLEN]))
    return s


def emulator(code):
    mu = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    mu.mem_map(0, 0x1000000)
    mu.mem_write(CODE, code)
    mu.mem_write(JOB, struct.pack('<I', LUT) + struct.pack('<6i', RAW, ROWLEN, 8, 0, 4024, ROWS)
                 + bytes([1, 2, 0, 1]) + struct.pack('<iI', 0, WORK))
    return mu


def run(mu, addr, rt, strip):
    mu.mem_write(LUT, rt)
    mu.mem_write(RAW, strip)
    mu.reg_write(UC_ARM_REG_R0, JOB)
    mu.reg_write(UC_ARM_REG_SP, STACK)
    mu.reg_write(UC_ARM_REG_LR, RET)
    mu.emu_start(addr, RET)
    return bytes(mu.mem_read(RAW, len(strip))), mu.reg_read(UC_ARM_REG_R0)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--raw', nargs='*', default=[], help='full CHDK-packed RAW files (4104 x 3048) to slice')
    ap.add_argument('--build', default=os.path.join(HERE, 'out'))
    ap.add_argument('--cycles', action='store_true', help='rough ARM946 cycles per function (needs capstone)')
    ap.add_argument('--listing', metavar='FUNC', help='with --cycles: cycles per instruction of FUNC (asm build)')
    a = ap.parse_args()
    tmp = tempfile.mkdtemp()
    try:
        host = os.path.join(tmp, 'host_ref.exe')
        cc = os.environ.get('CC') or ('clang' if os.name == 'nt' else 'cc')
        subprocess.check_call([cc, '-O2', '-w', '-I', os.path.join(REPO, 'modules'), '-o', host,
                               os.path.join(HERE, 'host_ref.c')])
        bins = {}
        for v in ('asm', 'c'):
            code = read(os.path.join(a.build, v + '.bin'))
            addr = int(read(os.path.join(a.build, v + '.addr'), 'r'), 16)
            bins[v] = (emulator(code), addr, code)
        luts = {}
        conv = os.path.join(REPO, 'tools', 'lut3d', 'cube2l3d.py')
        for name, args in (('MONO', ['--builtin', 'mono', '--render', 'linear']),
                           ('SWAPRB', ['--builtin', 'swap-rb', '--render', 'linear'])):
            luts[name] = os.path.join(tmp, name + '.L3D')
            subprocess.check_call([sys.executable, conv] + args + [luts[name]], stdout=subprocess.DEVNULL)
        dark = os.path.join(tmp, 'dark.cube')
        with open(dark, 'w') as f:
            f.write('LUT_3D_SIZE 2\n' + ''.join('%g %g %g\n' % (0.8 * r, 0.8 * g, 0.8 * b)
                                               for b in (0, 1) for g in (0, 1) for r in (0, 1)))
        luts['DARK'] = os.path.join(tmp, 'DARK.L3D')
        subprocess.check_call([sys.executable, conv, dark, luts['DARK']], stdout=subprocess.DEVNULL)
        strips = synthetic() + raw_slices(a.raw)
        bad = total = 0
        for name, data in strips:
            sp = os.path.join(tmp, 'strip.raw')
            write(sp, data)
            for lut in luts:
                for st in SETTINGS:
                    ref, rt = os.path.join(tmp, 'ref.raw'), os.path.join(tmp, 'rt.bin')
                    args = [host, luts[lut], sp, ref, rt]
                    subprocess.check_call(args + ([str(x) for x in st] if st else []))
                    want, rtb = read(ref), read(rt)
                    for v, (mu, addr, _) in bins.items():
                        got, _ = run(mu, addr, rtb, data)
                        total += 1
                        if got != want:
                            bad += 1
                            i = next(k for k in range(len(got)) if got[k] != want[k])
                            print('MISMATCH %s build, %s, %s %s: row %d byte %d' % (v, name, lut, st, i // ROWLEN, i % ROWLEN))
        print('%d of %d runs bit-exact with the host C result (%d strips, ARM builds: asm and C)' % (total - bad, total, len(strips)))
        # instructions per block on the scene strip
        scene = dict(strips)['scene']
        write(os.path.join(tmp, 'strip.raw'), scene)
        subprocess.check_call([host, luts['MONO'], os.path.join(tmp, 'strip.raw'),
                               os.path.join(tmp, 'ref.raw'), os.path.join(tmp, 'rt.bin')])
        rtb = read(os.path.join(tmp, 'rt.bin'))
        for v, (_, addr, code) in bins.items():
            mu = emulator(code)                       # fresh: hooks do not see cached blocks
            n = [0]
            mu.hook_add(UC_HOOK_BLOCK, lambda uc, ad, size, user: n.__setitem__(0, n[0] + size // 4))
            _, blocks = run(mu, addr, rtb, scene)
            print('%-3s build: %.1f instructions per 2x2 block' % (v, n[0] / blocks))
        if a.cycles:
            import cycles
            for v, (_, addr, code) in bins.items():
                syms = []
                for line in read(os.path.join(a.build, v + '.syms'), 'r').splitlines():
                    f = line.split()
                    if len(f) == 3:
                        syms.append((int(f[0], 16), f[2]))
                # real RAW slices when given (a photo has far fewer edges than the scene strip)
                sample = [d for n, d in strips if '@' in n] or [scene]
                cyc, blocks = {}, 0
                for strip in sample:
                    c1, b1, cnt = cycles.count(emulator, run, code, CODE, syms, addr, rtb, strip)
                    blocks += b1
                    for k, x in c1.items():
                        cyc[k] = cyc.get(k, 0) + x
                if a.listing and v == 'asm':
                    print('\n'.join(cycles.listing(cnt, a.listing, b1)))
                total_c = sum(cyc.values())
                print('%-3s build: %.1f cycles per block (%s, no cache misses)' % (
                    v, total_c / blocks, 'RAW slices' if len(sample) > 1 or sample[0] is not scene else 'scene strip'))
                for name, cy in sorted(cyc.items(), key=lambda kv: -kv[1]):
                    if cy / blocks >= 0.5:
                        print('      %-28s %6.1f' % (name, cy / blocks))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    sys.exit(1 if bad else 0)


main()
