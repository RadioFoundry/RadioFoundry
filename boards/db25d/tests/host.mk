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

# The standby: off until the next press of the power key, the restart cause's words cleared first, the hang and stall
# checks quiet (power_db25d.c). Without the crash log the board keeps the words the BL2 goes by
TESTS   += db25dPowerTest db25dPowerTestNoCrashLog
db25dPowerTest db25dPowerTestNoCrashLog: $(HERE)db25dPowerTest.c $(HERE)../power_db25d.c $(CORE)/app/watchdog.c $(wildcard $(HERE)power_stub/*.h) \
		$(ROOT)/hal/hal_crash.h
	$(CC) $(CFLAGS) -I$(dir $<)power_stub -I$(dir $<).. -I$(ROOT)/hal -I$(ROOT)/platform/hrc7000 -Wshadow \
		-DCONFIG_CRASH_LOG=$(if $(filter %NoCrashLog,$@),0,1) -o $@ $(filter %.c,$^)

# The display bus: SPI2 with its FIFO kept filled, or bit-banged (the test includes both files)
TESTS   += displayDb25dTest
displayDb25dTest: $(HERE)displayDb25dTest.c $(ROOT)/drivers/display/st7735/st7735.c $(HERE)../display_db25d.c $(ROOT)/platform/hrc7000/ssi.c
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I$(ROOT)/drivers -I$(ROOT)/platform/hrc7000 -I$(dir $<).. -Wshadow -o $@ $< $(word 2,$^)

run-boards:: db25dCalTest bootDb25dTest db25dPowerTest db25dPowerTestNoCrashLog displayDb25dTest
	./db25dCalTest
	./bootDb25dTest
	./db25dPowerTest
	./db25dPowerTestNoCrashLog
	./displayDb25dTest
