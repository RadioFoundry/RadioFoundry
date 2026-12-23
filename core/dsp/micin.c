// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The microphone before a vocoder's encoder (micin.h)
#include <string.h>
#include "dsp/micin.h"

// The rest level follows the samples with a corner near 20 Hz (8 ms at 8 kHz): under the voice a vocoder codes, and
// quick enough for a path that drifts back over 100 ms
#define REST_SHIFT	6
// Four times as quick through the blocks nobody hears, so it has caught up with a settling path at the first one heard
#define REST_SHIFT_MUTE	4
// The fewest samples the first level is taken from (10 ms, a cycle of 100 Hz hum): fewer after the converter's start wait for the next block
#define REST_SEED	80

void micin_reset(micin_t *m, uint16_t gain_q8)
{
	miclimit_reset(&m->limit, gain_q8);
	m->rest_set = false;
}

void micin_block(micin_t *m, micin_src_t src, uint16_t gain_q8, const int16_t *in, int16_t *out, uint16_t n)
{
	if (src != MICIN_LINE) {
		uint16_t i = 0;
		if (!m->rest_set) {
			// Exact zeros first: the converter isn't running yet, and the mic then jumps to its rest level
			while (i < n && in[i] == 0) {
				out[i++] = 0;
			}
			if (i != 0 && n - i < REST_SEED) {
				memset(&out[i], 0, (size_t)(n - i) * sizeof *out);
				i = n;
			}
			int32_t sum = 0;
			for (uint16_t k = i; k < n; k++) {
				sum += in[k];
			}
			if (i < n) {
				m->rest_q8 = sum * 256 / (int32_t)(n - i);
				m->rest_set = true;
			}
		}
		int32_t rest = m->rest_q8;
		uint8_t shift = src == MICIN_MUTE ? REST_SHIFT_MUTE : REST_SHIFT;
		for (; i < n; i++) {
			int32_t d = (int32_t)in[i] * 256 - rest;
			int32_t v = d / 256;
			out[i] = (int16_t)(v > INT16_MAX ? INT16_MAX : v < INT16_MIN ? INT16_MIN : v);
			rest += d >> shift;
		}
		m->rest_q8 = rest;
		if (src == MICIN_MUTE) {
			memset(out, 0, n * sizeof *out);
			return;
		}
		in = out;
	}
	if (gain_q8 != MICLIMIT_UNITY) {
		miclimit_block(&m->limit, gain_q8, in, out, n);
	} else if (out != in) {
		memcpy(out, in, n * sizeof *out);
	}
}
