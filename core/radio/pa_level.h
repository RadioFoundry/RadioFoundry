// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Power levels under a radio's lowest calibrated one, from its own calibrated drives: never a fixed drive or a fixed
// offset, since where a PA's output dies moves from radio to radio and over the band (power-calibration.md)
#ifndef RADIO_PA_LEVEL_H
#define RADIO_PA_LEVEL_H
#include <stdint.h>

// The drive for p_mw under two calibrated levels (d_a at p_a_mw, d_b at p_b_mw, p_mw < p_a_mw < p_b_mw), on the
// straight line in power through them, rounded to the nearest count, 0 at the least. A PA's output bends upward over
// its turn-on, so the drive reads over p_mw: a margin over the point where the output drops out. Rows out of order
// (d_b at or under d_a) give d_a
static inline uint16_t pa_level_below(uint16_t d_a, uint16_t p_a_mw, uint16_t d_b, uint16_t p_b_mw, uint16_t p_mw)
{
	int32_t step = (int32_t)d_b - d_a;
	if (step <= 0 || p_b_mw <= p_a_mw || p_mw >= p_a_mw) {
		return d_a;
	}
	uint32_t den = (uint32_t)p_b_mw - p_a_mw;
	int32_t d = d_a - (int32_t)(((uint32_t)step * (p_a_mw - p_mw) + den / 2u) / den);
	return (uint16_t)(d > 0 ? d : 0);
}

// A part of a calibrated level's drive, per mille, rounded to the nearest count
static inline uint16_t pa_level_part(uint16_t d, uint16_t pm)
{
	return (uint16_t)(((uint32_t)d * pm + 500u) / 1000u);
}

#endif
