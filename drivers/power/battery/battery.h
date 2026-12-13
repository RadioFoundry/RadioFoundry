// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Battery voltage for display (hal_power_t.battery_mv, battery_pct): a running average of the board's readings, so TX
// load and ADC noise don't make the number jump, and a charge estimate between an empty and a full voltage.
//
// battery_avg_mv() takes a new reading at most every BATTERY_AVG_MS and averages over about 2^BATTERY_AVG_SHIFT of
// them; the first reading fills the average. Header only: the board keeps one battery_avg_t and its own scale.
#ifndef BATTERY_H
#define BATTERY_H

#include <stdint.h>
#include <stdbool.h>

#define BATTERY_AVG_MS		500u
#define BATTERY_AVG_SHIFT	3u

typedef struct {
	uint32_t sum;		// the average << BATTERY_AVG_SHIFT
	uint32_t ms;		// when the last reading was taken
	bool valid;
} battery_avg_t;

static inline uint16_t battery_avg_mv(battery_avg_t *a, uint32_t now_ms, uint32_t (*read_mv)(void))
{
	if (!a->valid || now_ms - a->ms >= BATTERY_AVG_MS) {
		uint32_t mv = read_mv();
		if (!a->valid) {
			a->sum = mv << BATTERY_AVG_SHIFT;
			a->valid = true;
		} else {
			a->sum += mv - (a->sum >> BATTERY_AVG_SHIFT);
		}
		a->ms = now_ms;
	}
	return (uint16_t)(a->sum >> BATTERY_AVG_SHIFT);
}

// 0 at or below empty_mv, 100 at or above full_mv, linear between
static inline uint8_t battery_linear_pct(uint32_t mv, uint32_t empty_mv, uint32_t full_mv)
{
	if (mv <= empty_mv) {
		return 0;
	}
	if (mv >= full_mv) {
		return 100;
	}
	return (uint8_t)((mv - empty_mv) * 100u / (full_mv - empty_mv));
}

// A two-cell Li-ion pack's charge from its resting voltage: per cell 3.20 V empty to 4.10 V full, doubled, the
// discharge curve's knee and plateau as straight segments between the points
static inline uint8_t battery_2s_liion_pct(uint32_t mv)
{
	static const struct {
		uint16_t mv;
		uint8_t pct;
	} curve[] = {
		{ 6400, 0 }, { 6800, 4 }, { 7000, 10 }, { 7200, 22 }, { 7400, 42 },
		{ 7600, 60 }, { 7800, 75 }, { 8000, 88 }, { 8200, 100 },
	};
	const uint32_t n = sizeof(curve) / sizeof(curve[0]);
	if (mv <= curve[0].mv) {
		return 0;
	}
	for (uint32_t i = 1; i < n; i++) {
		if (mv < curve[i].mv) {
			uint32_t span = curve[i].mv - curve[i - 1].mv;
			uint32_t rise = curve[i].pct - curve[i - 1].pct;
			return (uint8_t)(curve[i - 1].pct + (mv - curve[i - 1].mv) * rise / span);
		}
	}
	return 100;
}

#endif
