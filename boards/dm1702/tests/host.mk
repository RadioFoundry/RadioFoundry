# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# This board's host tests, included by tests/host/Makefile and run from there. HERE is this directory, read while the
# file is included; recipes use $< (the test, first) and $^ instead, which keep the paths they were given
HERE := $(dir $(lastword $(MAKEFILE_LIST)))

# The factory calibration block's transmit fields (hardware-dm1702.md 15.14)
TESTS   += dm1702CalTest
dm1702CalTest: $(HERE)dm1702CalTest.c $(HERE)../cal_dm1702.c $(HERE)../cal_dm1702.h $(CORE)/radio/cal_curve.h
	$(CC) $(CFLAGS) -I$(dir $<).. -Wshadow -o $@ $(filter %.c,$^)

run-boards:: dm1702CalTest
	./dm1702CalTest
