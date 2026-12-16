# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
#
# Host-only D-STAR + MBE2400 voice-loop end-to-end prototype.
# Links the in-tree sources directly; nothing under core/ is copied or modified.

CC ?= cc
CFLAGS ?= -std=gnu99 -O2 -Wall -Wextra
CPPFLAGS ?=
LDFLAGS ?=
LDLIBS ?= -lm

ROOT := ../../..
CORE := $(ROOT)/core

TARGET := dstar_voice_e2e
OBJS := dstar_voice_e2e.o dstar.o mbe2400.o mbe2400_frame.o mbe2400_tab.o \
        mbe_dsp.o mbe_est.o mbe_synth.o mbe_tab.o mbe_q.o golay.o

CPPFLAGS += -I$(CORE)/dstar -I$(CORE)/mbe -I$(CORE) -DCONFIG_MBE2400=1

.PHONY: all test clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(LDFLAGS) -o $@ $(OBJS) $(LDLIBS)

dstar_voice_e2e.o: dstar_voice_e2e.c $(CORE)/dstar/dstar.h $(CORE)/mbe/mbe2400.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ dstar_voice_e2e.c

dstar.o: $(CORE)/dstar/dstar.c $(CORE)/dstar/dstar.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $(CORE)/dstar/dstar.c

mbe2400.o: $(CORE)/mbe/mbe2400.c $(CORE)/mbe/mbe2400.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $(CORE)/mbe/mbe2400.c

mbe2400_frame.o: $(CORE)/mbe/mbe2400_frame.c $(CORE)/mbe/mbe2400.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $(CORE)/mbe/mbe2400_frame.c

mbe2400_tab.o: $(CORE)/mbe/mbe2400_tab.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $(CORE)/mbe/mbe2400_tab.c

mbe_dsp.o: $(CORE)/mbe/mbe_dsp.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $(CORE)/mbe/mbe_dsp.c

mbe_est.o: $(CORE)/mbe/mbe_est.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $(CORE)/mbe/mbe_est.c

mbe_synth.o: $(CORE)/mbe/mbe_synth.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $(CORE)/mbe/mbe_synth.c

mbe_tab.o: $(CORE)/mbe/mbe_tab.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $(CORE)/mbe/mbe_tab.c

mbe_q.o: $(CORE)/mbe/mbe_q.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $(CORE)/mbe/mbe_q.c

golay.o: $(CORE)/fec/golay.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $(CORE)/fec/golay.c

test: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET) $(OBJS)
