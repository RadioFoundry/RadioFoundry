// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Tests radio/volume_pot.h: the position of a volume potentiometer below and above mid-rotation, at both ends, and when
// it counts as silent; and which of a knob's readings count as a turn
#include <stdio.h>
#include "radio/volume_pot.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

// A resting knob's reading with noise: the sum of 12 even random numbers is near enough to normal, rms in tenths of a
// percent
static int noisy(int rest, int rms10)
{
	static uint32_t x = 1;
	int32_t sum = 0;
	for (int i = 0; i < 12; i++) {
		x = x * 1664525u + 1013904223u;
		sum += (int32_t)(x >> 20) - 2048;
	}
	int v = (int)((rest * 40960L + sum * (int32_t)rms10 + 20480) / 40960);
	return v < 0 ? 0 : v > 100 ? 100 : v;
}

static int moves(int rest, int rms10, int readings)
{
	volume_knob_t k = { 0 };
	int seen = rest, n = 0;
	for (int i = 0; i < readings; i++) {
		int now = volume_knob_follow(&k, seen, noisy(rest, rms10));
		n += now != seen;
		CHECK(now - rest <= 5 && rest - now <= 5);
		seen = now;
	}
	return n;
}

static int readings_to(int from, int to)
{
	volume_knob_t k = { 0 };
	for (int i = 1; i <= 200; i++) {
		int now = volume_knob_follow(&k, from, to);
		if (now != from) {
			CHECK(now == to);
			return i;
		}
	}
	return -1;
}

static void follow_checks(void)
{
	volume_knob_t k = { 0 };
	CHECK(volume_knob_follow(&k, -1, 40) == 40);	// the first reading, at once
	// The larger the turn, the sooner it counts; 1 % never does, but an end does
	for (int d = VOLUME_KNOB_SLACK + 1; d < 50; d++) {
		int n = (VOLUME_KNOB_LIMIT + d - VOLUME_KNOB_SLACK - 1) / (d - VOLUME_KNOB_SLACK);
		CHECK(readings_to(50, 50 + d) == n && readings_to(50, 50 - d) == n);
	}
	CHECK(readings_to(50, 50 + VOLUME_KNOB_SLACK) == -1 && readings_to(50, 50 - VOLUME_KNOB_SLACK) == -1);
	CHECK(readings_to(99, 100) == VOLUME_KNOB_END && readings_to(1, 0) == VOLUME_KNOB_END);
#ifndef TUNED
	CHECK(readings_to(50, 70) == 1 && readings_to(50, 56) == 4 && readings_to(50, 53) == 9);	// radio-features.md 4.2
#else
	// A radio whose transmitter throws readings a third of the turn to either side, never three in a row to one side
	int far = 50;
	for (int n = 0; n < 6000; n++) {
		far = volume_knob_follow(&k, far, n % 4 < 2 ? 80 : 20);
	}
	CHECK(far == 50);
	k = (volume_knob_t){ 0 };
#endif
	// Ten minutes (24000 polls of 25 ms) of the loudest receive noise measured, 1.8 % rms: a rare step or two a minute
	CHECK(moves(84, 18, 24000) <= 20);
	CHECK(moves(84, 9, 24000) == 0);
	// The same at and near the stops, where a noisy reading is often exactly 0 or 100
	for (int d = 0; d <= 5; d++) {
		CHECK(moves(d, 18, 24000) <= 20);
		CHECK(moves(100 - d, 18, 24000) <= 20);
	}
	// A turn to the stop, 2 % a poll, gets there within 0.9 s of reaching it
	for (int to = 0; to <= 100; to += 100) {
		int at = 50;
		k = (volume_knob_t){ 0 };
		for (int n = 1; n <= 60; n++) {
			at = volume_knob_follow(&k, at, to == 0 ? (n < 25 ? 50 - 2 * n : 0) : (n < 25 ? 50 + 2 * n : 100));
		}
		CHECK(at == to);
	}
	// The supply step at key-up and release, as measured on a reading of 84 %
	static const int8_t step[] = { 81, 82, 83, 84, 84, 84, 86, 86, 85, 85, 84 };
	int seen = 84;
	k = (volume_knob_t){ 0 };
	for (int n = 0; n < 50; n++) {
		seen = volume_knob_follow(&k, seen, step[n % (int)sizeof step]);
	}
	CHECK(seen == 84);
}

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
	follow_checks();
	printf(fails ? "volumePotTest: %d failed\n" : "volumePotTest: ok\n", fails);
	return fails != 0;
}
