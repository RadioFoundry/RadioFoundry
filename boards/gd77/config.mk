# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# GD-77 feature defaults (config/features.mk lists them all). Bring-up state (docs/spec/hardware-gd77.md 12): the UI on
# the 128x64 display, keys, power and FM receive. DMR: the HR_C6000 slot engine, the voice port (SPI1) and the PCM
# stream are wired; the codec is the radio's own, merged on the user's machine (docs/spec/codec-gd77.md)
# Transmit, FM and DMR: off until the PA path and the calibration are confirmed on a radio. With y the bands allow it
# and tx() keys only with a valid calibration point (docs/build-config.md, "Board build variables")
CONFIG_GD77_TX ?= n
MCU_DEFS += -DCONFIG_GD77_TX=$(if $(filter y,$(CONFIG_GD77_TX)),1,0)
# Bench cap for a first transmit with no dummy load: every transmission drives this percentage of the calibrated LOW
# power drive, whatever power the channel asks for. 100 (the default) is no cap
CONFIG_GD77_TX_DRIVE_PCT ?= 100
MCU_DEFS += -DCONFIG_GD77_TX_DRIVE_PCT=$(CONFIG_GD77_TX_DRIVE_PCT)
# Codeplug writes in place on a radio with a 1 MB data flash (saving a channel, a CPS write): off until confirmed on a
# radio. With y the core's journal goes into the EEPROM and the NOR's rewrite copy (docs/spec/hardware-gd77.md 6.3)
CONFIG_GD77_CODEPLUG_WRITE ?= n
MCU_DEFS += -DCONFIG_GD77_CODEPLUG_WRITE=$(if $(filter y,$(CONFIG_GD77_CODEPLUG_WRITE)),1,0)
# USB serial (CDC-ACM) with the host link, the debug link and the open-firmware CPS (docs/spec/hardware-gd77.md 13)
# The radio's languages: off, as the image doesn't fit the flash below the codec slot with them (11 KB over with
# Spanish); the maximal configuration leaves them off too
CONFIG_LANG_ES ?= n
MAXIMAL_SKIP := LANG_ES LANG_IT LANG_FR LANG_CS LANG_ZH CJK_GLYPHS LANG_DEFAULT_ES LANG_DEFAULT_IT LANG_DEFAULT_FR LANG_DEFAULT_CS LANG_DEFAULT_ZH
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
BOARD_UNSUPPORTED += VOLUME_BAR	# the volume knob is analog, on the audio path: the MCU never reads it
BOARD_UNSUPPORTED += FAULT_TRACE	# needs a host UART: the host port is USB only
# What the hardware can do but this radio's driver or glue doesn't yet, the same way. The watchdog is the platform's
# (platform/k22f/config.mk)
CONFIG_ZONE_SHARE ?= n
CONFIG_USB_NETWORK ?= n
CONFIG_APRS_RX ?= n
CONFIG_APRS_IGATE ?= n
CONFIG_VOX ?= n
BOARD_NOT_WRITTEN += HOTSPOT_SPLIT	# the split duplex outbound (hal_dmr_modem bs_*) isn't in this radio's DMR glue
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
BOARD_NOT_WRITTEN += APRS_RX	# the received FM audio isn't sampled on this radio (board.afsk rx_start, an audio tap)
BOARD_NOT_WRITTEN += APRS_IGATE	# needs APRS receive (above)
BOARD_NOT_WRITTEN += VOX	# no hal_power_t.mic_level hook yet
BOARD_NOT_WRITTEN += AUDIO_PROBE	# the probe's audio tap (board.audio_tap) isn't written for this radio
BOARD_NOT_WRITTEN += GPS	# no receiver from the factory; the UART wiring for one fitted by a modification isn't written
BOARD_NOT_WRITTEN += GPS_SKY	# needs GPS (above)
# Supported, but off by default: they don't fit the flash below the codec slot with the rest, or need what this build
# doesn't have yet. Not in either list above, so a leaner custom build can turn one on
# No GPS receiver is fitted (hardware-gd77.md 1), but one can be added by a modification, so GPS isn't unsupported: the
# wiring for such a module isn't written (below). The satellite data, which needs a position, is off with it
CONFIG_GPS ?= n
CONFIG_SATELLITE_TLE ?= n
# DMR trunking (about 39 KB) doesn't fit with the rest of the default image. Without dual watch, roaming, the debug link
# and the trunking debug link extras (SUPL, GW) it does, with transmit (board.toml's czech-trunk build)
CONFIG_DMR_TRUNK ?= n
# P25 and NXDN (board.air: the HR_C6000 physical layer mode, dmr_gd77.c) don't fit with the rest either: each is a
# build of its own with less of the rest (board.toml's czech-p25 and czech-nxdn builds)
CONFIG_P25 ?= n
CONFIG_NXDN ?= n
# D-STAR (about 34 KB, receive only: board.audio_tap, tap_gd77.c) the same: a build without the debug link holds it
CONFIG_DSTAR ?= n
CONFIG_DSTAR_TX ?= n
# YSF the same: with the soft modem's options about 36 KB, the size of the debug link it takes the place of. English
# only: the Czech strings and font don't fit beside it (board.toml's ysf build)
CONFIG_YSF ?= n
# DMR roaming (about 11 KB) and AES privacy (about 5 KB) don't fit with the rest either: the image was 9 KB over the
# codec slot with them. A build without the debug link (about 16 KB) has room for one of them, or for the MMDVM hotspot
# (about 12 KB; board.toml's ci builds)
CONFIG_DMR_ROAMING ?= n
CONFIG_DMR_AES ?= n
CONFIG_HOTSPOT ?= n
# APRS (positions over DMR, beacons on FM through the tone generator) the same: about 12 KB
CONFIG_APRS ?= n
# Editing zones on the radio (about 8 KB) the same: the default image was 5 KB over the codec slot with it. Zones come
# from the codeplug
CONFIG_ZONE_EDIT ?= n
# The crash report goes out over DMR: off while transmit is (CONFIG_GD77_TX above)
CONFIG_CRASH_REPORT ?= n
# Single frequency repeating transmits: off while transmit is (CONFIG_GD77_TX above)
CONFIG_SFR ?= n
# The maximal configuration leaves these off too: with them on, the image doesn't fit
MAXIMAL_SKIP += ZONE_EDIT VOICE_CAPTURE DSTAR DSTAR_TX P25 P25_TRUNK NXDN NXDN_SCRAMBLER YSF YSF_VW AIR_RX_ADAPT HOTSPOT CRASH_REPORT APRS DMR_ROAMING DMR_AES DMR_TRUNK DMR_TRUNK_TX DMR_TRUNK_SUPL DMR_TRUNK_GW SATELLITE_TLE SFR SFR_DUALPATH_RX SFR_CWID
# Keep room for build provenance in the maximal image. The backlight test is a bench screen.
MAXIMAL_SKIP += BACKLIGHT_TEST
# FM is the one mode this build has
BOARD_REQUIRED := FM
