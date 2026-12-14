// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Pure RT-4D mappings shared by the board drivers and the host tests. No platform headers, so the
// host tests can compile this directly (tests/host/boardMathTest.c).
#ifndef RT4D_MATH_H
#define RT4D_MATH_H

#include <stdbool.h>
#include <stdint.h>

// Backlight: PA3 = TMR9_CH2, 144 MHz APB2, 720-count period -> 200 kHz PWM in 1 % steps.
#define RT4D_BACKLIGHT_PERIOD 720u

static inline uint32_t rt4d_backlight_duty(unsigned percent)
{
	if (percent > 100u) {
		percent = 100u;
	}
	return (uint32_t)percent * RT4D_BACKLIGHT_PERIOD / 100u;
}

// Squelch noise in the core's 0..255 scale (open under the line, closed over it). The BK4819's
// 0x65 low seven bits fall on a quiet channel and rise with a signal, so mirror it; with no carrier
// report "can't hear" rather than let the noise number open the audio.
static inline uint8_t rt4d_squelch_noise(int16_t rssi_dbm, uint16_t r65)
{
	uint8_t n65 = (uint8_t)(r65 & 0x7Fu);
	return rssi_dbm > -120 ? (uint8_t)(n65 < 140u ? 140u - n65 : 0u) : UINT8_MAX;
}

// Battery: 2S Li-ion open-circuit curve. A product choice, not a hardware fact.
static inline uint8_t rt4d_battery_curve(uint16_t mv)
{
	static const uint16_t points_mv[] = {
		6000, 6200, 6400, 6600, 6800, 7000, 7200, 7400, 7600, 7800, 8000, 8200, 8400,
	};
	static const uint8_t points_pct[] = {
		0, 4, 8, 15, 25, 35, 45, 55, 65, 75, 85, 95, 100,
	};
	if (mv <= points_mv[0]) {
		return 0;
	}
	for (unsigned i = 1; i < sizeof(points_mv) / sizeof(points_mv[0]); i++) {
		if (mv <= points_mv[i]) {
			uint16_t span = (uint16_t)(points_mv[i] - points_mv[i - 1]);
			uint16_t over = (uint16_t)(mv - points_mv[i - 1]);
			return (uint8_t)(points_pct[i - 1] +
					 (over * (points_pct[i] - points_pct[i - 1])) / span);
		}
	}
	return 100;
}

// 30 mV hysteresis: a change under the threshold is noise (or the charger's last millivolts).
static inline bool rt4d_battery_apply(uint16_t mv, uint16_t *last_mv, uint8_t *shown)
{
	uint16_t delta = mv > *last_mv ? (uint16_t)(mv - *last_mv) : (uint16_t)(*last_mv - mv);
	if (*last_mv != 0 && delta < 30u) {
		return false;
	}
	*last_mv = mv;
	*shown = rt4d_battery_curve(mv);
	return true;
}

// AF level: 0..100 % -> 0 (mute) or a 1..16 step; -6 dB floor, 0 dB at 100 %.
static inline unsigned rt4d_volume_step(unsigned percent)
{
	if (percent > 100u) {
		percent = 100u;
	}
	return (percent * 16u + 50u) / 100u;
}

static inline int rt4d_volume_db(unsigned step)
{
	int db = ((int)step - 16) * 3;
	return db < -6 ? -6 : db;
}

#endif
