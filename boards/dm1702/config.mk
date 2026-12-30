# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# DM-1702 feature defaults (config/features.mk lists them all). The data flash keeps the settings at the top of the
# chip, above a write floor (flash_dm1702.c)

# FM receive is the radio's base mode (the HR_C6000 also carries its audio and beeps), so the matrix has no FM-less
# configuration
BOARD_REQUIRED += FM

# SNMP (about 7 KB), rig control over the network (rigctld, about 4 KB), the split duplex repeater (about 18 KB) and
# the APRS iGate (1.9 KB) are off by default: the app region holds the rest of the default image only without them. Web
# control stays. A build that wants one turns it on and makes room elsewhere, CONFIG_YSF=n or CONFIG_LANG_ES=n
CONFIG_SNMP ?= n
CONFIG_NET_RIGCTL ?= n
CONFIG_HOTSPOT_SPLIT ?= n
CONFIG_APRS_IGATE ?= n

# tools/ci.sh's maximal configuration: link-time optimization, and left out: PPP stands in for the
# USB network adapter on UART-only radios (docs/spec/ppp.md) and this one has the adapter; the four switches off by
# default (above); French, Italian, Portuguese and Chinese, and smooth text with the larger text that needs it, so that
# the maximal build keeps satellite tracking and still fits the app region (with Italian and smooth text in, about
# 1 KB was left)
MAXIMAL_VARS := LTO=1
MAXIMAL_SKIP := NET_PPP APRS_IGATE SNMP NET_RIGCTL HOTSPOT_SPLIT LANG_FR LANG_PT LANG_DEFAULT_PT LANG_IT LANG_DEFAULT_IT LANG_ZH LANG_DEFAULT_ZH FONT_AA

# What the hardware can't do
BOARD_UNSUPPORTED += FONT_XL	# the 160 px panel is too small for the large font (it is for 240 px and wider)
BOARD_UNSUPPORTED += NAND_STORAGE	# the data flash is a 16 MB SPI NOR
BOARD_UNSUPPORTED += BT_PTT	# no Bluetooth module
BOARD_UNSUPPORTED += BT	# no Bluetooth module
BOARD_UNSUPPORTED += BT_AUDIO	# no Bluetooth module
BOARD_UNSUPPORTED += BT_HOSTLINK	# no Bluetooth module
BOARD_UNSUPPORTED += BT01	# no Bluetooth module
BOARD_UNSUPPORTED += SPEAKER_SELECT	# no speaker besides the one in the radio

# Not known yet whether the radio has the part: board.toml [hardware] unconfirmed says what is missing
CONFIG_AM_RX ?= n
CONFIG_BCAST_FM ?= n
CONFIG_RX_EXT ?= n
