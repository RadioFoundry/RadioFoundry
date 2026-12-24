// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The receive tap's audio onto the 8 kHz stream (tap_stream_dsp.h)
#include "tap_stream_dsp.h"
#include <string.h>

// The half-band's taps from the center out, Q15 (every other one past the center is 0); they sum to 32768
static const int16_t hb[] = { 16384, 10313, 0, -3141, 0, 1569, 0, -844, 0, 443, 0, -215, 0, 92, 0, -31, 0, 6, 0, 0 };
#define HB_MID	((TAP_STREAM_HB_TAPS - 1u) / 2u)

// De-emphasis 750 us at 16 kHz: y += a (x - y), a = 1 - e^(-1 / (16000 x 750 us)), Q15
#define DE_A	2620
// High-pass 300 Hz (Butterworth) at 8 kHz, Q14
#define HP_B0	13868
#define HP_B1	(-2 * HP_B0)	// exact: no gain at DC
#define HP_A1	(-27348)
#define HP_A2	11741

static int16_t sat16(int32_t v)
{
	return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

void tap_stream_dsp_init(tap_stream_dsp_t *d, bool deemph, bool invert, int32_t gain_q8)
{
	memset(d, 0, sizeof *d);
	d->deemph = deemph;
	d->invert = invert;
	d->gain_q8 = gain_q8;
}

static int32_t hb_out(const tap_stream_dsp_t *d)
{
	// hist is a ring: the sample k back from the newest is hist[(pos - 1 - k) mod taps]
	int32_t acc = 0;
	for (uint8_t k = 0; k < TAP_STREAM_HB_TAPS; k++) {
		int8_t off = (int8_t)k - (int8_t)HB_MID;
		uint8_t c = (uint8_t)(off < 0 ? -off : off);
		if (hb[c] == 0) {
			continue;
		}
		uint8_t i = (uint8_t)((d->pos + TAP_STREAM_HB_TAPS * 2u - 1u - k) % TAP_STREAM_HB_TAPS);
		acc += (int32_t)hb[c] * d->hist[i];
	}
	return acc >> 15;
}

uint16_t tap_stream_dsp_run(tap_stream_dsp_t *d, const int16_t *in, uint16_t n, int16_t *out)
{
	uint16_t m = 0;
	for (uint16_t i = 0; i < n; i++) {
		int32_t x = d->invert ? -(int32_t)in[i] : in[i];
		if (d->deemph) {
			d->de += (int32_t)(((int64_t)(x * 256) - d->de) * DE_A >> 15);
			x = d->de >> 8;
		}
		d->hist[d->pos] = sat16(x);
		d->pos = (uint8_t)((d->pos + 1u) % TAP_STREAM_HB_TAPS);
		d->odd = !d->odd;
		if (d->odd) {
			continue;
		}
		int32_t v = hb_out(d);
		// The output keeps 8 fraction bits: truncated to whole units the loop holds an offset of its own
		int64_t acc = (int64_t)HP_B0 * (v * 256) + (int64_t)HP_B1 * d->x1 + (int64_t)HP_B0 * d->x2 -
			      (int64_t)HP_A1 * d->y1 - (int64_t)HP_A2 * d->y2;
		int32_t y = (int32_t)((acc + (1 << 13)) >> 14);
		d->x2 = d->x1;
		d->x1 = v * 256;
		d->y2 = d->y1;
		d->y1 = y;
		out[m++] = sat16((int32_t)(((int64_t)y * d->gain_q8 + (1 << 15)) >> 16));
	}
	return m;
}
