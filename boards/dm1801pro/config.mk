# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# DM-1801 Pro feature defaults (config/features.mk lists them all). Bring-up state (docs/spec/hardware-dm1801pro.md 12):
# the UI, keys, data flash, battery, analog FM, DMR (voice with the radio's own codec merged into the slot,
# docs/spec/codec-dm1801pro.md) and the broadcast tuner. Transmit needs the calibration to be found, so it is refused
# without it
# The host link runs on the programming cable's UART0; USB, PPP and TCP_CONNS follow the platform
# (platform/hrc7000/config.mk)
# The vibration motor on PTB24 (Settings > Sound > Vibrate)
CONFIG_VIBRATE ?= y
# 128x64 monochrome: no room for the large font, and no colors to set
CONFIG_FONT_XL ?= n
CONFIG_UI_COLOR ?= n
# What the radio's hardware can't do, one switch per line with the reason (tools/boards.py checks there is one;
# docs/build-config.md, "Unsupported, not written, unconfirmed"): ci's maximal configuration leaves these off. USB
# and USB_NETWORK are in the platform's list.
BOARD_UNSUPPORTED += FONT_XL	# the 128x64 panel is too small for the large font
BOARD_UNSUPPORTED += FONT_BIG	# the 9x18 font is drawn only on panels 220 px and wider; this one is 128x64
BOARD_UNSUPPORTED += UI_COLOR	# the 128x64 panel is monochrome: no colors to set
BOARD_UNSUPPORTED += NAND_STORAGE	# the data flash is SPI NOR: 4 KB erase (docs/spec/hardware-dm1801pro.md 6.1)
CONFIG_GPS ?= n
# USRP voice over UDP: received audio alone is 352 B every 20 ms (about 17.6 KB/s before PPP, IP and UDP headers),
# more than the programming cable's 115200 baud PPP link carries (about 11.5 KB/s each way)
CONFIG_NET_USRP ?= n
BOARD_UNSUPPORTED += GPS	# no GPS receiver, and no room inside for one (owner, 2026-10-22)
BOARD_UNSUPPORTED += BT	# no Bluetooth module: the SoC's UARTs are unused (docs/spec/hardware-dm1801pro.md 4)
BOARD_UNSUPPORTED += BT_AUDIO	# no Bluetooth module
BOARD_UNSUPPORTED += BT_HOSTLINK	# no Bluetooth module
BOARD_UNSUPPORTED += BT01	# no Bluetooth module
BOARD_UNSUPPORTED += GPS_SKY	# needs the GPS receiver (above)
# What the hardware can do but this radio's driver or glue doesn't yet, the same way: off by default, and off in ci's
# maximal configuration too
BOARD_NOT_WRITTEN += NET_USRP	# USRP's 8 kHz PCM both ways needs more than the host link's 115200 baud

# Chinese needs a hand-tuned CJK bitmap face shorter than 16 px and a layout that gives its lines that glyph's
# height: the generated 16x16 face is clipped by the 5x8 words here (core/ui/gfx.c, docs/spec/ui.md 2.5,
# tools/cjkfont.py). Until one with a suitable license exists the switch stays unsupported. This is a font and layout
# gap, not a build-switch or flash one
BOARD_UNSUPPORTED += LANG_ZH	# a Chinese line needs 16 px; this layout draws its words in a smaller font
BOARD_UNSUPPORTED += LANG_DEFAULT_ZH	# needs LANG_ZH
BOARD_UNSUPPORTED += SPEAKER_SELECT	# no speaker besides the one in the radio


# The HR_C7000 engine implements the hotspot MS outbound path (drivers/modem/hrc7000/hrc7000_dmr.c)
MCU_DEFS += -DHOTSPOT_MS_HW=1
# the RF driver reports a synthesizer without lock (fd6818_lock_lost): the lock watch, with RX_EXT
BOARD_SYNTH_LOCK := y
