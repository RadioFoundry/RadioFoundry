# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# GD-88 SoC B feature defaults. B runs no radio core: analog FM and DMR receive, the link to A and the watchdog. Every
# other switch is off and listed, one a line with the reason: unsupported where B has no display, keys, host port,
# transmitter or storage, so what needs one runs on A; not written where B's receiver could. ci's maximal
# configuration is this one.
# USB and USB_NETWORK are the platform's (platform/hrc7000/config.mk)
CONFIG_FM ?= y
CONFIG_SUBTONE ?= y
CONFIG_DMR ?= y
CONFIG_WATCHDOG ?= y
# Peek and poke through A (debuglink.md 3.24), with B's debug link server (board.mk, GD88B_DEBUG)
CONFIG_DEBUG_MEM ?= $(if $(filter 0,$(GD88B_DEBUG)),n,y)
BOARD_UNSUPPORTED += DMR_PRIVACY	# B has no display, keys or host port to use it: SoC A runs it on the bursts B hands over
BOARD_UNSUPPORTED += DMR_TALKER_ALIAS	# B has no display, keys or host port to use it: SoC A runs it on the bursts B hands over
BOARD_UNSUPPORTED += DMR_GPS	# B has no display, keys or host port to use it: SoC A runs it on the bursts B hands over
BOARD_UNSUPPORTED += DMR_SMS	# B has no display, keys or host port to use it: SoC A runs it on the bursts B hands over
BOARD_UNSUPPORTED += DMR_TMS	# B has no display, keys or host port to use it: SoC A runs it on the bursts B hands over
BOARD_UNSUPPORTED += DMR_ARS	# B has no display, keys or host port to use it: SoC A runs it on the bursts B hands over
BOARD_UNSUPPORTED += DMR_LRRP	# B has no display, keys or host port to use it: SoC A runs it on the bursts B hands over
BOARD_UNSUPPORTED += DMR_SIGNALING	# B has no display, keys or host port to use it: SoC A runs it on the bursts B hands over
BOARD_UNSUPPORTED += DMR_EMERGENCY	# B has no display, keys or host port to use it: SoC A runs it on the bursts B hands over
BOARD_UNSUPPORTED += DMR_ROAMING	# B has no display, keys or host port to use it: SoC A runs it on the bursts B hands over
BOARD_UNSUPPORTED += DMR_IP_GATEWAY	# B has no display, keys or host port to use it: SoC A runs it on the bursts B hands over
BOARD_UNSUPPORTED += DMR_UDP_COMPRESS	# B has no display, keys or host port to use it: SoC A runs it on the bursts B hands over
BOARD_UNSUPPORTED += DMR_CONTROL_STATION	# B has no display, keys or host port to use it: SoC A runs it on the bursts B hands over
BOARD_UNSUPPORTED += NET_TCP	# B has no host port, only the link to A: SoC A runs the network
BOARD_UNSUPPORTED += NET_KISS	# B has no host port, only the link to A: SoC A runs the network
BOARD_UNSUPPORTED += NET_HTTP	# B has no host port, only the link to A: SoC A runs the network
BOARD_UNSUPPORTED += NET_HTTP_GZIP	# B has no host port, only the link to A: SoC A runs the network
BOARD_UNSUPPORTED += NET_RIGCTL	# B has no host port, only the link to A: SoC A runs the network
BOARD_UNSUPPORTED += NET_APRSIS	# B has no host port, only the link to A: SoC A runs the network
BOARD_UNSUPPORTED += NET_USRP	# B has no host port, only the link to A: SoC A runs the network
BOARD_UNSUPPORTED += NET_PPP	# B has no host port, only the link to A: SoC A runs the network
BOARD_UNSUPPORTED += MDNS	# B has no host port, only the link to A: SoC A runs the network
BOARD_UNSUPPORTED += TFTP	# B has no host port, only the link to A: SoC A runs the network
BOARD_UNSUPPORTED += TFTP_IDDB	# B has no host port, only the link to A: SoC A runs the network
BOARD_UNSUPPORTED += SNMP	# B has no host port, only the link to A: SoC A runs the network
BOARD_UNSUPPORTED += HOSTLINK	# B has no host port, only the link to A (UART3)
BOARD_UNSUPPORTED += DEBUGLINK	# B has no host port, only the link to A (UART3)
BOARD_UNSUPPORTED += CPS_OPENFW	# B has no host port, only the link to A (UART3)
BOARD_UNSUPPORTED += CPS_FAST	# B has no host port, only the link to A (UART3)
BOARD_UNSUPPORTED += HOTSPOT	# B has no host port, only the link to A (UART3)
BOARD_UNSUPPORTED += HOTSPOT_SPLIT	# B has no host port, only the link to A (UART3)
BOARD_UNSUPPORTED += SFR	# B has no transmitter
BOARD_UNSUPPORTED += VFO	# B has no display or keys: SoC A runs the user interface
BOARD_UNSUPPORTED += VFO_FM	# B has no display or keys: SoC A runs the user interface
BOARD_UNSUPPORTED += VFO_DMR	# B has no display or keys: SoC A runs the user interface
BOARD_UNSUPPORTED += SCAN	# B has no display or keys: SoC A runs the user interface
BOARD_UNSUPPORTED += DUAL_WATCH	# B has no display or keys: SoC A runs the user interface
BOARD_UNSUPPORTED += CHANNEL_LIST	# B has no display or keys: SoC A runs the user interface
BOARD_UNSUPPORTED += CHANNEL_EDIT	# B has no display or keys: SoC A runs the user interface
BOARD_UNSUPPORTED += KEY_ASSIGN	# B has no display or keys: SoC A runs the user interface
BOARD_UNSUPPORTED += UI_COLOR	# B has no display or keys: SoC A runs the user interface
BOARD_UNSUPPORTED += UI_SETTINGS	# B has no display or keys: SoC A runs the user interface
BOARD_UNSUPPORTED += FONT_XL	# B has no display or keys: SoC A runs the user interface
BOARD_UNSUPPORTED += FONT_AA	# B has no display or keys: SoC A runs the user interface
BOARD_UNSUPPORTED += FONT_BIG	# B has no display or keys: SoC A runs the user interface
BOARD_UNSUPPORTED += DIAG	# B has no display or keys: SoC A runs the user interface
BOARD_UNSUPPORTED += BEEP	# B has no speaker path or transmitter of its own: SoC A does this
BOARD_UNSUPPORTED += FM_TX_TONES	# B has no speaker path or transmitter of its own: SoC A does this
BOARD_UNSUPPORTED += VOX	# B has no speaker path or transmitter of its own: SoC A does this
BOARD_UNSUPPORTED += VIBRATE	# B has no speaker path or transmitter of its own: SoC A does this
BOARD_UNSUPPORTED += BT	# B has no PTT or host port: SoC A runs the transmit side
BOARD_UNSUPPORTED += BT_AUDIO	# B has no PTT or host port: SoC A runs the transmit side
BOARD_UNSUPPORTED += BT_HOSTLINK	# B has no PTT or host port: SoC A runs the transmit side
BOARD_UNSUPPORTED += BT01	# B has no PTT or host port: SoC A runs the transmit side
BOARD_UNSUPPORTED += BT01_RF	# B has no PTT or host port: SoC A runs the transmit side
BOARD_UNSUPPORTED += SPEAKER_SELECT	# no speaker besides the one in the radio
BOARD_UNSUPPORTED += AUDIO_PROBE	# B has no speaker path or transmitter of its own: SoC A does this
BOARD_UNSUPPORTED += DTMF	# B has no transmitter
BOARD_UNSUPPORTED += BATTERY_SAVE	# SoC A powers B down and up
BOARD_UNSUPPORTED += STUB_ENTRY	# B's stub comes through its first stage and A's bridge
BOARD_UNSUPPORTED += NAND_STORAGE	# B keeps no settings: SoC A stores them
BOARD_UNSUPPORTED += TASK_STACKS	# B has no storage or display to report on: SoC A does this
BOARD_UNSUPPORTED += CRASH_SCREEN	# B has no storage or display to report on: SoC A does this
BOARD_UNSUPPORTED += CRASH_REPORT	# B has no storage or display to report on: SoC A does this
BOARD_UNSUPPORTED += FAULT_TRACE	# B has no storage or display to report on: SoC A does this
BOARD_UNSUPPORTED += AM_RX	# the air band, broadcast tuner and APRS are SoC A's
BOARD_UNSUPPORTED += BCAST_FM	# the air band, broadcast tuner and APRS are SoC A's
BOARD_UNSUPPORTED += APRS	# the air band, broadcast tuner and APRS are SoC A's
BOARD_UNSUPPORTED += APRS_RX	# the air band, broadcast tuner and APRS are SoC A's
BOARD_UNSUPPORTED += APRS_IGATE	# the air band, broadcast tuner and APRS are SoC A's
BOARD_UNSUPPORTED += GPS_SKY	# the GPS receiver and APRS are SoC A's
BOARD_NOT_WRITTEN += P25	# B's receiver can; B's app and the link to A take FM and DMR only so far (A alternates)
BOARD_NOT_WRITTEN += P25_TRUNK	# with P25 on B
BOARD_NOT_WRITTEN += P25_PHASE2	# with P25 on B
BOARD_NOT_WRITTEN += NXDN	# B's receiver can; B's app and the link to A take FM and DMR only so far (A alternates)
BOARD_UNSUPPORTED += AIR_RAW	# B has no host port, only the link to A (UART3)
# Every unsupported or not written switch defaults off, read before the platform's defaults (CONFIG_HOSTLINK among them)
$(foreach f,$(BOARD_UNSUPPORTED) $(BOARD_NOT_WRITTEN),$(eval CONFIG_$(f) ?= n))
# The receiver is the board: FM always (a configuration without DMR is still a receiver)
BOARD_REQUIRED := FM
# With DMR: the platform's linker script with the codec window at the top of SRAM and the modem SRAM table window
# (memory.ld) and its codec host (profile ids gd88b-<version>). Without DMR: A's FM-only script (the same layout)
ifeq ($(CONFIG_DMR),y)
MCU_DEFS += -DHRC_STUB_BASE=0x00045000u -DHRC_STUB_SIZE=0x00013000u
MCU_DEFS += -DHRC7000_RX_NEXT_SLOT_XOR=0u
else
LDSCRIPT := boards/gd88/fm_only.ld
CPU_RAM_SECTION :=
MCU_DEFS += -DHRC_STUB_BASE=0x00045000u -DHRC_STUB_SIZE=0x00013000u
endif
# No transmitter of its own for the user: the shared radio code refuses tx() in FM. In DMR it keys its own chip per
# burst as A's second transmitter (GD88B_DMR_TX, core/rx2/rx2_dmr.h: an SFR's repeat while A receives). 0: receive only
GD88B_DMR_TX ?= 1
MCU_DEFS += -DGD88_TX=0 -DGD88_BAND_LO_GPIO=0
ifeq ($(CONFIG_DMR),y)
MCU_DEFS += -DGD88_DMR_TX=$(GD88B_DMR_TX)
endif
# B's IF: A's is 45 MHz
MCU_DEFS += -DGD88_IF_HZ=51550000u
