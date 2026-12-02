// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Civil time for the radio's clock (hal_time.h): the UTC date and time of Unix seconds, so the position service can
// answer the date and time a fix would have given (docs/spec/position.md 8). The firmware keeps no time zone table and
// no DST rules: what it stores is UTC.
#ifndef APP_CIVIL_TIME_H
#define APP_CIVIL_TIME_H

#include <stdint.h>

// The UTC date and time of Unix seconds. Any of the outputs may be NULL
void unix_to_civil(uint32_t unix_utc, uint16_t *year, uint8_t *month, uint8_t *day, uint8_t *hour, uint8_t *minute,
	uint8_t *second);

#endif
