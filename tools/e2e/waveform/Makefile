# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
#
# Host-only waveform/signal-chain prototype (RRC 4FSK + GMSK).
# Pure C, libm only; build output goes under build/.

CC ?= cc
CFLAGS ?= -std=gnu99 -O2 -Wall -Wextra
LDLIBS ?= -lm

BUILD_DIR := build
TARGET := $(BUILD_DIR)/waveform_e2e
SRC := waveform_e2e.c

.PHONY: all test clean

all: $(TARGET)

$(TARGET): $(SRC) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(SRC) $(LDLIBS)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

test: $(TARGET)
	./$(TARGET)

clean:
	rm -rf $(BUILD_DIR)
