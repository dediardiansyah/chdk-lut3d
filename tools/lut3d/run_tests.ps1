# Host tests for the lut3d converter and module core (Windows: Python 3, clang).
$ErrorActionPreference = 'Stop'
$out = Join-Path ([IO.Path]::GetTempPath()) ("lut3d-tests-" + [guid]::NewGuid())
New-Item -ItemType Directory $out | Out-Null
Push-Location $PSScriptRoot

function Run {
    & $args[0] $args[1..($args.Count - 1)] | Out-Null
    if ($LASTEXITCODE) { throw "failed: $args" }
}

try {
    python -m unittest -q test_cube2l3d
    if ($LASTEXITCODE) { throw 'converter tests failed' }

    # test LUTs for the core: render linear (with the highlight fade), plus one canon file
    Run python cube2l3d.py --builtin identity --render linear "$out\IDENTITY.L3D"
    Run python cube2l3d.py --builtin swap-rb --render linear "$out\SWAPRB.L3D"
    Run python cube2l3d.py --builtin mono --render linear "$out\MONO.L3D"
    Run python cube2l3d.py --builtin mono --render linear --wb-mult '1.6,1.76' "$out\MONOWB.L3D"
    Run python cube2l3d.py --builtin mono --render linear --wb-mult '0.895,3.049' "$out\MONOT.L3D"
    Run python cube2l3d.py --builtin mono "$out\MONOC.L3D"
    Run python gen_vectors.py --builtin swap-rb "$out\SWAPRB.TXT"
    Run python gen_vectors.py --builtin mono "$out\MONO.TXT"
    Run python gen_vectors.py --builtin mono --wb-mult '1.6,1.76' "$out\MONOWB.TXT"
    Run python gen_vectors.py --builtin mono --wb-mult '0.895,3.049' "$out\MONOT.TXT"

    Run clang -O2 -Wall -Wextra -I..\..\modules -o "$out\test_core.exe" test_core.c
    & "$out\test_core.exe" $out
    if ($LASTEXITCODE) { throw 'core tests failed' }
}
finally {
    Pop-Location
    Remove-Item -Recurse -Force $out
}
