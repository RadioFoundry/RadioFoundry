# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Baofeng DM-1702 / DM-X: STM32F405VG + HR_C6000 + AT1846S (docs/spec/hardware-dm1702.md 1.1, 3). Bring-up image:
# USB, the ST7735S display on the FSMC and its backlight, the keypad on the display's data lines and PTT (7, 14.5),
# the battery and volume readings, and FM receive on the AT1846S (15).
# The radio's other wiring is unknown, so the rest of its interfaces are placeholders in board.c until traced
# (section 12)
PLATFORM   := stm32f4
MCU        := stm32f405
# The HSE crystal: 8 MHz (hardware-dm1702.md 14.1; the measuring start-up read 8.03 MHz against the HSI). board.c sets
# the PLL from it
HSE_VALUE  := 8000000
# The image starts at sector 2, where the vendor bootloader starts it; sectors 0 (bootloader) and 1 (configuration
# block with the anti-cloning value) are never written (hardware-dm1702.md 1.3, 10.2)
APP_BASE   := 0x08008000
BOARD_DIRS := boards/dm1702 platform/stm32f4/fsmc_lcd platform/stm32f4/fsmc_keypad drivers/display/st7735 \
	drivers/input/keymatrix drivers/bus/i2c_gpio platform/stm32f4/adc_scan \
	drivers/rf/at1846s drivers/rf/subaudio drivers/modem/hrc6000 drivers/modem/hrc_common \
	platform/stm32f4/spi_flash drivers/flash/spi_nor platform/stm32f4/hrc platform/stm32f4/hrc_afsk \
	drivers/gps/nmea_line drivers/gps/gps_rx platform/stm32f4/gps_uart
# The transmitter (radio_dm1702.c, hardware-dm1702.md 15.14, 15.17): FM and DMR, both power levels, with the PA drive
# from the radio's own factory calibration and no transmission without it. TX=n builds an image that never transmits,
# TX_HIGH=n one that keeps to the low power level; build either into its own directory, e.g.
# make BOARD=dm1702 TX=n BUILD=build/dm1702-rx
TX ?= y
TX_HIGH ?= y
# The codec descriptor at the end of the merged codec, below the last 4 KB the vendor update can't write (memory.ld;
# stockfw.py's DM-1702 placement, "desc")
MCU_DEFS += -DCODEC_DESC_ADDR=0x080F6000u
# The open-firmware image's data flash addresses, as the flash map has them (flash_dm1702.c): core/codeplug's fallback
# when a driver has no map, kept the same
MCU_DEFS += -DCODEPLUG_OPENFW_EEPROM_BASE=0xD00000u -DCODEPLUG_OPENFW_FLASH_BASE=0xD20000u
MCU_DEFS += -DDM1702_TX=$(if $(filter y,$(TX)),1,0) -DDM1702_TX_HIGH=$(if $(filter y,$(TX_HIGH)),1,0)
# The battery divider on PA1 (power_dm1702.c): battery voltage / PA1 voltage x 1000, measured on the owner's radio
# against a meter at two charge levels (board.battery.pin_mv, the average of three readings, receiving): 8.06 V over
# 2624 gives 3072, 7.92 V over 2588 gives 3060; 3066 is their average, within 0.2 % of both. To check it again, read
# board.battery.pin_mv in the debug link's board view and the battery with a meter at the same time; BATT_DIV_X1000 =
# meter mV * 1000 / pin_mv, e.g. make BOARD=dm1702 BATT_DIV_X1000=3080
BATT_DIV_X1000 ?= 3066
MCU_DEFS += -DDM1702_BATT_DIV_X1000=$(BATT_DIV_X1000)u
# Display bench knobs (display_dm1702.c has the words), set from what the screen shows, e.g.
# make BOARD=dm1702 LCD_MADCTL_XOR=0x08 BUILD=build/dm1702-bgr
# LCD_MADCTL_XOR: MADCTL bits flipped on the landscape default (0x80 left-right, 0x40 top-bottom, 0x08 red/blue);
# LCD_INVERT=y: display inversion on; LCD_COL_OFFSET, LCD_ROW_OFFSET: the panel address of visible pixel (0, 0)
LCD_MADCTL_XOR ?= 0x00
LCD_INVERT ?= n
LCD_COL_OFFSET ?= 0
LCD_ROW_OFFSET ?= 0
# The display bus write cycle in HCLK cycles (display_dm1702.c): LCD_ADDSET (max 15), LCD_DATAST (1-255), LCD_BUSTURN
# (max 15). Empty keeps the driver's default
LCD_ADDSET ?=
LCD_DATAST ?=
LCD_BUSTURN ?=
MCU_DEFS += $(if $(LCD_ADDSET),-DDM1702_LCD_ADDSET=$(LCD_ADDSET)) $(if $(LCD_DATAST),-DDM1702_LCD_DATAST=$(LCD_DATAST)) \
	$(if $(LCD_BUSTURN),-DDM1702_LCD_BUSTURN=$(LCD_BUSTURN))
MCU_DEFS += -DDM1702_LCD_MADCTL_XOR=$(LCD_MADCTL_XOR) -DDM1702_LCD_INVERT=$(if $(filter y,$(LCD_INVERT)),1,0) \
	-DDM1702_LCD_COL_OFFSET=$(LCD_COL_OFFSET) -DDM1702_LCD_ROW_OFFSET=$(LCD_ROW_OFFSET)
# LCD_PROBE=y: the display probe image, a bring-up build (hardware-dm1702.md 14.5): before the display driver starts,
# the LCD controller's ID registers read on FSMC bank 1 through each candidate RS line and enable pin
# (display_dm1702.c), results in the board view (lcd.*). It drives PE3-PE5 and the address lines A16 and A18-A21, which the
# default image leaves alone.
# Build it into its own directory: make BOARD=dm1702 LCD_PROBE=y BUILD=build/dm1702-lcdprobe
LCD_PROBE ?= n
ifeq ($(LCD_PROBE),y)
BOARD_DIRS += platform/stm32f4/fsmc_lcd_probe drivers/display/lcd_id
MCU_DEFS += -DDM1702_LCD_PROBE=1
else
MCU_DEFS += -DDM1702_LCD_PROBE=0
endif
# Which USB core the micro USB port is wired to is unknown (hardware-dm1702.md 14.1, 14.3 M9): one image for each.
# pa11 (the default): the OTG_FS core on PA11/PA12; pb14: the OTG_HS core's full speed PHY on PB14/PB15
# (build/dm1702-pb14/rfoundry_dm1702-pb14.bin). board.toml [[build_options]] has the words
BUILD_OPTIONS := USB_PINS
USB_PINS_VALUES := pa11 pb14
STM32_USB_CORE = $(if $(filter pb14,$(USB_PINS)),hs_fs,fs)
# The 160x128 gallery class is drawn in 16 colors: a 4 bpp frame buffer of 10240 B and 128 rows, not the 40 KB / 160 row
# RGB565 default. A screen has at most 16 colors (core/ui/gfx.h)
MCU_DEFS   += -DGFX_INDEXED=1 -DGFX_FB_BYTES=10240u -DGFX_MAX_ROWS=128u
