# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# This board's host tests, included by tests/host/Makefile and run from there. HERE is this directory, read while the
# file is included; recipes use $< (the test, first) and $^ instead, which keep the paths they were given
HERE := $(dir $(lastword $(MAKEFILE_LIST)))

# The bit-banged RF bus (rfbus_md380.c, with the real pins.h) against fake chips on the documented wiring; stub/ holds
# the stand-in platform.h and FreeRTOS.h the board code includes
TESTS   += md380RfbusTest
md380RfbusTest: $(HERE)md380RfbusTest.c $(HERE)../rfbus_md380.c $(ROOT)/drivers/modem/hrc5000/hrc5000.c \
                $(ROOT)/drivers/modem/hrc_common/hrc.c $(ROOT)/core/dmr/ambe/ambeFec.c \
                $(HERE)../rfbus_md380.h $(HERE)../pins.h $(wildcard $(HERE)stub/*.h) $(ROOT)/hal/hal_dmr_modem.h \
                $(wildcard $(ROOT)/drivers/modem/hrc5000/*.h $(ROOT)/drivers/modem/hrc_common/*.h)
	$(CC) $(CFLAGS) -I$(dir $<)stub -I$(dir $<).. -I$(ROOT)/hal -Wshadow -o $@ $(filter %.c,$^)

# The panel type from the controller's ID and the factory byte (panel_md380.c)
TESTS   += md380PanelTest
md380PanelTest: $(HERE)md380PanelTest.c $(HERE)../panel_md380.c $(HERE)../panel_md380.h
	$(CC) $(CFLAGS) -I$(dir $<).. -o $@ $(filter %.c,$^)

# The calibration reader on a synthetic table (calibration_md380.c, hardware-md380.md 11)
TESTS   += md380CalTest
md380CalTest: $(HERE)md380CalTest.c $(HERE)../calibration_md380.c $(HERE)../md380.h $(CORE)/radio/cal_curve.h \
               $(CORE)/radio/pa_level.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I$(ROOT)/platform/stm32f4 -I$(dir $<).. -Wshadow -o $@ $(filter %.c,$^)

# The backlight's PWM rates and levels (backlight_md380.h)
TESTS   += md380BacklightTest
md380BacklightTest: $(HERE)md380BacklightTest.c $(HERE)../backlight_md380.h
	$(CC) $(CFLAGS) -I$(dir $<).. -o $@ $(filter %.c,$^)

run-boards:: md380RfbusTest md380PanelTest md380CalTest md380BacklightTest
	./md380RfbusTest
	./md380PanelTest
	./md380CalTest
	./md380BacklightTest

# The receive tap's interrupt and reader on stand-in registers (disc_md380.c), for each band. The register writes take
# 32-bit addresses, cut short here
MD380DISC := $(HERE)md380DiscTest.c $(HERE)../disc_md380.c $(HERE)../disc_fir_md380.h $(CORE)/dsp/flatfill.h \
	$(wildcard $(HERE)disc_stub/*.h $(HERE)disc_stub/hrc/*.h)
TESTS   += md380DiscTest md380DiscTestVhf
md380DiscTest: $(MD380DISC)
	$(CC) $(CFLAGS) -I$(dir $<)disc_stub -I$(ROOT)/hal -I$(ROOT)/platform/stm32f4 -Wshadow -Wno-pointer-to-int-cast -DCONFIG_P25=1 -DRFOUNDRY_BAND_VHF=0 -o $@ $<
md380DiscTestVhf: $(MD380DISC)
	$(CC) $(CFLAGS) -I$(dir $<)disc_stub -I$(ROOT)/hal -I$(ROOT)/platform/stm32f4 -Wshadow -Wno-pointer-to-int-cast -DCONFIG_P25=1 -DRFOUNDRY_BAND_VHF=1 -o $@ $<

run-boards:: md380DiscTest md380DiscTestVhf
	./md380DiscTest
	./md380DiscTestVhf
