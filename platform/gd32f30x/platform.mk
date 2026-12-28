# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# GD32F30x and Artery AT32F403A (the same F1-class map: GPIO, timers, USART, SPI, ADC, DMA and the fsdev USB core):
# arm-none-eabi GCC, Cortex-M4F hard float, register-level platform code (gd32f30x.h) + CMSIS core, FreeRTOS CM4F port,
# TinyUSB's fsdev driver on the USB device core. The parts differ in the clock set-up only (clock.c)
# The pinned release in ~/opt (platform.toml [toolchain] version), else the last one there by name,
# else /usr/bin
ARM_GCC_PIN := $(shell tools/platform_toolchain.sh gd32f30x version 2>/dev/null)
ARM_GCC_DIR ?= $(or $(firstword $(wildcard $(HOME)/opt/arm-gnu-toolchain-$(ARM_GCC_PIN)-*-arm-none-eabi/bin/)),$(lastword $(sort $(wildcard $(HOME)/opt/arm-gnu-toolchain-*-arm-none-eabi/bin/))),/usr/bin/)
CROSS ?= $(ARM_GCC_DIR)arm-none-eabi-
CC := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
SIZE := $(CROSS)size

CPUFLAGS := -mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard
# Bytes a task's stack holds beyond its call chain (make stack-check): as on the STM32F4 (platform/stm32f4/platform.mk)
STACK_OVERHEAD := 208
STACK_OVERHEAD_NOFPU := 72
# Half the default margin: the MPU guard sits in it (platform/cortexm/stack_guard.h), so a stack the check
# undercounts faults instead of overwriting RAM. The radio test still sees 64 bytes free (docs/dev/stack-check.md)
STACK_MARGIN ?= 64

CMSIS_CORE := third_party/cmsis-core
RTOS := third_party/FreeRTOS-Kernel
TUSB := third_party/tinyusb/src

# The board's part (board.mk MCU)
ifeq ($(MCU),gd32f303)
else ifeq ($(MCU),at32f403a)
MCU_DEFS += -DMCU_AT32F403A=1
else
$(error boards/$(BOARD)/board.mk: MCU must name a supported part (gd32f303, at32f403a), not "$(MCU)")
endif
$(if $(APP_BASE),,$(error boards/$(BOARD)/board.mk: APP_BASE, the image address, is missing))
# The link's code generation (LTO) puts every function in its own section too, or text_hot.ld can't place the hot ones
LTO_LD_EXTRA := -ffunction-sections
# The task stacks and kernel objects (core/app/rtos_static.h) in a section of their own: common.ld keeps it above the
# flash stub's copy
MCU_DEFS += -DRFOUNDRY_RTOS_RAM_SECTION='".rtos_ram"'
LDSCRIPT ?= boards/$(BOARD)/memory.ld

# The USB device stack, built only with CONFIG_USB. The USBD core is the STM32F103's (stm32f1xx.h here says where)
BOARD_USB_DIRS ?= drivers/usb
MCU_DEFS += -DCFG_TUSB_MCU=OPT_MCU_STM32F1 -DSTM32F103xG
TUSB_SRC := $(TUSB)/tusb.c $(TUSB)/common/tusb_fifo.c $(TUSB)/device/usbd.c \
	$(TUSB)/class/cdc/cdc_device.c $(TUSB)/portable/st/stm32_fsdev/dcd_stm32_fsdev.c \
	$(TUSB)/portable/st/stm32_fsdev/fsdev_common.c \
	$(if $(filter y,$(CONFIG_USB_NETWORK)),$(TUSB)/class/net/ncm_device.c)

# platform/cortexm: the shared Cortex-M crash log (crash_cm.c), clock (dwt_time.c) and FOTA flash port (fota_iflash.c)
PLATFORM_DIRS := platform/gd32f30x platform/cortexm
PLATFORM_INC := -I$(CMSIS_CORE)/Include -I$(RTOS)/include -I$(RTOS)/portable/GCC/ARM_CM4F -I$(TUSB) -Idrivers/usb

PLATFORM_3P_SRC := $(RTOS)/tasks.c $(RTOS)/queue.c $(RTOS)/list.c $(RTOS)/timers.c $(RTOS)/event_groups.c \
	$(RTOS)/portable/GCC/ARM_CM4F/port.c $(RTOS)/portable/MemMang/heap_4.c \
	$(if $(filter y,$(CONFIG_USB)),$(TUSB_SRC))
