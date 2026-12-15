// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The bands, in a header of their own so a host test can check them (tests/dm1801proRxExtTest.c)
static const band_t bands[] = {
	{ 136000000, 174000000, true },
	{ 400000000, 470000000, true },
#if CONFIG_AM_RX
	{ 108000000, 136000000, false },	// the air band, AM receive only (docs/spec/airband-and-broadcast.md 3)
#endif
#if CONFIG_BCAST_FM
	{ 65000000, 108000000, false },		// the broadcast band, on the tuner (airband-and-broadcast.md 4)
#endif
#if CONFIG_RX_EXT
	// Receive only past the rated bands, while the user turns it on (hardware-dm1801pro.md, Receive past the rated
	// bands). The synthesizer locks to 585 MHz and from 738.25 MHz, never between: 1 MHz inside each. Keep these last
	{ 16000000, 65000000, false },
	{ 174000000, 400000000, false },
	{ 470000000, 584000000, false },
	{ 740000000, 880000000, false },
#endif
};
#define BANDS_RX_EXT_COUNT	4	// the entries under CONFIG_RX_EXT (board_t.rx_ext_count)
