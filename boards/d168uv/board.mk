# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# AnyTone AT-D168UV (handheld; sold also as the Radioddity GD-168 and the Radtel RT-7D): Artery AT32F403A + SCT3288 DMR
# baseband + one WX4818N transceiver + ST7735S 128x160 on an 8080 bus + 2 Gbit SPI NAND
PLATFORM   := gd32f30x
MCU        := at32f403a
# The image starts where the radio's bootloader starts the application
APP_BASE   := 0x08004000
BOARD_T_NAME := AT-D168UV
BOARD_PACKET_MODEM := y
BOARD_DIRS := boards/d168uv drivers/display/st7735 drivers/flash/spi_nand drivers/flash/nand_store drivers/input/keymatrix drivers/input/quadrature \
              drivers/rf/rfbus drivers/rf/subaudio drivers/rf/wx4818n drivers/bus/i2c_gpio drivers/bcast/rda5807m drivers/modem/sct drivers/audio/sample_tap drivers/audio/line_tap drivers/audio/line_tones \
              drivers/gps/nmea_line drivers/gps/gps_rx platform/gd32f30x/gps_uart
# The 128x160 panel in 16 colors, as on the other radios of this panel size
MCU_DEFS   += -DGFX_INDEXED=1 -DGFX_FB_BYTES=10240u -DGFX_MAX_ROWS=160u
# Bench knobs, e.g. D168UV_DEFS="-DD168UV_POWER_SWITCH=0" (power_d168uv.c)
D168UV_DEFS ?=
MCU_DEFS   += $(D168UV_DEFS)
# The core's storage on the NAND, with CONFIG_NAND_STORAGE; the FOTA image's blocks there with CONFIG_FOTA
BOARD_NAND_DIRS := drivers/flash/nand_sectors drivers/flash/nand_blocks drivers/flash/nand_fota
# FOTA (CONFIG_FOTA, docs/spec/fota.md): the image stages in the NAND (nand_d168uv.c, 4 KB units), the area in the top
# 32 KB of the internal flash holds the record and the plan only. The first stage (boot/gd32f30x, with the flash stub it
# starts when no application is whole) takes the 24 KB at APP_BASE (boot/README.md; 16 KB leaves too little room)
# and starts the application after them; it reads the NAND through stage_d168uv.c. The stack pointer at its first word
# is what the radio's loader checks. Built with or without CONFIG_FOTA: the stage gives the boot and charging screens
# and the loader either way, and the application keeps one address
BOARD_FOTA_AREA := 0x080F8000
BOARD_FOTA_SIZE := 0x00008000
BOARD_FOTA_IMAGE := y
MCU_DEFS   += -DFOTA_XFER_PROG_MAX=4096u
BOOT_STAGE := gd32f30x
BOOT_SIZE := 0x6000
# KEPT's origin in memory.ld: where the stage reads the restart word (the loader asked for)
BOOT_KEPT := 0x20037EF0
# The loader starts an image whose stack begins at 64 KB of SRAM
BOOT_RAM := 0x10000
BOOT_SIGNATURE := 00000120
BOOT_BOARD_SRC := boards/d168uv/stage_d168uv.c
BOOT_SHARED_SRC := drivers/flash/spi_nand/spi_nand.c drivers/flash/nand_fota/nand_fota.c drivers/display/st7735/st7735.c \
	boards/d168uv/lcd_d168uv.c
# The start task's deepest chain (make stack-check: 2,320 bytes, the satellite channel sync's zone write down to a NAND page move;
# 2,536 with DMR) needs more than the default 640 words with the port's 208 and the 128 margin. With DMR the radio task's
# (2,896 bytes, a DMR data packet down to the network services) needs more too
# The UI task: 1,736 bytes deep with P25 off (make stack-check), the overhead and margin
MCU_DEFS   += -DUI_TASK_STACK_WORDS=520
# YSF VW's voice codec gets its own RAM: the baseband codes the DMR voice, so no vocoder lends any
BOARD_YSF_VW_OWN := y
# The SCT link's readers (sct_link.h) for the dibit ring of P25 and NXDN
MCU_DEFS   += -DSCT_LINK_READERS=$(if $(filter y,$(CONFIG_P25) $(CONFIG_NXDN)),1,0)
# P25 and NXDN (CONFIG_P25, CONFIG_NXDN) deepen both, P25 trunking most (start 3,304 bytes, radio 3,760: make stack-check)
MCU_DEFS   += $(if $(filter y,$(CONFIG_DMR)),$(if $(filter y,$(CONFIG_P25) $(CONFIG_NXDN)),-DSTART_TASK_STACK=912 -DRADIO_TASK_STACK=1028,-DSTART_TASK_STACK=728 -DRADIO_TASK_STACK=836),-DSTART_TASK_STACK=672)
