# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
#
# RadioFoundry RT-4D clean-room D-STAR DV framing/header engine (host tests).

CC ?= cc
CFLAGS ?= -std=gnu99 -O2 -Wall -Wextra
CPPFLAGS ?=
LDFLAGS ?=

TARGET := test_dstar
OBJS := test_dstar.o dstar.o

.PHONY: all test clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(LDFLAGS) -o $@ $(OBJS)

test_dstar.o: test_dstar.c dstar.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ test_dstar.c

dstar.o: dstar.c dstar.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ dstar.c

test: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET) $(OBJS)
