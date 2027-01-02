# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# The GD32F30x flash stub (docs/spec/stub-gd32f30x.md): one image for every GD32F30x radio behind a vendor bootloader.
# No board code: it keeps the pin levels RadioFoundry left, and the host sends the bootloader's end in a CONFIG record.
# The protocol engine is shared with the other stubs (stub/common).
#
#   make -C stub/gd32f30x                build/stub-gd32f30x/gd32stub.bin
#   make -C stub/gd32f30x BUILD=DIR      elsewhere
#   make -C stub/gd32f30x check          build, then fail if the copy embedded in stub/f4stub.py differs (ci.sh runs it)
ROOT := ../..
TP_ROOT := $(ROOT)
include $(ROOT)/platform/third_party.mk
$(TP_CHECK)
# The pinned release in ~/opt (platform.toml [toolchain] version), else the last one there by name,
# else /usr/bin
ARM_GCC_PIN := $(shell $(ROOT)/tools/platform_toolchain.sh gd32f30x version 2>/dev/null)
ARM_GCC_DIR ?= $(or $(firstword $(wildcard $(HOME)/opt/arm-gnu-toolchain-$(ARM_GCC_PIN)-*-arm-none-eabi/bin/)),$(lastword $(sort $(wildcard $(HOME)/opt/arm-gnu-toolchain-*-arm-none-eabi/bin/))),/usr/bin/)
CROSS ?= $(ARM_GCC_DIR)arm-none-eabi-
CC := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
BUILD ?= $(ROOT)/build/stub-gd32f30x

# Soft float: the stub has no floating point, and RadioFoundry may hand over with the FPU context flag in any state.
# Link-time optimization across the engine's ops and the port's callbacks, as the STM32F4 stub
# GCC 15's CRC tables cost flash, as in the firmware (../../Makefile NO_CRC_OPT); older GCC rejects the option
NO_CRC_OPT := $(shell $(CC) -fno-optimize-crc -E -x c /dev/null > /dev/null 2>&1 && echo -fno-optimize-crc)
# SPI NAND only, no SPI NOR flash: the engine without its NOR commands, which makes room for LZ4 on READ,
# PEEK of the NAND (stubeng.h) and the count of pages whose ECC failed (stubnand.h).
# tests/host/Makefile builds the engine with the same switches
ENGINE_OPTS := -DSTUBENG_NO_NOR -DSTUBENG_LZ4 -DSTUBENG_XPEEK -DSTUBNAND_COUNT_BAD
CFLAGS := $(ENGINE_OPTS) -mcpu=cortex-m4 -mthumb -mfloat-abi=soft -Os $(NO_CRC_OPT) -flto -std=gnu11 -ffreestanding -fno-builtin -ffunction-sections \
	-fdata-sections -fno-common -DFMC_MS=stub_ms -DFMC_POLL=usb_poll -Wall -Wextra -Wshadow -Wstrict-prototypes \
	-I. -I../common -I$(ROOT)/core -I$(ROOT)/platform/gd32f30x $(call TP_INCLUDES,-I$(ROOT)/third_party/cmsis-core/Include) \
	$(TP_PREFIX_MAP)
LDFLAGS := -mcpu=cortex-m4 -mthumb -mfloat-abi=soft -Os -flto -nostdlib -nostartfiles -Wl,--gc-sections -T gd32stub.ld \
	-Wl,-Map=$(BUILD)/gd32stub.map -Wl,--print-memory-usage -Wl,--no-warn-rwx-segments

SRC := gd32stub_main.c stubeng.c gd32stub_board.c gd32stub_usb.c fmc.c stubnand.c gd32stub_nand.c cps_lz4.c
OBJ := $(patsubst %.c,$(BUILD)/%.o,$(SRC))
vpath stubeng.c ../common
vpath stubnand.c ../common
vpath cps_lz4.c $(ROOT)/core/cps
# The flash controller, shared with RadioFoundry and the BL2; its waits run on the stub's clock and serve USB
vpath fmc.c $(ROOT)/platform/gd32f30x

all: $(BUILD)/gd32stub.bin

$(BUILD)/%.o: %.c ../common/stubeng.h ../common/stubnand.h $(ROOT)/core/cps/cps_lz4.h gd32stub.h gd32stub_header.h gd32stub_usb.h $(ROOT)/platform/gd32f30x/fmc.h $(ROOT)/boot/boot_gfx.h Makefile
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/gd32stub.elf: $(OBJ) gd32stub.ld
	$(CC) $(LDFLAGS) -o $@ $(OBJ) -lgcc

$(BUILD)/gd32stub.bin: $(BUILD)/gd32stub.elf
	$(OBJCOPY) -O binary -j .image $< $@
	@echo "stub image $@: $$(wc -c < $@ | tr -d ' ') bytes (at most 8192)"

check: $(BUILD)/gd32stub.bin
	@python3 ../f4stub.py --check-embedded $< > /dev/null || \
		{ echo "the copy embedded in stub/f4stub.py differs from $<: python3 stub/f4stub.py --embed $<"; exit 1; }

clean:
	rm -rf $(BUILD)

.PHONY: all check clean
