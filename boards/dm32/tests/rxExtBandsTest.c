// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The receive-only extension (hardware-dm32.md, Receive past the rated bands): in force only while turned on, never
// inside the synthesizer's gap, never a transmit band
#include <stdio.h>
#include "board.h"

#define CONFIG_AM_RX 1
#define CONFIG_BCAST_FM 1
#define CONFIG_RX_EXT 1
#include "../bands.h"
static bool rx_ext_on;
const board_t board = {
	.bands = bands, .band_count = sizeof bands / sizeof bands[0],
	.rx_ext_count = BANDS_RX_EXT_COUNT, .rx_ext_on = &rx_ext_on,
};

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static bool rated(uint32_t hz)
{
	return (hz >= 136000000u && hz <= 174000000u) || (hz >= 400000000u && hz <= 480000000u);
}

int main(void)
{
	static const uint32_t ext_only[] = { 16000000u, 50000000u, 200000000u, 480000001u, 600000000u, 625000000u,
					     761000000u, 851000000u, 880000000u };
	static const uint32_t never[] = { 15999999u, 625000001u, 650000000u, 700000000u, 740000000u, 759000000u,
					  760999999u, 880000001u, 927250000u, 1120000000u,
					  1300000000u };
	for (unsigned ext = 0; ext < 2; ext++) {
		board_rx_ext_set(ext != 0);
		for (unsigned i = 0; i < sizeof ext_only / sizeof ext_only[0]; i++) {
			CHECK(board_in_band(ext_only[i], false) == (ext != 0));
			CHECK(!board_in_band(ext_only[i], true));
		}
		for (unsigned i = 0; i < sizeof never / sizeof never[0]; i++) {
			CHECK(!board_in_band(never[i], false));
		}
		// Only the rated bands transmit, with the extension on or off
		for (uint32_t hz = 10000000u; hz <= 1200000000u; hz += 250000u) {
			CHECK(board_in_band(hz, true) == rated(hz));
		}
		CHECK(board_in_band(121500000u, false) && board_in_band(98000000u, false));
	}
	if (failures) {
		printf("rxExtBandsTest: %d failures\n", failures);
		return 1;
	}
	printf("rxExtBandsTest: passed\n");
	return 0;
}
