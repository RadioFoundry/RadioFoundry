// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// TIA-102.CAAA-F Phase 1 test signals, shared by the bench tool and the radio's bench diagnostics.
#ifndef RFOUNDRY_P25_PATTERN_H
#define RFOUNDRY_P25_PATTERN_H

#include "p25.h"

enum {
	P25_PATTERN_OFF,
	P25_PATTERN_1011,
	P25_PATTERN_V52,
	P25_PATTERN_SILENCE,
	P25_PATTERN_BUSY,
	P25_PATTERN_RATE,
	P25_PATTERN_LOW,
	P25_PATTERN_FIDELITY,
	P25_PATTERN_COUNT
};

typedef struct {
	uint8_t id;
	uint16_t phase;		// next LDU or the nine stages of the O.153 register
} p25_pattern_t;

// Start with { .id = P25_PATTERN_... }. Each call writes P25_LDU_SYMS packed symbols, even for the unframed
// signals. The caller can send them in pieces. Keep the state across blocks, reset at the next key-up.
void p25_pattern_next(p25_pattern_t *p, uint8_t *out);

#endif
