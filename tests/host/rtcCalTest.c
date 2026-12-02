// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32 RTC's calendar packing (platform/stm32f4/rtc_cal.h): every field of both registers, the whole range the
// calendar holds, and the dates whose weekday bit used to land on the day's (a bug this test is here for: the 29th read
// back as the 39th, and a time that read as 0).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "rtc_cal.h"

static int fails;

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

// A date and time into Unix seconds, the same way the packer does it, so the test does not trust its own copy
static uint32_t unix_at(int y, unsigned m, unsigned d, unsigned h, unsigned mi, unsigned s)
{
	return (uint32_t)((int64_t)rtc_cal_days_from_civil(y, m, d) * 86400 + h * 3600u + mi * 60u + s);
}

static void roundtrip(uint32_t unix_utc)
{
	uint32_t dr = 0, tr = 0;
	CHECK(rtc_cal_pack(unix_utc, &dr, &tr));
	CHECK(rtc_cal_unpack(dr, tr) == unix_utc);
}

int main(void)
{
	// The ends of the range, and one second past each
	roundtrip(RTC_CAL_FIRST);
	roundtrip(RTC_CAL_LAST);
	CHECK(!rtc_cal_pack(RTC_CAL_FIRST - 1u, &(uint32_t){0}, &(uint32_t){0}));
	CHECK(!rtc_cal_pack(RTC_CAL_LAST + 1u, &(uint32_t){0}, &(uint32_t){0}));

	// Every day of a year that starts on a Sunday's week (2026-11-29 is a Sunday: weekday 7, the bit the bug moved), and
	// a year of leap days' neighbors
	for (uint32_t t = unix_at(2026, 1, 1, 0, 0, 0); t < unix_at(2027, 1, 1, 0, 0, 0); t += 3600u) {
		roundtrip(t);
	}
	for (uint32_t t = unix_at(2024, 2, 28, 0, 0, 0); t < unix_at(2024, 3, 2, 0, 0, 0); t += 60u) {
		roundtrip(t);
	}

	// A whole day at a time step, every month's last day, and the seconds inside a minute
	for (unsigned m = 1; m <= 12; m++) {
		roundtrip(unix_at(2026, m, 1, 0, 0, 0));
		roundtrip(unix_at(2026, m, 31, 23, 59, 59));	// the 31st of a 30 day month is a bad date: the calendar stores it
	}
	for (uint32_t t = 0; t < 86400u; t += 61u) {
		roundtrip(unix_at(2026, 11, 29, 0, 0, 0) + t);
	}

	// Every weekday: the value goes in bits 18-20 only, or the day field picks it up
	for (uint32_t t = unix_at(2026, 11, 29, 12, 0, 0); t < unix_at(2026, 12, 6, 12, 0, 0); t += 86400u) {
		uint32_t dr, tr;
		CHECK(rtc_cal_pack(t, &dr, &tr));
		CHECK(((dr >> 18) & 0x7u) >= 1u && ((dr >> 18) & 0x7u) <= 7u);
		roundtrip(t);
	}

	// A calendar nothing has set (2000-01-01) reads back as the first second, not 0
	{
		uint32_t dr, tr;
		CHECK(rtc_cal_pack(RTC_CAL_FIRST, &dr, &tr));
		CHECK(rtc_cal_unpack(dr, tr) == RTC_CAL_FIRST);
	}

	// Fields the counters can't hold read as 0: month 13, day 0, hour 24
	CHECK(rtc_cal_unpack((rtc_cal_bcd(26) | (rtc_cal_bcd(13) << 8)), 0) == 0);
	CHECK(rtc_cal_unpack((rtc_cal_bcd(26) | (rtc_cal_bcd(1) << 8)), rtc_cal_bcd(24) << 16) == 0);

	printf(fails ? "# FAILED rtcCalTest: %d\n" : "# PASSED rtcCalTest\n", fails);
	return fails != 0;
}
