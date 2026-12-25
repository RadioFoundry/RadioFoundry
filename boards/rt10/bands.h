// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The bands, in a header of their own so a host test can check them (tests/rt10BandsTest.c)
static const band_t bands[] = {
	{ 902000000, 928000000, true },
#if CONFIG_RX_EXT
	// Receive only past the rated band (hardware-rt10.md 7.4). No rx_ext_count: with no VFO or
	// menu, only a channel programmed there tunes there, so nothing needs a setting to turn it on
	{ 16000000, 575000000, false },
	// Without the US cellular telephone bands, 824-849 and 869-894 MHz. 12.5 kHz clear of each, so the widest channel's
	// passband stays outside too
	{ 719000000, 823987500, false },
	{ 849012500, 868987500, false },
	{ 894012500, 902000000, false },
	{ 928000000, 999999990, false },	// a channel record holds eight digits of 10 Hz
#endif
};
