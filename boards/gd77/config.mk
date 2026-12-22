# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# GD-77 feature defaults (config/features.mk lists them all). Bring-up state (docs/spec/hardware-gd77.md 12): the UI on
# the 128x64 display, keys, power and FM receive. DMR: the HR_C6000 slot engine, the voice port (SPI1) and the PCM
# stream are wired; the codec is the radio's own, merged on the user's machine (docs/spec/codec-gd77.md)
# Transmit, FM and DMR: off until the PA path and the calibration are confirmed on a radio. With y the bands allow it
# and tx() keys only with a valid calibration point (docs/build-config.md, "Board build variables")
CONFIG_GD77_TX ?= n
MCU_DEFS += -DCONFIG_GD77_TX=$(if $(filter y,$(CONFIG_GD77_TX)),1,0)
# USB serial (CDC-ACM) with the host link, the debug link and the open-firmware CPS (docs/spec/hardware-gd77.md 13)
# The radio's languages: off, as the image doesn't fit the flash below the codec slot with them (11 KB over with
# Spanish); the maximal configuration leaves them off too
CONFIG_LANG_ES ?= n
MAXIMAL_SKIP := LANG_ES LANG_IT LANG_FR LANG_ZH CJK_GLYPHS LANG_DEFAULT_ES LANG_DEFAULT_IT LANG_DEFAULT_FR LANG_DEFAULT_ZH
# What the radio's hardware can't do, one switch per line with the reason (tools/boards.py checks there is one;
# docs/build-config.md, "Unsupported, not written, unconfirmed"): off by default, and off in ci's maximal configuration
CONFIG_AM_RX ?= n
CONFIG_BCAST_FM ?= n
CONFIG_FAULT_TRACE ?= n
CONFIG_FONT_XL ?= n
CONFIG_UI_COLOR ?= n
BOARD_UNSUPPORTED += AM_RX	# no air band receiver: the AT1846S is FM only (docs/spec/airband-and-broadcast.md)
BOARD_UNSUPPORTED += BCAST_FM	# no broadcast receiver (docs/spec/hardware-gd77.md 1)
BOARD_UNSUPPORTED += NAND_STORAGE	# the data flash is a SPI NOR (docs/spec/hardware-gd77.md 6.2)
BOARD_UNSUPPORTED += VIBRATE	# no vibration motor (docs/spec/hardware-gd77.md 3.1)
BOARD_UNSUPPORTED += FONT_XL	# the 128x64 panel is too small for the large font (it is for 240 px and wider)
BOARD_UNSUPPORTED += FONT_AA	# a 1 bit panel: no edge grays
BOARD_UNSUPPORTED += UI_COLOR	# monochrome panel
BOARD_UNSUPPORTED += FONT_BIG	# the 9x18 font is drawn only on panels 220 px and wider; this one is 128x64
BOARD_UNSUPPORTED += BT	# no Bluetooth module
BOARD_UNSUPPORTED += BT_AUDIO	# no Bluetooth module
BOARD_UNSUPPORTED += BT_HOSTLINK	# no Bluetooth module
BOARD_UNSUPPORTED += BT01	# no Bluetooth module
BOARD_UNSUPPORTED += SPEAKER_SELECT	# no speaker besides the one in the radio
BOARD_UNSUPPORTED += FAULT_TRACE	# needs a host UART: the host port is USB only
# What the hardware can do but this radio's driver or glue doesn't yet, the same way.
CONFIG_HOTSPOT ?= n
CONFIG_ZONE_SHARE ?= n
CONFIG_USB_NETWORK ?= n
CONFIG_APRS ?= n
CONFIG_DTMF ?= n
CONFIG_FM_TX_TONES ?= n
CONFIG_VOX ?= n
BOARD_NOT_WRITTEN += HOTSPOT	# with the CPS on, its buffers overflow the 64 KB SRAM_L; nothing moves them to SRAM_U yet
BOARD_NOT_WRITTEN += HOTSPOT_SPLIT	# needs the hotspot (above)
BOARD_NOT_WRITTEN += ZONE_SHARE	# its air queue and fragment buffers overflow the 64 KB SRAM_L (4 KB over with it on); nothing moves them to SRAM_U yet
BOARD_NOT_WRITTEN += USB_NETWORK	# the network adapter personality (CDC-NCM) isn't brought up on this radio's USB
BOARD_NOT_WRITTEN += NET_PPP	# the IP stack isn't brought up on this radio
BOARD_NOT_WRITTEN += DMR_IP_GATEWAY	# rides the USB network adapter (above)
BOARD_NOT_WRITTEN += DMR_CONTROL_STATION	# needs the IP gateway (above)
BOARD_NOT_WRITTEN += NET_TCP	# a service of the USB network adapter (above)
BOARD_NOT_WRITTEN += NET_KISS	# a service of the USB network adapter (above)
BOARD_NOT_WRITTEN += NET_HTTP	# a service of the USB network adapter (above)
BOARD_NOT_WRITTEN += NET_HTTP_GZIP	# a service of the USB network adapter (above)
BOARD_NOT_WRITTEN += NET_WEBCTL	# a service of the USB network adapter (above)
BOARD_NOT_WRITTEN += NET_RIGCTL	# a service of the USB network adapter (above)
BOARD_NOT_WRITTEN += NET_APRSIS	# a service of the USB network adapter (above)
BOARD_NOT_WRITTEN += NET_USRP	# a service of the USB network adapter (above)
BOARD_NOT_WRITTEN += MDNS	# a service of the USB network adapter (above)
BOARD_NOT_WRITTEN += TFTP	# a service of the USB network adapter (above)
BOARD_NOT_WRITTEN += TFTP_IDDB	# a service of the USB network adapter (above)
BOARD_NOT_WRITTEN += SNMP	# a service of the USB network adapter (above)
BOARD_NOT_WRITTEN += APRS	# board.afsk (AFSK through the FM transmitter) isn't written for this radio
BOARD_NOT_WRITTEN += APRS_RX	# needs APRS (above)
BOARD_NOT_WRITTEN += APRS_IGATE	# needs APRS receive (above)
BOARD_NOT_WRITTEN += DTMF	# board.radio->tx_dtmf isn't written for this radio
BOARD_NOT_WRITTEN += FM_TX_TONES	# board.radio->tx_tone isn't written for this radio
BOARD_NOT_WRITTEN += VOX	# no hal_power_t.mic_level hook yet
BOARD_NOT_WRITTEN += GPS	# no receiver from the factory; the UART wiring for one fitted by a modification isn't written
BOARD_NOT_WRITTEN += GPS_SKY	# needs GPS (above)
CONFIG_P25 ?= n
CONFIG_NXDN ?= n
CONFIG_YSF ?= n
CONFIG_SPEAKER_SELECT ?= n
BOARD_NOT_WRITTEN += YSF	# needs board.air, as P25 (below)
BOARD_NOT_WRITTEN += AIR_RX_ADAPT	# options of the soft modem's receive, which isn't written here (P25, below)
BOARD_NOT_WRITTEN += P25_PHASE2	# needs P25 (below)
BOARD_NOT_WRITTEN += P25	# board.air (the HR_C6000 physical layer mode) isn't written for this radio
BOARD_NOT_WRITTEN += P25_TRUNK	# needs P25 (above)
BOARD_NOT_WRITTEN += NXDN	# needs board.air, as P25 (above)
BOARD_NOT_WRITTEN += NXDN_SCRAMBLER	# needs NXDN (above)
# Supported, but off by default: they don't fit the flash below the codec slot with the rest, or need what this build
# doesn't have yet. Not in either list above, so a leaner custom build can turn one on
# No GPS receiver is fitted (hardware-gd77.md 1), but one can be added by a modification, so GPS isn't unsupported: the
# wiring for such a module isn't written (below). The satellite data, which needs a position, is off with it
CONFIG_GPS ?= n
CONFIG_SATELLITE_TLE ?= n
# DMR trunking (about 39 KB) doesn't fit with the rest of the default image
CONFIG_DMR_TRUNK ?= n
# DMR roaming (12.6 KB) and what only does anything in transmit, which is off (CONFIG_GD77_TX above): the emergency
# alarm (3.2 KB), location answers and position reports (7.5 KB), registration (1.9 KB) and the signaling tone chains
# (5 KB). The plain beeps stay
CONFIG_DMR_ROAMING ?= n
CONFIG_DMR_EMERGENCY ?= n
CONFIG_DMR_LRRP ?= n
CONFIG_DMR_GPS ?= n
CONFIG_DMR_ARS ?= n
CONFIG_SIG_TONES ?= n
# Single frequency repeating transmits: off while transmit is (CONFIG_GD77_TX above)
CONFIG_SFR ?= n
# The maximal configuration leaves these off too: with them on, the image doesn't fit
MAXIMAL_SKIP += DMR_TRUNK DMR_TRUNK_TX DMR_TRUNK_SUPL DMR_TRUNK_GW SATELLITE_TLE SFR SFR_DUALPATH_RX SFR_CWID \
	DMR_ROAMING DMR_EMERGENCY DMR_LRRP DMR_GPS DMR_ARS SIG_TONES
# FM is the one mode this build has
BOARD_REQUIRED := FM
