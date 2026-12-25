// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The bands, in a header of their own so a host test can check them (tests/rt10BandsTest.c)
static const band_t bands[] = {
	{ 902000000, 928000000, true },
#if CONFIG_RX_EXT
	// Receive only past the rated band (hardware-rt10.md 7.4). No rx_ext_count: with no VFO or
	// menu, only a channel programmed there tunes there, so nothing needs a setting to turn it on
	{ 16000000, 584000000, false },
	{ 761000000, 902000000, false },
	{ 928000000, 1120000000, false },
#endif
};
