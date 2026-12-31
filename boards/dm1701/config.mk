# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# DM-1701 feature defaults (config/features.mk lists them all). 720 KB for code and read-only data: flash sectors 3-9,
# 0x0800C000 to 0x080BFFFF; the codec runs in place in sectors 10 and 11, which the app never links into
# (boards/dm1701/memory.ld, docs/spec/codec-dm1701.md). docs/feature-matrix.md has the image's size
# 160x120 display. The fault trace, the large font and LTO follow the platform (platform/stm32f4/config.mk)
# APRS receive takes the HR_C6000's FM receive audio from the I2S stream (docs/spec/aprs.md 5.3). The iGate (RF to
# APRS-IS through tools/aprs_gate.py, 1.9 KB) is off by default
CONFIG_APRS_IGATE ?= n
# M17 voice runs the CPU at 144 MHz: the codec's decode doesn't keep up at 72 (docs/spec/hardware-dm1701.md 1.2.1).
# Recursive, so it reads CONFIG_M17_VOICE after config/features.mk sets its default; STM32_SYSCLK_MHZ=72 on the
# command line still wins
STM32_SYSCLK_MHZ ?= $(if $(filter y,$(CONFIG_M17_VOICE)),144,72)
# The over-temperature monitor (about 2.3 KB) follows the clock: on in a 144 MHz build, which must have it
# (platform/stm32f4/platform.mk), and off at the standard 72 MHz to save flash, where a custom build can turn it on.
# ci's maximal image, a 72 MHz one, has it on. Recursive, as the clock above
CONFIG_THERMAL ?= $(if $(filter 144,$(STM32_SYSCLK_MHZ)),y,n)
BOARD_DEFAULT_OFF += THERMAL	# Off by default on this radio to save flash: the warning when the processor runs hot, and the switch-off when the processor gets hotter still. M17 voice needs this feature, because the processor then runs at 144 MHz instead of 72 MHz.
# The same rule for the web flasher, which sets every switch itself: M17 voice selects 144 MHz (above)
BOARD_NEEDS := M17_VOICE:THERMAL
# SNMP (about 7 KB), rig control over the network (rigctld, about 4 KB) and the split duplex repeater (about 18 KB) are
# off by default: since P25 trunking and Phase 2 came in, the app region holds YSF, the soft modem's receive options and
# the single frequency repeater only without them. Web control stays. A build that wants one turns it on and makes room
# elsewhere, CONFIG_YSF=n or CONFIG_LANG_ES=n (docs/user/23-radios.md)
CONFIG_SNMP ?= n
CONFIG_NET_RIGCTL ?= n
CONFIG_HOTSPOT_SPLIT ?= n
# Tier III telephone calls through a site's telephone gateway (about 3.5 KB) are off by default too: the app region has
# no room left for them beside the rest. Trunking itself stays
CONFIG_DMR_TRUNK_GW ?= n
# The TFTP server on the USB network link (codeplug and ID database files, about 8 KB) is off too: the app region had no
# room left beside the rest. The codeplug and the ID database still go in over the USB serial link and the web tools
CONFIG_TFTP ?= n
# The maximal image needs third-party LTO to fit alongside M17 text. Keep the default build's recipe.
MAXIMAL_VARS := LTO=1 LTO_3P=1
# The decoder fits with the existing lend and conventional P25 retained (split duplex is off by default, above). YSF
# (about 26 KB here) is out of this build: with it, the maximal M17 image was 16 KB over the app region. Phase 2 needs
# P25 trunking, so it goes with it
MAXIMAL_M17_VARS := CONFIG_M17_STATIC_CODEC=n CONFIG_P25_TRUNK=n CONFIG_P25_PHASE2=n CONFIG_YSF=n
# Left out of tools/ci.sh's maximal configuration: PPP stands in for the USB network adapter on UART-only radios
# (docs/spec/ppp.md), and this one has the adapter; the APRS iGate is off by default (above); French, off by default, so
# that the maximal build keeps satellite tracking and still fits the app region, and Italian, off by default too, for
# YSF and the soft modem's options (about 20 KB; the HR_C7000 radios' maximal builds keep Italian); Chinese stays out
# too (its glyph table does not fit beside the rest); SNMP, rig control and split duplex, off by default (above), stay
# out as well, and so do smooth text and the larger text that needs it, trunked telephone calls and the TFTP server, off
# by default too
MAXIMAL_SKIP := NET_PPP APRS_IGATE LANG_FR LANG_PT LANG_DEFAULT_PT LANG_IT LANG_DEFAULT_IT LANG_ZH LANG_DEFAULT_ZH SNMP NET_RIGCTL HOTSPOT_SPLIT FONT_AA \
	DMR_TRUNK_GW TFTP TFTP_IDDB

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
BOARD_UNSUPPORTED += BT	# no Bluetooth module
BOARD_UNSUPPORTED += BT_AUDIO	# no Bluetooth module
BOARD_UNSUPPORTED += BT_HOSTLINK	# no Bluetooth module
BOARD_UNSUPPORTED += BT01	# no Bluetooth module
BOARD_UNSUPPORTED += SPEAKER_SELECT	# no speaker besides the one in the radio
BOARD_UNSUPPORTED += FAULT_TRACE	# needs a host UART: the host port is USB, and the one UART is the GPS line
# GPS stays on: no module from the factory, but owners fit one on PA10 / PA9 (hardware-dm1701.md 14.2). Detected at run
# time in the background: a radio without one stops listening after 5 s of silence

# Chinese (CONFIG_LANG_ZH, docs/build-config.md): a line of it needs 16 px, and this class draws its words in the 6x12
# font, so core/ui/ui_screens.c moves lists, labels, the strip, the hints and the text pages up to the 8x16 font while a
# wide language is in use; Home then has no room for the zone line and a list shows 5 rows instead of 7 on the 160x120
# panel (docs/spec/ui.md 2.5). Off by default like on every radio. Its glyph table (about 27 KB, docs/feature-matrix.md)
# is far smaller than the old GB2312 one: the `chinese` CI extra builds it beside the default build
#
#	make BOARD=dm1701 CONFIG_LANG_ZH=y CONFIG_LANG_DEFAULT_ZH=y CONFIG_SATELLITE_TLE=n CONFIG_NXDN=n CONFIG_SNMP=n CONFIG_P25_PHASE2=n CONFIG_NET_USRP=n
#
# board.toml's "chinese" ci extra builds exactly that. The web flasher offers Chinese to a browser that asks for it
# (docs/user/02-installing.md); the build keeps Spanish, and leaves out satellite tracking, NXDN,
# P25 Phase 2, audio linking and SNMP to make room for the glyph table beside YSF (docs/user/23-radios.md)
