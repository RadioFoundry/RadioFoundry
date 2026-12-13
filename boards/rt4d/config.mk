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
CONFIG_SUBTONE ?= y
CONFIG_BEEP ?= y
CONFIG_DTMF ?= y
CONFIG_VFO ?= y
CONFIG_VFO_FM ?= y
CONFIG_VFO_DMR ?= n
CONFIG_SCAN ?= y
CONFIG_DUAL_WATCH ?= y
CONFIG_CHANNEL_LIST ?= y
CONFIG_CHANNEL_EDIT ?= y
CONFIG_ZONE_EDIT ?= y
CONFIG_CONTACT_EDIT ?= n
CONFIG_KEY_ASSIGN ?= y
CONFIG_UI_SETTINGS ?= y
CONFIG_VOLUME_BAR ?= y
CONFIG_BATTERY_SAVE ?= y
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
