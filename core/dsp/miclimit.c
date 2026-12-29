// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The gain with its peak limiter (miclimit.h): one copy for the microphone and the voice played, whatever the vocoder
#include "dsp/miclimit.h"

uint16_t miclimit_block(miclimit_t *l, uint16_t set_q8, const int16_t *in, int16_t *out, uint16_t n)
{
	uint32_t peak = 0;
	for (uint16_t i = 0; i < n; i++) {
		int32_t v = in[i];
		uint32_t a = (uint32_t)(v < 0 ? -v : v);
		if (a > peak) {
			peak = a;
		}
	}
	if (peak > l->peak_in) {
		l->peak_in = (uint16_t)(peak > 0xFFFFu ? 0xFFFFu : peak);
	}
	uint32_t prev = l->gain_q8;
	uint32_t target = (prev * MICLIMIT_RELEASE_Q8) / 256u;	// the most it may recover by in this block
	if (target <= prev) {
		target = prev + 1u;	// a gain too small for the ratio to move it still recovers
	}
	if (target > set_q8) {
		target = set_q8;
	}
	if (peak > 0) {
		uint32_t allowed = ((uint32_t)MICLIMIT_CEILING * 256u) / peak;	// rounded down: peak x allowed / 256 <= ceiling
		if (target > allowed) {
			target = allowed;
		}
	}
	uint32_t out_peak = 0;
	if (target < prev || n == 0) {
		// Falling (or the set gain lowered): the whole block at the new gain, which its peak allows
		for (uint16_t i = 0; i < n; i++) {
			int32_t v = ((int32_t)in[i] * (int32_t)target) / 256;
			uint32_t a = (uint32_t)(v < 0 ? -v : v);
			out_peak = a > out_peak ? a : out_peak;
			out[i] = (int16_t)v;
		}
	} else {
		// Rising or steady: prev to target across the block; every sample's gain is at most target
		int32_t span = (int32_t)target - (int32_t)prev;
		for (uint16_t i = 0; i < n; i++) {
			int32_t g = (int32_t)prev + (span * (int32_t)(i + 1u)) / (int32_t)n;
			int32_t v = ((int32_t)in[i] * g) / 256;
			uint32_t a = (uint32_t)(v < 0 ? -v : v);
			out_peak = a > out_peak ? a : out_peak;
			out[i] = (int16_t)v;
		}
	}
	if (out_peak > l->peak_out) {
		l->peak_out = (uint16_t)out_peak;
	}
	if (target < set_q8) {
		l->limited++;
	}
	if (target < l->low_q8) {
		l->low_q8 = (uint16_t)target;
	}
	l->gain_q8 = (uint16_t)target;
	return (uint16_t)target;
}

void miclimit_play_block(miclimit_t *l, uint16_t set_q8, bool playing, int16_t *buf, uint16_t n)
{
	if (!playing || set_q8 <= MICLIMIT_UNITY) {
		miclimit_reset(l, set_q8);
		return;
	}
	(void)miclimit_block(l, set_q8, buf, buf, n);
}
