// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The receive-only ranges (hardware-rt10.md 7.4): in force without a setting, never inside the
// synthesizer's gap or the cellular telephone bands, and only 902-928 MHz transmits
#include <stdio.h>
#include "board.h"

#define CONFIG_RX_EXT 1
#include "../bands.h"
const board_t board = { .bands = bands, .band_count = sizeof bands / sizeof bands[0] };

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int main(void)
{
	static const uint32_t rx[] = { 16000000u, 145050000u, 438500000u, 575000000u, 719000000u, 823987500u, 849012500u,
				       868987500u, 894012500u, 902000000u, 920000000u, 928000000u, 999999990u };
	static const uint32_t never[] = { 0u, 15999999u, 575000001u, 660000000u, 718999999u, 823987510u, 824000000u,
					  849000000u, 849012490u, 868987510u, 869000000u, 894000000u, 894012490u, 1000000000u };
	for (unsigned i = 0; i < sizeof rx / sizeof rx[0]; i++) {
		CHECK(board_in_band(rx[i], false));
	}
	for (unsigned i = 0; i < sizeof never / sizeof never[0]; i++) {
		CHECK(!board_in_band(never[i], false));
	}
	// A 25 kHz channel in a listed range never reaches into 824-849 or 869-894 MHz
	for (uint32_t hz = 823900000u; hz <= 894100000u; hz += 10u) {
		bool cellular = (hz + 12500u > 824000000u && hz < 849012500u) || (hz + 12500u > 869000000u && hz < 894012500u);
		CHECK(board_in_band(hz, false) == !cellular);
	}
	for (uint32_t hz = 10000000u; hz <= 1300000000u; hz += 250000u) {
		CHECK(board_in_band(hz, true) == (hz >= 902000000u && hz <= 928000000u));
	}
	CHECK(!board_in_band(901999999u, true) && !board_in_band(928000001u, true));
	// The first entry is the rated band: code that wants one frequency of the radio's takes its start
	CHECK(board_bands()[0].tx);
	if (failures) {
		printf("rt10BandsTest: %d failures\n", failures);
		return 1;
	}
	printf("rt10BandsTest: passed\n");
	return 0;
}
