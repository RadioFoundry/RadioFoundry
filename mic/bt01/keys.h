// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#ifndef KEYS_H
#define KEYS_H

#include <stdint.h>
#include <stdbool.h>

// Key codes, the mic's own numbering. Names are best guesses from the stock firmware's use of each code; the screen
// shows the code beside the name so the bench can correct them
#define K_STAR	11
#define K_HASH	12
#define K_MENU	14
#define K_EXIT	15
#define K_UP	16	// stock: zone up
#define K_DOWN	17	// stock: zone down
#define K_CHUP	18	// stock: channel up
#define K_CHDN	19	// stock: channel down
#define K_P1	20
#define K_P2	21
#define K_P3	22

// The two key pairs the user sets (Mic settings > Keys). NOT YET CHECKED by a press on the mic: the manual puts
// CH-/DN, power, CH+/UP on the top edge, so the top pair is taken as CH+/CH- and the front pair as the arrows. If a
// press shows otherwise, swap them here and nowhere else
#define KEY_TOP_UP	K_CHUP
#define KEY_TOP_DN	K_CHDN
#define KEY_FRONT_UP	K_UP
#define KEY_FRONT_DN	K_DOWN

extern bool keys_late;		// PA14 is a GPIO now (hw_late): read it as the second PTT
uint8_t keys_poll(void);	// a new key press (debounced), or 0
uint8_t keys_held(void);	// the key held now, or 0
bool key_ptt(void);
bool key_power(void);
const char *key_name(uint8_t k);

#endif
