// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D board symbols: the physical key bits the scan returns and the services it exports.
#ifndef RT4D_H
#define RT4D_H

#include "board.h"

// Physical keys, in the order the key map and the keymap_entry_t table use them
enum {
	KEY_1, KEY_2, KEY_3, KEY_UP,
	KEY_4, KEY_5, KEY_6, KEY_DOWN,
	KEY_7, KEY_8, KEY_9, KEY_MENU,
	KEY_STAR, KEY_0, KEY_HASH, KEY_EXIT,
	// Side keys, outside the 4x4 matrix: each ties one KEYIN line to ground.
	// Bench-verified: KEY_F2 (KEYIN1/PF1) = button above green MENU/OK;
	// KEY_F1 (KEYIN2/PA8) = upper side key below PTT; KEY_MONI (KEYIN3/PA9) =
	// lower side key below PTT. KEYIN1-3 are also matrix rows, so the scan
	// suppresses a held side key's line or one press reads as four keys.
	KEY_F2, KEY_F1, KEY_MONI,
	KEY_PTT,
	KEY_COUNT
};

extern const hal_input_t rt4d_input;
extern const hal_radio_t rt4d_radio;
extern const hal_display_t rt4d_display;

#endif
