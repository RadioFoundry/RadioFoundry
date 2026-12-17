# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# The shared Cortex-M first stage (boot/stage.S, stage.c, stage.ld), included by a platform's boot/<platform>/stage.mk,
# which adds its own part (boot/<platform>/boot.c: stage_port.h), its flash writer (iflash.h), clock, ADC and GPIO, the
# platform stub's USB device and helpers, and its include paths. Here: the shared FOTA install logic (core/fota, the
# same code the host tests run), SHA-256 in software, the internal-flash FOTA port (platform/cortexm/fota_iflash.c),
# the loader that takes the platform's flash stub from the host for a radio with no application to start, and the
# screen. The board gives the area in BOOT_DEFS (FOTA_AREA_ADDR, FOTA_AREA_SIZE, FOTA_APP_ADDR) and its steps
# (boot/stage_board.h) as BOOT_BOARD_SRC.
BOOT_SRC := boot/stage.S boot/stage.c $(BOOT_DIR)/boot.c
BOOT_LD := boot/stage.ld
BOOT_SRC += core/fota/fota_stage.c core/fota/fota_record.c core/fota/fota_plan.c core/support/sha256.c \
	platform/cortexm/fota_iflash.c
BOOT_CFLAGS += -DBOOT_STAGE=1 -Iboot -I$(BOOT_DIR) -Idrivers -Iboards/$(BOARD) -DBOOT_BOARD_ID=\"$(BOARD)\" -std=gnu99 \
	-fno-tree-loop-distribute-patterns -ffunction-sections -Wl,--gc-sections -Icore -Ihal -Iplatform/$(PLATFORM)
BOOT_DEPS += $(wildcard core/fota/*.h) hal/hal_fota.h platform/$(PLATFORM)/iflash.h core/support/sha256.h \
	core/radio/battery.h boot/stage_board.h boot/stage_port.h $(BOOT_DIR)/stage_platform.h \
	$(wildcard boards/$(BOARD)/pins.h)
BOOT_LIBS += -lgcc
# The kept RAM (board.mk BOOT_KEPT, the board's memory.ld KEPT, which the application's link checks): the restart word
# where the application asks for the loader (HAL_REBOOT_LOADER)
$(if $(BOOT_KEPT),,$(error boards/$(BOARD)/board.mk: the $(BOOT_STAGE) stage needs BOOT_KEPT, KEPT's origin in memory.ld))
BOOT_CFLAGS += -DBOOT_KEPT_ADDR=$(BOOT_KEPT)u
# The SRAM the stage runs in: its data, then its stack down from the end, which its first word names and the radio's
# loader checks (BOOT_SIGNATURE). The stub from the computer is held above it until it starts, so the smallest chip's
# SRAM holds both. A platform's stage.mk sets it first for its smallest chip
BOOT_RAM ?= 0x10000
BOOT_CFLAGS += -Wl,--defsym=__boot_ram=$(BOOT_RAM)
# Link-time optimization: the shared code (the stub entry listener, the USB device) keeps only the paths BL2 takes
BOOT_CFLAGS += -flto

# The loader (boot/loader.c) with the stub entry's listener (core/stubentry, core/debuglink/dl_frame.c), so the radio
# with no application takes the flash stub from the host on the platform stub's USB device
BOOT_SRC += boot/loader.c core/stubentry/stub_link.c core/stubentry/stub_load.c core/debuglink/dl_frame.c
BOOT_CFLAGS += -Istub/common
BOOT_DEPS += boot/loader.h $(wildcard core/stubentry/*.h) core/debuglink/dl_frame.h

# The screen (boot/boot_gfx.h): icons, text and a progress bar on the board's panel (stage_board.h), and the table a flash
# stub draws through. pad.py fills in the table's CRC
BOOT_SRC += boot/boot_gfx.c
# A board without a battery (board.mk BOOT_NO_BATTERY := y) leaves out the battery's screens, their icons and checks
BOOT_CFLAGS += -DBOOT_BATTERY=$(if $(BOOT_NO_BATTERY),0,1)
BOOT_DEPS += boot/boot_gfx.h boot/boot_glyphs.inc
BOOT_PAD_ARGS += $(APP_BASE)
