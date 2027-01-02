# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# This board's host tests, included by tests/host/Makefile and run from there. HERE is this directory, read while the
# file is included; recipes use $< (the test, first) and $^ instead, which keep the paths they were given
HERE := $(dir $(lastword $(MAKEFILE_LIST)))

# The PA switching per DMR burst (pa_gate.h)
TESTS   += d578uvPaGateTest
d578uvPaGateTest: $(HERE)d578uvPaGateTest.c $(HERE)../pa_gate.h
	$(CC) $(CFLAGS) -I$(dir $<).. -Wshadow -o $@ $(filter %.c,$^)

run-boards:: d578uvPaGateTest
	./d578uvPaGateTest

# The plain microphone's key lines, the backlight levels and the speaker amplifier (front_io.h)
TESTS   += d578uvFrontIoTest
d578uvFrontIoTest: $(HERE)d578uvFrontIoTest.c $(HERE)../front_io.h
	$(CC) $(CFLAGS) -I$(dir $<).. -Wshadow -o $@ $(filter %.c,$^)

run-boards:: d578uvFrontIoTest
	./d578uvFrontIoTest

# The frequency plans outside the RF chips (rf_plan.h) and the model line (model_line.h)
TESTS   += d578uvRfPlanTest
d578uvRfPlanTest: $(HERE)d578uvRfPlanTest.c $(HERE)../rf_plan.h $(HERE)../model_line.h $(CORE)/ui/fmt.c
	$(CC) $(CFLAGS) -I$(dir $<).. -I$(ROOT)/hal -Wshadow -DCONFIG_LANG_ES=0 -DCONFIG_LANG_IT=0 -DCONFIG_LANG_FR=0 -DCONFIG_LANG_ZH=0 -o $@ $(filter %.c,$^)

run-boards:: d578uvRfPlanTest
	./d578uvRfPlanTest

# PB9's samples: APRS tones through the core's demodulator (tone_synth.h)
TESTS   += d578uvToneSynthTest
d578uvToneSynthTest: $(HERE)d578uvToneSynthTest.c $(HERE)../../../drivers/audio/tone_synth/tone_synth.h $(CORE)/aprs/hdlc.c $(CORE)/aprs/afsk.c $(CORE)/aprs/ax25.c
	$(CC) $(CFLAGS) -I$(dir $<).. -Wshadow -o $@ $(filter %.c,$^)

run-boards:: d578uvToneSynthTest
	./d578uvToneSynthTest

# The standby: off until the power key is held, the hang and stall checks quiet (power_d578uv.c)
TESTS   += d578uvPowerTest d578uvPowerTestNoDmr
d578uvPowerTest: $(HERE)d578uvPowerTest.c $(HERE)../power_d578uv.c $(CORE)/app/watchdog.c $(wildcard $(HERE)power_stub/*.h)
	$(CC) $(CFLAGS) -I$(dir $<)power_stub -I$(dir $<).. -I$(ROOT)/hal -Wshadow -DCONFIG_CRASH_LOG=1 -DCONFIG_DMR=1 -o $@ $(filter %.c,$^)

# A build without DMR: the baseband's supply off all the same
d578uvPowerTestNoDmr: $(HERE)d578uvPowerTest.c $(HERE)../power_d578uv.c $(CORE)/app/watchdog.c $(wildcard $(HERE)power_stub/*.h)
	$(CC) $(CFLAGS) -I$(dir $<)power_stub -I$(dir $<).. -I$(ROOT)/hal -Wshadow $(FMONLY) -DCONFIG_CRASH_LOG=1 -o $@ $(filter %.c,$^)

run-boards:: d578uvPowerTest d578uvPowerTestNoDmr
	./d578uvPowerTest
	./d578uvPowerTestNoDmr

# The WX4818N-class chips' noise reading (wx_noise.h)
TESTS   += d578uvWxNoiseTest
d578uvWxNoiseTest: $(HERE)d578uvWxNoiseTest.c $(HERE)../wx_noise.h
	$(CC) $(CFLAGS) -I$(dir $<).. -Wshadow -o $@ $(filter %.c,$^)

run-boards:: d578uvWxNoiseTest
	./d578uvWxNoiseTest

# The data flash map with satellite tracking built in, under the store and its debug link command (nand_d578uv.c)
TESTS   += d578uvFlashMapTest
d578uvFlashMapTest: $(HERE)d578uvFlashMapTest.c $(HERE)../nand_d578uv.c $(SAT_STORE) $(HERE)../d578uv.h $(HERE)../pins.h \
		$(wildcard $(CORE)/satellite/*.h $(CORE)/storage/*.h $(HERE)power_stub/*.h) sim/sim_flash.h
	$(CC) $(CFLAGS) -I$(dir $<)power_stub -I$(dir $<).. -I$(ROOT)/hal -I. -Wshadow -DCONFIG_SATELLITE_TLE=1 \
		-DCONFIG_NAND_STORAGE=1 -DNAND_STORE_BLOCKS=1 -o $@ $(filter %.c,$^)

run-boards:: d578uvFlashMapTest
	./d578uvFlashMapTest
