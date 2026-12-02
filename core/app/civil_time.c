// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Civil time for the radio's clock (app/civil_time.h): the days of a date counted from 1970-01-01 the way the calendar
// counts them, and back, so the position service needs no C library and no time zone table.
#include <stddef.h>

#include "app/civil_time.h"

static bool leap(uint16_t y)
{
	return (y % 4u == 0u && y % 100u != 0u) || y % 400u == 0u;
}

uint8_t civil_days_in_month(uint16_t year, uint8_t month)
{
	static const uint8_t days[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

	if (month < 1u || month > 12u) {
		return 0u;
	}
	return (month == 2u && leap(year)) ? 29u : days[month - 1u];
}

// Days since 1970-01-01 of a proleptic Gregorian date (Howard Hinnant's days_from_civil): the count the calendar gives,
// leap years included, without a loop and without a table of centuries
static uint32_t days_from_civil(uint16_t y, uint8_t m, uint8_t d)
{
	int32_t yy = (int32_t)y;
	int32_t era, yoe, doy, doe;

	yy -= m <= 2u ? 1 : 0;
	era = (yy >= 0 ? yy : yy - 399) / 400;
	yoe = yy - era * 400;					// [0, 399]
	doy = (153 * (m > 2u ? m - 3u : m + 9u) + 2) / 5 + d - 1;	// [0, 365]
	doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;		// [0, 146096]
	return (uint32_t)(era * 146097 + doe - 719468);
}

bool civil_to_unix(uint16_t year, uint8_t month, uint8_t day, uint8_t hour, uint8_t minute, uint8_t second,
	uint32_t *unix_utc)
{
	if (year < 1970u || month < 1u || month > 12u || day < 1u || day > civil_days_in_month(year, month) ||
	    hour > 23u || minute > 59u || second > 59u) {
		return false;
	}
	if (unix_utc != NULL) {
		*unix_utc = days_from_civil(year, month, day) * 86400u + (uint32_t)hour * 3600u +
			(uint32_t)minute * 60u + second;
	}
	return true;
}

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

uint32_t civil_local_seconds(uint32_t unix_utc, int16_t offset_min)
{
	int32_t local = (int32_t)unix_utc + (int32_t)offset_min * 60;

	return local > 0 ? (uint32_t)local : 0u;
}

