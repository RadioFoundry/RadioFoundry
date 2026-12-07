// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#ifndef RFOUNDRY_DMR_VOICE_PLAYOUT_H
#define RFOUNDRY_DMR_VOICE_PLAYOUT_H

#include <stdbool.h>
#include <stdint.h>

// The next A-F position, and how many of the preceding positions were filled without a host burst.
typedef struct {
	uint8_t next, filled;
} dmrVoicePlayout_t;

// Three AMBE+2 silence frames.
static const uint8_t DMR_VOICE_SILENCE[27] = {
	0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, 0x00, 0x2A, 0x6B, 0xB9, 0xE8, 0x81, 0x52,
	0x61, 0x73, 0x00, 0x2A, 0x6B, 0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, 0x00, 0x2A, 0x6B,
};

static inline void dmrVoicePlayed(dmrVoicePlayout_t *p, uint8_t index)
{
	p->next = (uint8_t)((index + 1u) % 6u);
	p->filled = 0;
}

static inline uint8_t dmrVoiceFill(dmrVoicePlayout_t *p)
{
	uint8_t index = p->next;

	p->next = (uint8_t)((index + 1u) % 6u);
	p->filled = (uint8_t)((p->filled + 1u) % 6u);
	return index;
}

// The host provides a cyclic index, so only the last partial cycle of silence is unambiguous.
static inline bool dmrVoiceLate(dmrVoicePlayout_t *p, uint8_t index)
{
	uint8_t behind = (uint8_t)((p->next + 6u - index) % 6u);

	if (behind == 0 || behind > p->filled) {
		return false;
	}
	p->filled = behind - 1u;
	return true;
}

static inline bool dmrVoiceNeedsFill(const dmrVoicePlayout_t *p, uint8_t index)
{
	// A queued voice burst waits for its position. A terminator waits for A's position.
	return p->next != index;
}

#endif
