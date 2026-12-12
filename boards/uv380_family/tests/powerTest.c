// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The UV380 family's power levels (power_uvf.h) and the shared rule for levels under the lowest calibrated one
// (radio/pa_level.h): every level from the radio's own rows, in order, lit
#include <stdio.h>
#include "power_uvf.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static const uvf_power_band_t five[2] = { { .frac = { 723, 791 } }, { .frac = { 838, 809 } } };
static const uint16_t upper[2] = { 250, 550 };

static void test_level_below(void)
{
	// 1 W less a third of the 1 W to 2.5 W step, rounded to the nearest count
	for (int one = 0; one <= 4095; one += 7) {
		for (int step = 1; step <= 3000; step += 13) {
			int want = one - (step + 1) / 3;
			want = want > 0 ? want : 0;
			CHECK(pa_level_below((uint16_t)one, 1000u, (uint16_t)(one + step), 2500u, 500u) == want);
		}
	}
	CHECK(pa_level_below(782, 1000u, 1285, 2500u, 500u) == 614);
	CHECK(pa_level_below(782, 1000u, 782, 2500u, 500u) == 782);	// rows out of order
	CHECK(pa_level_below(782, 1000u, 700, 2500u, 500u) == 782);
	CHECK(pa_level_below(100, 1000u, 2000, 2500u, 500u) == 0);
	CHECK(pa_level_part(782, 660u) == 516);
}

// Rows whose 1 W, 2.5 W and 5 W are the measured radio's at 440 MHz (782, 1285, 2080)
static void test_five(void)
{
	const uint16_t rows[4] = { 600, 817, 1400, 2080 };
	uint16_t d[5];
	for (uint8_t l = 0; l < 5; l++) {
		d[l] = uvf_level_drive(rows, &five[1], upper, l);
	}
	CHECK(d[2] == 600 + (817 - 600) * 838 / 1000);
	CHECK(d[3] == 817 + (1400 - 817) * 809 / 1000);
	CHECK(d[4] == 2080);
	CHECK(d[1] == pa_level_below(d[2], 1000u, d[3], 2500u, 500u));
	CHECK(d[0] == pa_level_part(d[2], UVF_250MW_PM));
	for (uint8_t l = 1; l < 5; l++) {
		CHECK(d[l] > d[l - 1]);
	}
	// A radio whose PA needs more drive gets more at every level under 1 W too
	const uint16_t hot[4] = { 900, 1200, 1900, 2600 };
	for (uint8_t l = 0; l < 2; l++) {
		CHECK(uvf_level_drive(hot, &five[1], upper, l) > d[l]);
	}
	// A narrow 1 W to 2.5 W step: 250 mW never over 500 mW
	const uint16_t narrow[4] = { 900, 1200, 1230, 2600 };
	CHECK(uvf_level_drive(narrow, &five[0], upper, 0) <= uvf_level_drive(narrow, &five[0], upper, 1));
	// No row: every level 0
	const uint16_t none[4] = { 0, 0, 0, 0 };
	for (uint8_t l = 0; l < 5; l++) {
		CHECK(uvf_level_drive(none, &five[0], upper, l) == 0);
	}
}

// Eight levels: every one under 1 W from the low (1 W) and mid (2 W) rows, never from the very low row
static void test_eight(void)
{
	const uint16_t rows[4] = { 600, 900, 1500, 2400 };
	uint16_t d[8];
	for (uint8_t l = 0; l < 8; l++) {
		d[l] = uvf_level_drive(rows, NULL, upper, l);
	}
	CHECK(d[0] == 594 && d[1] == 600 && d[2] == 750);	// 0.66 x 900; 900 - 600 / 2; 900 - 600 / 4
	CHECK(d[3] == 900 && d[4] == 1500 && d[7] == 2400);
	CHECK(d[5] == 1500 + 900 * 250 / 1000 && d[6] == 1500 + 900 * 550 / 1000);
	for (uint8_t l = 1; l < 8; l++) {
		CHECK(d[l] > d[l - 1]);
	}
	CHECK(uvf_level_drive(rows, NULL, upper, 20) == 2400);
	// The very low row changes no level
	const uint16_t other[4] = { 100, 900, 1500, 2400 };
	for (uint8_t l = 0; l < 8; l++) {
		CHECK(uvf_level_drive(other, NULL, upper, l) == d[l]);
	}
	// A wide 1 W to 2 W step: 500 mW at 0, 250 mW never over it
	const uint16_t wide[4] = { 300, 400, 1400, 2400 };
	CHECK(uvf_level_drive(wide, NULL, upper, 1) == 0 && uvf_level_drive(wide, NULL, upper, 0) == 0);
}

int main(void)
{
	test_level_below();
	test_five();
	test_eight();
	if (failures) {
		printf("powerTest: %d failure(s)\n", failures);
		return 1;
	}
	printf("powerTest: all passed\n");
	return 0;
}
