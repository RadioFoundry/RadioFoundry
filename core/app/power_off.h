// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Switching off with the power switch, at start-up and later (docs/spec/radio-features.md 5.5). Start-up task only.
#ifndef APP_POWER_OFF_H
#define APP_POWER_OFF_H

#include <stdbool.h>

#define POWER_OFF_STAY_MS	2000	// still running this long after the latch dropped: something else holds the supply

// The housekeeping poll: true once the user has switched the radio off
bool power_switched_off(void);
// Between two steps of the start-up, where nothing is half written: switches off if the knob was turned off meanwhile.
// A knob at on costs one reading; one that reads off is watched until it is off for sure or reads on again
void power_start_check(void);
// Lets go of the latch between flash writes: one under way ends first, and none starts while the supply falls.
// Returns if something else holds the supply
void power_latch_drop(void);
// The same for good: waits for the supply to go. knob: the volume knob switched the radio off, so turning it on again
// before the supply is gone starts the radio again
void power_latch_off(bool knob) __attribute__((noreturn));

#endif
