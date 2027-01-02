# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
HERE := $(dir $(lastword $(MAKEFILE_LIST)))
TESTS += txBandsTest
txBandsTest: $(HERE)txBandsTest.c $(HERE)../../dm32/bands.h $(HERE)../pins.h $(HERE)../../dm32/pins.h $(ROOT)/hal/board.h fuzz.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -o $@ $<
run-boards:: txBandsTest
	./txBandsTest

TESTS += preflashTest
preflashTest: $(HERE)preflashTest.c $(HERE)../io_init.h $(HERE)../volume.h $(HERE)../pins.h \
		$(HERE)../../dm32/board_keys.h $(ROOT)/drivers/input/keymatrix/keymatrix.h $(ROOT)/drivers/input/quadrature/quadrature.c fuzz.h
	$(CC) $(CFLAGS) -I$(dir $<).. -I. -I$(ROOT)/hal -o $@ $< $(ROOT)/drivers/input/quadrature/quadrature.c
run-boards:: preflashTest
	./preflashTest

# LTO drops unused board hardware before the host sanitizers register its globals.
# Linux Clang can use its own linker when the system linker lacks the LLVM plugin.
DM36_TEST_LD := $(if $(and $(findstring clang,$(CC)),$(filter Linux,$(shell uname -s)),$(shell command -v ld.lld)),-fuse-ld=lld)
TESTS += receiveControlTest
receiveControlTest: $(HERE)receiveControlTest.c $(HERE)../../dm32/power_dm32.c $(HERE)../../dm32/radio_dm32.c \
		$(HERE)../../dm32/audio_route.h $(HERE)../pins.h $(HERE)../volume.h $(ROOT)/platform/hrc7000/dmr_glue.h
	$(CC) $(CFLAGS) -DCONFIG_P25=1 -U__attribute__ -O2 -flto $(DM36_TEST_LD) \
		-I$(dir $<).. -I$(ROOT)/boards/dm32 -I$(ROOT)/hal -I$(ROOT)/platform/hrc7000 -o $@ $(wordlist 1,2,$^)
run-boards:: receiveControlTest
	./receiveControlTest

# The DM-36's BK4829 setup (FM muted start, AFC toggle, AM entry order, air words)
TESTS += dm36RfchipTest
DM36_RF := $(ROOT)/drivers/rf/bk48xx/bk48xx.c $(ROOT)/drivers/rf/bk48xx/bk48xx_io.c $(ROOT)/drivers/rf/bk4829/bk4829_setup.c \
	$(ROOT)/drivers/rf/rfbus/rfbus.c $(ROOT)/drivers/rf/subaudio/subaudio.c
dm36RfchipTest: $(HERE)dm36RfchipTest.c $(HERE)../rfchip_dm36.c $(DM36_RF) rfbus_fake.c rfbus_fake.h
	$(CC) $(CFLAGS) -I. -DCONFIG_AM_RX=1 -DCONFIG_AIR=1 -Wshadow -o $@ $(filter %.c,$^)
run-boards:: dm36RfchipTest
	./dm36RfchipTest
