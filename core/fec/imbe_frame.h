// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The full-rate voice frame's code (TIA-102.BAAA-A 5.3): 88 vocoder bits to and from 144 bits on air. P25 Phase 1 and
// YSF's VW (docs/spec/ysf-air.md 8) carry the same frame
#ifndef FEC_IMBE_FRAME_H
#define FEC_IMBE_FRAME_H

#include <stdint.h>

#define FEC_IMBE_BYTES		11	// u0..u3 12 bits each, u4..u6 11 each, u7 7, first bit first
#define FEC_IMBE_AIR_BYTES	18

// What the codes corrected, in one byte as the decoder reads it (core/mbe/imbe.h IMBE_ERRS): the bits in all seven
// code words, in the first (the others are descrambled with it) and in the fifth
#define FEC_IMBE_ERRS(total, c0, c4)	((total) | (c0) << 4 | (c4) << 6)

// Never refuses: returns what was corrected (FEC_IMBE_ERRS), which says whether the frame is to be trusted
uint8_t fec_imbe_get(const uint8_t air[FEC_IMBE_AIR_BYTES], uint8_t imbe[FEC_IMBE_BYTES]);
void fec_imbe_put(uint8_t air[FEC_IMBE_AIR_BYTES], const uint8_t imbe[FEC_IMBE_BYTES]);

#endif
