# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# AT-D168UV feature defaults (config/features.mk lists them all)
# What the hardware can't do, one switch per line with the reason
BOARD_UNSUPPORTED += VIBRATE	# no vibration motor
BOARD_UNSUPPORTED += FONT_XL	# the 160x128 panel is too small for the large font (it is for 240 px and wider)
BOARD_UNSUPPORTED += AM_RX	# no AM receiver: the two-wire bus has only the broadcast FM chip (RDA5807-class) and an accelerometer, and the WX4818N demodulates FM
BOARD_UNSUPPORTED += BT	# no Bluetooth module
BOARD_UNSUPPORTED += BT_AUDIO	# no Bluetooth module
BOARD_UNSUPPORTED += BT_HOSTLINK	# no Bluetooth module
BOARD_UNSUPPORTED += BT01	# no Bluetooth module
# What the hardware can do but this radio's driver or glue doesn't yet
BOARD_NOT_WRITTEN += VOX	# needs a microphone level (hal_power_t.mic_level): the mic reaches only the baseband, which answers no amplitude read (DC_OFFSET), and its PCM recorder needs the DMR loop-back mode, not FM receive
BOARD_NOT_WRITTEN += SPEAKER_SELECT	# no switch of a speaker microphone's speaker is known on the accessory jack yet
BOARD_NOT_WRITTEN += HOTSPOT_SPLIT	# the SCT driver has no continuous base station outbound
BOARD_NOT_WRITTEN += SFR	# needs the voice frames on the MCU in calls and receive between our bursts
BOARD_NOT_WRITTEN += NET_USRP	# needs a flat receive audio source: PC0 is band-passed on FM and digital channels alike (peak 1.2-1.8 kHz, 500 Hz 27 dB down), and the baseband's sample tap has no FM audio path yet
BOARD_REQUIRED := FM
# Beeps: a tone on PB9 through the radio's tone hook (radio_d168uv.c beep_tone()). The MCU has no PCM path to the
# speaker of its own
BOARD_NO_PCM := y
# The baseband carries the P25 voice codec's microphone and speaker as PCM (BOARD_MODEM_PCM, modem-sct.md 7.3)
BOARD_MODEM_PCM := y
# The core's storage in RadioFoundry's own NAND block ranges (d168uv.h)
CONFIG_NAND_STORAGE ?= y
