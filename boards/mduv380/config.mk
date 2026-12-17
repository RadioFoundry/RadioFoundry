# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# MD-UV380 feature defaults (config/features.mk lists them all). 720 KB for code and read-only data: flash sectors 3-9;
# the codec sectors 10 and 11 are never linked into (boards/mduv380/memory.ld, docs/spec/codec-placement.md).
# 160x128 display, every row visible. The fault trace, the large font and LTO follow the platform
# (platform/stm32f4/config.mk)
# APRS receive takes the HR_C6000's FM receive audio from the I2S stream (docs/spec/aprs.md 5.3). The iGate (RF to
# APRS-IS through tools/aprs_gate.py, 1.9 KB) is off by default
CONFIG_APRS_IGATE ?= n
# Left out of an M17 build: its flash and RAM have no room for M17 contacts beside M17. Builds, and
# the maximal image keeps it
CONFIG_M17_CONTACTS ?= n
BOARD_DEFAULT_OFF += M17_CONTACTS	# Off by default on this radio (with M17 on) for lack of flash and RAM: M17 stations in the contact list and the Talk to picker built on them. M17 itself stays. Turn it on in a custom build if you need it.
# SNMP (about 7 KB), rig control over the network (rigctld, about 4 KB) and the split duplex repeater (about 18 KB) are
# off by default: since P25 trunking and Phase 2 came in, the app region holds YSF, the soft modem's receive options and
# the single frequency repeater only without them. Web control stays. A build that wants one turns it on and makes room
# elsewhere, CONFIG_YSF=n or CONFIG_LANG_ES=n (docs/user/23-radios.md)
CONFIG_SNMP ?= n
CONFIG_NET_RIGCTL ?= n
CONFIG_HOTSPOT_SPLIT ?= n
# The maximal image needs third-party LTO to fit alongside M17 text. Keep the default build's recipe.
MAXIMAL_VARS := LTO=1 LTO_3P=1
# The decoder fits with the existing lend and conventional P25 retained (split duplex is off by default, above). YSF
# (about 26 KB here) is out of this build: with it, the maximal M17 image was 16 KB over the app region. Phase 2 needs
# P25 trunking, so it goes with it
MAXIMAL_M17_VARS := CONFIG_M17_STATIC_CODEC=n CONFIG_P25_TRUNK=n CONFIG_P25_PHASE2=n CONFIG_YSF=n
# Left out of tools/ci.sh's maximal configuration: PPP stands in for the USB network adapter on UART-only radios
# (docs/spec/ppp.md), and this one has the adapter; the APRS iGate is off by default (above); French, off by default,
# and Italian, off by default too, for YSF and the soft modem's options (about 20 KB; the HR_C7000 radios' maximal
# builds keep Italian); Chinese stays out too (its glyph table does not fit beside the rest); SNMP, rig control and
# split duplex, off by default (above), stay out as well
MAXIMAL_SKIP := NET_PPP APRS_IGATE LANG_FR LANG_IT LANG_DEFAULT_IT LANG_ZH LANG_DEFAULT_ZH SNMP NET_RIGCTL HOTSPOT_SPLIT

# What the radio's hardware can't do, one switch per line with the reason (tools/boards.py checks there is one;
# docs/build-config.md, "Unsupported, not written, unconfirmed"): ci's maximal configuration leaves these off
BOARD_UNSUPPORTED += FONT_XL	# the 160x128 panel is too small for the large font (it is for 240 px and wider)
BOARD_UNSUPPORTED += FONT_BIG	# the 9x18 font is drawn only on panels 220 px and wider; this one is 160x128
CONFIG_AM_RX ?= n
BOARD_UNSUPPORTED += AM_RX	# no air band receiver: the AT1846S is FM only (docs/spec/airband-and-broadcast.md)
CONFIG_BCAST_FM ?= n
BOARD_UNSUPPORTED += BCAST_FM	# no broadcast receiver (docs/spec/airband-and-broadcast.md)
BOARD_UNSUPPORTED += NAND_STORAGE	# the data flash is a 16 MB SPI NOR (docs/spec/hardware-mduv380.md, the overview)
BOARD_UNSUPPORTED += VIBRATE	# no vibration motor (docs/user/23-radios.md, What the MD-UV380 lacks)
BOARD_UNSUPPORTED += SPEAKER_SELECT	# no speaker besides the one in the radio
BOARD_UNSUPPORTED += BT_PTT	# no Bluetooth module
BOARD_UNSUPPORTED += FAULT_TRACE	# needs a host UART: the host port is USB, and the one UART is the G models' GPS line

# Chinese (CONFIG_LANG_ZH): a 160x128 panel is the 160 px class, whose layout moves its words up to the 8x16 font while
# a wide language is in use (core/ui/ui_screens.c, docs/spec/ui.md 2.5), so a 16 px CJK glyph fits; Home then has no
# zone line and a list shows 5 rows instead of 7. Off by default like on every radio. Its glyph table (about 27 KB,
# docs/feature-matrix.md) is far smaller than the old GB2312 one: the `chinese` CI extra builds it beside the default build
