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
# defaults, for the RAM. Radio: a scan step's DMR set-up looking up the talk target's
# name, down to a NAND read, 2420 bytes. Host: a debug link key store down to a NAND page move, 2100. UI: 1604. Input
# (the Bluetooth module's sends) 472, USB 520. With make stack-check's overhead and margin (336 bytes then, 280 now): 696, 612, 487, 202
# and 216 words. Start: a zone edit's write-back down to a NAND sector write with the codeplug's second materialize
# trip and an assertion's second capture, 2568, 712 words
MCU_DEFS   += -DRADIO_TASK_STACK=696 -DHOSTLINK_TASK_STACK=612 -DUI_TASK_STACK_WORDS=487 -DSTART_TASK_STACK=712
MCU_DEFS   += -DINPUT_TASK_STACK=202 -DUSB_TASK_STACK=216
# The debug log ring (core/debuglink/dlog.h): 576 B, about 8 lines, so Bluetooth and DMR privacy both fit the RAM
MCU_DEFS   += -DDLOG_RING_BYTES=576
# NXDN's receive filter in the soft modem (core/air/air_softmodem.h), on here first
MCU_DEFS   += -DAIR_SOFTMODEM_NXDN_RX=1
BOARD_DIRS := boards/d578uv drivers/display/st7735 drivers/flash/spi_nand drivers/flash/nand_store drivers/input/quadrature drivers/modem/sct drivers/audio/sample_tap \
              drivers/rf/rfbus drivers/rf/subaudio drivers/rf/qa4818 drivers/gps/nmea_line drivers/gps/gps_rx \
              platform/gd32f30x/gps_uart drivers/bcast/ktamfm drivers/bcast/rda5807m drivers/bus/i2c_gpio drivers/bluetooth drivers/bluetooth/cmd_at
# The core's storage on the NAND, with CONFIG_NAND_STORAGE; the FOTA image's blocks there with CONFIG_FOTA
BOARD_NAND_DIRS := drivers/flash/nand_sectors drivers/flash/nand_blocks drivers/flash/nand_fota
# FOTA (CONFIG_FOTA, docs/spec/fota.md): the image stages in the NAND (nand_d578uv.c, 4 KB units); the area at
# 0x082E0000 holds the record and the plan only. It sits near the top of the 3 MB, below the radio's own data at
# 0x082F5800, so the application can grow past 1 MB up to it (2896 KB). The first
# stage (boot/gd32f30x, with the flash stub it starts when no application is whole) takes the 16 KB at APP_BASE
# (boot/README.md) and starts the application after them; it reads the NAND through
# stage_d578uv.c. The stack pointer at its first word is what the radio's loader checks. Built with or
# without CONFIG_FOTA: the stage gives the boot screen and the way back to update mode either way, and the
# application keeps one address
BOARD_FOTA_AREA := 0x082E0000
BOARD_FOTA_SIZE := 0x00008000
BOARD_FOTA_IMAGE := y
MCU_DEFS   += -DFOTA_XFER_PROG_MAX=4096u
BOOT_STAGE := gd32f30x
BOOT_SIZE := 0x4000
# No battery: the stage leaves out the flat-battery and charging screens
BOOT_NO_BATTERY := y
# KEPT's origin in memory.ld: where the stage reads the restart word (the loader asked for)
BOOT_KEPT := 0x20017EF0
BOOT_SIGNATURE := 00c00020
BOOT_BOARD_SRC := boards/d578uv/stage_d578uv.c
BOOT_SHARED_SRC := drivers/flash/spi_nand/spi_nand.c drivers/flash/nand_fota/nand_fota.c drivers/display/st7735/st7735.c \
	boards/d578uv/lcd_d578uv.c
# The 160x128 panel in 16 colors (display_d578uv.c): the 4 bpp frame buffer is 10240 B and 128 rows, not the 40 KB / 160 row
# RGB565 default. A screen has at most 16 colors (core/ui/gfx.h); with CONFIG_FONT_AA the edge grays compete for them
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
