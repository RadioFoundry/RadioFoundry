// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The receive-only extension (hardware-dm32.md, Receive past the rated bands): in force only while turned on, never
// inside the synthesizer's gap of the RF section start-up found, never a transmit band
#include <stdio.h>
#define BOARD_BANDS_ALT
#include "board.h"

#define CONFIG_AM_RX 1
#define CONFIG_BCAST_FM 1
#define CONFIG_RX_EXT 1
#include "../bands.h"
static bool rx_ext_on, bands_b_on;
const board_t board = {
	.bands = bands, .band_count = sizeof bands / sizeof bands[0],
	.rx_ext_count = BANDS_RX_EXT_COUNT, .rx_ext_on = &rx_ext_on,
};

const band_t *board_bands(void)
{
	return bands_b_on ? bands_b : bands;
}

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static bool rated(uint32_t hz)
{
	return (hz >= 136000000u && hz <= 174000000u) || (hz >= 400000000u && hz <= 480000000u);
}

// Each set-up: what it receives with the extension on, and what never
static void check_setup(bool setup_b, const uint32_t *ext_only, unsigned n_ext, const uint32_t *never, unsigned n_never)
{
	bands_b_on = setup_b;
	for (unsigned ext = 0; ext < 2; ext++) {
		board_rx_ext_set(ext != 0);
		for (unsigned i = 0; i < n_ext; i++) {
			CHECK(board_in_band(ext_only[i], false) == (ext != 0));
			CHECK(!board_in_band(ext_only[i], true));
		}
		for (unsigned i = 0; i < n_never; i++) {
			CHECK(!board_in_band(never[i], false));
		}
		// Only the rated bands transmit, with the extension on or off
		for (uint32_t hz = 10000000u; hz <= 1200000000u; hz += 250000u) {
			CHECK(board_in_band(hz, true) == rated(hz));
		}
		CHECK(board_in_band(121500000u, false) && board_in_band(98000000u, false));
	}
}

int main(void)
{
	// Set-up A: locks to 629.75 MHz and from 759.0-760.3 MHz
	static const uint32_t a_ext[] = { 16000000u, 50000000u, 200000000u, 480000001u, 600000000u, 628000000u,
					  761000000u, 851000000u, 880000000u };
	static const uint32_t a_never[] = { 15999999u, 628000001u, 650000000u, 700000000u, 740000000u, 759000000u,
					    760999999u, 880000001u, 927250000u, 1120000000u, 1300000000u };
	// Set-up B: locks to 585 MHz and from 738.25 MHz
	static const uint32_t b_ext[] = { 16000000u, 200000000u, 480000001u, 584000000u, 740000000u, 760000000u,
					  880000000u };
	static const uint32_t b_never[] = { 15999999u, 584000001u, 600000000u, 628000000u, 700000000u, 739999999u,
					    880000001u, 927250000u };
	check_setup(false, a_ext, sizeof a_ext / sizeof a_ext[0], a_never, sizeof a_never / sizeof a_never[0]);
	check_setup(true, b_ext, sizeof b_ext / sizeof b_ext[0], b_never, sizeof b_never / sizeof b_never[0]);
	// Back to set-up A, as on a radio that found it
	check_setup(false, a_ext, sizeof a_ext / sizeof a_ext[0], a_never, sizeof a_never / sizeof a_never[0]);
	if (failures) {
		printf("rxExtBandsTest: %d failures\n", failures);
		return 1;
	}
	printf("rxExtBandsTest: passed\n");
	return 0;
}
