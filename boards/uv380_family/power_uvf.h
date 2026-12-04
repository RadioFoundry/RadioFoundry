// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The UV380 family's power levels: the PA drive (APC DAC) each takes from the four calibrated rows at a TX frequency
// (hardware-dm1701.md 7). Separate from uvf.h so the host tests build it alone
#ifndef UVF_POWER_H
#define UVF_POWER_H
#include <stdint.h>
#include <stdbool.h>
#include "radio/pa_level.h"

// One band's five levels (hardware-dm1701.md 7.1): 1 W and 2.5 W lie between factory rows, 5 W is the high row, and
// the two under 1 W come from 1 W and 2.5 W (power-calibration.md)
typedef struct {
	uint16_t frac[2];	// per mille: 1 W from the very low row to the low row, 2.5 W from the low row to the mid row
} uvf_power_band_t;

// 250 mW as a part of 1 W's drive. Swept on a DM-1701 top-down at six frequencies over both bands, the output doesn't follow the
// rows under about 0.5 W: 0.1 W lay at 0.33-0.65 of 1 W's drive. 0.66 of it read 0.11-0.58 W, lit everywhere; no
// rule on the rows put 100 mW within 6 dB
#define UVF_250MW_PM	660u
#define UVF_DAC_MAX	4095

static inline int32_t uvf_lerp(int32_t a, int32_t b, uint16_t per_mille)
{
	return a + (b - a) * (int32_t)per_mille / 1000;
}

// Under 1 W: 250 mW at UVF_250MW_PM of 1 W's drive, the rest on the straight line in power through the 1 W and
// 2 W (or 2.5 W) drives, 250 mW never over the next level up
static inline uint16_t uvf_under_1w(uint16_t one, uint16_t two, uint16_t two_mw, uint16_t mw)
{
	uint16_t half = pa_level_below(one, 1000u, two, two_mw, 500u);
	if (mw > 250u) {
		return pa_level_below(one, 1000u, two, two_mw, mw);
	}
	uint16_t quarter = pa_level_part(one, UVF_250MW_PM);
	return quarter < half ? quarter : half;
}

// Level -> DAC value from the rows [very low, low, mid, high]. Five levels from p when p is not NULL. Else eight: 250,
// 500 and 750 mW from the 1 W and 2 W drives, 1 W the low row, 2 W the mid row, then two levels from mid to high at
// upper[0] and upper[1], then the high row (7). The very low row is the low row times a fixed factor (12.1), not a
// factory measurement, so no level rests on it but the five levels' 1 W
static inline uint16_t uvf_level_drive(const uint16_t rows[4], const uvf_power_band_t *p, const uint16_t upper[2],
				       uint8_t level)
{
	int32_t vl = rows[0], lo = rows[1], mid = rows[2], hi = rows[3];
	int32_t v;
	if (p != NULL) {
		uint16_t one = (uint16_t)uvf_lerp(vl, lo, p->frac[0]);
		uint16_t two = (uint16_t)uvf_lerp(lo, mid, p->frac[1]);
		switch (level) {
		case 0: v = uvf_under_1w(one, two, 2500u, 250u); break;
		case 1: v = uvf_under_1w(one, two, 2500u, 500u); break;
		case 2: v = one; break;
		case 3: v = two; break;
		default: v = hi; break;
		}
	} else {
		switch (level) {
		case 0: v = uvf_under_1w((uint16_t)lo, (uint16_t)mid, 2000u, 250u); break;
		case 1: v = uvf_under_1w((uint16_t)lo, (uint16_t)mid, 2000u, 500u); break;
		case 2: v = uvf_under_1w((uint16_t)lo, (uint16_t)mid, 2000u, 750u); break;
		case 3: v = lo; break;
		case 4: v = mid; break;
		case 5: v = uvf_lerp(mid, hi, upper[0]); break;
		case 6: v = uvf_lerp(mid, hi, upper[1]); break;
		default: v = hi; break;
		}
	}
	if (v < 0) {
		v = 0;
	}
	return (uint16_t)(v > UVF_DAC_MAX ? UVF_DAC_MAX : v);
}

#endif
