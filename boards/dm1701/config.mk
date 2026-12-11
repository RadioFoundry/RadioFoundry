# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# DM-1701 feature defaults (config/features.mk lists them all). 720 KB for code and read-only data: flash sectors 3-9,
# 0x0800C000 to 0x080BFFFF; the codec runs in place in sectors 10 and 11, which the app never links into
# (boards/dm1701/memory.ld, docs/spec/codec-dm1701.md). docs/feature-matrix.md has the image's size
# 160x120 display. The fault trace, the large font and LTO follow the platform (platform/stm32f4/config.mk)
# Safe area: the lens hides about 5 px left and right (bench, 2026-10-09). Top and bottom are 0: the 5 px there were
# dead space on the radio (owner, 2026-10-11). Left and right stay 5 until checked on the radio the same way
CONFIG_DISPLAY_INSET ?= 5
CONFIG_DISPLAY_INSET_TOP ?= 0
CONFIG_DISPLAY_INSET_BOTTOM ?= 0
# APRS receive takes the HR_C6000's FM receive audio from the I2S stream (docs/spec/aprs.md 5.3). The iGate (RF to
# APRS-IS through tools/aprs_gate.py, 1.9 KB) is off by default
CONFIG_APRS_IGATE ?= n
# M17 voice runs the CPU at 144 MHz: the codec's decode doesn't keep up at 72 (docs/spec/hardware-dm1701.md 1.2.1).
# Recursive, so it reads CONFIG_M17_VOICE after config/features.mk sets its default; STM32_SYSCLK_MHZ=72 on the
# command line still wins
STM32_SYSCLK_MHZ ?= $(if $(filter y,$(CONFIG_M17_VOICE)),144,72)
# Stored uncompressed, web control's page and drawing take about 15 KB more flash, and this image has no room
# for them (4.3 KB over): CONFIG_NET_HTTP_GZIP=n builds the plain status page instead
CONFIG_NET_WEBCTL ?= $(CONFIG_NET_HTTP_GZIP)
# The maximal image needs third-party LTO to fit alongside M17 text. Keep the default build's recipe.
MAXIMAL_VARS := LTO=1 LTO_3P=1
# The decoder fits with the existing lend, split duplex off and conventional P25 retained.
MAXIMAL_M17_VARS := CONFIG_M17_STATIC_CODEC=n CONFIG_HOTSPOT_SPLIT=n CONFIG_P25_TRUNK=n
# Left out of tools/ci.sh's maximal configuration: PPP stands in for the USB network adapter on UART-only radios
# (docs/spec/ppp.md), and this one has the adapter; the APRS iGate is off by default (above); French and Italian, off
# by default, so that the maximal build keeps satellite tracking and M17 and still fits the app region (both build in
# the other boards' maximal configurations); Chinese stays out too (its glyph table does not fit beside the rest)
MAXIMAL_SKIP := NET_PPP APRS_IGATE LANG_FR LANG_IT LANG_DEFAULT_IT LANG_ZH LANG_DEFAULT_ZH

# What the radio's hardware can't do, one switch per line with the reason (tools/boards.py checks there is one;
# docs/build-config.md, "Unsupported, not written, unconfirmed"): ci's maximal configuration leaves these off
BOARD_UNSUPPORTED += FONT_XL	# the 160x120 panel is too small for the large font (it is for 240 px and wider)
BOARD_UNSUPPORTED += FONT_BIG	# the 9x18 font is drawn only on panels 220 px and wider; this one is 160x120
CONFIG_AM_RX ?= n
BOARD_UNSUPPORTED += AM_RX	# no air band receiver: the AT1846S is FM only (docs/spec/airband-and-broadcast.md)
CONFIG_BCAST_FM ?= n
BOARD_UNSUPPORTED += BCAST_FM	# no broadcast receiver (docs/spec/airband-and-broadcast.md)
BOARD_UNSUPPORTED += NAND_STORAGE	# the data flash is a 16 MB SPI NOR (docs/spec/hardware-dm1701.md, the overview)
BOARD_UNSUPPORTED += VIBRATE	# no vibration motor (docs/user/23-radios.md, What the DM-1701 lacks)
BOARD_UNSUPPORTED += BT_PTT	# no Bluetooth module
BOARD_UNSUPPORTED += FAULT_TRACE	# needs a host UART: the host port is USB, and the one UART is the GPS line
# GPS stays on: no module from the factory, but owners fit one on PA10 / PA9 (hardware-dm1701.md 14.2). Detected at run
# time in the background: a radio without one stops listening after 5 s of silence

# Chinese (CONFIG_LANG_ZH, docs/build-config.md): a line of it needs 16 px, and this class draws its words in the 6x12
# font, so core/ui/ui_screens.c moves lists, labels, the strip, the hints and the text pages up to the 8x16 font while a
# wide language is in use; Home then has no room for the zone line and a list shows 5 rows instead of 7 on the 160x120
# panel (docs/spec/ui.md 2.5). Off by default like on every radio. Its glyph table (about 27 KB, docs/feature-matrix.md)
# is far smaller than the old GB2312 one: the `chinese` CI extra builds it beside the default build
#
#	make BOARD=dm1701 CONFIG_LANG_ZH=y CONFIG_LANG_DEFAULT_ZH=y
#
# board.toml's "chinese" ci extra builds exactly that. The web flasher offers Chinese to a browser that asks for it
# (docs/user/02-installing.md); the build fits without dropping Spanish (docs/user/23-radios.md)
