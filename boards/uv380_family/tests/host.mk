# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# The UV380 family's host tests, included by tests/host/Makefile and run from there. HERE is this directory, read while
# the file is included; recipes use $< (the test, first) and $^ instead, which keep the paths they were given
HERE := $(dir $(lastword $(MAKEFILE_LIST)))

# The calibration reader on a fake flash image, with the DM-1701's power conversion and with the MD-UV380's
TESTS   += calibrationTest calibrationTestMduv380
calibrationTest: $(HERE)calibrationTest.c $(HERE)../calibration_uvf.c $(HERE)../uvf.h $(CORE)/radio/cal_curve.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I$(ROOT)/platform/stm32f4 -Wshadow -I$(dir $<).. -o $@ $(filter %.c,$^)
calibrationTestMduv380: $(HERE)calibrationTest.c $(HERE)../calibration_uvf.c $(HERE)../uvf.h $(CORE)/radio/cal_curve.h
	$(CC) $(CFLAGS) -DTEST_MDUV380=1 -I$(ROOT)/hal -I$(ROOT)/platform/stm32f4 -Wshadow -I$(dir $<).. -o $@ $(filter %.c,$^)

# The power levels from the rows (power_uvf.h, radio/pa_level.h)
TESTS   += uvfPowerTest
uvfPowerTest: $(HERE)powerTest.c $(HERE)../power_uvf.h $(CORE)/radio/pa_level.h
	$(CC) $(CFLAGS) -I$(dir $<).. -Wshadow -o $@ $(filter %.c,$^)

# The backlight PWM steps (#330)
TESTS   += backlightTest
backlightTest: $(HERE)backlightTest.c $(HERE)../backlight_uvf.h $(ROOT)/tests/host/fuzz.h
	$(CC) $(CFLAGS) -I$(dir $<).. -I$(ROOT)/tests/host -Wshadow -o $@ $(filter %.c,$^)

# The timers' count clocks and the LCD bus phases at each clock profile (timing_uvf.h)
TESTS   += uvfTimingTest
uvfTimingTest: $(HERE)uvfTimingTest.c $(HERE)../timing_uvf.h $(HERE)../backlight_uvf.h $(ROOT)/platform/stm32f4/clock_math.h
	$(CC) $(CFLAGS) -I$(dir $<).. -I$(ROOT)/platform/stm32f4 -Wshadow -o $@ $(filter %.c,$^)

# The backlight itself on registers in memory: a transmission that starts during a brightness change. The registers hold
# 32-bit addresses
TESTS   += displayTest
displayTest: $(HERE)displayTest.c $(HERE)../display_uvf.c $(HERE)../backlight_uvf.h $(HERE)stubs/platform.h
	$(CC) $(CFLAGS) -Wno-pointer-to-int-cast -I$(dir $<)stubs -I$(ROOT)/tests/host/stubs/radio_task -I$(ROOT)/hal \
		-I$(ROOT)/platform/stm32f4 -DUVF_LCD_HIDDEN_ROWS=8 -DCONFIG_BACKLIGHT_TEST=1 -o $@ $<

run-boards:: calibrationTest calibrationTestMduv380 uvfPowerTest backlightTest displayTest uvfTimingTest
	./calibrationTest
	./calibrationTestMduv380
	./uvfPowerTest
	./backlightTest
	./uvfTimingTest
	./displayTest
