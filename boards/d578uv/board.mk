# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# AnyTone AT-D578UV (mobile), GD32F303 builds: GD32F303VK + SCT3258 DMR baseband + four QA4818N RF chips (BK4819-class) +
# ST7735S 160x128 on an 8080 bus. Radios built from mid-2022 carry an Artery AT32F43x
# instead, which this image doesn't run on
PLATFORM   := gd32f30x
MCU        := gd32f303
# The image starts where the vendor bootloader starts the application
APP_BASE   := 0x08006000
# Bench knobs, e.g. D578UV_DEFS="-DD578UV_LEVEL_IC=0" to keep SWD on
# board_t .name, the Artery build (boards/d578uva) has its own
BOARD_T_NAME := AT-D578UV
D578UV_DEFS ?=
MCU_DEFS   += $(D578UV_DEFS)
# Task stacks sized to their deepest chains (make stack-check, the default and maximal builds alike), not the core's
# defaults, for the RTOS heap's spare (freertos_board.h). Radio: a scan step's DMR set-up looking up the talk target's
# name, down to a NAND read, 2300 bytes. Host: a debug link key store down to a NAND page move, 2100. UI: 1588. Input 364,
# USB 520. With make stack-check's overhead and margin (336 bytes): 660, 612, 484, 180 and 216 words, 4 to 16 bytes to
# spare. Start: a zone edit's write-back down to a NAND sector write, 2292 (maximal), 660 words
MCU_DEFS   += -DRADIO_TASK_STACK=660 -DHOSTLINK_TASK_STACK=612 -DUI_TASK_STACK_WORDS=484 -DSTART_TASK_STACK=660
MCU_DEFS   += -DINPUT_TASK_STACK=180 -DUSB_TASK_STACK=216
# The debug log ring (core/debuglink/dlog.h): 512 B, about 7 lines, for RAM (768 before Bluetooth's raw line and
# Settings > Connections > Bluetooth took about 250 B)
MCU_DEFS   += -DDLOG_RING_BYTES=512
# The BT01 display hand mic (bt_d578uv.c, docs/spec/bt01-mic.md) doesn't fit: about 1.1 KB of RAM. Bluetooth PTT,
# keys and Settings > Connections > Bluetooth stay; the module's raw line keeps 64 reply bytes, not 256
MCU_DEFS   += -DD578UV_BT01=0 -DBT_AT_RAW_KEEP=64u
# NXDN's receive filter in the soft modem (core/air/air_softmodem.h), on here first
MCU_DEFS   += -DAIR_SOFTMODEM_NXDN_RX=1
BOARD_DIRS := boards/d578uv drivers/display/st7735 drivers/flash/spi_nand drivers/input/quadrature drivers/modem/sct drivers/audio/sample_tap \
              drivers/rf/rfbus drivers/rf/subaudio drivers/rf/qa4818 drivers/gps/nmea_line drivers/gps/gps_rx \
              platform/gd32f30x/gps_uart drivers/bcast/ktamfm drivers/bcast/rda5807m drivers/bus/i2c_gpio
# The core's storage on the NAND, with CONFIG_NAND_STORAGE
BOARD_NAND_DIRS := drivers/flash/nand_sectors drivers/flash/nand_blocks
# The 160x128 panel in 16 colors (display_d578uv.c): the 4 bpp frame buffer is 10240 B and 128 rows, not the 40 KB / 160 row
# RGB565 default. A screen has at most 16 colors (core/ui/gfx.h); with CONFIG_FONT_AA the edge grays compete for them
MCU_DEFS   += -DGFX_INDEXED=1 -DGFX_FB_BYTES=10240u -DGFX_MAX_ROWS=128u
# Hardware traits (hal/hal_traits.h): the SCT3258 is a packet modem that plays the voice, the air tap gives the
# demodulator's slope (rxtap_d578uv.c), side B has its own volume knob, and the board lists temperature sensors
BOARD_PACKET_MODEM := y
BOARD_SLOPE_TAP := y
BOARD_VOLUME_B := y
BOARD_TEMP := y
