// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the battery meter. The cell is on PA1 (ADC 1) behind a divider by two, 0.01 V = raw x
// 660 / 4096 (not checked with a meter; a full charge ends at raw 2596, 4.18 V by it). The percentage is time left, from a run-down of one mic linked to a
// radio (38 h, 2026-12-18): raw against the share of the run still to go. Its first 13 hours weren't kept, so the curve
// above 66 % is a straight line to the full charge's reading. The mic stopped at raw 2060-2070 (3.33 V)
#include "hw.h"
#include "batt.h"

#define SAMPLE_MS	500u
#define SMOOTH		64u	// 32 s: a transmission's sag doesn't move the percentage much
#define LOW_PCT		10u	// low battery from here, about 4 hours before the end
#define LOW_END_PCT	13u

static const struct {
	uint16_t raw;
	uint8_t pct;
} curve[] = {
	{2065, 0}, {2091, 6}, {2114, 9}, {2127, 11}, {2141, 14}, {2169, 19}, {2190, 24}, {2207, 30}, {2219, 35}, {2229, 40},
	{2238, 45}, {2250, 51}, {2267, 56}, {2294, 61}, {2321, 66}, {2570, 100},
};
#define CURVE_N	(sizeof curve / sizeof curve[0])

static uint32_t next_ms, sum;	// sum: SMOOTH times the smoothed reading
static uint8_t pct;
static bool low;

uint8_t batt_curve(uint16_t raw)
{
	if (raw <= curve[0].raw) {
		return curve[0].pct;
	}
	for (unsigned i = 1; i < CURVE_N; i++) {
		if (raw < curve[i].raw) {
			unsigned span = curve[i].raw - curve[i - 1u].raw, d = raw - curve[i - 1u].raw;
			return (uint8_t)(curve[i - 1u].pct + d * (curve[i].pct - curve[i - 1u].pct) / span);
		}
	}
	return 100u;
}

void batt_poll(void)
{
	if (sum != 0u && (int32_t)(ms_now - next_ms) < 0) {
		return;
	}
	next_ms = ms_now + SAMPLE_MS;
	uint16_t r = adc_read(1);
	if (r > 4095u) {
		return;			// the converter didn't answer
	}
	bool first = sum == 0u;
	sum = first ? r * SMOOTH : sum - sum / SMOOTH + r;
	uint8_t p = batt_curve((uint16_t)(sum / SMOOTH));
	if (first || p > pct + 1u || p + 1u < pct || p == 0u || p == 100u) {	// a step of two: no flicker between two values
		pct = p;
	}
	low = low ? pct < LOW_END_PCT : pct <= LOW_PCT;
}

bool batt_known(void)
{
	return sum != 0u;
}

uint16_t batt_cv(void)
{
	return (uint16_t)(sum / SMOOTH * 660u / 4096u);
}

uint8_t batt_pct(void)
{
	return pct;
}

bool batt_low(void)
{
	return low;
}
