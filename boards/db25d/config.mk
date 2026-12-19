# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# DB25-D feature defaults (config/features.mk lists them all). Bring-up state (docs/spec/hardware-db25d.md 9): analog FM
# on the BK4819s and the host link on UART1, settings stored on the SPI NAND, DMR receive and transmit on the shared
# modem glue with the codec recipe. The open-firmware CPS (qdmr, tools/cps_client.py) runs on the host link over the
# stored codeplug (hardware-db25d.md 6.6, 9). RAM is the limit, as on the other HR_C7000 boards: RadioFoundry has 216,576 B below the codec
# window (memory.ld). The switches that are off are listed below; USB, PPP and TCP_CONNS follow the platform
# (platform/hrc7000/config.mk)
# The core's storage over RadioFoundry's NAND block range (hardware-db25d.md 6.6)
CONFIG_NAND_STORAGE ?= y
# DMR (hardware-db25d.md 4.5, 9): receive and transmit checked on the SDR bench. Voice needs the codec merged (8). With
# it the hotspot (the MMDVM host port on UART1) is on: simplex whole calls through the same per-burst TX path as a call
# (hardware-db25d.md 9). CONFIG_VFO follows the default (the core's DMR VFO, checked on this radio)
CONFIG_DMR ?= y
# USRP voice over UDP needs 8 kHz 16-bit PCM both ways (128 kbit/s plus headers): more than the 115200 baud host port carries.
# On the radio it filled the link whenever a call was heard and the host link task stopped answering (core/usbaudio/usrp_net.c)
CONFIG_NET_USRP ?= n
# The split-duplex roles need a continuous base-station outbound that the per-burst TX path doesn't have: the core
# would refuse the role, so the 1.8 KB of RAM stays free
CONFIG_HOTSPOT_SPLIT ?= n
# The single frequency repeater (CONFIG_SFR, with dual-path RX and the CW ID) follows the default: RX and TX switch
# every slot on the per-burst retune, with the RF TX interrupt's lead and the TX off timed for it (hardware-db25d.md
# 4.5), checked on the SDR bench
# With DMR: the platform's linker script with the codec window at the top of SRAM and the modem SRAM table window
# (memory.ld), its codec host (the profile ids are db25d-2501, db25d-2409, db25d-2405, db25d-2307, db25d-020; hardware-db25d.md 8),
# the core's CPU state in .ram_lo and the runtime stub's load span inside the codec window (0x45000..0x58000; the
# universal stub copies itself to its run address). Without DMR: no codec window, the CPU state in .bss, and the stub
# in the 128 KB above it (fm_only.ld). Bench knobs (dmr_db25d.c, radio_db25d.c): DB25D_DMR_RF_MODE (the modem's RF_MODE word), DB25D_DMR_AF_GAIN
# (the main chip's AF DAC gain in DMR, 0-15), DB25D_DMR_SPK_SWITCH=1 (PTC18 stays high in DMR, as before)
ifeq ($(CONFIG_DMR),y)
MCU_DEFS += -DHRC_STUB_BASE=0x00045000u -DHRC_STUB_SIZE=0x00013000u
ifneq ($(DB25D_DMR_RF_MODE),)
MCU_DEFS += -DDB25D_DMR_RF_MODE=$(DB25D_DMR_RF_MODE)
endif
ifneq ($(DB25D_DMR_AF_GAIN),)
MCU_DEFS += -DDB25D_DMR_AF_GAIN=$(DB25D_DMR_AF_GAIN)
endif
DB25D_DMR_SPK_SWITCH ?= 0
MCU_DEFS += -DDB25D_DMR_SPK_SWITCH=$(DB25D_DMR_SPK_SWITCH)
# DMR transmit (hardware-db25d.md 4.5), checked on the SDR bench; DB25D_DMR_TX=0 builds receive only. DB25D_DMR_TX_INVERT=1
# flips the 4FSK polarity (the modem's RF_MODE bit 7) for a bench check against the stock setting
DB25D_DMR_TX ?= 1
DB25D_DMR_TX_INVERT ?= 0
MCU_DEFS += -DDB25D_DMR_TX=$(DB25D_DMR_TX) -DDB25D_DMR_TX_INVERT=$(DB25D_DMR_TX_INVERT)
else
LDSCRIPT := boards/db25d/fm_only.ld
CPU_RAM_SECTION :=
MCU_DEFS += -DHRC_STUB_BASE=0x00030000u -DHRC_STUB_SIZE=0x00020000u
endif
# ci's maximal configuration (CONFIG_DMR on) builds the DMR transmitter too
MAXIMAL_VARS := DB25D_DMR_TX=1
# Bench sweep of the reference trim: make BOARD=db25d DB25D_TX_CENTER=116 replaces the page's TX center byte (the bias the C7000
# modem drives into the TCXO, hardware-db25d.md 4.6). Unset: the page's value
DB25D_TX_CENTER ?=
ifneq ($(DB25D_TX_CENTER),)
MCU_DEFS += -DDB25D_TX_CENTER_OVERRIDE=$(DB25D_TX_CENTER)
endif
# APRS AFSK's tone level (radio_db25d.c, hardware-db25d.md 4.9): make BOARD=db25d DB25D_AFSK_AMP=n sets the PCM amplitude
# per level step for a bench sweep. Unset: the bench-set default
ifneq ($(DB25D_AFSK_AMP),)
MCU_DEFS += -DDB25D_AFSK_AMP=$(DB25D_AFSK_AMP)
endif
# APRS receive takes the main chip's FM audio from the modem's AF input (hardware-db25d.md 4.10), which needs the DMR
# glue's system interrupt (platform/hrc7000/fm_rx_audio.c). Without DMR it would only take RAM: the application's RAM
# window ends where the runtime stub's begins (fm_only.ld), and the CPS's request buffer needs the room (2 KB)
ifneq ($(CONFIG_DMR),y)
CONFIG_APRS_RX ?= n
endif
# The RDA5802N (CAP_BCAST_FM) isn't wired yet (the shared glue, platform/hrc7000 hrc_bcast, would carry it); the
# radio has no air band receive
CONFIG_BCAST_FM ?= n
CONFIG_AM_RX ?= n
# VOX reads the microphone level through hal_power_t.mic_level, which this board doesn't have yet
CONFIG_VOX ?= n
# 160x128 like the other 160x128 radios, which build without the large font
CONFIG_FONT_XL ?= n
# What the radio's hardware can't do, one switch per line with the reason (tools/boards.py checks there is one;
# docs/build-config.md, "Unsupported, not written, unconfirmed"): ci's maximal configuration leaves these off. USB
# and USB_NETWORK are in the platform's list.
BOARD_UNSUPPORTED += FONT_XL	# the 160x128 panel is too small for the large font (it is for 240 px and wider)
BOARD_UNSUPPORTED += FONT_BIG	# the 9x18 font is drawn only on panels 220 px and wider; this one is 160x128
BOARD_UNSUPPORTED += VIBRATE	# no vibration motor (owner, 2026-10-22)
BOARD_UNSUPPORTED += AM_RX	# no air band receive (owner, 2026-10-22)
# What the hardware can do but this radio's driver or glue doesn't yet, the same way: off by default, and off in ci's
# maximal configuration too
BOARD_NOT_WRITTEN += NET_USRP	# USRP's 8 kHz PCM both ways needs more than the host link's 115200 baud; it stalled the link here
BOARD_NOT_WRITTEN += HOTSPOT_SPLIT	# the per-burst TX path has no continuous base-station outbound yet (above)
BOARD_NOT_WRITTEN += BCAST_FM	# the RDA5802N broadcast receiver is fitted, its glue isn't written
BOARD_NOT_WRITTEN += VOX	# no hal_power_t.mic_level hook yet
# DMR needs the codec merged for voice, so FM stays the one mode every configuration needs
BOARD_REQUIRED := FM

# A Chinese character is 16 px tall (core/ui/cjk_font.h) and these layouts draw their words in the 6x12 font:
# there is no room for a 16 px line, and the CJK face must not be built in (docs/build-config.md)
BOARD_UNSUPPORTED += LANG_ZH	# a Chinese line needs 16 px; this layout draws its words in a smaller font
BOARD_UNSUPPORTED += LANG_DEFAULT_ZH	# needs LANG_ZH


# The HR_C7000 engine implements the hotspot MS outbound path (drivers/modem/hrc7000/hrc7000_dmr.c)
MCU_DEFS += -DHOTSPOT_MS_HW=1
BOARD_NOT_WRITTEN += BT_HOSTLINK	# no Bluetooth serial link is given as the host link's second port
BOARD_NOT_WRITTEN += BT_AUDIO	# no hands-free audio path is switched to a Bluetooth module
