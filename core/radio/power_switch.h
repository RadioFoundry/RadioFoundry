// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The power switch, for every radio (docs/spec/radio-features.md 5.5). There are two kinds, and a board gives only
// which one it has (board trait POWER_BUTTON) and its level now (hal_power_t.switch_off):
// - a switch on the volume knob: it stays where it was turned, so its position counts from the first poll;
// - a power button: held to switch off. The press that switched the radio on is usually still held at start-up, so it
//   counts only once it has been seen released.
// Pure logic, no hardware access.
#ifndef RADIO_POWER_SWITCH_H
#define RADIO_POWER_SWITCH_H

#include <stdint.h>
#include <stdbool.h>

#define PWRSW_POLL_MS		100
#define PWRSW_KNOB_POLLS	3	// the knob at off this many polls in a row: no contact bounce lasts that long
#define PWRSW_BUTTON_POLLS	20	// the button held this many
// A knob whose switch only breaks the battery divider: a reading below this is off, far under a flat 2S pack (6.0 V
// critical)
#define PWRSW_OFF_MV		5500

// That knob's level now, from the battery reading in mV
static inline bool pwrsw_battery_off(uint32_t battery_mv)
{
	return battery_mv < PWRSW_OFF_MV;
}

typedef struct {
	uint8_t polls;		// at off, or pressed, this many polls in a row
	bool released;		// the button was seen up since start-up
} pwrsw_t;

// One poll, at least PWRSW_POLL_MS after the last: active is the knob at off, or the button pressed. True once the user
// has switched the radio off. Inline: button is a constant in the firmware, and the other kind's half folds away
static inline bool pwrsw_off(pwrsw_t *s, bool button, bool active)
{
	const uint8_t need = button ? PWRSW_BUTTON_POLLS : PWRSW_KNOB_POLLS;

	if (!active) {
		if (button) {
			s->released = true;
		}
		s->polls = 0;
	} else if ((!button || s->released) && s->polls < need) {
		s->polls++;
	}
	return s->polls >= need;
}

#endif
