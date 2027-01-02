# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# This board's host tests, included by tests/host/Makefile and run from there. HERE is this directory, read while the
# file is included; recipes use $< (the test, first) and $^ instead, which keep the paths they were given
HERE := $(dir $(lastword $(MAKEFILE_LIST)))

# The factory calibration sector (hardware-rt10.md 4)
TESTS   += rt10CalTest
rt10CalTest: $(HERE)rt10CalTest.c $(HERE)../calibration_rt10.c $(HERE)../rt10.h $(HERE)../rt10_bk4829.h $(ROOT)/platform/hrc7000/dmr_rfburst_timing.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I$(ROOT)/platform/hrc7000 -I$(dir $<).. -DRFOUNDRY_RF_BK4829=1 -Wshadow -o $@ $(filter %.c,$^)

# The RF chip layer: the chip by its ID, the FD6818 path's frames unchanged, the BK4829 path (hardware-rt10.md 7)
TESTS   += rt10RfchipTest
RT10_RF := $(ROOT)/drivers/rf/fd6818/fd6818.c $(ROOT)/drivers/rf/fd6818/fd6818_io.c $(ROOT)/drivers/rf/bk48xx/bk48xx.c $(ROOT)/drivers/rf/bk48xx/bk48xx_io.c \
	$(ROOT)/drivers/rf/bk4829/bk4829_setup.c $(ROOT)/drivers/rf/bk4829/bk4829_setup_tx.c \
	$(ROOT)/drivers/rf/rfbus/rfbus.c $(ROOT)/drivers/rf/subaudio/subaudio.c
rt10RfchipTest: $(HERE)rt10RfchipTest.c $(HERE)../rfchip_rt10.c $(HERE)../rfchip_rt10.h $(HERE)../bk4829_rt10.c $(HERE)../rt10_bk4829.h $(ROOT)/drivers/rf/bk48xx/bk48xx_id.h $(RT10_RF)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -I$(dir $<).. -DCONFIG_AIR=1 -DRFOUNDRY_RF_BK4819=0 -DRFOUNDRY_RF_BK4829=1 -DRFOUNDRY_RF_FD6818=1 -Wshadow -o $@ $(filter-out %/rfchip_rt10.c,$(filter %.c,$^))

# The bands: receive only outside 902-928 MHz
TESTS   += rt10BandsTest
rt10BandsTest: $(HERE)rt10BandsTest.c $(HERE)../bands.h $(ROOT)/hal/board.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ $<

run-boards:: rt10CalTest rt10RfchipTest rt10BandsTest
	./rt10CalTest
	./rt10RfchipTest
	./rt10BandsTest
