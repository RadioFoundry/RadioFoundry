// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: what the keys do on the home screen. Two key pairs (top, front) each step the
// channel, the zone or the volume; P1-P3 each have a short, a long (1.5 s) and an extra long (3 s) press, each set to a
// function; * held 1 s locks and unlocks the keys
#ifndef KEYFN_H
#define KEYFN_H

#include <stdint.h>
#include <stdbool.h>

// The side keys' functions. FN_DEFAULT is the radio's own choice for the key (its item 09); the ones from FN_BAND on
// that act on the radio go as the stock frames do (08 19, 08 39, 04 2C/2D), the rest run on the mic
enum {
	FN_DEFAULT, FN_NONE, FN_BAND, FN_ZONE_UP, FN_ZONE_DN, FN_CH_UP, FN_CH_DN, FN_VOL_UP, FN_VOL_DN, FN_LOCK,
	FN_ROTATE, FN_MUTE, FN_BACKLIGHT, FN_BANDS,
	// The radio's own key functions, done by a radio running RadioFoundry (bt01_rf.h 71; none on a stock radio)
	FN_R_MONITOR, FN_R_POWER, FN_R_SCAN, FN_R_EMERGENCY, FN_R_CALL_BACK, FN_R_HOME_ZONE, FN_R_DUAL, FN_R_AB,
	FN_R_TARGET, FN_R_SILENCE, FN_R_SPLIT, FN_N
};
extern const char *const fn_name[FN_N];
extern const char *const pair_name[3];

#define LONG_MS		1500u
#define EXTRA_MS	3000u

void keyfn_press(uint8_t k, bool held);	// a key the screens didn't take; held: a real key (it can be held), not a link one
void keyfn_poll(void);
void keyfn_star_down(void);	// * pressed (a real key, before the menu or the lock take it): the lock's hold starts
uint8_t keyfn_effective(uint8_t slot);	// the function a P slot runs now (FN_DEFAULT resolved)
void keyfn_run(uint8_t fn);

#endif
