// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Tests radio/volume_pot.h: the position of a volume potentiometer below and above mid-rotation, at both ends, and when
// it counts as silent
#include <stdio.h>
#include "radio/volume_pot.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(void)
{
	const volume_pot_cal_t cal = { 20, 320, 2020, 5 };
	volume_pot_t s = { 0 };
	// A knob that starts silent stays silent up to min + mute + hysteresis
	CHECK(volume_pot_percent(&s, &cal, 20) == 0);
	CHECK(volume_pot_percent(&s, &cal, 30) == 0);
	CHECK(volume_pot_percent(&s, &cal, 31) == 1);	// one count further: turned up
	// Once turned up, it is silent again only at min + mute
	CHECK(volume_pot_percent(&s, &cal, 26) == 1);
	CHECK(volume_pot_percent(&s, &cal, 25) == 0);
	// Below and above mid-rotation, and the ends
	CHECK(volume_pot_percent(&s, &cal, 170) == 25);
	CHECK(volume_pot_percent(&s, &cal, 320) == 50);
	CHECK(volume_pot_percent(&s, &cal, 1170) == 75);
	CHECK(volume_pot_percent(&s, &cal, 2020) == 100);
	CHECK(volume_pot_percent(&s, &cal, 4095) == 100);
	// A knob that is never silent: no reading gives 0
	const volume_pot_cal_t open = { 2, 310, 2012, VOLUME_POT_NO_MUTE };
	volume_pot_t o = { 0 };
	CHECK(volume_pot_percent(&o, &open, 0) == 1);
	CHECK(volume_pot_percent(&o, &open, 2) == 1);
	CHECK(volume_pot_percent(&o, &open, 2012) == 100);
	// Stepped: readings at the quarters of the turn, linear between them
	static const uint16_t q[5] = { 0, 59, 129, 671, 1010 };
	const volume_pot_steps_t st = { q, 5, 21, 1 };
	CHECK(volume_pot_position(&st, 0) == 0);
	CHECK(volume_pot_position(&st, -3) == 0);
	CHECK(volume_pot_position(&st, 59) == 25);
	CHECK(volume_pot_position(&st, 129) == 50);
	CHECK(volume_pot_position(&st, 671) == 75);
	CHECK(volume_pot_position(&st, 1010) == 100);
	CHECK(volume_pot_position(&st, 1023) == 100);
	int32_t p400 = volume_pot_position(&st, 400), w400 = 50 + (400 - 129) * 25 / (671 - 129);
	CHECK(p400 >= w400 && p400 <= w400 + 1);
	int32_t last = 0;
	for (int32_t raw = 0; raw <= 1023; raw++) {
		int32_t p = volume_pot_position(&st, raw);
		CHECK(p >= last && p <= 100);	// never goes down as the knob turns up
		last = p;
	}
	// Steps of 5 % with 1 % of hysteresis: a boundary holds, the stops reach the end steps. A reading per percent:
	// 59..129 is 25..50 %, 2.8 counts a percent
	volume_pot_t k = { 0 };
	CHECK(volume_pot_step_percent(&k, &st, 1010) == 100 && k.level == 20);
	k.level = 1;
	CHECK(volume_pot_step_percent(&k, &st, 0) == 0 && k.level == 0);
	k.level = 5;			// 25 %
	CHECK(volume_pot_step_percent(&k, &st, 57) == 25);	// 24 %: within the hysteresis below
	CHECK(volume_pot_step_percent(&k, &st, 50) == 20);	// 21 %: past it
	k.level = 5;
	CHECK(volume_pot_step_percent(&k, &st, 73) == 25);	// 30 %: within the hysteresis above
	CHECK(volume_pot_step_percent(&k, &st, 76) == 30);	// 31 %: past it
	k.level = 0;
	for (int32_t raw = 0; raw <= 1010; raw++) {
		volume_pot_step_percent(&k, &st, raw);
	}
	CHECK(k.level == 20);	// turned all the way up: the top step
	for (int32_t raw = 1010; raw >= 0; raw--) {
		volume_pot_step_percent(&k, &st, raw);
	}
	CHECK(k.level == 0);
	printf(fails ? "volumePotTest: %d failed\n" : "volumePotTest: ok\n", fails);
	return fails != 0;
}
