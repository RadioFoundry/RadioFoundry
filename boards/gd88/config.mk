# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# GD-88 SoC A feature defaults (config/features.mk lists them all). Bring-up state.
# Analog FM and DMR on the RF chip pair and the C7000 modem, the host link on UART1, settings on the SPI NAND, SoC B as the second receiver (dual watch), transmit on A's
# chip through B's PA (GD88_TX). The switches that are off are listed below; USB, PPP and TCP_CONNS follow the platform
# (platform/hrc7000/config.mk)
CONFIG_NAND_STORAGE ?= y
CONFIG_DMR ?= y
# Not written yet (the list below)
CONFIG_NET_USRP ?= n
# The split-duplex roles need a continuous base-station outbound that the per-burst TX path (B keys the PA per
# burst) doesn't have
CONFIG_HOTSPOT_SPLIT ?= n
# The 320x240 panel takes the large fonts (they are for 240 px and wider)
CONFIG_FONT_XL ?= y
CONFIG_FONT_AA ?= y
CONFIG_FONT_BIG ?= $(CONFIG_FONT_AA)
# The bezel hides the 320x240 panel's right edge (not the small glass's: display_gd88.c). 5 px still cut the status
# bar's % sign in half on the radio
CONFIG_DISPLAY_INSET_RIGHT ?= 10
# With DMR: the platform's linker script with the codec window at the top of SRAM and the modem SRAM table window
# (memory.ld), its codec host (profile ids gd88-<version>), the core's CPU state in .ram_lo and the runtime stub's load
# span inside the codec window (0x45000..0x58000). Without DMR: no codec window, the CPU state in .bss and the stub in
# the same span, above RAM (fm_only.ld). Bench knobs (dmr_gd88.c): GD88_DMR_RF_MODE, GD88_DMR_AF_GAIN
ifeq ($(CONFIG_DMR),y)
MCU_DEFS += -DHRC_STUB_BASE=0x00045000u -DHRC_STUB_SIZE=0x00013000u
ifneq ($(GD88_DMR_RF_MODE),)
MCU_DEFS += -DGD88_DMR_RF_MODE=$(GD88_DMR_RF_MODE)
endif
ifneq ($(GD88_DMR_AF_GAIN),)
MCU_DEFS += -DGD88_DMR_AF_GAIN=$(GD88_DMR_AF_GAIN)u
endif
# The voice-access flag on the slot the RX timeslot interrupt shows, as on the other HR_C7000 radios (same modem)
MCU_DEFS += -DHRC7000_RX_NEXT_SLOT_XOR=0u
GD88_DMR_TX_INVERT ?= 0
MCU_DEFS += -DGD88_DMR_TX_INVERT=$(GD88_DMR_TX_INVERT)
else
LDSCRIPT := boards/gd88/fm_only.ld
CPU_RAM_SECTION :=
MCU_DEFS += -DHRC_STUB_BASE=0x00045000u -DHRC_STUB_SIZE=0x00013000u
endif
# Transmit (common/gd88_rf.h): A's chip, B's PA. GD88_TX=0 builds a receiver
GD88_TX ?= 1
MCU_DEFS += -DGD88_TX=$(GD88_TX)
# A bench sweep of the reference trim: GD88_TX_CENTER=116 replaces the page's TX center byte
GD88_TX_CENTER ?=
ifneq ($(GD88_TX_CENTER),)
MCU_DEFS += -DGD88_TX_CENTER_OVERRIDE=$(GD88_TX_CENTER)
endif
# The RDA5807-class broadcast tuner (CAP_BCAST_FM, I2C 0x11 on PTA7 / PTA8); the air band isn't wired yet
CONFIG_BCAST_FM ?= y
CONFIG_AM_RX ?= n
# Left out of tools/ci.sh's maximal configuration: the radio languages, so that the maximal build fits the app region
MAXIMAL_SKIP := LANG_ES LANG_DEFAULT_ES LANG_FR LANG_DEFAULT_FR LANG_IT LANG_DEFAULT_IT LANG_ZH LANG_DEFAULT_ZH
# Off by default (docs/build-config.md, "Unsupported, not written, unconfirmed"), one switch a line with the reason.
# The hardware has each of these; the code for it on this radio isn't written yet. USB and USB_NETWORK are the
# platform's (no USB data port)
BOARD_NOT_WRITTEN += NET_USRP	# the host link stalls under USRP's PCM; another HR_C7000 board carries it at the same 115200 baud
BOARD_NOT_WRITTEN += HOTSPOT_SPLIT	# the per-burst TX path has no continuous base-station outbound yet (above)
BOARD_NOT_WRITTEN += AM_RX	# the air band isn't wired yet (board.radio->rx_am)
BOARD_NOT_WRITTEN += AUDIO_PROBE	# the probe's audio tap (board.audio_tap) isn't written for this radio
BOARD_NOT_WRITTEN += FREQ_SEARCH	# no board.freq_search (hal_freq_search.h) yet: the RF chip's counter and tone readout aren't wired
# DMR needs the codec merged for voice, so FM stays the one mode every configuration needs
BOARD_REQUIRED := FM
BOARD_UNSUPPORTED += SPEAKER_SELECT	# no speaker besides the one in the radio
