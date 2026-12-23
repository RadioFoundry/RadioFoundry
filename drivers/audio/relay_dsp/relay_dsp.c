// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A relay's audio (relay_dsp.h)
#include "relay_dsp.h"
#include <string.h>

#define FADE		64u	// 2.7 ms
#define ENV_UP		3	// the peaks' level rises in a few samples ...
#define ENV_DOWN	13	// ... and falls over a third of a second
#define GAIN_DOWN	7	// 5 ms
#define GAIN_UP		14	// 0.7 s

// Second order Butterworth at RELAY_DSP_HZ, Q14: b0 b1 b2, a1 a2 (as they are subtracted)
static const int32_t hp300[5] = { 15499, -30998, 15499, -30950, 14662 };
static const int32_t lp3000[5] = { 1600, 3199, 1600, -15447, 5461 };

__attribute__((hot)) static int32_t bq(relay_dsp_bq_t *q, const int32_t *c, int32_t x)
{
	int64_t acc = (int64_t)c[0] * x + (int64_t)c[1] * q->x1 + (int64_t)c[2] * q->x2 - (int64_t)c[3] * q->y1 -
		      (int64_t)c[4] * q->y2;
	int32_t y = (int32_t)((acc + 8192) >> 14);

	q->x2 = q->x1;
	q->x1 = x;
	q->y2 = q->y1;
	q->y1 = y;
	return y;
}

void relay_dsp_init(relay_dsp_t *d, int16_t *line, int16_t max)
{
	memset(d, 0, sizeof(*d));
	memset(line, 0, RELAY_DSP_DELAY * sizeof(line[0]));
	d->line = line;
	d->max = max;
	d->wait = RELAY_DSP_DELAY;
	d->gain = d->want = (RELAY_DSP_UNITY << 8) * 3 / 4;
}

__attribute__((hot)) int16_t relay_dsp_step(relay_dsp_t *d, int16_t in, bool open)
{
	// Four more bits through the filters
	int32_t y = (bq(&d->lp2, lp3000, bq(&d->lp1, lp3000, bq(&d->hp, hp300, (int32_t)in * 16))) + 8) >> 4;
	y = y > 32767 ? 32767 : y < -32767 ? -32767 : y;
	int32_t x = d->line[d->at];

	d->line[d->at] = (int16_t)y;
	if (++d->at == RELAY_DSP_DELAY) {
		d->at = 0;
	}
	if (!open) {
		d->wait = RELAY_DSP_DELAY;
		d->env = d->top = 0;
		d->voice = false;
	} else {
		int32_t a = y < 0 ? -y : y;
		if (a > d->env) {
			d->env += ((a - d->env) >> ENV_UP) + 1;
		} else if (d->voice) {
			d->env -= d->env >> ENV_DOWN;
		}
		d->top = a > d->top ? a : d->top;
		if (d->wait != 0) {
			d->wait--;
		}
	}
	if (++d->block >= RELAY_DSP_BLOCK) {
		d->block = 0;
		d->voice = d->top >= RELAY_DSP_QUIET && d->top >= d->env / 8;
		d->top = 0;
		if (d->voice) {
			int32_t g = d->max * RELAY_DSP_TARGET_PC / 100 * RELAY_DSP_UNITY / (d->env + 1);
			g = g > RELAY_DSP_GAIN_MAX ? RELAY_DSP_GAIN_MAX : g < RELAY_DSP_GAIN_MIN ? RELAY_DSP_GAIN_MIN : g;
			d->want = g << 8;
		} else {
			d->want = d->gain;
		}
	}
	if (d->want < d->gain) {
		d->gain -= ((d->gain - d->want) >> GAIN_DOWN) + 1;
	} else if (d->want > d->gain) {
		d->gain += ((d->want - d->gain) >> GAIN_UP) + 1;
	}
	if (d->wait == 0) {
		d->fade += d->fade < FADE;
	} else {
		d->fade -= d->fade > 0;
	}
	int32_t v = (int32_t)(((int64_t)x * d->gain) >> 16);
	if (v > d->max || v < -d->max) {
		d->clipped++;
		v = v < 0 ? -d->max : d->max;
	}
	return (int16_t)(v * d->fade / (int32_t)FADE);
}
