// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// STM32F4 temperature sensor arithmetic (platform/stm32f4/temp_math.h): linear between the factory calibration points,
// and the typical slope when the words are erased, zero or implausible.
#include <stdint.h>
#include <stdio.h>
#include "../../platform/stm32f4/temp_math.h"

static int failures, checks;

#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static void factory(void)
{
	// A typical part: 0.7725 V at 30 C (959 counts), 2.5 mV per C up to 110 C (1207 counts)
	stm32_ts_cal_t c = stm32_ts_cal_make(959, 1207);
	CHECK(c.factory);
	CHECK(stm32_ts_c10(&c, 959) == 300);		// the points themselves
	CHECK(stm32_ts_c10(&c, 1207) == 1100);
	CHECK(stm32_ts_c10(&c, 1083) == 700);		// halfway
	CHECK(stm32_ts_c10(&c, 1145) == 900);		// 186 of 248 counts: 30 + 60 C
	CHECK(stm32_ts_c10(&c, 960) == 303);		// 800 / 248 = 3.2: rounded to 3
	CHECK(stm32_ts_c10(&c, 958) == 297);		// and below the first point, rounded the same way
	CHECK(stm32_ts_c10(&c, 897) == 100);		// 10 C: below CAL1, extrapolated
	CHECK(stm32_ts_c10(&c, 0) == -2794);		// no reading yet: far below, never a wrap
	CHECK(stm32_ts_c10(&c, 4095) == 10416);		// a stuck-high input: far above

	// A part reading 20 counts high at both points: its own calibration takes it out
	stm32_ts_cal_t hi = stm32_ts_cal_make(979, 1227);
	CHECK(stm32_ts_c10(&hi, 979) == 300);
	CHECK(stm32_ts_c10(&hi, 1103) == 700);
	// Either side of the warning and halt levels (65 and 80 C) on the typical part
	CHECK(stm32_ts_c10(&c, 1067) == 648);
	CHECK(stm32_ts_c10(&c, 1068) == 652);
	CHECK(stm32_ts_c10(&c, 1113) == 797);
	CHECK(stm32_ts_c10(&c, 1114) == 800);
}

static void fallback(void)
{
	// The typical slope as before the calibration: 943 counts at 25 C, 3.1 counts per C, truncated
	stm32_ts_cal_t none = stm32_ts_cal_make(0xFFFF, 0xFFFF);
	CHECK(!none.factory);
	CHECK(stm32_ts_c10(&none, 943) == 250);
	CHECK(stm32_ts_c10(&none, 974) == 350);
	CHECK(stm32_ts_c10(&none, 1137) == 875);
	CHECK(stm32_ts_c10(&none, 912) == 150);

	// Every implausible pair falls back
	CHECK(!stm32_ts_cal_make(0, 0).factory);		// zero
	CHECK(!stm32_ts_cal_make(0, 1207).factory);
	CHECK(!stm32_ts_cal_make(959, 0xFFFF).factory);	// half erased
	CHECK(!stm32_ts_cal_make(0xFFFF, 1207).factory);
	CHECK(!stm32_ts_cal_make(1207, 959).factory);	// CAL2 below CAL1
	CHECK(!stm32_ts_cal_make(959, 959).factory);	// equal: no slope
	CHECK(!stm32_ts_cal_make(959, 1000).factory);	// 0.5 mV per C
	CHECK(!stm32_ts_cal_make(959, 1500).factory);	// 6.7 mV per C
	CHECK(!stm32_ts_cal_make(600, 850).factory);	// 0.48 V at 30 C
	CHECK(!stm32_ts_cal_make(1300, 1548).factory);	// 1.05 V at 30 C
	// The edges of the plausible range are accepted
	CHECK(stm32_ts_cal_make(STM32_TS_CAL1_MIN, STM32_TS_CAL1_MIN + STM32_TS_SPAN_MIN).factory);
	CHECK(stm32_ts_cal_make(STM32_TS_CAL1_MAX, STM32_TS_CAL1_MAX + STM32_TS_SPAN_MAX).factory);
	CHECK(!stm32_ts_cal_make(STM32_TS_CAL1_MIN - 1u, STM32_TS_CAL1_MIN + 200u).factory);
	CHECK(!stm32_ts_cal_make(STM32_TS_CAL1_MAX + 1u, STM32_TS_CAL1_MAX + 200u).factory);
	CHECK(!stm32_ts_cal_make(959, 959 + STM32_TS_SPAN_MIN - 1u).factory);
	CHECK(!stm32_ts_cal_make(959, 959 + STM32_TS_SPAN_MAX + 1u).factory);
	// The words are kept as read for the debug link
	stm32_ts_cal_t bad = stm32_ts_cal_make(0xFFFF, 0x1234);
	CHECK(bad.cal1 == 0xFFFF && bad.cal2 == 0x1234);
}

static void one_point(void)
{
	// TS_CAL1 valid, TS_CAL2 blank (a part with one factory point): the typical slope, 3.1 counts per C, through CAL1 at 30 C
	stm32_ts_cal_t c = stm32_ts_cal_make(959, 0xFFFF);
	CHECK(!c.factory && c.one_point);
	CHECK(stm32_ts_c10(&c, 959) == 300);
	CHECK(stm32_ts_c10(&c, 990) == 400);		// 31 counts: 10 C
	CHECK(stm32_ts_c10(&c, 928) == 200);
	CHECK(c.cal1 == 959 && c.cal2 == 0xFFFF);
	// CAL2 present but implausible is the same; both valid or neither are not one-point
	CHECK(stm32_ts_cal_make(959, 0).one_point);
	CHECK(stm32_ts_cal_make(959, 959).one_point);
	CHECK(!stm32_ts_cal_make(959, 1207).one_point);
	CHECK(!stm32_ts_cal_make(0xFFFF, 0xFFFF).one_point);
	CHECK(!stm32_ts_cal_make(0xFFFF, 1207).one_point);
	CHECK(!stm32_ts_cal_make(0, 0xFFFF).one_point);
}

int main(void)
{
	factory();
	one_point();
	fallback();
	printf("stm32f4TempTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
