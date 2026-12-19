# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# The STM32U5 flash stub (docs/spec/stub-stm32u5.md): one image for every STM32U5 radio behind a radio bootloader.
# No board code: it keeps the pin levels RadioFoundry left, and the host sends the bootloader's end in a CONFIG record.
# The protocol engine and the USB device are shared with the other stubs (stub/common).
#
#   make -C stub/stm32u5                 build/stub-stm32u5/u5stub.bin
#   make -C stub/stm32u5 BUILD=DIR       elsewhere
#   make -C stub/stm32u5 check           build, then fail if the copy embedded in stub/f4stub.py differs (ci.sh runs it)
ROOT := ../..
TP_ROOT := $(ROOT)
include $(ROOT)/platform/third_party.mk
$(TP_CHECK)
# The pinned release in ~/opt (platform.toml [toolchain] version), else the last one there by name,
# else /usr/bin
ARM_GCC_PIN := $(shell $(ROOT)/tools/platform_toolchain.sh stm32u5 version 2>/dev/null)
ARM_GCC_DIR ?= $(or $(firstword $(wildcard $(HOME)/opt/arm-gnu-toolchain-$(ARM_GCC_PIN)-*-arm-none-eabi/bin/)),$(lastword $(sort $(wildcard $(HOME)/opt/arm-gnu-toolchain-*-arm-none-eabi/bin/))),/usr/bin/)
CROSS ?= $(ARM_GCC_DIR)arm-none-eabi-
CC := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
BUILD ?= $(ROOT)/build/stub-stm32u5

# Soft float: the stub has no floating point, and RadioFoundry may hand over with the FPU context flag in any state.
# Link-time optimization across the engine's ops and the port's callbacks, as the other stubs
# GCC 15's CRC tables cost flash, as in the firmware (../../Makefile NO_CRC_OPT); older GCC rejects the option
NO_CRC_OPT := $(shell $(CC) -fno-optimize-crc -E -x c /dev/null > /dev/null 2>&1 && echo -fno-optimize-crc)
# SPI NAND only, no SPI NOR flash: the engine without its NOR commands, which makes room for LZ4 on READ (stubeng.h).
# tests/host/Makefile builds the engine with the same switches
ENGINE_OPTS := -DSTUBENG_NO_NOR -DSTUBENG_LZ4
CFLAGS := $(ENGINE_OPTS) -mcpu=cortex-m33 -mthumb -mfloat-abi=soft -Os $(NO_CRC_OPT) -flto -std=gnu11 -ffreestanding -fno-builtin -ffunction-sections \
	-fdata-sections -fno-common -Wall -Wextra -Wshadow -Wstrict-prototypes -DSTM32U575xx \
	-I../common -I$(ROOT)/core $(call TP_INCLUDES,-I$(ROOT)/third_party/cmsis-core/Include -I$(ROOT)/third_party/cmsis-device-u5/Include) \
	$(TP_PREFIX_MAP)
LDFLAGS := -mcpu=cortex-m33 -mthumb -mfloat-abi=soft -Os -flto -nostdlib -nostartfiles -Wl,--gc-sections -T u5stub.ld \
	-Wl,-Map=$(BUILD)/u5stub.map -Wl,--print-memory-usage -Wl,--no-warn-rwx-segments

SRC := u5stub_main.c u5stub_hw.c stubeng.c stubusb_dwc2.c u5stub_board.c u5stub_flash.c u5stub_nand.c stubnand.c cps_lz4.c
OBJ := $(patsubst %.c,$(BUILD)/%.o,$(SRC))
vpath stubeng.c ../common
vpath stubusb_dwc2.c ../common
vpath stubnand.c ../common
vpath cps_lz4.c $(ROOT)/core/cps

all: $(BUILD)/u5stub.bin

$(BUILD)/%.o: %.c ../common/stubeng.h ../common/stubusb_dwc2.h ../common/stubnand.h $(ROOT)/core/cps/cps_lz4.h u5stub.h u5stub_header.h u5stub_flash.h $(ROOT)/boot/boot_gfx.h Makefile
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/u5stub.elf: $(OBJ) u5stub.ld
	$(CC) $(LDFLAGS) -o $@ $(OBJ) -lgcc

$(BUILD)/u5stub.bin: $(BUILD)/u5stub.elf
	$(OBJCOPY) -O binary -j .image $< $@
	@echo "stub image $@: $$(wc -c < $@ | tr -d ' ') bytes (at most 8192)"

check: $(BUILD)/u5stub.bin
	@python3 ../f4stub.py --check-embedded $< > /dev/null || \
		{ echo "the copy embedded in stub/f4stub.py differs from $<: python3 stub/f4stub.py --embed $<"; exit 1; }

clean:
	rm -rf $(BUILD)

.PHONY: all check clean
