# Host-only M17 Stream Mode + Codec 2 3200 voice-loop prototype.
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
#
# Codec 2 (LGPL-2.1) is an external, separately licensed build-time
# dependency. It is built out-of-tree from CODEC2_DIR into build/codec2 and
# is never copied into this directory or the RadioFoundry source tree.

CC ?= cc
CFLAGS ?= -std=gnu99 -O2 -Wall -Wextra

ROOT := ../../..
M17_DIR := $(ROOT)/core/m17
CODEC2_DIR ?= $(ROOT)/build/deps/codec2

BUILD_DIR := build
C2_BUILD_DIR := $(BUILD_DIR)/codec2
C2_LIB := $(C2_BUILD_DIR)/src/libcodec2.a

M17_SRC := $(M17_DIR)/m17.c
M17_HDR := $(M17_DIR)/m17.h
TEST_OBJ := $(BUILD_DIR)/m17_voice_loop.o
M17_OBJ := $(BUILD_DIR)/m17.o
TEST_BIN := $(BUILD_DIR)/m17_voice_loop

INCLUDES := -I$(M17_DIR) -I$(CODEC2_DIR)/src -I$(C2_BUILD_DIR)
ALL_CFLAGS := $(CFLAGS) $(INCLUDES)
LDLIBS := $(C2_LIB) -lm

.PHONY: all test clean

all: test

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(C2_LIB): | $(BUILD_DIR)
	@test -f "$(CODEC2_DIR)/CMakeLists.txt" || { \
		echo "Codec 2 source not found at $(CODEC2_DIR)"; \
		echo "Fetch it from the repo root with: python3 tools/deps/fetch_codec2.py"; \
		exit 1; \
	}
	cmake -S "$(CODEC2_DIR)" -B "$(C2_BUILD_DIR)" \
		-DBUILD_SHARED_LIBS=OFF -DCMAKE_BUILD_TYPE=Release -DUNITTEST=OFF
	cmake --build "$(C2_BUILD_DIR)" --target codec2 --parallel

$(M17_OBJ): $(M17_SRC) $(M17_HDR) | $(BUILD_DIR)
	$(CC) $(ALL_CFLAGS) -c -o $@ $(M17_SRC)

# codec2.h includes the CMake-generated <codec2/version.h>, so the external
# Codec 2 static library is configured/built before this object is compiled.
$(TEST_OBJ): m17_voice_loop.c $(M17_HDR) | $(C2_LIB)
	$(CC) $(ALL_CFLAGS) -c -o $@ m17_voice_loop.c

$(TEST_BIN): $(M17_OBJ) $(TEST_OBJ) $(C2_LIB)
	$(CC) $(ALL_CFLAGS) -o $@ $(M17_OBJ) $(TEST_OBJ) $(LDLIBS)

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -rf $(BUILD_DIR)
