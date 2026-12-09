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
	// False once the user has switched the radio off (the core then saves and calls latch(false))
	bool (*switch_on)(void);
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
	// Optional: the MCU's die temperature in 0.1 C, HAL_TEMP_NONE until the first reading has settled; NULL on a radio
	// without a sensor. The over-temperature monitor (core/radio/thermal.c, CONFIG_THERMAL) and the debug link read it
	int16_t (*temp_c10)(void);
} hal_power_t;

#define HAL_TEMP_NONE	INT16_MIN

#endif
