// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The bands of every board on this radio code, in a header of their own so a host test can check them
// (tests/rxExtBandsTest.c): one table per RF section (hardware-dm32.md 8.10), the same but for the receive-only
// ranges either side of the synthesizer's gap
#if CONFIG_AM_RX
#define BANDS_AM	{ 108000000, 136000000, false },	// the air band, AM receive only (airband-and-broadcast.md 3)
#else
#define BANDS_AM
#endif
#if CONFIG_BCAST_FM
#define BANDS_BCAST	{ 65000000, 108000000, false },		// the broadcast band, on the RDA5807M (airband-and-broadcast.md 4)
#else
#define BANDS_BCAST
#endif
// Receive only past the rated bands, while the user turns it on (hardware-dm32.md, Receive past the rated bands), up
// to 1 MHz inside where the synthesizer locks. Keep these last
#if CONFIG_RX_EXT
#define BANDS_EXT(gap_lo, gap_hi)	{ 16000000, 65000000, false }, { 174000000, 400000000, false }, \
					{ 480000000, gap_lo, false }, { gap_hi, 880000000, false },
#else
#define BANDS_EXT(gap_lo, gap_hi)
#endif
#define BANDS_TABLE(gap_lo, gap_hi)	{ { 136000000, 174000000, true }, { 400000000, 480000000, true }, \
					  BANDS_AM BANDS_BCAST BANDS_EXT(gap_lo, gap_hi) }
static const band_t bands[] = BANDS_TABLE(628000000, 761000000);	// set-up A: locks to 629.75, from 759-760.3 MHz
static const band_t bands_b[] = BANDS_TABLE(584000000, 740000000);	// set-up B (board_bands): to 585, from 738.25
_Static_assert(sizeof bands == sizeof bands_b, "board_bands() has band_count entries");
#define BANDS_RX_EXT_COUNT	4	// the entries under CONFIG_RX_EXT (board_t.rx_ext_count)
