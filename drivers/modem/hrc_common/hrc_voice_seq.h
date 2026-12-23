// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Voice burst numbering from an HRC modem's slot count and voice RAM.
#ifndef HRC_VOICE_SEQ_H
#define HRC_VOICE_SEQ_H

#include <stdbool.h>
#include <stdint.h>
#include "hal_dmr_modem.h"

#define HRC_VOICE_INDEX_UNKNOWN	0xFFu

typedef struct {
	bool active;
	uint8_t last;
	uint8_t next;
	uint8_t cc;
	uint16_t sum;
	uint32_t tick;
} hrc_voice_seq_t;

enum {
	HRC_VOICE_SEQ_STALE = 1u << 0,
	HRC_VOICE_SEQ_FILL = 1u << 1,
	HRC_VOICE_SEQ_JUMP = 1u << 2,
	HRC_VOICE_SEQ_FIX = 1u << 3,
};

// Fletcher-16 distinguishes a fresh voice RAM write from the modem reporting the burst taken last again.
static inline uint16_t hrc_voice_sum(const uint8_t *v)
{
	uint16_t a = 0, b = 0;
	for (int i = 0; i < DMR_VOICE_BYTES; i++) {
		a = (uint16_t)((a + v[i]) % 255u);
		b = (uint16_t)((b + a) % 255u);
	}
	return (uint16_t)((b << 8) | a);
}

// Number a voice report in a superframe already in progress. The status flags let each driver keep its counters.
static inline uint8_t hrc_voice_seq_by_count(bool timing, uint32_t tick, const hrc_voice_seq_t *s,
					      uint8_t *index, uint16_t sum)
{
	uint8_t flags = 0;
	uint32_t gap = tick - s->tick;
	bool last_no = *index == s->last && s->last != HRC_VOICE_INDEX_UNKNOWN;
	uint8_t want = (uint8_t)((s->last + gap / 2u) % 6u);

	if (last_no && sum == s->sum) {
		return HRC_VOICE_SEQ_STALE;
	}
	// A burst A the modem found by its sync: a count started or run on wrongly (A's sync missed, a gap) ends here. A
	// number left over from an A comes right after it
	if (*index == 0u && s->last != 0u && s->last != HRC_VOICE_INDEX_UNKNOWN) {
		return s->next != 0u ? HRC_VOICE_SEQ_JUMP : 0u;
	}
	// A fresh payload one frame after F can still carry F's status when the modem misses A's sync.
	bool wrap = s->last == 5u && gap == 2u && sum != s->sum;
	// Count across A only on that next frame, never extrapolate it across a gap.
	if (!timing || s->last == HRC_VOICE_INDEX_UNKNOWN || gap < 2u || (gap & 1u) != 0u ||
	    (want == 0u && !wrap)) {
		if (*index == HRC_VOICE_INDEX_UNKNOWN) {
			*index = s->next;
			flags |= HRC_VOICE_SEQ_FILL;
		} else if (last_no) {
			return HRC_VOICE_SEQ_STALE;
		} else if (*index != s->next) {
			flags |= HRC_VOICE_SEQ_JUMP;
		}
		return flags;
	}
	if (*index == HRC_VOICE_INDEX_UNKNOWN) {
		flags |= HRC_VOICE_SEQ_FILL;
	} else if (*index != want) {
		flags |= HRC_VOICE_SEQ_FIX;
	}
	if (gap > 2u) {
		flags |= HRC_VOICE_SEQ_JUMP;
	}
	*index = want;
	return flags;
}

#endif
