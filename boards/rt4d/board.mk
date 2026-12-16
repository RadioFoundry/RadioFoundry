# SPDX-License-Identifier: MIT
# Draft RT-4D build facts. The platform is the existing AT32F43x platform for now; a dedicated
# at32f423 platform may replace it if the HAL diverges.
PLATFORM   := at32f423
MCU        := at32f423
# The factory loader keeps the first 10 KB (0x08000000-0x080027FF, five 2 KB sectors); the application starts at
# 0x08002800 and its vector table is copied there (SCB->VTOR). See docs/reverse-engineering/rt4d-evidence.md for how
# the base was established.
APP_BASE   := 0x08002800
BOARD_T_NAME := RT-4D

# TODO: confirm the BK4819/BK1080 driver directories.
BOARD_DIRS := boards/rt4d \
	drivers/display/st7567 \
	drivers/rf/rfbus \
	drivers/rf/bk4819 \
	drivers/rf/subaudio \
	drivers/flash/spi_nor \
	drivers/input/keymatrix \
	drivers/input/sharedptt \
	drivers/bus/i2c_gpio \
	drivers/bus/spi_bitbang

# 128x64 monochrome panel. TODO: confirm indexed/1bpp and the exact frame-buffer size.
# The FreeRTOS heap is 24 KB by default (platform/at32f423/FreeRTOSConfig.h). 11 KB is what lets DMR with
# talker alias, texting and GPS sit beside P25 and NXDN in 48 KB of SRAM: measured 48,536 B, and make
# stack-check passes (the least free is the idle task's 24 B)
MCU_DEFS += -DconfigTOTAL_HEAP_SIZE=12288
# Bring-up only: print each key's matrix bit on USART6 (PA11, 115200) to lock the physical key map
ifeq ($(KEY_PROBE),y)
MCU_DEFS += -DRT4D_KEY_PROBE
endif
MCU_DEFS += -DGFX_INDEXED=0 -DGFX_MAX_ROWS=64u -DGFX_FB_BYTES=1024u
# The RT-4D's receiver is hot: level 3 is the usable default here, not the core's 5
MCU_DEFS += -DRADIO_SQUELCH_DEFAULT=3

# Diagnostic build with K1 diagnostics + no-button updater (retains the resident updater at top of app flash).
ifeq ($(K1_UPDATE),y)
MCU_DEFS += -DRT4D_K1_UPDATE -DRT4D_DIAG
EXTRA_BIN_SECTIONS := .updater
endif

# Diagnostic: mirror HF6853 USART3 frames to the K1 port (USART6). Build with BB_TRACE=y.
ifeq ($(BB_TRACE),y)
MCU_DEFS += -DRT4D_BB_TRACE
endif

# Diagnostic: probe the HF6853 at boot and mirror the exchange to K1. Build with BB_PROBE=y.
ifeq ($(BB_PROBE),y)
MCU_DEFS += -DRT4D_BB_PROBE
endif

# Diagnostic: raw USART6 (PA11/PA12) echo on K1. Phase 1 polls STS/DT with no interrupt at all, phase 2 uses
# USART6_IRQn. Every byte prints its raw STS, so PA12/MUX8/pull/baud and the NVIC path are separated in one boot.
# Build with K1_ECHO=y.
ifeq ($(K1_ECHO),y)
MCU_DEFS += -DRT4D_K1_ECHO
endif
