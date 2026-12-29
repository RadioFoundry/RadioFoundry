// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// MD-380 backlight PWM (backlight_md380.h): the standard rate stays 40 kHz, the rates run fastest first, and the
// core's percent maps onto the compare value with 0 off and 100 full
#include <stdio.h>
#include "backlight_md380.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

int main(void)
{
	CHECK(md380_bl_rate_hz(MD380_BL_RATE_STD) == 40000u);
	CHECK(md380_bl_rate_hz(MD380_BL_RATES - 1u) == 100u);
	CHECK(md380_bl_rate_hz(200) == 100u);
	CHECK(MD380_BL_RATE_STD < MD380_BL_RATES);
	for (uint8_t i = 0; i < MD380_BL_RATES; i++) {
		CHECK(md380_bl_div[i] >= 1u && md380_bl_div[i] - 1u <= 0xFFFFu);	// a 16-bit prescaler
		if (i > 0) {
			CHECK(md380_bl_rate_hz(i) < md380_bl_rate_hz((uint8_t)(i - 1)));
		}
	}
	CHECK(MD380_BL_PERIOD - 1u <= 0xFFFFu);
	CHECK(md380_bl_cv(0) == 0);
	CHECK(md380_bl_cv(1) == MD380_BL_FIRST_LIGHT);
	CHECK(md380_bl_cv(9) == MD380_BL_FIRST_LIGHT);
	CHECK(md380_bl_cv(10) == 20u);
	CHECK(md380_bl_cv(50) == 90u);
	CHECK(md380_bl_cv(90) == 894u);
	CHECK(md380_bl_cv(99) < MD380_BL_PERIOD);
	for (uint8_t p = 1; p <= 100; p++) {
		CHECK(md380_bl_cv(p) >= md380_bl_cv((uint8_t)(p - 1u)));	// never darker for a higher percent
	}
	// The settings' steps: each ratio 1.3 to 2.1, never smaller than the one before (gentle at the bottom, bigger on top)
	for (uint8_t i = 1; i + 1u < sizeof(md380_bl_level) / sizeof(md380_bl_level[0]); i++) {
		uint32_t lo = md380_bl_level[i], hi = md380_bl_level[i + 1u];
		CHECK(hi * 10u >= lo * 13u && hi * 10u <= lo * 21u);
		if (i > 1) {
			uint32_t prev = md380_bl_level[i - 1u];
			CHECK(hi * prev * 100u >= lo * lo * 97u);	// ratio hi/lo at least the last one, 3 % rounding allowed
		}
	}
	CHECK(md380_bl_cv(100) == MD380_BL_PERIOD);	// above ARR: on through the whole period
	CHECK(md380_bl_cv(255) == MD380_BL_PERIOD);
	if (failures) {
		printf("md380BacklightTest: %d failure(s)\n", failures);
		return 1;
	}
	printf("md380BacklightTest: all passed\n");
	return 0;
}
