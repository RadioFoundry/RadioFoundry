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

# The data flash parts the family accepts (flash_uvf.h, the shared spi_flash_part.h) (#1701)
TESTS   += uvfFlashPartTest
uvfFlashPartTest: $(HERE)flashPartTest.c $(HERE)../flash_uvf.h $(ROOT)/platform/stm32f4/spi_flash/spi_flash_part.h
	$(CC) $(CFLAGS) -I$(ROOT)/platform/stm32f4 -I$(dir $<).. -Wshadow -o $@ $(filter %.c,$^)

run-boards:: calibrationTest calibrationTestMduv380 uvfPowerTest backlightTest uvfFlashPartTest
	./calibrationTest
	./calibrationTestMduv380
	./uvfPowerTest
	./backlightTest
	./uvfFlashPartTest
