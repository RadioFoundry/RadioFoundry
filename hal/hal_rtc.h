// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The clock kept while the radio is off: an RTC chip with a backup cell (docs/spec/hardware-dm32.md 3.3). The core
// reads it for the status strip's hh:mm and Settings > Display sets it. A board without one leaves board.rtc NULL.
#ifndef HAL_RTC_H
#define HAL_RTC_H

#include <stdint.h>
#include <stdbool.h>

typedef struct {
	// The time now; false when the bus does not answer or the chip holds no valid time
	bool (*get)(uint8_t *hour, uint8_t *minute, uint8_t *second, uint16_t *day);
	// Set the time and mark it valid: the chip counts on from here on its cell
	bool (*set)(uint8_t hour, uint8_t minute, uint8_t second, uint16_t day);
	// Optional: the chip holds a time it reads back as valid (the cell kept it). NULL = valid after any read
	bool (*valid)(void);
	// Optional, diagnostics: one register as the chip holds it (the bench page, the debug link)
	bool (*reg)(uint8_t reg, uint8_t *value);
} hal_rtc_t;

#endif
