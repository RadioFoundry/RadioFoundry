# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Board wiring and layout: docs/spec/hardware-dm36.md.
include boards/dm32/board.mk
# The Bluetooth module's UART for the debug link's tunnel (bt_uart_dm36.c)
BOARD_BT_UART := y
BOARD_DIRS := boards/dm36 $(BOARD_DIRS)
MCU_DEFS += -DBOARD_EXTERNAL_DESCRIPTOR -Iboards/dm36 -Iboards/dm32
LDSCRIPT := boards/dm36/memory.ld
# Preserve the 48 KiB stock bootloader (hardware-dm36.md 2).
APP_BASE := 0x0300C000
# The board flash map reserves 0xE00000..0xEFFFFF before the native codeplug (hardware-dm36.md 10.3).
