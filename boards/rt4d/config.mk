# SPDX-License-Identifier: MIT
# RT-4D feature defaults (draft, bring-up). The part has 48 KB of SRAM and the image 246 KB of
# flash, so the core's maximal set does not fit; this is the smallest set that still boots.
#
# The DMR baseband is a black box on USART3: it frames and plays the voice itself. The radio has no
# discriminator tap to the MCU, so P25 and NXDN (the soft modem's samples) and the APRS receive tap
# cannot run on this hardware, whatever the flash budget.
CONFIG_DMR ?= n	# first bootable FM image: no digital modes, so board.dmr is never used
CONFIG_DMR_PRIVACY ?= n
CONFIG_DMR_AES ?= n
# The optional DMR services do not fit beside P25 and NXDN in 246 KB: measured, they cost 57,848 B of
# flash and 12,096 B of RAM (hardware-rt4d.md, sizes)
CONFIG_DMR_SMS ?= n	# texting: about 6.6 KB of RAM, which the codeplug layer now needs
CONFIG_DMR_TMS ?= n
CONFIG_DMR_ARS ?= n
CONFIG_DMR_LRRP ?= n
CONFIG_DMR_SIGNALING ?= n
CONFIG_DMR_EMERGENCY ?= n
CONFIG_DMR_ROAMING ?= n
CONFIG_DMR_TRUNK ?= n
CONFIG_DMR_TALKER_ALIAS ?= n
CONFIG_DMR_GPS ?= n
CONFIG_DMR_UDP_COMPRESS ?= n
CONFIG_FM ?= y
CONFIG_BEEP ?= y
CONFIG_VFO ?= y
CONFIG_VFO_DMR ?= n
CONFIG_SCAN ?= y
# DUAL_WATCH is derived from SCAN in config/features.mk; pinning it here made "CONFIG_SCAN=n" an
# invalid combination in the CI matrix.
CONFIG_CHANNEL_LIST ?= y
# CHANNEL_EDIT and ZONE_EDIT are derived from CHANNEL_LIST in config/features.mk. Setting them here as
# well made "CONFIG_CHANNEL_LIST=n" (a CI matrix entry) fail the dependency check.
CONFIG_CONTACT_EDIT ?= n
CONFIG_KEY_ASSIGN ?= y
CONFIG_UI_SETTINGS ?= y
CONFIG_VOLUME_BAR ?= y
CONFIG_CRASH_LOG ?= y
CONFIG_CRASH_REPORT ?= n	# its screen and report cost about 40 KB of flash
CONFIG_CRASH_SCREEN ?= n
CONFIG_LANG_ES ?= n	# one UI language: the budget is 246 KB
CONFIG_WATCHDOG ?= y
CONFIG_SUPPORT_INFO ?= y
CONFIG_CPS_OPENFW ?= n	# the CPS runs over the USB host link, which the UART pins rule out
CONFIG_CPS_FAST ?= n
CONFIG_STUB_ENTRY ?= n
CONFIG_DEBUGLINK ?= n
CONFIG_TASK_STACKS ?= n
CONFIG_UI_COLOR ?= n	# 1 bpp monochrome panel
CONFIG_FONT_XL ?= n
CONFIG_FONT_AA ?= n
CONFIG_FONT_BIG ?= n

# No USB: PA11/PA12 carry USART6, the K1 host link
CONFIG_USB ?= n
CONFIG_HOSTLINK ?= n
CONFIG_USB_NETWORK ?= n
CONFIG_NET_PPP ?= n

# Nothing that needs the USB network adapter or a bigger RAM
CONFIG_NET_TCP ?= n
CONFIG_NET_KISS ?= n
CONFIG_NET_HTTP ?= n
CONFIG_NET_HTTP_GZIP ?= n
CONFIG_NET_WEBCTL ?= n
CONFIG_NET_RIGCTL ?= n
CONFIG_NET_APRSIS ?= n
CONFIG_NET_USRP ?= n
CONFIG_MDNS ?= n
CONFIG_TFTP ?= n
CONFIG_SNMP ?= n
CONFIG_SFR ?= n
CONFIG_HOTSPOT ?= n
CONFIG_ZONE_SHARE ?= n
CONFIG_DMR_IP_GATEWAY ?= n
CONFIG_DMR_CONTROL_STATION ?= n

