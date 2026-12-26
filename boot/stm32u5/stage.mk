# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# The STM32U5 first stage: the shared Cortex-M stage (boot/stage.mk) with the U5's part (boot.c), its flash
# (iflash_u5.c), clock, ADC and GPIO, and the U5 stub's OTG_FS USB device and helpers. SHA-256 in software only: the
# HASH unit's driver doesn't fit beside a board's external flash reader in the stage, and the hashes check against the
# plan either way. The clock code is the application's (clock.c)
include boot/stage.mk
BOOT_SRC += platform/stm32u5/iflash_u5.c platform/stm32u5/clock.c platform/stm32u5/adc.c platform/stm32u5/gpio.c \
	stub/common/stubusb_dwc2.c stub/stm32u5/u5stub_hw.c
BOOT_CFLAGS += -DSTM32U575xx -Istub/stm32u5 $(call TP_INCLUDES,-I$(CMSIS_CORE)/Include -I$(CMSIS_U5)/Include)
BOOT_DEPS += stub/common/stubusb_dwc2.h stub/stm32u5/u5stub_hw.h stub/stm32u5/u5stub_header.h
