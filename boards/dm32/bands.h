// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The bands, in a header of their own so a host test can check them (tests/rxExtBandsTest.c)
static const band_t bands[] = {
	{ 136000000, 174000000, true },
	{ 400000000, 480000000, true },
#if CONFIG_AM_RX
	{ 108000000, 136000000, false },	// the air band, AM receive only (docs/spec/airband-and-broadcast.md 3)
#endif
#if CONFIG_BCAST_FM
	{ 65000000, 108000000, false },		// the broadcast band, on the RDA5807M (airband-and-broadcast.md 4)
#endif
#if CONFIG_RX_EXT
	// Receive only past the rated bands, while the user turns it on (hardware-dm32.md, Receive past the rated bands).
	// The synthesizer locks to 625 MHz and from 760 MHz, never between. Keep these last
	{ 16000000, 65000000, false },
	{ 174000000, 400000000, false },
	{ 480000000, 625000000, false },
	{ 761000000, 880000000, false },
#endif
};
#define BANDS_RX_EXT_COUNT	4	// the entries under CONFIG_RX_EXT (board_t.rx_ext_count)
