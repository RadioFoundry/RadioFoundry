// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// IMA ADPCM, 4 bits a sample (IMA Digital Audio Focus and Technical Working Groups, "Recommended Practices for
// Enhancing Digital Audio Compatibility in Multimedia Systems", 1992): the voice prompts' clips
// (docs/spec/voice-prompts.md 1). The encoder is the reference for tests; tools/voice_pack.py has its own.
#ifndef DSP_IMA_ADPCM_H
#define DSP_IMA_ADPCM_H

#include <stdint.h>

#define IMA_ADPCM_INDEX_MAX	88

typedef struct {
	int16_t pred;		// the last sample
	uint8_t index;		// into the step table, 0..IMA_ADPCM_INDEX_MAX
} ima_adpcm_t;

// One 4-bit code to the next sample (the state moves on)
int16_t ima_adpcm_decode(ima_adpcm_t *s, uint8_t code);
// One sample to its 4-bit code (the state moves on as the decoder's will)
uint8_t ima_adpcm_encode(ima_adpcm_t *s, int16_t sample);

#endif
