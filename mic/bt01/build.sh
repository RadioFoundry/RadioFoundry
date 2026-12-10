#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Builds the RadioFoundry BT01 mic test firmware and its update files (run in WSL from this folder)
set -e
CROSS=${CROSS:-arm-none-eabi-}
mkdir -p build
CFLAGS="-I../../core/ui -mcpu=cortex-m4 -mthumb -mfloat-abi=soft -Os -std=c11 -Wall -Wextra -Wno-unused-parameter -Wno-format-zero-length \
	-ffunction-sections -fdata-sections -ffreestanding -fno-common -fno-tree-loop-distribute-patterns -g -fstack-usage"
${CROSS}gcc $CFLAGS -c startup.c -o build/startup.o
for f in minilibc hw lcd keys link ui usbdump console dlink main; do
	${CROSS}gcc $CFLAGS -c $f.c -o build/$f.o
done
${CROSS}gcc -mcpu=cortex-m4 -mthumb -mfloat-abi=soft -nostdlib \
	-Wl,--gc-sections -Wl,-Map=build/bt01rf.map -T link.ld build/*.o -o build/bt01rf.elf
${CROSS}objcopy -O binary build/bt01rf.elf build/bt01rf.bin
${CROSS}size build/bt01rf.elf
# Every build keeps its own files: out/BT01_RF_bNN.*, NN = BUILD_NO in console.h (shown on the mic's start screen).
# A build number already in out/ is never overwritten: raise BUILD_NO first
N=$(sed -n 's/^#define BUILD_NO[[:space:]]*\([0-9][0-9]*\).*/\1/p' console.h)
NAME=out/BT01_RF_b$(printf %02d "$N")
if [ -e "$NAME.spi" ] && [ "$1" != "--replace" ]; then
	echo "$NAME.spi already exists: raise BUILD_NO in console.h (or build.sh --replace)"; exit 1
fi
python3 mkupdate.py build/bt01rf.bin "$NAME"
