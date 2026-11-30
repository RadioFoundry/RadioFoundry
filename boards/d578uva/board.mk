# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# AnyTone AT-D578UV (mobile), Artery builds (from mid-2022): AT32F435 + SCT3258 DMR baseband + four RF
# chips (QA4818N or WX4818N class) + ST7735S 160x128 on an 8080 bus. The wiring is the GD32F303
# builds', so the radio's code is boards/d578uv's, built here on the AT32F43x platform; this directory holds what
# differs: the platform, the memory layout and the feature defaults
PLATFORM   := at32f43x
MCU        := at32f435
# The image starts where the vendor bootloader starts the application, as on the GD32 builds
APP_BASE   := 0x08006000
# Bench knobs, e.g. D578UV_DEFS="-DD578UV_LEVEL_IC=0" to keep SWD on
# board_t .name (boards/d578uv/board.c): not the GD32 build's, so the tools tell the two apart
BOARD_T_NAME := AT-D578UV-AT32
D578UV_DEFS ?=
MCU_DEFS   += $(D578UV_DEFS)
# The deepest chains here end in a NAND read's lock, under which a kernel assert would capture the crash
# (crash_assert: its 88 bytes and the kernel's 136). In the maximal build the radio task's (a settings reload that
# releases PTT and polls the DMR call into its data receive) is 3184 bytes, the host task's (a debug link command)
# 2784, the UI's 1896 and the start task's (the first zone's channel at boot) 2328.
# With make stack-check's overhead and margin that's 882, 782, 558 and 668 words, 0 to 8 bytes to spare
MCU_DEFS   += -DRADIO_TASK_STACK=882 -DHOSTLINK_TASK_STACK=782 -DUI_TASK_STACK_WORDS=558 -DSTART_TASK_STACK=668
BOARD_DIRS := boards/d578uva boards/d578uv drivers/display/st7735 drivers/flash/spi_nand drivers/input/quadrature \
              drivers/modem/sct drivers/audio/sample_tap drivers/rf/rfbus drivers/rf/subaudio drivers/rf/qa4818 drivers/gps/nmea_line \
              drivers/gps/gps_rx platform/at32f43x/gps_uart drivers/bcast/ktamfm drivers/bcast/rda5807m drivers/bus/i2c_gpio
# Both RF chip classes, chosen per slot by a probe at start-up (boards/d578uv/d578uv.h): these builds' radios carry
# either. BOARD_RF_WX=n builds QA4818N-only, as on the GD32 builds
BOARD_RF_WX ?= y
ifeq ($(BOARD_RF_WX),y)
BOARD_DIRS += drivers/rf/wx4818n
endif
MCU_DEFS   += -DD578UV_RF_WX=$(if $(filter y,$(BOARD_RF_WX)),1,0)
# The core's storage on the NAND, with CONFIG_NAND_STORAGE
BOARD_NAND_DIRS := drivers/flash/nand_sectors drivers/flash/nand_blocks
# The 160x128 panel in 16 colors, as on the GD32 builds (boards/d578uv/board.mk)
MCU_DEFS   += -DGFX_INDEXED=1 -DGFX_FB_BYTES=10240u -DGFX_MAX_ROWS=128u
# Hardware traits (hal/hal_traits.h): the SCT3258 is a packet modem that plays the voice, the air tap gives the
# demodulator's slope (rxtap_d578uv.c), side B has its own volume knob, and the board lists temperature sensors
BOARD_PACKET_MODEM := y
BOARD_SLOPE_TAP := y
BOARD_VOLUME_B := y
BOARD_TEMP := y