# No sample tap, so no soft-modem modes and no APRS receive
CONFIG_P25 ?= n
CONFIG_P25_TRUNK ?= n
CONFIG_NXDN ?= n
CONFIG_NXDN_SCRAMBLER ?= n
CONFIG_APRS ?= n
CONFIG_APRS_RX ?= n
CONFIG_APRS_IGATE ?= n

# No GPS receiver and no satellite tracking on this radio
CONFIG_GPS ?= n
CONFIG_GPS_SKY ?= n
CONFIG_SATELLITE_TLE ?= n
CONFIG_POSITION ?= n

# No Bluetooth module and no vibration motor
CONFIG_BT_PTT ?= n
CONFIG_VIBRATE ?= n

BOARD_UNSUPPORTED += BT_PTT	# no Bluetooth module on this radio
BOARD_UNSUPPORTED += VIBRATE	# no vibration motor
BOARD_UNSUPPORTED += NAND_STORAGE	# the data flash is SPI NOR, not SPI NAND
BOARD_UNSUPPORTED += APRS_RX	# no receive-audio path to the MCU: the baseband owns the audio
BOARD_UNSUPPORTED += GPS	# no GPS receiver on this radio
BOARD_UNSUPPORTED += GPS_SKY	# no GPS receiver on this radio
BOARD_UNSUPPORTED += UI_COLOR	# the panel is 1 bpp monochrome
BOARD_UNSUPPORTED += USB	# no USB data port: PA11/PA12 are USART6, the K1 host link
BOARD_UNSUPPORTED += USB_NETWORK	# the network adapter needs that USB port
BOARD_UNSUPPORTED += NET_PPP	# PPP runs over that USB port

# The port has no working digital path yet; FM is the mode it must build with.
BOARD_REQUIRED := FM

# Left out of tools/ci.sh's maximal configuration because the port does not carry them yet.
# Hardware could, the glue does not: the voice frames never reach the MCU (the HF6853 owns them).
BOARD_NOT_WRITTEN += HOTSPOT	# needs voice frames on the MCU: the baseband owns them
BOARD_NOT_WRITTEN += HOTSPOT_SPLIT	# needs the hotspot (above)
BOARD_NOT_WRITTEN += SFR	# needs the voice frames on the MCU (above)
BOARD_NOT_WRITTEN += SFR_DUALPATH_RX	# needs SFR (above)
BOARD_NOT_WRITTEN += SFR_CWID	# needs SFR (above)
BOARD_NOT_WRITTEN += VOICE_CAPTURE	# needs an audio tap: the voice stays in the baseband
# Not implemented for this port at all (no network path, no P25/NXDN stack wired to this radio).
BOARD_NOT_WRITTEN += NET_TCP NET_KISS NET_HTTP NET_HTTP_GZIP NET_WEBCTL NET_RIGCTL NET_APRSIS MDNS
BOARD_NOT_WRITTEN += TFTP TFTP_IDDB IDDB_COMPACT SNMP DMR_CONTROL_STATION ZONE_SHARE
BOARD_NOT_WRITTEN += APRS APRS_AFSK APRS_DMR APRS_IGATE SATELLITE_TLE
BOARD_NOT_WRITTEN += DMR_TRUNK DMR_TRUNK_TX DMR_TRUNK_SUPL DMR_TRUNK_GW DMR_IP_GATEWAY DMR_UDP_COMPRESS
BOARD_NOT_WRITTEN += P25 P25_TRUNK P25_PHASE2 NXDN NXDN_SCRAMBLER

# Left out of the maximal configuration for flash budget only (246 KB): these build, but not all at once.
MAXIMAL_SKIP := LANG_ZH CJK_GLYPHS LANG_DEFAULT_ZH LANG_ES LANG_IT LANG_FR LANG_DEFAULT_ES \
	LANG_DEFAULT_IT LANG_DEFAULT_FR FONT_XL FONT_AA DEBUGLINK DEBUG_MEM CPS_OPENFW CPS_FAST \
	TASK_STACKS CRASH_SCREEN FAULT_TRACE SUPPORT_INFO BACKLIGHT_TEST
