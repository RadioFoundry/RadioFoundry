// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 key map (docs/ux/information-architecture.md 7.3): the physical keys of keys.h to the logical actions. The
// roles are the board's configuration. Pure data: tests/gd77KeymapTest.c checks the rules every key map follows
// (information-architecture.md 2).
#ifndef GD77_KEYMAP_H
#define GD77_KEYMAP_H

#include <stdint.h>
#include "hal_input.h"
#include "keys.h"

// The top key: short is the reassignable top key role (power level by default), held is emergency where it is built,
// else the same role's long function, as on the other boards with a top key
#if defined(CONFIG_DMR_EMERGENCY) && CONFIG_DMR_EMERGENCY
#define GD77_TOP_LONG	ACT_EMERGENCY
#else
#define GD77_TOP_LONG	ACT_USER_3
#endif

__attribute__((unused)) static const keymap_entry_t gd77_keymap[] = {
	{ KEY_GREEN, ACT_SELECT, ACT_SELECT, false, false, 0 },
	{ KEY_RED, ACT_BACK, ACT_BACK, false, false, 0 },
	{ KEY_UP, ACT_NAV_UP, ACT_NAV_UP, false, true, 0 },
	{ KEY_DOWN, ACT_NAV_DOWN, ACT_NAV_DOWN, false, true, 0 },
	{ KEY_LEFT, ACT_NAV_LEFT, ACT_USER_1, false, true, 0 },
	{ KEY_RIGHT, ACT_NAV_RIGHT, ACT_USER_4, false, true, 0 },
	{ KEY_STAR, ACT_QUICK, ACT_QUICK, false, false, 0 },
	{ KEY_HASH, ACT_CONTEXT, ACT_CONTEXT, false, false, 0 },
	{ KEY_0, ACT_DIGIT_0, ACT_DIGIT_0, false, false, 0 },
	{ KEY_1, ACT_DIGIT_1, ACT_DIGIT_1, false, false, 0 },
	{ KEY_2, ACT_DIGIT_2, ACT_DIGIT_2, false, false, 0 },
	{ KEY_3, ACT_DIGIT_3, ACT_DIGIT_3, false, false, 0 },
	{ KEY_4, ACT_DIGIT_4, ACT_DIGIT_4, false, false, 0 },
	{ KEY_5, ACT_DIGIT_5, ACT_DIGIT_5, false, false, 0 },
	{ KEY_6, ACT_DIGIT_6, ACT_DIGIT_6, false, false, 0 },
	{ KEY_7, ACT_DIGIT_7, ACT_DIGIT_7, false, false, 0 },
	{ KEY_8, ACT_DIGIT_8, ACT_DIGIT_8, false, false, 0 },
	{ KEY_9, ACT_DIGIT_9, ACT_DIGIT_9, false, false, 0 },
	{ KEY_SIDE_UPPER, ACT_MONITOR, ACT_MONITOR, true, false, 0 },
	{ KEY_SIDE_LOWER, ACT_TALK_TARGET, ACT_USER_2, false, false, 0 },
	{ KEY_TOP, ACT_USER_3, GD77_TOP_LONG, false, false, 0 },
	{ KEY_PTT, ACT_PTT, ACT_PTT, true, false, 0 },
};

#define GD77_KEYMAP_LEN	(sizeof(gd77_keymap) / sizeof(gd77_keymap[0]))

// Reassignable in Settings > Keys and the codeplug (core/input/keyassign.h), in role order: side key 1, side key 2,
// top key
__attribute__((unused)) static const uint8_t gd77_side_keys[] = { KEY_SIDE_UPPER, KEY_SIDE_LOWER, KEY_TOP };

#endif
