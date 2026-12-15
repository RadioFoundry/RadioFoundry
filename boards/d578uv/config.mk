# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# AT-D578UV feature defaults (config/features.mk lists them all). Bring-up state: the
# bring-up records. RAM is the limit: 96 KB, no CCM
# DMR runs through the SCT3258 baseband, which carries its own vocoder and plays the voice to the codec itself
# (CAP_MODEM_VOICE). Its driver (drivers/modem/sct), the voice set-up and the RF side (receive,
# the transmit keying and the PA per burst) are written
CONFIG_DMR ?= y
# What needs the voice frames on the MCU is not written (below); with DMR on, what needs RAM this radio doesn't have
# is off: the USB network adapter and the IP gateway behind it take about 6 KB, zone sharing about 4.7 KB, Tier III
# trunking about 5 KB
CONFIG_HOTSPOT ?= n
CONFIG_SFR ?= n
# P25 and NXDN: the SCT3258 gives no symbols, so the MCU samples the RF chip's demodulator on PC0 and the soft
# modem makes them (rxtap_d578uv.c); to transmit, the baseband's codec DAC plays the soft modem's samples into chip 0's
# 4FSK entry (rxtap_d578uv.c). The MCU has no PCM path to the speaker or from the microphone: the baseband plays and
# encodes the NXDN voice (modem-sct.md 7), and carries the P25 voice codec's microphone and speaker as PCM
# (BOARD_MODEM_PCM, modem-sct.md 7.3), the codec on a task of its own. Together about 9.2 KB of RAM with the 2 KB
# sample ring and the codec; P25 trunking (about 1.5 KB more) doesn't fit beside them
BOARD_NO_PCM := y
BOARD_MODEM_PCM := y
CONFIG_P25_TRUNK ?= n
# RAM with P25 and NXDN on: satellite tracking (about 1.2 KB) and signaling tones (about 0.7 KB) don't fit beside them
CONFIG_SATELLITE_TLE ?= n
CONFIG_SIG_TONES ?= n
ifeq ($(CONFIG_DMR),y)
CONFIG_USB_NETWORK ?= n
CONFIG_ZONE_SHARE ?= n
CONFIG_DMR_TRUNK ?= n
endif
# 160x128 like the other 160x128 radios
CONFIG_FONT_XL ?= n
# The core's storage in RadioFoundry's own NAND block range
CONFIG_NAND_STORAGE ?= y
# PTT and keys from the Bluetooth module on UART4 (PC10 / PC11). Found by asking it at start,
# so a radio without the module (not every model has it) only shows it absent
CONFIG_BT_PTT ?= y
# Air band AM and broadcast FM receive run on the KTMicro receiver on PB6/PB7, AM behind side B's chips
#
# APRS receive samples the receive audio on PC0 (afsk_d578uv.c). It doesn't fit with DMR on:
# it takes about 11.6 KB (the demodulator, the station list and the 2 KB sample ring) and about 6.4 KB is free. With
# DMR off it fits with about 3.9 KB to spare, so it stays off there too unless asked for
CONFIG_APRS_RX ?= n
# The KISS TNC (docs/spec/packet.md 5) doesn't fit beside DMR either: its queue, tone buffer and host ring take about
# 2.6 KB more RAM than APRS alone, and the build is about 2.5 KB short with it. Without APRS receive it could only send
CONFIG_PACKET_TNC ?= n
# USRP needs PCM both ways (below)
CONFIG_NET_USRP ?= n
# What the radio's hardware can't do, one switch per line with the reason (tools/boards.py checks there is one;
# docs/build-config.md, "Unsupported, not written, unconfirmed")
BOARD_UNSUPPORTED += FONT_XL	# the 160x128 panel is too small for the large font (it is for 240 px and wider)
BOARD_UNSUPPORTED += VIBRATE	# no vibration motor (a mobile)
BOARD_UNSUPPORTED += SPEAKER_SELECT	# no speaker besides the one in the radio
# Left out of tools/ci.sh's maximal configuration: what doesn't fit the RAM with DMR on (above). The USB network adapter
# and everything that runs on it (about 30 KB together), zone sharing (about 6 KB there), Tier III trunking, P25
# trunking and Phase 2 on it, satellite tracking, signaling tones, the KISS TNC, voice capture (off by default, a bench
# tool; about 330 bytes). The packet layer's state (about 116 bytes beside what APRS had) left the build 120 bytes over,
# so three more that are off by default stay out too: Chinese (56 bytes of RAM), the anti-aliased font (40) and the
# backlight test pages (24). That leaves next to nothing: the next byte of RAM here needs another one out
MAXIMAL_SKIP := USB_NETWORK NET_PPP DMR_IP_GATEWAY NET_TCP NET_KISS NET_HTTP NET_HTTP_GZIP NET_WEBCTL NET_RIGCTL \
	NET_APRSIS MDNS TFTP TFTP_IDDB SNMP DMR_CONTROL_STATION ZONE_SHARE APRS_RX APRS_IGATE DMR_TRUNK DMR_TRUNK_TX \
	DMR_TRUNK_SUPL DMR_TRUNK_GW P25_TRUNK P25_PHASE2 SATELLITE_TLE SIG_TONES VOICE_CAPTURE PACKET_TNC \
	LANG_ZH CJK_GLYPHS LANG_DEFAULT_ZH FONT_AA BACKLIGHT_TEST
# (those two follow the debug link and beeps by default, so the maximal configuration turns them off by name)
MAXIMAL_VARS := CONFIG_SATELLITE_TLE=n CONFIG_SIG_TONES=n
# What the hardware can do but this radio's driver or glue doesn't yet
BOARD_NOT_WRITTEN += HOTSPOT	# needs the voice frames on the MCU: the baseband's frame bypass isn't written
BOARD_NOT_WRITTEN += HOTSPOT_SPLIT	# needs the hotspot (above)
BOARD_NOT_WRITTEN += SFR	# needs the voice frames on the MCU (above)
BOARD_NOT_WRITTEN += SFR_DUALPATH_RX	# needs SFR (above)
BOARD_NOT_WRITTEN += SFR_CWID	# needs SFR (above)
BOARD_NOT_WRITTEN += AUDIO_PROBE	# the probe taps an audio chip's PCM path; the voice stays in the baseband here
BOARD_NOT_WRITTEN += NET_USRP	# needs an audio tap (PCM both ways): the voice stays in the baseband, only receive audio reaches the MCU
BOARD_REQUIRED := FM
