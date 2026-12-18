// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the mic's own settings, kept across power-off in the last flash sector
#ifndef SETTINGS_H
#define SETTINGS_H

#include <stdint.h>
#include <stdbool.h>

#define SET_RADIO	0xFFu	// a level left to the radio (its item 09)
#define VOLUME_DEFAULT	5u	// the volume (0-10): the radio follows it (BT01_RF_VOL), so it has no "Radio" choice

typedef struct {
	uint8_t orient;		// ORIENT_*
	uint8_t bright;		// 1-5
	uint8_t dim_s;		// backlight dims after this many seconds without a key; 0 never
	uint8_t volume;		// mic speaker 0 (off) - 10 (SET_RADIO from an older build: VOLUME_DEFAULT)
	uint8_t mic_gain;	// 1-16, or SET_RADIO
	uint8_t nr_tx;		// noise-reduction chip's transmit level 0-15, or SET_RADIO
	uint8_t updn_vol;	// CH+/CH- set the volume (short power key toggles)
	uint8_t beep_off;	// 0: a short beep on each key
	// version 2
	uint8_t top_pair;	// PAIR_*: what the top keys (beside the power key) step
	uint8_t front_pair;	// PAIR_*: what the front arrows step
	uint8_t pf[9];		// FN_*: P1 short, long, extra long, then P2, P3 (keyfn.h)
	uint8_t theme;		// THEME_* (lcd.h)
	uint8_t text_small;	// the menus' text size: TEXT_NORMAL, TEXT_SMALL (more rows), TEXT_LARGE
	uint8_t bands;		// BANDS_*: both bands, the main one, A only, B only
	uint8_t lock;		// the keys are locked (hold * 1 s)
	uint8_t bt_off;		// the Bluetooth module powered off (Settings > Mic > Bluetooth): no link but the cable
	// version 3
	uint8_t volume_b;	// band B's volume in a dual watch, 0-10 (volume is band A's); 0xFF: as band A's
	// version 4
	uint8_t permit_off;	// 0: three short beeps when the radio is on air after PTT (talk permit)
} settings_t;

enum { PAIR_CHANNEL, PAIR_ZONE, PAIR_VOLUME, PAIR_N };
enum { TEXT_NORMAL, TEXT_SMALL, TEXT_LARGE, TEXT_N };
enum { BANDS_DUAL, BANDS_SINGLE, BANDS_A, BANDS_B, BANDS_N };

extern settings_t S;
void settings_load(void);
void settings_reset(void);	// every mic setting to its default, saved (the caller applies them)
void settings_changed(void);	// saved a couple of seconds after the last change
void settings_poll(void);
uint32_t settings_saves(void);	// records written since start (the bench)
// Bank 2's flash: a 2 KB sector erased, words programmed (and read back); the settings' and the menu store's (mcache.c)
bool flash2_erase(uint32_t a);
void flash2_erase_start(uint32_t a);	// an erase left running: flash2_erase_busy says when it is done
bool flash2_erase_busy(void);
void flash2_settle(void);		// waits for an erase still running: before bank 2 is read or written
bool flash2_program(uint32_t a, const uint32_t *w, unsigned n);

#endif
