// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Over-temperature monitor (thermal.h)
#include <string.h>
#include "radio/thermal.h"

void thermal_init(thermal_t *t)
{
	memset(t, 0, sizeof(*t));
	t->c10 = THERM_NONE;
}

// Whether the readings at or above a level have lasted THERM_CONFIRM_MS (run: there are such readings in a row, since:
// the first of them)
static bool held(bool *run, uint32_t *since, bool above, uint32_t now_ms)
{
	if (!above) {
		*run = false;
		return false;
	}
	if (!*run) {
		*run = true;
		*since = now_ms;
	}
	return now_ms - *since >= THERM_CONFIRM_MS;
}

therm_event_t thermal_update(thermal_t *t, int16_t c10, uint32_t now_ms)
{
	if (c10 == THERM_NONE || t->level == THERM_HALT) {
		return THERM_EV_NONE;
	}
	t->c10 = c10;
	bool first = !t->seen;
	t->seen = true;
	bool halt = held(&t->halt_run, &t->halt_since_ms, c10 >= THERM_HALT_C10, now_ms);
	if (halt || (first && c10 >= THERM_HALT_C10)) {
		t->level = THERM_HALT;
		t->halts++;
		return THERM_EV_HALT;
	}

	bool warm = held(&t->warn_run, &t->warn_since_ms, c10 >= THERM_WARN_C10, now_ms);
	if (t->level == THERM_WARN && c10 < THERM_CLEAR_C10) {
		t->level = THERM_OK;
		return THERM_EV_NONE;
	}
	if (t->level == THERM_OK) {
		if (!warm) {
			return THERM_EV_NONE;
		}
		t->level = THERM_WARN;
		t->warnings++;
		t->warned_ms = now_ms;
		return THERM_EV_WARN;
	}
	if (now_ms - t->warned_ms >= THERM_REMIND_MS) {
		t->warned_ms = now_ms;
		t->reminders++;
		return THERM_EV_REMIND;
	}
	return THERM_EV_NONE;
}
