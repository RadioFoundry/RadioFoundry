# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Baofeng DM-32UV: HR_C7000 SoC (C-SKY CK803S + DMR modem) + FD6818 + ST7789 240x320 on i8080
PLATFORM   := hrc7000
# Behind the Baofeng bootloader (hardware-dm32.md 2)
APP_BASE   := 0x0300C000
# The CPS-compatible codeplug image sits at +0x700000 in the 16 MB data flash, below it is all stock data
# (docs/spec/open-firmware-cps.md 7.4, hardware-dm32.md 10.1)
MCU_DEFS   := -DCODEPLUG_OPENFW_EEPROM_BASE=0x700000u -DCODEPLUG_OPENFW_FLASH_BASE=0x720000u
# The RF chips this board drives, by their ID (Makefile, BOARD_RF_CHIPS)
BOARD_RF_CHIPS := bk4819 bk4829
BOARD_DIRS := boards/dm32 drivers/rf/rfbus drivers/rf/bk48xx drivers/rf/bk4819 drivers/rf/bk4829 drivers/rf/subaudio drivers/modem/hrc7000 drivers/display/st7789 drivers/flash/spi_nor \
	drivers/input/keymatrix drivers/input/quadrature drivers/input/sharedptt drivers/input/plugptt drivers/cal/baofeng \
	drivers/bcast/rda5807m drivers/bus/i2c_gpio
# P25 and NXDN sent as samples through a measured path (radio_dm32.c tx_path)
BOARD_AIR_PCM_TX := y
MCU_DEFS   += -DBOARD_BANDS_ALT	# bands.h: one table per RF section
# The 240x320 panel at full resolution in 16 colors (display_dm32.c). The frame buffer holds only the safe area inside
# the bezel's insets, so config.mk sizes it (GFX_FB_BYTES) once the insets are known. 320 panel rows
MCU_DEFS   += -DGFX_INDEXED=1 -DGFX_FB_SAFE_AREA=1 -DGFX_MAX_ROWS=320u
# Scan timing measured on the SDR bench (ER #356): FM speech, DMR, P25 and NXDN calls at
# squelch 5, the least value catching every call plus a margin. The dwell is set by CTCSS (70 ms; the scan's 25 ms
# poll makes 55-75 one cost); the probes keep the defaults (a shorter FM probe leaves before the CTCSS decode)
MCU_DEFS   += -DSCAN_SETTLE_MS=45 -DRADIO_SCAN_DWELL_MS=75
# The bezel hides the panel's edges, in panel pixels: text 6 px from the left or right edge was still clipped on the
# radio, so 10 px left and right (the 8 px measured on the right leaves no more 8 px columns), 5 px top and bottom
DISPLAY_INSET_LEFT := 10
DISPLAY_INSET_RIGHT := 10
DISPLAY_INSET_TOP := 5
DISPLAY_INSET_BOTTOM := 5
BOARD_RX_SETTLES := y	# the FD6818's receiver after a DMR burst of ours (docs/spec/hardware-dm32.md 8.5)
