#!/bin/sh
# Host tests for the lut3d converter and module core.
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
cd "$here"

python3 -m unittest -q test_cube2l3d

# test LUTs for the core: render linear (with the highlight fade), plus one canon file
l3d() { python3 cube2l3d.py "$@" > /dev/null; }
l3d --builtin identity --render linear "$out/IDENTITY.L3D"
l3d --builtin swap-rb --render linear "$out/SWAPRB.L3D"
l3d --builtin mono --render linear "$out/MONO.L3D"
l3d --builtin mono --render linear --wb-mult 1.6,1.76 "$out/MONOWB.L3D"
l3d --builtin mono --render linear --wb-mult 0.895,3.049 "$out/MONOT.L3D"
l3d --builtin mono "$out/MONOC.L3D"
python3 gen_vectors.py --builtin swap-rb "$out/SWAPRB.TXT"
python3 gen_vectors.py --builtin mono "$out/MONO.TXT"
python3 gen_vectors.py --builtin mono --wb-mult 1.6,1.76 "$out/MONOWB.TXT"
python3 gen_vectors.py --builtin mono --wb-mult 0.895,3.049 "$out/MONOT.TXT"

${CC:-cc} -O2 -Wall -Wextra -I../../modules -o "$out/test_core" test_core.c -lm
"$out/test_core" "$out"
