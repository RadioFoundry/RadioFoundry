// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#ifndef KEYS_H
#define KEYS_H

#include <stdint.h>
#include <stdbool.h>

// The keys, in the order of their codes: a key's code is its number here + 1 (0: no key). The debug link's keys, the
// trace and the settings use the codes; the names are the drawing's too (site/static/img/radios/src/bt01.svg)
enum {
	KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9, KEY_STAR, KEY_HASH,
	KEY_PTT, KEY_MENU, KEY_EXIT,
	KEY_UP, KEY_DOWN,		// the front pair, between MENU and EXIT
	KEY_CHUP, KEY_CHDN,		// the top pair, either side of the power key
	KEY_PF1, KEY_PF2, KEY_PF3,
	KEY_POWER,
	KEY_COUNT
};
#define K_STAR	(KEY_STAR + 1)
#define K_HASH	(KEY_HASH + 1)
#define K_MENU	(KEY_MENU + 1)
#define K_EXIT	(KEY_EXIT + 1)
#define K_UP	(KEY_UP + 1)
#define K_DOWN	(KEY_DOWN + 1)
#define K_CHUP	(KEY_CHUP + 1)
#define K_CHDN	(KEY_CHDN + 1)
#define K_P1	(KEY_PF1 + 1)
#define K_P2	(KEY_PF2 + 1)
#define K_P3	(KEY_PF3 + 1)

extern bool keys_late;		// PA14 is a GPIO now (hw_late): read it as the second PTT
uint8_t keys_poll(void);	// a new key press (debounced), or 0
uint8_t keys_held(void);	// the key held now, or 0
bool key_ptt(void);
bool key_power(void);
const char *key_name(uint8_t k);

#endif
