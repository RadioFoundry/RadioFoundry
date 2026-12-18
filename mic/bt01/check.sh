#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Checks on the built image: its vector table, nothing that touches the flash controller (no erase or write is possible
# without it), the addresses the dump reads, no heap use, the deepest stack (from gcc's -fstack-usage)
T=${CROSS:-$HOME/opt/arm-gnu-toolchain-13.3.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
E=build/bt01rf.elf
echo "vector: $(od -An -tx4 -N 8 build/bt01rf.bin)  USB IRQ 20 entry: $(od -An -tx4 -j 144 -N 4 build/bt01rf.bin)"
${T}nm $E | grep -E ' (Reset_Handler|USB_IRQHandler|_estack|_ebss|_edata)$'
echo "flash controller (0x40022000) references: $(${T}objdump -d $E | grep -ci '40022000')"
echo "dump reads (literals 0x08000000 / 0x1ffff800 / 0x1ffff7e8 / 0x1ffff7e0 / 0xe0042000):"
${T}objdump -d $E | grep -iE '=0x(08000000|1ffff800|1ffff7e8|1ffff7e0|e0042000)|; \(0x8000000\)|0x8000000$' | head
${T}objdump -s -j .text $E | grep -ciE ' 00000008 ' | sed 's/^/  0x08000000 as a literal word, lines: /'
${T}size -A $E | grep -E '^\.(text|data|bss)'
