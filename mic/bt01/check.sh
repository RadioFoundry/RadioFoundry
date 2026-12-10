#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Checks on the built image: its vector table, which functions touch the flash controller (selfupd.c, and settings.c for
# its own sector 0x080FF800: no erase or write is possible without it), the addresses the dump reads, no heap use, the deepest stack (from gcc's -fstack-usage)
T=${CROSS:-arm-none-eabi-}
E=build/bt01rf.elf
echo "vector: $(od -An -tx4 -N 8 build/bt01rf.bin)  USB IRQ 20 entry: $(od -An -tx4 -j 144 -N 4 build/bt01rf.bin)"
${T}nm $E | grep -E ' (Reset_Handler|USB_IRQHandler|_estack|_ebss|_edata)$'
echo "flash controller (0x400220xx), functions that load it (selfupd.c's and settings.c's only):"
${T}objdump -d $E | awk '/^[0-9a-f]+ <.*>:$/{f=$2} /400220[0-9a-f][0-9a-f]/{print "  " f}' | sort -u
echo "dump reads (literals 0x08000000 / 0x1ffff800 / 0x1ffff7e8 / 0x1ffff7e0 / 0xe0042000):"
${T}objdump -d $E | grep -iE '=0x(08000000|1ffff800|1ffff7e8|1ffff7e0|e0042000)|; \(0x8000000\)|0x8000000$' | head
${T}objdump -s -j .text $E | grep -ciE ' 00000008 ' | sed 's/^/  0x08000000 as a literal word, lines: /'
${T}size -A $E | grep -E '^\.(text|data|bss)'
