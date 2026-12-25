// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The audio of a relay (crossband repeat, hal_rx2_t.relay): the receiver's samples in, the transmitter's out, one a
// call. Integer only, no division but one every RELAY_DSP_BLOCK samples, so a sampling interrupt can run it.
//
// - The voice band alone: a high pass at 300 Hz (the source's sub-audio) and a low pass at 3 kHz.
// - Every talker at one level: the peaks are brought to RELAY_DSP_TARGET of the most the path may send, the gain falling
//   at once and rising slowly, within a range, and held while nobody speaks. The most is never passed.
// - No squelch tail: the audio is sent RELAY_DSP_DELAY samples late, so when the squelch shuts (open false) the noise it
//   let in hasn't gone out yet, and it never does. After the squelch opens, what came before it isn't sent either.
#ifndef RELAY_DSP_H
#define RELAY_DSP_H

#include <stdint.h>
#include <stdbool.h>

#define RELAY_DSP_HZ		24000u
#define RELAY_DSP_DELAY		1920u	// 80 ms: three of the squelch's polls and a margin
#define RELAY_DSP_BLOCK		64u	// samples between two looks at the gain
#define RELAY_DSP_UNITY		256	// the gain that leaves a sample as it is
#define RELAY_DSP_GAIN_MAX	512
#define RELAY_DSP_GAIN_MIN	32
#define RELAY_DSP_QUIET		1500	// peaks under this (of 32767), or an eighth of the level, are a pause: the gain stays
#define RELAY_DSP_TARGET_PC	66	// the peaks' level, % of the most

typedef struct {
	int32_t x1, x2, y1, y2;
} relay_dsp_bq_t;

typedef struct {
	int16_t *line;			// RELAY_DSP_DELAY samples
	uint16_t at;
	uint16_t wait;			// samples until what was heard since the squelch opened comes out
	uint16_t block;
	uint16_t fade;			// 0 silent .. 64 whole
	int32_t max;			// the most, in the samples' units
	int32_t env;			// the peaks' level, falling slowly while somebody speaks
	int32_t top;			// this block's peak
	bool voice;			// the last block held speech
	int32_t gain, want;		// Q8, the gain with 8 more bits
	relay_dsp_bq_t hp, lp1, lp2;
	uint32_t clipped;
} relay_dsp_t;

void relay_dsp_init(relay_dsp_t *d, int16_t *line, int16_t max);
int16_t relay_dsp_step(relay_dsp_t *d, int16_t in, bool open);
static inline uint16_t relay_dsp_gain(const relay_dsp_t *d) { return (uint16_t)(d->gain >> 8); }

#endif
