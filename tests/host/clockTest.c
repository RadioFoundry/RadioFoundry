// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The calendar behind the radio's clock (core/app/civil_time.c): the date and time a page sets and the Unix seconds the
// RTC keeps (hal_time.h), both ways, with the leap years the calendar really has.
//
//   make -C tests/host clockTest && ./tests/host/clockTest
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "app/civil_time.h"

static int failures;

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static void around(uint16_t y, uint8_t mo, uint8_t d, uint8_t h, uint8_t mi, uint8_t s, uint32_t want)
{
	uint32_t got = 0;
	uint16_t gy = 0;
	uint8_t gmo = 0, gd = 0, gh = 0, gmi = 0, gs = 0;

	CHECK(civil_to_unix(y, mo, d, h, mi, s, &got));
	CHECK(got == want);
	unix_to_civil(want, &gy, &gmo, &gd, &gh, &gmi, &gs);
	CHECK(gy == y && gmo == mo && gd == d && gh == h && gmi == mi && gs == s);
}

int main(void)
{
	// The epoch is the epoch, and the dates the calendars around it are known by
	around(1970, 1, 1, 0, 0, 0, 0u);
	around(2000, 3, 1, 0, 0, 0, 951868800u);
	around(2024, 2, 29, 23, 59, 59, 1709251199u);		// a leap day
	around(2026, 11, 29, 12, 34, 56, 1795955696u);
	around(2026, 12, 1, 0, 0, 0, 1796083200u);
	around(2099, 12, 31, 23, 59, 59, 4102444799u);		// past the 32 bit second count's own century

	// Months and leap years the way the calendar has them
	CHECK(civil_days_in_month(2024, 2) == 29);
	CHECK(civil_days_in_month(2023, 2) == 28);
	CHECK(civil_days_in_month(2000, 2) == 29);
	CHECK(civil_days_in_month(1900, 2) == 28);		// a century that is not a leap one
	CHECK(civil_days_in_month(2026, 4) == 30);
	CHECK(civil_days_in_month(2026, 12) == 31);
	CHECK(civil_days_in_month(2026, 0) == 0);
	CHECK(civil_days_in_month(2026, 13) == 0);

	// The time zone: the clock keeps UTC, the pages show local time with the offset the operator set
	CHECK(civil_local_seconds(1795953600u, 480) == 1795982400u);	// 2026-11-29 20:00 at UTC+8
	CHECK(civil_local_seconds(1795953600u, 0) == 1795953600u);
	CHECK(civil_local_seconds(1795953600u, -300) == 1795935600u);	// UTC-5
	CHECK(civil_local_seconds(3600u, -480) == 0u);			// before the epoch: clamped, not wrapped

	// A date that does not exist is refused, not moved into the next month
	uint32_t t = 12345;
	CHECK(!civil_to_unix(2023, 2, 29, 0, 0, 0, &t));
	CHECK(t == 12345u);
	CHECK(!civil_to_unix(2026, 13, 1, 0, 0, 0, NULL));
	CHECK(!civil_to_unix(2026, 1, 32, 0, 0, 0, NULL));
	CHECK(!civil_to_unix(2026, 1, 1, 24, 0, 0, NULL));
	CHECK(!civil_to_unix(2026, 1, 1, 0, 60, 0, NULL));
	CHECK(!civil_to_unix(2026, 1, 1, 0, 0, 60, NULL));
	CHECK(!civil_to_unix(1969, 12, 31, 23, 59, 59, NULL));	// before the epoch, which the uint32 cannot show

	printf(failures ? "# clockTest FAILED (%d)\n" : "# clockTest PASSED\n", failures);
	return failures ? 1 : 0;
}
