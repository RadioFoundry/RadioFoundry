# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# DM-1702 feature defaults (config/features.mk lists them all). The data flash keeps the settings at the top of the
# chip, above a write floor (flash_dm1702.c)

# FM receive is the radio's base mode (the HR_C6000 also carries its audio and beeps), so the matrix has no FM-less
# configuration
BOARD_REQUIRED += FM

# tools/ci.sh's maximal configuration: link-time optimization, and left out: PPP stands in for the
# USB network adapter on UART-only radios (docs/spec/ppp.md) and this one has the adapter; the APRS iGate; French and
# Chinese, so that the maximal build keeps satellite tracking and still fits the app region
MAXIMAL_VARS := LTO=1
MAXIMAL_SKIP := NET_PPP APRS_IGATE LANG_FR LANG_ZH LANG_DEFAULT_ZH

# What the hardware can't do
BOARD_UNSUPPORTED += FONT_XL	# the 160 px panel is too small for the large font (it is for 240 px and wider; hardware-dm1702.md 6)
BOARD_UNSUPPORTED += NAND_STORAGE	# the data flash is a 16 MB SPI NOR (hardware-dm1702.md 3)
BOARD_UNSUPPORTED += BT_PTT	# no Bluetooth module
BOARD_UNSUPPORTED += SPEAKER_SELECT	# no speaker besides the one in the radio

# Not known yet whether the radio has the part: board.toml [hardware] unconfirmed says what is missing
CONFIG_AM_RX ?= n
CONFIG_BCAST_FM ?= n
CONFIG_RX_EXT ?= n
