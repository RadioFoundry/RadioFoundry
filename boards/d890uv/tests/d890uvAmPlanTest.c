// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The AT-D890UV's air band plan (am_plan.h): chip 1's LO, the tracking word from a unit's three calibration
// points across the range, and the squelch value against the radio's own AM squelch levels
#include <stdio.h>
#include "am_plan.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static void lo(uint32_t hz, uint16_t hi, uint16_t lo_)
{
	uint32_t w = am_lo_hz(hz);	// chip 1's 0x69 (high 16 bits) and 0x68
	CHECK((w >> 16) == hi && (w & 0xFFFFu) == lo_);
}

int main(void)
{
	// The LO 29.25 MHz below; with the crystal trim of 20 Hz at 118 MHz the word is 0x054A 0x37C4
	CHECK(am_lo_hz(118000000u) == 88750000u);
	lo(118000020u, 0x054A, 0x37C4);
	lo(121500020u, 0x057F, 0x9FA4);
	lo(108000020u, 0x04B1, 0xA144);

	// Tracking: points 28, 160 and 253 (108, 127 and 145 MHz)
	static const uint8_t p[3] = { 28, 160, 253 };
	CHECK(am_track_word(p, 108000000u) == 0x11C2);
	CHECK(am_track_word(p, 118000000u) == 0x1582);
	CHECK(am_track_word(p, 121500000u) == 0x16D2);
	CHECK(am_track_word(p, 125000000u) == 0x1822);
	CHECK(am_track_word(p, 127000000u) == 0x1A02);	// p1
	CHECK(am_track_word(p, 137000000u) == 0x1D72);
	CHECK(am_track_word(p, 144990000u) == 0x1F92);
	CHECK(am_track_word(p, 145000000u) == 0x1FD2);	// p2 from the top of the range

	// Squelch: the radio's levels 1-5 open over floor + 0, 2, 4, 6, 8; core level L opens under 64 - 3 (L - 1)
	for (int level = 1; level <= 5; level++) {
		uint8_t th = (uint8_t)(64 - 3 * (level - 1));
		uint8_t floor = 0x31, open_at = (uint8_t)(floor + 2 * (level - 1) + 1);
		CHECK(am_noise(open_at, floor) < th);
		CHECK(am_noise((uint8_t)(open_at - 1u), floor) >= th);
	}
	CHECK(am_noise(0, 0x7F) == 254);	// no carrier at all: far over every level
	CHECK(am_noise(0x7F, 0) == 0);

	printf("d890uvAmPlanTest: %s\n", failures ? "FAILED" : "ok");
	return failures ? 1 : 0;
}
