// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What every digital mode does to the microphone before its vocoder's encoder: the rest level off, silence while the
// mic is muted, the gain with its peak limiter (docs/spec/radio-features.md 3.6). The AMBE voice path (DMR, NXDN, YSF
// DN) and the full-rate one (P25, YSF VW) both run it, so a mode has no rule of its own.
//
// The rest level: a mic that rests off zero, or whose path is still drifting back after it switched on, meets the
// encoder as a step or a ramp, which it codes as a thump. The level is followed through the muted blocks too, so the
// first block that is heard starts from it.
#ifndef MICIN_H
#define MICIN_H

#include <stdbool.h>
#include <stdint.h>
#include "dsp/miclimit.h"

typedef enum {
	MICIN_MIC,		// the microphone
	MICIN_MUTE,		// the microphone, sent as silence; the limiter holds its state
	MICIN_LINE,		// not the microphone's samples (a host's audio, the test signal): the gain alone
} micin_src_t;

typedef struct {
	miclimit_t limit;
	int32_t rest_q8;	// the rest level, Q8
	bool rest_set;
} micin_t;

// A new transmission at the gain set then
void micin_reset(micin_t *m, uint16_t gain_q8);
// n samples of in to out (they may be the same buffer)
void micin_block(micin_t *m, micin_src_t src, uint16_t gain_q8, const int16_t *in, int16_t *out, uint16_t n);

#endif
