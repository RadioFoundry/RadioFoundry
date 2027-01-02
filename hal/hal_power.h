// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Power, battery, volume knob and status LEDs
#ifndef HAL_POWER_H
#define HAL_POWER_H

#include <stdint.h>
#include <stdbool.h>
#include "hal_traits.h"

// LED_BLUE is sent only to a board with CAP_LED_RGB
enum { LED_GREEN, LED_RED, LED_BLUE };

typedef struct {
	void (*init)(void);
	// Keep the radio powered (true) or let it turn off (false)
	void (*latch)(bool on);
	// battery_mv and battery_pct are read only when the board has a battery (board_has_battery(), CAP_NO_BATTERY unset)
	uint16_t (*battery_mv)(void);
	// Battery percentage 0..100 from the board's own curve
	uint8_t (*battery_pct)(void);
	// Volume knob position 0..100, or -1 if the MCU doesn't read a volume knob. On a radio whose volume the firmware
	// sets (hal_radio_t.volume), -1 must mean there is no knob, every time it is asked. Other radios may also return -1
	// until the first reading is ready
	int8_t (*volume)(void);
	// Optional: a second volume knob's position 0..100, side B's on a radio with a knob per side (the board sets that
	// side's level itself); NULL when the radio has one. The UI's volume bar shows both (radio_view_t.volume_b). Read only
	// where board.mk says BOARD_VOLUME_B := y (hal_traits.h)
	int8_t (*volume_b)(void);
	// The power switch's level now, right from init and with no filtering (core/radio/power_switch.h does that for every
	// radio): true with the volume knob at off, or with the power button pressed (board trait POWER_BUTTON). False while
	// it can't be read yet
	bool (*switch_off)(void);
	void (*led)(uint8_t which, bool on);
	// Optional: microphone level 0..100, logarithmic (about 0.7 dB per step, 0 = silence), for VOX
	uint8_t (*mic_level)(void);
	// Optional: run the vibration motor for ms milliseconds and return at once (a call while it runs restarts the time);
	// NULL when the radio has no motor. The core's vibration alerts use it (core/radio/vibe.c, CONFIG_VIBRATE)
	void (*vibrate)(uint16_t ms);
	// Optional: the DC input in mV on a radio without a battery (CAP_NO_BATTERY) that measures its
	// supply, such as a mobile; NULL otherwise. Shown only: the battery warnings, charge level and
	// power-off never act on it (board_volts)
	uint16_t (*supply_mv)(void);
	// Optional: a charger is charging the battery now (false once it is done, or with no charger); NULL when the
	// radio can't tell. The status bar marks the battery while true
	bool (*charging)(void);
	// External power (a charger, a computer) alone can run the radio with the knob at off: the core restarts when it
	// keeps the radio running after a switch-off, and the second-stage bootloader shows the charging screen
	// (docs/spec/radio-features.md 5.5). Board trait CHARGE
	bool switch_at_start;
	// latch(false) is a standby on a supply that can go and come back without the user: the core keeps "switched off"
	// in the settings, and stays off at the next start unless software asked for that start, as the standby's wake does
	// (docs/spec/radio-features.md 5.5). Needs CONFIG_CRASH_LOG, which knows why a start happened
	bool remember_off;
} hal_power_t;

#endif
