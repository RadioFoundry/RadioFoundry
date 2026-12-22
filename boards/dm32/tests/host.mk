# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# This board's host tests, included by tests/host/Makefile and run from there. HERE is this directory, read while the
# file is included; recipes use $< (the test, first) and $^ instead, which keep the paths they were given
HERE := $(dir $(lastword $(MAKEFILE_LIST)))

# The power levels on the radio's calibration rows (hardware-dm32.md 11.4)
TESTS   += dm32PowerTest
dm32PowerTest: $(HERE)dm32PowerTest.c $(HERE)../power_levels.h $(ROOT)/drivers/cal/baofeng/baofeng_cal.c \
		$(ROOT)/drivers/cal/baofeng/baofeng_cal.h $(ROOT)/core/radio/apc_ramp.h $(ROOT)/core/radio/pa_level.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I$(dir $<).. -Wshadow -o $@ $(filter %.c,$^)

run-boards:: dm32PowerTest
	./dm32PowerTest

# The speaker source, path pin and FD6818 AF output by radio state, with the shared and the stock-usage options
TESTS   += audioRouteTest
audioRouteTest: $(HERE)audioRouteTest.c $(HERE)../audio_route.h
	$(CC) $(CFLAGS) -I$(dir $<).. -Wshadow -o $@ $<

run-boards:: audioRouteTest
	./audioRouteTest

# The receive-only extension past the rated bands, and the synthesizer's gap
TESTS   += rxExtBandsTest
rxExtBandsTest: $(HERE)rxExtBandsTest.c $(HERE)../bands.h $(ROOT)/hal/board.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ $<

run-boards:: rxExtBandsTest
	./rxExtBandsTest

# The board.* view rows: the board's own keys, then the shared PTT gate's log from board.ptt_gate (view_rows.h)
TESTS   += viewRowsTest
viewRowsTest: $(HERE)viewRowsTest.c $(HERE)../view_rows.h $(ROOT)/drivers/input/sharedptt/shared_ptt.c \
		$(ROOT)/drivers/input/sharedptt/shared_ptt.h $(ROOT)/drivers/input/plugptt/plug_ptt.c
	$(CC) $(CFLAGS) -I$(dir $<).. -Wshadow -o $@ $(filter %.c,$^)

run-boards:: viewRowsTest
	./viewRowsTest

# What the shared PTT gate takes for the radio's own sound. LTO drops the rest of the radio file, which needs hardware
OWN_SOUND_LD := $(if $(and $(findstring clang,$(CC)),$(filter Linux,$(shell uname -s)),$(shell command -v ld.lld)),-fuse-ld=lld)
TESTS   += ownSoundTest
ownSoundTest: $(HERE)ownSoundTest.c $(HERE)../radio_dm32.c $(HERE)../audio_route.h $(HERE)../pins.h $(ROOT)/core/radio/beep.h
	$(CC) $(CFLAGS) -U__attribute__ -O2 -flto $(OWN_SOUND_LD) -I$(dir $<).. -I$(ROOT)/hal \
		-I$(ROOT)/platform/hrc7000 -o $@ $<

run-boards:: ownSoundTest
	./ownSoundTest
