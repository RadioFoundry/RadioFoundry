# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# This board's host tests, included by tests/host/Makefile and run from there. HERE is this directory, read while the
# file is included; recipes use $< (the test, first) and $^ instead, which keep the paths they were given
HERE := $(dir $(lastword $(MAKEFILE_LIST)))

# The factory calibration page (hardware-db25d.md 6)
TESTS   += db25dCalTest
db25dCalTest: $(HERE)db25dCalTest.c $(HERE)../calibration_db25d.c $(CORE)/radio/sql_rssi.c $(HERE)../db25d.h $(CORE)/radio/cal_curve.h \
		$(ROOT)/platform/hrc7000/dmr_rfburst_timing.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I$(ROOT)/platform/hrc7000 -I$(dir $<).. -Wshadow -o $@ $(filter %.c,$^)

# The BL2 in front of the application (boot/db25d): the stub load, dropped frames, the window, a cold UART, the
# power latch. The test includes boot.c, which includes the shared protocol (boot/hrc7000/stage.c)
TESTS   += bootDb25dTest
bootDb25dTest: $(HERE)bootDb25dTest.c $(ROOT)/boot/db25d/boot.c $(ROOT)/boot/hrc7000/stage.c $(ROOT)/hal/hal_crash.h
	$(CC) $(CFLAGS) -Wshadow -o $@ $<

# The display bus: SPI2 with its FIFO kept filled, or bit-banged (the test includes both files)
TESTS   += displayDb25dTest
displayDb25dTest: $(HERE)displayDb25dTest.c $(ROOT)/drivers/display/st7735/st7735.c $(HERE)../display_db25d.c $(ROOT)/platform/hrc7000/ssi.c
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I$(ROOT)/drivers -I$(ROOT)/platform/hrc7000 -I$(dir $<).. -Wshadow -o $@ $< $(word 2,$^)

run-boards:: db25dCalTest bootDb25dTest displayDb25dTest
	./db25dCalTest
	./bootDb25dTest
	./displayDb25dTest
