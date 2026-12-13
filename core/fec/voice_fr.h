// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The full-rate voice frame: a vocoder's 88 bits and 56 of FEC in 144 bits, 20 ms of speech (TIA-102.BAAA 5.3). P25
// Phase 1 voice, and YSF's VW (docs/spec/ysf-air.md 8.1).
#ifndef FEC_VOICE_FR_H
#define FEC_VOICE_FR_H

#include <stdint.h>

#define FEC_VOICE_FR_BYTES	11	// u0..u3 12 bits each, u4..u6 11 each, u7 7, first bit first
#define FEC_VOICE_FR_AIR_BYTES	18	// as on air, first bit first

// What the codes corrected, packed: bits in all seven code words (0..15), in the first one (0..3), in the fifth (0, 1)
#define FEC_VOICE_FR_ERRS(total, c0, c4)	((total) | (c0) << 4 | (c4) << 6)

// Always gives a frame: the codes correct what they can and never refuse. Returns FEC_VOICE_FR_ERRS
int fec_voice_fr_get(const uint8_t air[FEC_VOICE_FR_AIR_BYTES], uint8_t v[FEC_VOICE_FR_BYTES]);
void fec_voice_fr_put(uint8_t air[FEC_VOICE_FR_AIR_BYTES], const uint8_t v[FEC_VOICE_FR_BYTES]);

#endif
