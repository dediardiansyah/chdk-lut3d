#!/bin/sh
# Build the ARM test binaries for armcheck.py with the toolchain CHDK uses
# (gcc-arm-none-eabi 10.3, ubuntu 22.04) and the flags of the lut3d module.
# Run from the repository root:
#   docker run --rm -v "$PWD:/src" ubuntu:22.04 sh /src/tools/lut3d/armcheck/build.sh
set -e
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq > /dev/null
apt-get install -y -qq --no-install-recommends gcc-arm-none-eabi binutils-arm-none-eabi > /dev/null
cd /src/tools/lut3d/armcheck
mkdir -p out
F="-O2 -fno-inline -fno-strict-aliasing -fno-schedule-insns2 -marm -mtune=arm946e-s -march=armv5te \
   -ffreestanding -fno-builtin -nostdlib -Wl,-Ttext=0x10000 -Wl,-e,run -I../../../modules"
for v in asm c; do
    D=""
    [ $v = c ] && D="-DLUT3D_NO_ASM"
    arm-none-eabi-gcc $F $D -o out/$v.elf wrap.c -lgcc
    arm-none-eabi-objcopy -O binary out/$v.elf out/$v.bin
    arm-none-eabi-nm out/$v.elf | grep ' T run$' | cut -d' ' -f1 > out/$v.addr
    arm-none-eabi-nm out/$v.elf | grep -i ' t ' > out/$v.syms
    echo "$v: $(stat -c %s out/$v.bin) bytes, run at 0x$(cat out/$v.addr)"
done
