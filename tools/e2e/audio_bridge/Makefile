# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
#
# Host-only RT-4D HF6853 8 kHz mu-law audio bridge end-to-end test.
# Compiles the in-tree board sources directly; nothing is copied or modified.

CC ?= cc
CFLAGS ?= -std=gnu99 -O2 -Wall -Wextra
CPPFLAGS ?=
LDFLAGS ?=
LDLIBS ?= -lm

ROOT := ../../..
BOARD := $(ROOT)/boards/rt4d
BUILD_DIR := build

TARGET := $(BUILD_DIR)/audio_bridge_e2e
TEST_OBJ := $(BUILD_DIR)/audio_bridge_e2e.o
BOARD_OBJS := $(BUILD_DIR)/audio_bridge.o $(BUILD_DIR)/audio_stream.o \
              $(BUILD_DIR)/baseband_rt4d.o

ALL_CFLAGS := $(CFLAGS) $(CPPFLAGS) -DRT4D_HOST_TEST -I$(BOARD)

.PHONY: all test clean

all: $(TARGET)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/audio_bridge_e2e.o: audio_bridge_e2e.c | $(BUILD_DIR)
	$(CC) $(ALL_CFLAGS) -c -o $@ $<

$(BUILD_DIR)/audio_bridge.o: $(BOARD)/audio_bridge.c $(BOARD)/audio_bridge.h $(BOARD)/baseband_rt4d.h | $(BUILD_DIR)
	$(CC) $(ALL_CFLAGS) -c -o $@ $<

$(BUILD_DIR)/audio_stream.o: $(BOARD)/audio_stream.c $(BOARD)/audio_stream.h $(BOARD)/audio_bridge.h | $(BUILD_DIR)
	$(CC) $(ALL_CFLAGS) -c -o $@ $<

$(BUILD_DIR)/baseband_rt4d.o: $(BOARD)/baseband_rt4d.c $(BOARD)/baseband_rt4d.h $(BOARD)/audio_bridge.h | $(BUILD_DIR)
	$(CC) $(ALL_CFLAGS) -c -o $@ $<

$(TARGET): $(TEST_OBJ) $(BOARD_OBJS)
	$(CC) $(ALL_CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

test: $(TARGET)
	./$(TARGET)

clean:
	rm -rf $(BUILD_DIR)
