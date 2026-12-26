# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Board wiring and layout: docs/spec/hardware-dm36.md.
include boards/dm32/board.mk
BOARD_RX_SETTLES := n	# not measured on this radio (docs/spec/hardware-dm32.md 8.5)
BOARD_DIRS := boards/dm36 $(BOARD_DIRS)
MCU_DEFS += -DBOARD_EXTERNAL_DESCRIPTOR -Iboards/dm36 -Iboards/dm32
LDSCRIPT := boards/dm36/memory.ld
# The RF chip's ID read isn't confirmed on this radio: an unlisted ID picks the set-up by the lock (hal_traits.h)
BOARD_RF_ID_BY_LOCK := y
# Preserve the 48 KiB stock bootloader (hardware-dm36.md 2).
APP_BASE := 0x0300C000
# The board flash map reserves 0xE00000..0xEFFFFF before the native codeplug (hardware-dm36.md 10.3).
