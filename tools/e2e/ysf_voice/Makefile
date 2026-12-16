# SPDX-License-Identifier: MIT
# Host-only YSF DN payload loop using the in-tree core/ysf engine.
# No external codec or library dependency.

CC ?= cc
CFLAGS ?= -std=gnu99 -O2 -Wall -Wextra

ROOT := ../../..
YSF_DIR := $(ROOT)/core/ysf
BUILD_DIR := build

YSF_SRC := $(YSF_DIR)/ysf.c
YSF_HDR := $(YSF_DIR)/ysf.h
YSF_OBJ := $(BUILD_DIR)/ysf.o
TEST_OBJ := $(BUILD_DIR)/ysf_voice_loop.o
TEST_BIN := $(BUILD_DIR)/ysf_voice_loop

INCLUDES := -I$(YSF_DIR)
ALL_CFLAGS := $(CFLAGS) $(INCLUDES)

.PHONY: all test clean

all: test

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(YSF_OBJ): $(YSF_SRC) $(YSF_HDR) | $(BUILD_DIR)
	$(CC) $(ALL_CFLAGS) -c -o $@ $(YSF_SRC)

$(TEST_OBJ): ysf_voice_loop.c $(YSF_HDR) | $(BUILD_DIR)
	$(CC) $(ALL_CFLAGS) -c -o $@ ysf_voice_loop.c

$(TEST_BIN): $(YSF_OBJ) $(TEST_OBJ)
	$(CC) $(ALL_CFLAGS) -o $@ $(YSF_OBJ) $(TEST_OBJ)

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -rf $(BUILD_DIR)
