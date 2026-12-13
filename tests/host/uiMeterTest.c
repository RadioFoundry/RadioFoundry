// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The signal meter's scale (core/ui/ui_meter.h): the default range, and a receiver whose reading stops early
#include <stdio.h>
#include "ui/ui_meter.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int main(void)
{
	// No full scale named: -120 to -60 dBm, 6 dB a segment
	CHECK(ui_meter_lit(-140, 0, 10) == 0);
	CHECK(ui_meter_lit(-120, 0, 10) == 0);
	CHECK(ui_meter_lit(-119, 0, 10) == 1);
	CHECK(ui_meter_lit(-90, 0, 10) == 5);
	CHECK(ui_meter_lit(-81, 0, 10) == 6);
	CHECK(ui_meter_lit(-60, 0, 10) == 10);
	CHECK(ui_meter_lit(-20, 0, 10) == 10);
	// A receiver that reports no more than -82 dBm fills the meter there
	CHECK(ui_meter_lit(-118, -82, 10) == 1);
	CHECK(ui_meter_lit(-101, -82, 10) == 5);
	CHECK(ui_meter_lit(-83, -82, 10) == 9);
	CHECK(ui_meter_lit(-82, -82, 10) == 10);
	CHECK(ui_meter_lit(-81, -82, 10) == 10);
	// The level never falls as the signal rises
	for (int16_t d = -140; d < 0; d++) {
		CHECK(ui_meter_lit((int16_t)(d + 1), -82, 10) >= ui_meter_lit(d, -82, 10));
	}
	// A full scale at or below the floor is no scale: the default
	CHECK(ui_meter_lit(-90, -120, 10) == 5);
	CHECK(ui_meter_lit(-90, -130, 10) == 5);
	printf("uiMeterTest: %d failures\n", failures);
	return failures != 0;
}
