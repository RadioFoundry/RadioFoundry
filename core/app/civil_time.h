// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Civil time for the radio's clock (hal_time.h): the UTC date and time of Unix seconds, and back, so a page can set the
// clock and the position service can answer the date and time a fix would have given (docs/spec/position.md 8). The
// firmware keeps no time zone table and no DST rules: what it stores is UTC, and the page shows local time through the
// stored offset.
#ifndef APP_CIVIL_TIME_H
#define APP_CIVIL_TIME_H

#include <stdint.h>
#include <stdbool.h>

// Unix seconds of a UTC date and time (proleptic Gregorian, 2000 to 2099 are the years the clocks accept). False for a
// date that does not exist (February 30th, a month past 12) or an hour, minute or second out of range
bool civil_to_unix(uint16_t year, uint8_t month, uint8_t day, uint8_t hour, uint8_t minute, uint8_t second,
	uint32_t *unix_utc);

// The UTC date and time of Unix seconds. Any of the outputs may be NULL
void unix_to_civil(uint32_t unix_utc, uint16_t *year, uint8_t *month, uint8_t *day, uint8_t *hour, uint8_t *minute,
	uint8_t *second);

// Days in a month of a year, February 29th on a leap year
uint8_t civil_days_in_month(uint16_t year, uint8_t month);

// The local seconds of a UTC one, with an offset in minutes (the time zone the page stores; the clock itself keeps UTC).
// 0 for a local time before 1970, which a uint32 cannot say
uint32_t civil_local_seconds(uint32_t unix_utc, int16_t offset_min);

#endif
