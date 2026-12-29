# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# This board's host tests, included by tests/host/Makefile and run from there. HERE is this directory, read while the
# file is included; recipes use $< (the test, first) and $^ instead, which keep the paths they were given
HERE := $(dir $(lastword $(MAKEFILE_LIST)))

# The air band's LO, tracking word and squelch value (am_plan.h)
TESTS   += d890uvAmPlanTest
d890uvAmPlanTest: $(HERE)d890uvAmPlanTest.c $(HERE)../am_plan.h $(ROOT)/drivers/rf/cal_curve/cal_curve.h
	$(CC) $(CFLAGS) -I$(dir $<).. -Wshadow -o $@ $(filter %.c,$^)

run-boards:: d890uvAmPlanTest
	./d890uvAmPlanTest

# The data flash map with satellite tracking built in, under the satellite store and its debug link command
TESTS   += d890uvFlashMapTest
d890uvFlashMapTest: $(HERE)d890uvFlashMapTest.c $(HERE)../nand_d890uv.c $(SAT_STORE) $(HERE)../d890uv.h $(HERE)../pins.h \
		$(wildcard $(CORE)/satellite/*.h $(CORE)/storage/*.h $(HERE)nand_stub/*.h) sim/sim_flash.h
	$(CC) $(CFLAGS) -I$(dir $<)nand_stub -I$(dir $<).. -I$(ROOT)/hal -I. -Wshadow -DCONFIG_SATELLITE_TLE=1 \
		-DCONFIG_NAND_STORAGE=1 -DRFOUNDRY_APP_UPDATE=0 -o $@ $(filter %.c,$^)

run-boards:: d890uvFlashMapTest
	./d890uvFlashMapTest
