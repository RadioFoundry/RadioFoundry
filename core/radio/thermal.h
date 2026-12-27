// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Over-temperature monitor (docs/spec/radio-features.md 5.8): the MCU's die temperature (the board_t.temp sensor of kind TEMP_KIND_MCU, docs/spec/temperature.md)
// against a warning and a halt level, each held for THERM_CONFIRM_MS before it counts, the warning with hysteresis and
// a reminder while it lasts. Pure logic: the radio core feeds it a reading about once a second and acts on what it
// returns (CONFIG_THERMAL).
#ifndef RADIO_THERMAL_H
#define RADIO_THERMAL_H

#include <stdint.h>
#include <stdbool.h>

typedef enum { THERM_OK, THERM_WARN, THERM_HALT } therm_level_t;
typedef enum { THERM_EV_NONE, THERM_EV_WARN, THERM_EV_REMIND, THERM_EV_HALT } therm_event_t;

// The STM32F405's junction limit is 105 C (-6 temperature range) and the sensor reads the die, which runs warmer than
// the case: the warning leaves 40 C of margin, the halt 25. Approximate by design
#define THERM_WARN_C10		650	// 65 C: warn ...
#define THERM_CLEAR_C10		600	// ... until it is back under 60 C
#define THERM_HALT_C10		800	// 80 C: stop transmitting and switch off (or park)
#define THERM_CONFIRM_MS	3000	// readings at or above a level for this long in a row before it counts
#define THERM_REMIND_MS		180000u	// the warning again every 3 min while it lasts (no tone)
#define THERM_PERIOD_MS		1000u	// how often the radio core reads the sensor
#define THERM_NONE		INT16_MIN	// no reading

typedef struct {
	uint8_t level;		// therm_level_t; THERM_HALT holds until a reset
	bool seen;		// a reading has come in (the first one decides the start-up halt)
	int16_t c10;		// the last reading, THERM_NONE = none yet
	bool warn_run, halt_run;	// readings in a row at or above THERM_WARN_C10 / THERM_HALT_C10 ...
	uint32_t warn_since_ms;	// ... since the first of them
	uint32_t halt_since_ms;
	uint32_t warned_ms;	// last warning or reminder
	uint16_t warnings;	// times the warning level was entered since start-up
	uint16_t reminders;	// reminders shown
	uint8_t halts;		// 1 once halted (counted, for the debug link)
} thermal_t;

void thermal_init(thermal_t *t);
// One reading in 0.1 C (THERM_NONE: ignored). Returns what to do now: show the warning with its tone (WARN), show it
// again without (REMIND), or stop (HALT). A first reading already at or above the halt level halts at once, so a reset
// loop can't keep the radio cooking
therm_event_t thermal_update(thermal_t *t, int16_t c10, uint32_t now_ms);

#endif
