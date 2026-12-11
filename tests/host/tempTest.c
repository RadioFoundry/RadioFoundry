// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The temperature framework (core/app/temp.c): curves rising and falling, the ends, rounding, and a board's sensors
// read through temp_read, and the over-temperature monitor's way to the STM32F4 die sensor through it
#include <stdio.h>
#include <stddef.h>
#include "app/temp.h"
#include "radio/thermal.h"
#include "../../platform/stm32f4/temp_math.h"

static int checks, failures;
#define CHECK(c, ...)                                                                                                  \
	do {                                                                                                           \
		checks++;                                                                                              \
		if (!(c)) {                                                                                            \
			failures++;                                                                                    \
			printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                    \
			printf(__VA_ARGS__);                                                                           \
			printf("\n");                                                                                  \
		}                                                                                                      \
	} while (0)

static uint16_t mv_now;
static uint16_t read_mv(void) { return mv_now; }
static bool read_dc(int16_t *dc) { *dc = 423; return true; }
static bool no_dc(int16_t *dc) { (void)dc; return false; }
static bool fan(void) { return true; }

// The STM32F4 boards' die sensor as board_t.temp lists it: read_dc from the platform's calibration (the board hands it
// the ADC count). The monitor takes the reading through temp_kind_dc
static stm32_ts_cal_t die_cal;
static uint16_t die_raw;
static bool die_settled;
static bool die_dc(int16_t *dc)
{
	if (!die_settled) {
		return false;
	}
	*dc = stm32_ts_c10(&die_cal, die_raw);
	return true;
}

// An STM32F4 board's over-temperature behavior: the reading the monitor gets through the framework is the one the platform
// calibration gives (same value, nothing added in between), the warning and halt levels fall on the same counts as
// before (65.0 and 80.0 C on the typical part: counts 1068 and 1114), and a part with TS_CAL1 alone keeps its
// one-point rule
static void die_sensor(void)
{
	static const hal_temp_sensor_t s[] = {
		{ .kind = TEMP_KIND_PA, .read_mv = NULL, .read_dc = no_dc },
		{ .kind = TEMP_KIND_MCU, .read_dc = die_dc },
	};
	const hal_temp_t t = { .sensors = s, .count = 2 };
	int16_t dc = 0;
	die_cal = stm32_ts_cal_make(959, 1207);
	die_settled = false;
	CHECK(!temp_kind_dc(&t, TEMP_KIND_MCU, &dc), "no reading until the readings settle");
	die_settled = true;
	int diff = 0;
	for (uint16_t raw = 800; raw < 1300; raw++) {
		die_raw = raw;
		if (!temp_kind_dc(&t, TEMP_KIND_MCU, &dc) || dc != stm32_ts_c10(&die_cal, raw)) {
			diff++;
		}
	}
	CHECK(diff == 0, "every count reads as the platform's calibration gives it (%d differ)", diff);
	// The levels on the same counts: 1067 is 64.8 C (ok), 1068 is 65.2 C (warn); 1113 is 79.7 C, 1114 is 80.0 C (halt)
	thermal_t m;
	thermal_init(&m);
	uint32_t now = 0;
	die_raw = 1067;
	for (int i = 0; i < 10; i++, now += THERM_PERIOD_MS) {
		CHECK(temp_kind_dc(&t, TEMP_KIND_MCU, &dc), "reading");
		thermal_update(&m, dc, now);
	}
	CHECK(m.level == THERM_OK, "64.8 C holds ok");
	die_raw = 1068;
	for (int i = 0; i < 4; i++, now += THERM_PERIOD_MS) {
		temp_kind_dc(&t, TEMP_KIND_MCU, &dc);
		thermal_update(&m, dc, now);
	}
	CHECK(m.level == THERM_WARN, "65.2 C warns after the confirm time");
	die_raw = 1113;
	for (int i = 0; i < 6; i++, now += THERM_PERIOD_MS) {
		temp_kind_dc(&t, TEMP_KIND_MCU, &dc);
		thermal_update(&m, dc, now);
	}
	CHECK(m.level == THERM_WARN, "79.7 C does not halt");
	die_raw = 1114;
	therm_event_t ev = THERM_EV_NONE;
	for (int i = 0; i < 5; i++, now += THERM_PERIOD_MS) {
		temp_kind_dc(&t, TEMP_KIND_MCU, &dc);
		ev = thermal_update(&m, dc, now) == THERM_EV_HALT ? THERM_EV_HALT : ev;
	}
	CHECK(ev == THERM_EV_HALT && m.level == THERM_HALT, "80.0 C halts");
	// TS_CAL1 alone: the data sheet slope through that point (the platform's rule, kept)
	die_cal = stm32_ts_cal_make(959, 0xFFFF);
	CHECK(die_cal.one_point && !die_cal.factory, "TS_CAL1 alone is the one-point calibration");
	die_raw = 959;
	CHECK(temp_kind_dc(&t, TEMP_KIND_MCU, &dc) && dc == 300, "the one-point calibration gives 30 C at TS_CAL1 (%d)", dc);
	// No MCU sensor in the list (a PA thermistor only): nothing to read
	const hal_temp_t pa_only = { .sensors = s, .count = 1 };
	CHECK(!temp_kind_dc(&pa_only, TEMP_KIND_MCU, &dc) && !temp_kind_dc(NULL, TEMP_KIND_MCU, &dc), "no MCU sensor");
}

