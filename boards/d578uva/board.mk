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
# (crash_assert: its 88 bytes and the kernel's 136). The radio task's (a DMR data receive into the IP gateway's TFTP
# write, down to a NAND page move) is 3028 bytes, the host task's (a debug link key store) 2248, the UI's 1844, the
# start task's (a codeplug import's zone write, with the codeplug's second materialize trip) 2660, input (the Bluetooth module's sends) 472 and USB 568, the default and maximal builds alike.
# With make stack-check's overhead and margin (336 bytes then, 280 now) that's 842, 648, 532, 736, 202 and 228 words, 0 to 16
# bytes to spare. The UI task's depth moves with link-time optimization: inlining across the whole image put
# 8 more bytes in a codeplug read's frame when unrelated code changed elsewhere, so its 0 spare is that margin
MCU_DEFS   += -DRADIO_TASK_STACK=842 -DHOSTLINK_TASK_STACK=648 -DUI_TASK_STACK_WORDS=532 -DSTART_TASK_STACK=736
MCU_DEFS   += -DINPUT_TASK_STACK=202 -DUSB_TASK_STACK=228
# The debug log ring (core/debuglink/dlog.h): 1 KB, about 15 lines, for RAM
MCU_DEFS   += -DDLOG_RING_BYTES=1024
# NXDN's receive filter in the soft modem (core/air/air_softmodem.h), on here first
MCU_DEFS   += -DAIR_SOFTMODEM_NXDN_RX=1
BOARD_DIRS := boards/d578uva boards/d578uv drivers/display/st7735 drivers/flash/spi_nand drivers/flash/nand_store drivers/input/quadrature \
              drivers/modem/sct drivers/audio/sample_tap drivers/rf/rfbus drivers/rf/subaudio drivers/rf/qa4818 drivers/gps/nmea_line \
              drivers/gps/gps_rx platform/at32f43x/gps_uart drivers/bcast/ktamfm drivers/bcast/rda5807m drivers/bus/i2c_gpio drivers/bluetooth drivers/bluetooth/cmd_at
# Both RF chip classes, chosen per slot by a probe at start-up (boards/d578uv/d578uv.h): these builds' radios carry
# either. BOARD_RF_WX=n builds QA4818N-only, as on the GD32 builds
BOARD_RF_WX ?= y
ifeq ($(BOARD_RF_WX),y)
BOARD_DIRS += drivers/rf/wx4818n
endif
MCU_DEFS   += -DD578UV_RF_WX=$(if $(filter y,$(BOARD_RF_WX)),1,0)
# The processor, for the RF values that differ by it (boards/d578uv/rf_plan.h qa_set)
MCU_DEFS   += -DD578UV_AT32=1
# The core's storage on the NAND, with CONFIG_NAND_STORAGE
BOARD_NAND_DIRS := drivers/flash/nand_sectors drivers/flash/nand_blocks
# The GD32 builds' FOTA BL2 steps (boards/d578uv/stage_d578uv.c) stay out of the application; FOTA here waits for
# the AT32F43x platform's part of the BL2
BOOT_BOARD_SRC := boards/d578uv/stage_d578uv.c
# The 160x128 panel in 16 colors, as on the GD32 builds (boards/d578uv/board.mk)
MCU_DEFS   += -DGFX_INDEXED=1 -DGFX_FB_BYTES=10240u -DGFX_MAX_ROWS=128u
# Hardware traits (hal/hal_traits.h): the SCT3258 is a packet modem that plays the voice, the air tap gives the
# demodulator's slope (rxtap_d578uv.c), side B has its own volume knob, and the board lists temperature sensors
BOARD_PACKET_MODEM := y
BOARD_SLOPE_TAP := y
BOARD_VOLUME_B := y
BOARD_POWER_BUTTON := y
BOARD_TEMP := y
# No beeps while it transmits: the talk permit waits before keying (hal/hal_traits.h)
BOARD_BEEP_BEFORE_KEY := y
