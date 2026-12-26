// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#ifndef UI_H
#define UI_H

#include <stdint.h>
#include <stdbool.h>

void ui_init(void);
void ui_poll(void);
bool ui_key(uint8_t k);		// true when the key was taken (the menu, the volume, waking the screen)
void ui_power_short(void);
// A large notice over the middle of the screen for ms (key lock, turning off); small may be ""
void ui_banner(const char *big, const char *small, uint32_t ms);
void ui_talk(bool permit);	// the radio on our PTT: talk now (three short beeps), or refused (a long one)
void ui_radio_note(const char *text);	// the radio's own message (its toast), small on the hint row
void ui_volume(uint8_t level);	// the volume overlay: level 0-10 in bricks, up 1.5 s after the last change
void ui_banner_end(void);	// the notice gone now (the power key let go)
void ui_note(const char *s);	// a short note on the hint row for 2 s
void ui_refresh(void);		// draw the home screen again from scratch (a theme, a view changed)
void ui_backlight_toggle(void);	// the screen dark until a key, or lit again	// a short press of the power key: CH+/CH- between channel and volume
void ui_orient(unsigned o);	// 0 upright, 1 sideways left, 2 sideways right, 3 upside down
void ui_orient_next(void);
void ui_installing(void);
void ui_off(const char *why);	// the last screen: "Turning off", and why (NULL none)

#endif