int main(void)
{
	int16_t dc = 0;
	// A rising sensor (higher mV = hotter), three points
	static const temp_point_t up[] = { { 500, 200 }, { 700, 500 }, { 800, 700 } };
	CHECK(temp_curve_dc(up, 3, 500, &dc) && dc == 200, "the first point (%d)", dc);
	CHECK(temp_curve_dc(up, 3, 600, &dc) && dc == 350, "halfway along a segment (%d)", dc);
	CHECK(temp_curve_dc(up, 3, 750, &dc) && dc == 600, "the second segment (%d)", dc);
	CHECK(temp_curve_dc(up, 3, 100, &dc) && dc == 200, "below the curve: the first point (%d)", dc);
	CHECK(temp_curve_dc(up, 3, 3300, &dc) && dc == 700, "above the curve: the last point (%d)", dc);
	CHECK(temp_curve_dc(up, 3, 501, &dc) && dc == 202, "rounded to the nearest 0.1 degree (%d)", dc);
	// A falling one (an NTC on the low side of a divider), with temperatures below zero
	static const temp_point_t down[] = { { 2800, -200 }, { 1650, 250 }, { 400, 1000 } };
	CHECK(temp_curve_dc(down, 3, 1650, &dc) && dc == 250, "a falling curve's middle point (%d)", dc);
	CHECK(temp_curve_dc(down, 3, 2225, &dc) && dc == 25, "between the first two (%d)", dc);
	CHECK(temp_curve_dc(down, 3, 3000, &dc) && dc == -200, "past the cold end (%d)", dc);
	CHECK(temp_curve_dc(down, 3, 100, &dc) && dc == 1000, "past the hot end (%d)", dc);
	CHECK(temp_curve_dc(down, 3, 2799, &dc) && dc == -200, "rounding near a negative point (%d)", dc);
	// One point, none, a flat segment
	static const temp_point_t one[] = { { 900, 300 } };
	CHECK(temp_curve_dc(one, 1, 10, &dc) && dc == 300 && temp_curve_dc(one, 1, 4000, &dc) && dc == 300, "one point");
	CHECK(!temp_curve_dc(NULL, 0, 600, &dc) && !temp_curve_dc(up, 0, 600, &dc), "no curve, no temperature");
	static const temp_point_t flat[] = { { 500, 100 }, { 500, 300 }, { 600, 500 } };
	CHECK(temp_curve_dc(flat, 3, 550, &dc) && dc == 400, "past a flat segment (%d)", dc);

	// A board's sensors: mV with a curve, mV without one, degrees only, a digital sensor with no reading
	static const hal_temp_sensor_t s[] = {
		{ .kind = TEMP_KIND_PA, .read_mv = read_mv, .curve = up, .curve_len = 3 },
		{ .kind = TEMP_KIND_BOARD, .read_mv = read_mv },
		{ .kind = TEMP_KIND_MCU, .read_dc = read_dc },
		{ .kind = TEMP_KIND_BATTERY, .read_dc = no_dc },
	};
	const hal_temp_t t = { .sensors = s, .count = 4, .fan_on = fan };
	temp_reading_t r;
	mv_now = 700;
	CHECK(temp_read(&t, 0, &r) && r.kind == TEMP_KIND_PA && r.has_mv && r.mv == 700 && r.has_dc && r.dc == 500,
	      "a PA sensor with a curve");
	CHECK(temp_read(&t, 1, &r) && r.has_mv && r.mv == 700 && !r.has_dc, "a sensor whose curve isn't known: mV only");
	CHECK(temp_read(&t, 2, &r) && !r.has_mv && r.has_dc && r.dc == 423, "a sensor that gives degrees");
	CHECK(temp_read(&t, 3, &r) && !r.has_mv && !r.has_dc, "no reading now");
	CHECK(!temp_read(&t, 4, &r) && !temp_read(NULL, 0, &r), "past the last sensor, or no sensors");
	CHECK(t.fan_on(), "the fan hook");

	die_sensor();

	printf("tempTest: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
