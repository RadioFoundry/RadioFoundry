# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# The GD32F30x / AT32F403A BL2: the shared Cortex-M stage (boot/stage.mk) with this platform's part (boot.c), its
# flash controller (fmc.c, iflash_gd32.c, shared with the flash stub and RadioFoundry), clock, ADC and GPIO, and the
# GD32 stub's USBD device. Its waits run on the stage's clock, which feeds the watchdog
# 48 KB unless the board sets more: the GD32F303 comes with 64 KB of SRAM too, where the 8 KB stub still fits below
# the kept RAM at its end
BOOT_RAM ?= 0xC000
include boot/stage.mk
BOOT_SRC += platform/gd32f30x/fmc.c platform/gd32f30x/iflash_gd32.c platform/gd32f30x/clock.c \
	platform/gd32f30x/adc.c platform/gd32f30x/gpio.c stub/gd32f30x/gd32stub_usb.c
# The part (board.mk MCU): clock.c, fmc.c and the density word differ on the AT32F403A
BOOT_CFLAGS += $(filter -DMCU_%,$(MCU_DEFS))
BOOT_CFLAGS += -DFMC_MS=stub_ms -Istub/gd32f30x $(call TP_INCLUDES,-I$(CMSIS_CORE)/Include)
BOOT_DEPS += platform/gd32f30x/fmc.h stub/gd32f30x/gd32stub_usb.h stub/gd32f30x/gd32stub_header.h
