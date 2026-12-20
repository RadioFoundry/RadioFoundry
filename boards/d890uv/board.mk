# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# AnyTone AT-D890UV (handheld; sold also as the BTECH DA-7X2 and BridgeCom Maverick): STM32U575 + SCT3288 DMR baseband
# + two WX4818N transceivers + ST7735S 160x128 on an 8080 bus + 4 Gbit SPI NAND
PLATFORM   := stm32u5
MCU        := stm32u575
# The image starts where the radio's bootloader starts the application
APP_BASE   := 0x0800C000
BOARD_T_NAME := AT-D890UV
BOARD_DIRS := boards/d890uv drivers/bus/i2c_gpio drivers/display/st7735 drivers/flash/spi_nand drivers/flash/nand_store drivers/input/keymatrix \
              drivers/input/quadrature drivers/modem/sct drivers/rf/rfbus drivers/rf/rssi_cal drivers/rf/subaudio drivers/rf/wx4818n drivers/bcast/ktamfm drivers/gps/nmea_line drivers/gps/gps_rx drivers/optboard \
              platform/stm32u5/gps_uart drivers/audio/sample_tap drivers/audio/line_tap drivers/audio/line_tones drivers/audio/tap_stream drivers/bluetooth drivers/bluetooth/cmd_at
# The DMR baseband is a packet modem (hal_traits.h): it keeps the slots and plays the voice itself
BOARD_PACKET_MODEM := y
BOARD_YSF_VW_OWN := y
# The core's storage on the NAND, with CONFIG_NAND_STORAGE
BOARD_NAND_DIRS := drivers/flash/nand_sectors drivers/flash/nand_blocks drivers/flash/nand_fota
# The 160x128 panel in 16 colors (display_d890uv.c): the 4 bpp frame buffer, as on the other radios of this panel size
# The start task's deepest chain (make stack-check, with the port's 212 and the 128 margin: 2,540 bytes, with DMR 2,920
# in the deepest configuration, UI_SETTINGS off; the Bluetooth service's saves run there) needs more than the default 640 words, and the radio task's 2,896 more than
# its DMR default of 776 words.
# Bench knobs, e.g. D890UV_DEFS="-DD890UV_TAP_INVERT=0" (tap_d890uv.c)
D890UV_DEFS ?=
MCU_DEFS   += $(D890UV_DEFS)
# Expanded when used (MCU_DEFS is a recursive variable here): CONFIG_DMR is set after this file is read. The radio
# task's deepest chain (a scan tuning P25 starts the SCT's PCM through the audio mux) is 2956 bytes: 828 words
MCU_DEFS   += $(if $(filter y,$(CONFIG_DMR)),-DSTART_TASK_STACK=730 -DRADIO_TASK_STACK=828,-DSTART_TASK_STACK=672)
# The UI task's deepest chain is 1736 bytes: with make stack-check's overhead and margin, 519 words; 522 leaves room
# for FOTA's few more bytes
MCU_DEFS   += -DUI_TASK_STACK_WORDS=522
# The input task's deepest chain (the key scan sending to the Bluetooth microphone, down to a queue wait) is 696 bytes:
# with the overhead and margin, 1036; 272 words leaves a little more
MCU_DEFS   += -DINPUT_TASK_STACK=272
# NXDN's receive filter in the soft modem (core/air/air_softmodem.h): 9600 bit/s needs it
MCU_DEFS   += -DAIR_SOFTMODEM_NXDN_RX=1
MCU_DEFS   += -DGFX_INDEXED=1 -DGFX_FB_BYTES=10240u -DGFX_MAX_ROWS=128u
# The radio's bootloader installs from a copy the application stages in the NAND: RadioFoundry serves the update mode
# (core/appupdate, docs/spec/app-update.md)
BOARD_APP_UPDATE := y
# FOTA (CONFIG_FOTA, docs/spec/fota.md): the image stages in the NAND (nand_d890uv.c board_fota_image, 4 KB units), the
# area below the radio's own data at 0x081E4000 holds the record and the plan only. Up to 8192 chunks: a whole image of
# up to 1832 KB. The first stage (boot/stm32u5, with the flash stub it starts when no application is whole) takes the
# three pages at APP_BASE (24 KB: boot/README.md) and starts the application after
# them; it reads the NAND through stage_d890uv.c. The stack pointer at its first word is what the radio's loader checks.
# Built with or without CONFIG_FOTA: the stage gives the boot screen and the way back to update mode either way, and
# the application keeps one address
BOARD_FOTA_AREA := 0x081DC000
BOARD_FOTA_SIZE := 0x00008000
BOARD_FOTA_IMAGE := y
MCU_DEFS   += -DFOTA_XFER_PROG_MAX=4096u -DFOTA_XFER_MAX_CHUNKS=8192u
BOOT_STAGE := stm32u5
BOOT_SIZE := 0x6000
# KEPT's origin in memory.ld: where the stage reads the restart word (the loader asked for)
BOOT_KEPT := 0x200BFEF0
BOOT_SIGNATURE := 00000120
BOOT_BOARD_SRC := boards/d890uv/stage_d890uv.c
BOOT_SHARED_SRC := drivers/flash/spi_nand/spi_nand.c drivers/flash/nand_fota/nand_fota.c drivers/display/st7735/st7735.c \
	boards/d890uv/lcd_d890uv.c
