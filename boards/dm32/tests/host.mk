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

# DAC C, the modem's AF ADC bias, by mode, RF section and band (hardware-dm32.md 8.10)
TESTS   += afBiasTest
afBiasTest: $(HERE)afBiasTest.c $(HERE)../af_bias.h
	$(CC) $(CFLAGS) -I$(dir $<).. -Wshadow -o $@ $<

run-boards:: afBiasTest
	./afBiasTest

# The RF chip layer: the set-up by the chip's ID, the lock fallback, set-up B's board words (hardware-dm32.md 8.10)
TESTS   += dm32RfchipTest dm32RfchipTestLock
DM32_RF := $(ROOT)/drivers/rf/bk48xx/bk48xx.c $(ROOT)/drivers/rf/bk48xx/bk48xx_io.c $(ROOT)/drivers/rf/bk4819/bk4819_setup.c \
	$(ROOT)/drivers/rf/bk4829/bk4829_setup.c $(ROOT)/drivers/rf/bk4829/bk4829_setup_tx.c \
	$(ROOT)/drivers/rf/rfbus/rfbus.c $(ROOT)/drivers/rf/subaudio/subaudio.c
dm32RfchipTest: $(HERE)dm32RfchipTest.c $(HERE)../rfchip_dm32.c $(HERE)../rfchip_dm32.h $(ROOT)/drivers/rf/bk48xx/bk48xx_id.h \
		$(DM32_RF) rfbus_fake.c rfbus_fake.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -I$(dir $<).. -DCONFIG_AM_RX=1 -DCONFIG_AIR=1 -DRFOUNDRY_RF_BK4819=1 -DRFOUNDRY_RF_BK4829=1 -DRFOUNDRY_RF_FD6818=0 -DRFOUNDRY_RF_ID_BY_LOCK=0 -Wshadow -o $@ $(filter %.c,$^)
# The same with an unconfirmed chip ID (BOARD_RF_ID_BY_LOCK)
dm32RfchipTestLock: $(HERE)dm32RfchipTest.c $(HERE)../rfchip_dm32.c $(HERE)../rfchip_dm32.h $(ROOT)/drivers/rf/bk48xx/bk48xx_id.h \
		$(DM32_RF) rfbus_fake.c rfbus_fake.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -I$(dir $<).. -DCONFIG_AM_RX=1 -DCONFIG_AIR=1 -DRFOUNDRY_RF_BK4819=1 -DRFOUNDRY_RF_BK4829=1 -DRFOUNDRY_RF_FD6818=0 -DRFOUNDRY_RF_ID_BY_LOCK=1 -Wshadow -o $@ $(filter %.c,$^)

run-boards:: dm32RfchipTest dm32RfchipTestLock
	./dm32RfchipTest
	./dm32RfchipTestLock
