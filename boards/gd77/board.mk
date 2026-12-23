# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Radioddity GD-77 / TYT MD-760: NXP MK22FN512 (Kinetis K22F, Cortex-M4F) + HR_C6000 + AT1846S + 128x64 monochrome
# UC1701 / ST7567-class LCD on a bit-banged serial bus. The image is the raw application for
# flash 0x4000, and with the codec's source file in codecs/ the image with the codec merged in (tools/k22f_codec.py).
# `rfoundry` and the web flasher put it into the radio's update file format
PLATFORM   := k22f
# The image starts behind the radio's 16 KB bootloader (memory.ld)
APP_BASE   := 0x00004000
BOARD_DIRS := boards/gd77 drivers/rf/at1846s drivers/rf/subaudio drivers/modem/hrc6000 drivers/modem/hrc_common \
	drivers/display/st7567 drivers/flash/spi_nor drivers/flash/i2c_eeprom drivers/flash/eeprom_flash drivers/cal drivers/input/keymatrix drivers/bus/i2c_gpio drivers/bus/spi_gpio
# The 128x64 panel at 1 bit a pixel: a 1 KB frame buffer of 64 rows instead of the 40 KB default
MCU_DEFS   += -DGFX_FB_BYTES=1024u -DGFX_MAX_ROWS=64u
# A 1 MB data flash has no room: the settings go to the free end of the EEPROM (eeprom_gd77.c)
BOARD_SETTINGS_FLASH := y
# The open-firmware codeplug images where the flash map has them (storage_gd77.h), not at the STM32 defaults
MCU_DEFS   += -DCODEPLUG_OPENFW_EEPROM_BASE=0x100000u -DCODEPLUG_OPENFW_FLASH_BASE=0x120000u
# Bring-up knobs, e.g. GD77_DEFS="-DGD77_I2C_A_HW=1 -DGD77_CLOCK_TARGET=1"
GD77_DEFS ?=
MCU_DEFS   += $(GD77_DEFS)
# The codec's descriptor is the last 128 bytes below this address (platform/cortexm/codec_desc.h)
MCU_DEFS   += -DCODEC_FLASH_END=0x0007B780u
