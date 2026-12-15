# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# DM-32UV feature defaults (config/features.mk lists them all). 880 KB of code space before the codec slot, so RAM is
# the limit: 211,456 B below the codec's RAM window (boards/dm32/memory.ld, docs/spec/hardware-dm32.md 17.1), the
# RTOS heap's 33 KB among them (freertos_board.h). Every feature the radio has hardware and glue for is on, and the
# image (P25, P25 trunking and NXDN among them) keeps about 920 B of it free: a feature that needs more RAM cuts some first, or shrinks the heap if
# tasks.heap_min_free shows room (tests/hil/test_task_stacks.py). The codec's encoder and decoder share one state block
# (platform/hrc7000/vocoder.c), which P25 borrows while it runs
# The host link runs on the programming cable's UART0; USB, PPP and TCP_CONNS follow the platform
# (platform/hrc7000/config.mk)
# The 240x320 panel at full resolution in 16 colors (display_dm32.c, board.mk). The 16x32 font is the large class's
# channel name; text is anti-aliased, and lists and labels are one size up (9x18)
CONFIG_FONT_XL ?= y
CONFIG_FONT_AA ?= y
# FONT_BIG needs FONT_AA: off with it
CONFIG_FONT_BIG ?= $(CONFIG_FONT_AA)
# The frame buffer holds only the safe area inside those insets, 4 bits a pixel with each row rounded up to whole bytes:
# 220 x 310, 34,100 B at the defaults instead of the whole panel's 38,400. Nothing is drawn in the insets; the panel's
# own memory keeps their background. It is worked out from the insets (board.mk) rather than written as a number,
# which fitted only the default insets: larger ones wasted RAM and smaller ones failed display_dm32.c's build-time
# check. tools/boards.py reads the number from MCU_DEFS, so it must be a literal
DM32_FB_BYTES := $(shell echo $$(( (240 - $(DISPLAY_INSET_LEFT) - $(DISPLAY_INSET_RIGHT) + 1) / 2 * \
	(320 - $(DISPLAY_INSET_TOP) - $(DISPLAY_INSET_BOTTOM)) )))
MCU_DEFS += -DGFX_FB_BYTES=$(DM32_FB_BYTES)u
# USRP voice over UDP: received audio alone is 352 B every 20 ms (about 17.6 KB/s before PPP, IP and UDP headers),
# more than the programming cable's 115200 baud PPP link carries (about 11.5 KB/s each way)
CONFIG_NET_USRP ?= n
# VOX reads the microphone level through hal_power_t.mic_level, which this board doesn't have yet
CONFIG_VOX ?= n
# The platform's three TCP connections; a fourth costs about 1.4 KB of main RAM. ci's maximal configuration has
# every switch but USB and USB_NETWORK (platform/hrc7000/config.mk), and NAND_STORAGE (below), and keeps about
# 520 B free
BOARD_UNSUPPORTED += NAND_STORAGE	# the data flash is SPI NOR, GD25Q128 class (docs/spec/hardware-dm32.md 10)
# SNMP (about 6 KB) follows the IP gateway, so the maximal configuration turns it off here, for YSF's VW and
# positions: with it the maximal image ran past the 880 KB of code space (the default image keeps SNMP)
MAXIMAL_VARS := CONFIG_SNMP=n
# What the hardware can do but this radio's driver or glue doesn't yet (docs/build-config.md, "Unsupported, not
# written, unconfirmed"): off by default, and off in ci's maximal configuration too
BOARD_NOT_WRITTEN += VOX	# no hal_power_t.mic_level hook yet
BOARD_NOT_WRITTEN += NET_USRP	# USRP's 8 kHz PCM both ways needs more than the host link's 115200 baud
BOARD_UNSUPPORTED += BT	# no Bluetooth module (none fitted on the radios checked)
BOARD_UNSUPPORTED += BT_AUDIO	# no Bluetooth module (none fitted on the radios checked)
BOARD_UNSUPPORTED += BT_HOSTLINK	# no Bluetooth module (none fitted on the radios checked)
BOARD_UNSUPPORTED += BT01	# no Bluetooth module (none fitted on the radios checked)
BOARD_UNSUPPORTED += BT01_RF	# no Bluetooth module (none fitted on the radios checked)
BOARD_UNSUPPORTED += SPEAKER_SELECT	# no speaker besides the one in the radio
# Bench knobs, both on the classic RF section: DM32_DMR_AF_RX_GAIN (radio_dm32.c: the modem's AF receive gain, RF_MODE
# bits 23:16, 0-255) and DM32_DMR_AF_LEVEL (the FD6818's AF level into the modem in DMR, 0x48 bits 3:0, 0-15; the
# driver's FD6818_DMR_AF_LEVEL). A value out of range stops the build
ifneq ($(DM32_DMR_AF_RX_GAIN),)
MCU_DEFS += -DDM32_DMR_AF_RX_GAIN=$(DM32_DMR_AF_RX_GAIN)
endif
ifneq ($(DM32_DMR_AF_LEVEL),)
MCU_DEFS += -DFD6818_DMR_AF_LEVEL=$(DM32_DMR_AF_LEVEL)
endif
# Left out of tools/ci.sh's maximal configuration: Chinese (about 48 KB, 27 KB of it the glyphs). With every other
# language and YSF the maximal image doesn't fit the app region; the maximal builds of the radios with room still
# carry Chinese
MAXIMAL_SKIP := LANG_ZH LANG_DEFAULT_ZH CJK_GLYPHS
# the RF driver reports a synthesizer without lock (fd6818_lock_lost): the lock watch, with RX_EXT
BOARD_SYNTH_LOCK := y
