// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "p25_pattern.h"

#if CONFIG_BENCH_DIAG
#include <string.h>

// 1.4.3.7 a, b, d. The 88 information bits recovered from the standard's voice codewords. The last bit
// alternates across all 18 frames, so the first frame of LDU2 starts with the opposite phase.
static void voice_ldu(p25_pattern_t *p, uint8_t *out)
{
	static const uint8_t tone[] = { 0x09, 0xB0, 0x88, 0x0C, 0xC6, 0x21, 0xF6, 0x80, 0xA8, 0x26, 0x00 };
	static const uint8_t silence[] = { 0x04, 0x0C, 0xFD, 0x7B, 0xFB, 0x7D, 0xF2, 0x7B, 0x3D, 0x9E, 0x44 };
	static const uint8_t lsd[2] = { 0 };
	uint8_t frame[P25_IMBE_BYTES];

	p25_unit_begin(out, P25_LDU_SYMS, P25_NAC_DEFAULT, p->phase ? P25_DUID_LDU2 : P25_DUID_LDU1,
		       p->id == P25_PATTERN_BUSY ? P25_SS_BUSY : P25_SS_TALKAROUND);
	if (p->phase) {
		static const uint8_t es[P25_ES_BYTES] = { [9] = P25_ALGID_CLEAR };

		p25_ldu_es_put(out, es);
	} else {
		static const p25_lc_t group = { .lcf = P25_LCF_GROUP, .tgid = 1, .src = 1 };
		uint8_t lc[P25_LC_BYTES];

		p25_lc_build(&group, lc);
		p25_ldu_lc_put(out, lc);
	}
	p25_ldu_lsd_put(out, lsd);
	memcpy(frame, p->id == P25_PATTERN_SILENCE ? silence : tone, sizeof frame);
	frame[P25_IMBE_BYTES - 1] ^= p->phase;
	for (uint8_t i = 0; i < P25_VOICE_FRAMES; i++) {
		p25_ldu_voice_put(out, i, frame);
		frame[P25_IMBE_BYTES - 1] ^= 1;
	}
	p->phase ^= 1;
}

void p25_pattern_next(p25_pattern_t *p, uint8_t *out)
{
	const unsigned bytes = P25_LDU_SYMS / 4;

	switch (p->id) {
	case P25_PATTERN_V52: {
		// 1.4.4.3, ITU-T O.153 2.1. Send stage 9 first, starting with nine ones. The 511-bit
		// period ends in the middle of a dibit, so never pad or reseed at a block boundary.
		uint16_t reg = p->phase ? p->phase : 0x1FF;

		for (unsigned i = 0; i < bytes; i++) {
			uint8_t b = 0;

			for (unsigned k = 0; k < 8; k++) {
				b = (uint8_t)((b << 1) | (reg >> 8));
				reg = ((reg << 1) & 0x1FF) | (((reg >> 4) ^ (reg >> 8)) & 1);
			}
			out[i] = b;
		}
		p->phase = reg;
		break;
	}
	case P25_PATTERN_RATE:		// 1.4.4.4
		memset(out, 0x5F, bytes);
		break;
	case P25_PATTERN_LOW:		// 1.4.4.5
		memset(out, 0xA0, bytes);
		break;
	case P25_PATTERN_FIDELITY:	// 1.4.4.6
		for (unsigned i = 0; i < bytes; i += 3) {
			out[i] = 0x5C;
			out[i + 1] = 0x19;
			out[i + 2] = 0xEF;
		}
		break;
	default:
		voice_ldu(p, out);
		break;
	}
}
#endif
