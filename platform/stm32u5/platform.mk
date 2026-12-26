# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# STM32U5: arm-none-eabi GCC, Cortex-M33 hard float, register-level platform code on ST's CMSIS device header
# (third_party/cmsis-device-u5) + CMSIS core, FreeRTOS's Cortex-M33 port without TrustZone, TinyUSB's dwc2 driver on
# the OTG_FS core
# The pinned release in ~/opt (platform.toml [toolchain] version), else the last one there by name,
# else /usr/bin
ARM_GCC_PIN := $(shell tools/platform_toolchain.sh stm32u5 version 2>/dev/null)
ARM_GCC_DIR ?= $(or $(firstword $(wildcard $(HOME)/opt/arm-gnu-toolchain-$(ARM_GCC_PIN)-*-arm-none-eabi/bin/)),$(lastword $(sort $(wildcard $(HOME)/opt/arm-gnu-toolchain-*-arm-none-eabi/bin/))),/usr/bin/)
CROSS ?= $(ARM_GCC_DIR)arm-none-eabi-
CC := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
SIZE := $(CROSS)size

CPUFLAGS := -mcpu=cortex-m33 -mthumb -mfpu=fpv5-sp-d16 -mfloat-abi=hard
# Bytes a task's stack holds beyond its call chain (make stack-check): the exception frame as on the Cortex-M4F
# (27 words, platform/stm32f4/platform.mk), and the CM33 port's context switch adds PSPLIM, lr, r4-r11 and s16-s31
# (26 words): 53 words
STACK_OVERHEAD := 212

CMSIS_CORE := third_party/cmsis-core
CMSIS_U5 := third_party/cmsis-device-u5
RTOS := third_party/FreeRTOS-Kernel
RTOS_PORT := $(RTOS)/portable/GCC/ARM_CM33_NTZ/non_secure
TUSB := third_party/tinyusb/src

# The board's part (board.mk MCU)
ifeq ($(MCU),stm32u575)
MCU_DEFS += -DSTM32U575xx
else
$(error boards/$(BOARD)/board.mk: MCU must name a supported part (stm32u575), not "$(MCU)")
endif
$(if $(APP_BASE),,$(error boards/$(BOARD)/board.mk: APP_BASE, the image address, is missing))
# The task stacks and kernel objects (core/app/rtos_static.h) in a section of their own: common.ld keeps it above the
# flash stub's copy
MCU_DEFS += -DRFOUNDRY_RTOS_RAM_SECTION='".rtos_ram"'
LDSCRIPT ?= boards/$(BOARD)/memory.ld

# The USB device stack, built only with CONFIG_USB. TinyUSB's dwc2 glue reads stm32u5xx.h for the core's address and
# interrupt
BOARD_USB_DIRS ?= drivers/usb
MCU_DEFS += -DCFG_TUSB_MCU=OPT_MCU_STM32U5
TUSB_SRC := $(TUSB)/tusb.c $(TUSB)/common/tusb_fifo.c $(TUSB)/device/usbd.c \
	$(TUSB)/class/cdc/cdc_device.c $(TUSB)/portable/synopsys/dwc2/dcd_dwc2.c \
	$(TUSB)/portable/synopsys/dwc2/dwc2_common.c \
	$(if $(filter y,$(CONFIG_USB_NETWORK)),$(TUSB)/class/net/ncm_device.c)

# platform/cortexm: the shared Cortex-M crash log (crash_cm.c), clock (dwt_time.c) and FOTA flash port (fota_iflash.c)
PLATFORM_DIRS := platform/stm32u5 platform/cortexm
PLATFORM_INC := -I$(CMSIS_CORE)/Include -I$(CMSIS_U5)/Include -I$(RTOS)/include -I$(RTOS_PORT) -I$(TUSB) -Idrivers/usb

PLATFORM_3P_SRC := $(RTOS)/tasks.c $(RTOS)/queue.c $(RTOS)/list.c $(RTOS)/timers.c $(RTOS)/event_groups.c \
	$(RTOS_PORT)/port.c $(RTOS_PORT)/portasm.c $(RTOS)/portable/MemMang/heap_4.c \
	$(if $(filter y,$(CONFIG_USB)),$(TUSB_SRC))
