# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# MD-UV380 feature defaults (config/features.mk lists them all). 720 KB for code and read-only data: flash sectors 3-9;
# the codec sectors 10 and 11 are never linked into (boards/mduv380/memory.ld, docs/spec/codec-placement.md).
# 160x128 display, every row visible. The fault trace, the large font and LTO follow the platform
# (platform/stm32f4/config.mk)
# APRS receive takes the HR_C6000's FM receive audio from the I2S stream (docs/spec/aprs.md 5.3). The iGate (RF to
# APRS-IS through tools/aprs_gate.py, 1.9 KB) is off by default
CONFIG_APRS_IGATE ?= n
# SNMP (about 7 KB), rig control over the network (rigctld, about 4 KB) and the split duplex repeater (about 18 KB) are
# off by default: since P25 trunking and Phase 2 came in, the app region holds YSF, the soft modem's receive options and
# the single frequency repeater only without them. Web control stays. A build that wants one turns it on and makes room
# elsewhere, CONFIG_YSF=n or CONFIG_LANG_ES=n (docs/user/23-radios.md)
CONFIG_SNMP ?= n
CONFIG_NET_RIGCTL ?= n
CONFIG_HOTSPOT_SPLIT ?= n
# Tier III telephone calls through a site's telephone gateway (about 3 KB) are off by default too: the app region has no
# room left for them beside the rest. Trunking itself stays
CONFIG_DMR_TRUNK_GW ?= n
# The TFTP server on the USB network link (codeplug and ID database files) is off too: the app region had no room left
# beside the rest. The codeplug and the ID database still go in over the USB serial link and the web tools
CONFIG_TFTP ?= n
# The computer's microphone on the web control page (about 3 KB) is off by default too, to keep the room there is
CONFIG_NET_WEBCTL_MIC ?= n
MAXIMAL_VARS := LTO=1
# Left out of tools/ci.sh's maximal configuration: PPP stands in for the USB network adapter on UART-only radios
# (docs/spec/ppp.md), and this one has the adapter; the APRS iGate is off by default (above); French, off by default,
# and Italian, off by default too, for YSF and the soft modem's options (about 20 KB; the HR_C7000 radios' maximal
# builds keep Italian); Chinese stays out too (its glyph table does not fit beside the rest); SNMP, rig control and
# split duplex, off by default (above), stay out as well, and so do the anti-aliased fonts, trunked telephone calls,
# the TFTP server and the web page's microphone, off by default too
MAXIMAL_SKIP := NET_PPP APRS_IGATE LANG_FR LANG_PT LANG_DEFAULT_PT LANG_IT LANG_DEFAULT_IT LANG_ZH LANG_DEFAULT_ZH SNMP NET_RIGCTL \
	HOTSPOT_SPLIT FONT_AA DMR_TRUNK_GW TFTP TFTP_IDDB NET_WEBCTL_MIC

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
BOARD_UNSUPPORTED += BT	# no Bluetooth module
BOARD_UNSUPPORTED += BT_AUDIO	# no Bluetooth module
BOARD_UNSUPPORTED += BT_HOSTLINK	# no Bluetooth module
BOARD_UNSUPPORTED += BT01	# no Bluetooth module
BOARD_UNSUPPORTED += SPEAKER_SELECT	# no speaker besides the one in the radio
BOARD_UNSUPPORTED += FAULT_TRACE	# needs a host UART: the host port is USB, and the one UART is the G models' GPS line

# Chinese (CONFIG_LANG_ZH): a 160x128 panel is the 160 px class, whose layout moves its words up to the 8x16 font while
# a wide language is in use (core/ui/ui_screens.c, docs/spec/ui.md 2.5), so a 16 px CJK glyph fits; Home then has no
# zone line and a list shows 5 rows instead of 7. Off by default like on every radio. Its glyph table (about 27 KB,
# docs/feature-matrix.md) is far smaller than the old GB2312 one: the `chinese` CI extra builds it beside the default build
