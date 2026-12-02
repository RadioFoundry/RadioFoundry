// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Civil time for the radio's clock (app/civil_time.h): the days of a date counted from 1970-01-01 the way the calendar
// counts them, and back, so the position service needs no C library and no time zone table.
#include <stddef.h>

#include "app/civil_time.h"

void unix_to_civil(uint32_t unix_utc, uint16_t *year, uint8_t *month, uint8_t *day, uint8_t *hour, uint8_t *minute,
	uint8_t *second)
{
	uint32_t days = unix_utc / 86400u;
	uint32_t rem = unix_utc % 86400u;
	// civil_from_days (Howard Hinnant): the same count backwards
	int32_t z = (int32_t)days + 719468;
	int32_t era = (z >= 0 ? z : z - 146096) / 146097;
	uint32_t doe = (uint32_t)(z - era * 146097);
	uint32_t yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
	int32_t y = (int32_t)yoe + era * 400;
	uint32_t doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
	uint32_t mp = (5u * doy + 2u) / 153u;
	uint32_t d = doy - (153u * mp + 2u) / 5u + 1u;
	uint32_t m = mp < 10u ? mp + 3u : mp - 9u;

	if (m <= 2u) {
		y++;
	}
	if (year != NULL) {
		*year = (uint16_t)(y > 0 ? y : 0);
	}
	if (month != NULL) {
		*month = (uint8_t)m;
	}
	if (day != NULL) {
		*day = (uint8_t)d;
	}
	if (hour != NULL) {
		*hour = (uint8_t)(rem / 3600u);
	}
	if (minute != NULL) {
		*minute = (uint8_t)((rem / 60u) % 60u);
	}
	if (second != NULL) {
		*second = (uint8_t)(rem % 60u);
	}
}
