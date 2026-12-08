#!/bin/sh
# Build CHDK 1.6.1 for the Canon IXUS 105 / PowerShot SD1300 IS (firmware
# 1.00d) with the 3D LUT module:
#
#   ./build.sh            (from any directory; Linux, macOS or Git Bash)
#   PLATFORMSUB=100c ./build.sh                  another firmware of the IXUS 105
#   PLATFORM=ixus95_sd1200 PLATFORMSUB=100c ./build.sh   another camera (see docs/DEVELOPER.md)
#
# Needs Docker. Builds in ubuntu 22.04 with gcc-arm-none-eabi 10.3 (CHDK
# needs GCC 4/5/8/9/10, not newer), from a clean clone of the last commit
# plus your changes to tracked files (new files: `git add` them first), so
# the line endings of a Windows checkout do not matter.
#
# Output in bin/ (ignored by git):
#   <platform>-<sub>-1.6.1-6355-full.zip   DISKBOOT.BIN + CHDK/ for the card
#   <platform>-<sub>-1.6.1-6355.zip        binaries only
#   lut3d.flt, build.log
set -e
cd "$(dirname "$0")"
mkdir -p bin
git diff HEAD --binary > bin/changes.patch
src=$(pwd -W 2>/dev/null || pwd)              # Windows path under Git Bash
PLATFORM=${PLATFORM:-ixus105_sd1300}
PLATFORMSUB=${PLATFORMSUB:-100d}
echo "camera $PLATFORM, firmware $PLATFORMSUB"

# the toolchain lives in a local image, downloaded on the first build only
# (remove it with `docker rmi chdk-lut3d-build` to download it again)
IMAGE=chdk-lut3d-build
if ! docker image inspect "$IMAGE" > /dev/null 2>&1; then
    echo "installing the toolchain (first build only)..."
    docker build -q -t "$IMAGE" - <<'EOF'
FROM ubuntu:22.04
RUN apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    gcc-arm-none-eabi binutils-arm-none-eabi make gcc libc6-dev zip git ca-certificates > /dev/null \
    && rm -rf /var/lib/apt/lists/* && git config --global --add safe.directory "*"
EOF
fi

MSYS_NO_PATHCONV=1 docker run --rm -v "$src:/src" -e PLATFORM="$PLATFORM" -e PLATFORMSUB="$PLATFORMSUB" "$IMAGE" sh -c '
set -e
git clone -q /src /build
cd /build
if [ -s /src/bin/changes.patch ]; then
    echo "applying uncommitted changes"
    git apply --binary /src/bin/changes.patch
fi
echo "building (a few minutes)..."
make PLATFORM="$PLATFORM" PLATFORMSUB="$PLATFORMSUB" DEF_SVN_REF=6355 firzipsubcomplete \
    > /src/bin/build.log 2>&1 || { tail -30 /src/bin/build.log; exit 1; }
cp bin/*.zip CHDK/MODULES/lut3d.flt /src/bin/
chown "$(stat -c %u:%g /src)" /src/bin/*
echo "warnings: $(grep -c -i warning /src/bin/build.log || true)"
'
rm -f bin/changes.patch
ls -l bin/*.zip bin/lut3d.flt
