// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 keys: the physical key bits input_gd77.c reports and the matrix positions.
// Pure data: tests/gd77BoardTest.c checks the decode. The tables are marked unused for the board files that only need
// the key bits
#ifndef GD77_KEYS_H
#define GD77_KEYS_H

#include <stdint.h>
#include "input/keymatrix/keymatrix.h"

enum {
	KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9,
	KEY_STAR, KEY_HASH,
	KEY_GREEN, KEY_UP, KEY_DOWN, KEY_RED,		// row PTB22, columns PTC0..PTC3
	KEY_RIGHT, KEY_LEFT,				// row PTB23, columns PTC0, PTC1
	KEY_SIDE_UPPER, KEY_SIDE_LOWER, KEY_TOP, KEY_PTT,	// direct keys PTB1, PTB9, PTA2, PTA1
	KEY_COUNT
};

#define N	KEYMATRIX_NONE
// [column driven][row read]: keymatrix_t's rows are the driven lines, its columns the read ones
__attribute__((unused)) static const uint8_t gd77_key_map[4 * 5] = {
	KEY_1, KEY_2, KEY_3, KEY_GREEN, KEY_RIGHT,	// PTC0 low
	KEY_4, KEY_5, KEY_6, KEY_UP, KEY_LEFT,	// PTC1
	KEY_7, KEY_8, KEY_9, KEY_DOWN, N,		// PTC2
	KEY_STAR, KEY_0, KEY_HASH, KEY_RED, N,	// PTC3
};
__attribute__((unused)) static const uint8_t gd77_key_direct[5] = { N, N, N, N, N };
#undef N

__attribute__((unused)) static const keymatrix_t gd77_keymatrix = { .rows = 4, .cols = 5, .map = gd77_key_map, .direct = gd77_key_direct };

#endif
