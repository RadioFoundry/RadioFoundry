// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Battery monitor (docs/spec/radio-features.md 5): the board's battery voltage against its low and critical levels,
// with hysteresis and repeat warnings, and the backlight level that follows from idle time and battery state. Pure
// logic: the radio core feeds it readings (never during or just after a transmission, whose load pulls the voltage
// down) and acts on what it returns.
#ifndef RADIO_BATTERY_H
#define RADIO_BATTERY_H

#include <stdint.h>
#include <stdbool.h>

typedef enum { BATT_OK, BATT_LOW, BATT_CRITICAL } batt_level_t;
typedef enum { BATT_EV_NONE, BATT_EV_LOW, BATT_EV_CRITICAL } batt_event_t;

#define BATT_HYST_MV		200	// back to a better level only this far above the threshold
#define BATT_CONFIRM		3	// readings in a row below a threshold before the level drops
#define BATT_LOW_REPEAT_MS	120000	// warning again while low
#define BATT_CRIT_REPEAT_MS	30000	// ... and while critical
#define BATT_DIM_PCT		30	// backlight cap while the battery is low or critical

typedef struct {
	uint8_t level;		// batt_level_t
	uint8_t below : 4;	// readings in a row below the next level's threshold
	uint8_t empty : 4;	// ... and below the board's empty level; one byte with below, no RAM added
	uint16_t mv;		// last reading
	uint32_t warned_ms;	// last warning, 0 = none at this level
	uint32_t critical_ms;	// when the level became critical, 0 = not critical
} batt_t;

void batt_init(batt_t *b);
// One reading (mV, 0 = none: ignored). low_mv / crit_mv from the board, 0 = that warning off. Returns a warning to
// sound now (a new level, or the repeat interval elapsed)
batt_event_t batt_update(batt_t *b, uint16_t mv, uint16_t low_mv, uint16_t crit_mv, uint32_t now_ms);
// True once BATT_CONFIRM readings in a row were below empty_mv (0 = never empty); a reading at or above it starts over
bool batt_empty(batt_t *b, uint16_t mv, uint16_t empty_mv);

#define BATT_START_MARGIN_MV	100	// above empty_mv at start-up, so the run-time cutoff doesn't fire right after the start

// Header only and stateless, so a boot stage can share it: false when a battery at mv is too flat to start on
static inline bool batt_can_start(uint16_t mv, uint16_t empty_mv)
{
	return empty_mv == 0 || mv == 0 || mv >= (uint32_t)empty_mv + BATT_START_MARGIN_MV;
}
// Header only too: the level a charging screen shows. Under charge current the voltage reads high, and it holds at
// the charger's limit through the last part of the charge, so a voltage says nothing about full: only the charger's
// done signal shows 100 (done), and until then the level stays at most 99
static inline uint8_t batt_charge_pct(uint8_t pct, bool done)
{
	return done ? 100u : (pct > 99u ? 99u : pct);
}
// Header only too: a charging screen's "Charged", latched. Near the end of a charge the charger's status flips between
// done and charging as the charger tops the battery up, so done held BATT_CHARGED_MS in a row with the level at
// BATT_CHARGED_PCT or more latches it; only the level falling below that lets go (the voltage reads true once the
// charger stops). done_ms: the caller's counter, 0 at start; pct: the voltage's level (100 without a reading); step_ms:
// the time since the last call
#define BATT_CHARGED_MS		2000u
#define BATT_CHARGED_PCT	95u
static inline bool batt_charged(uint32_t *done_ms, bool charging, uint8_t pct, uint32_t step_ms)
{
	if (pct < BATT_CHARGED_PCT) {
		*done_ms = 0;
	} else if (*done_ms < BATT_CHARGED_MS) {
		*done_ms = charging ? 0u : *done_ms + step_ms;
	}
	return *done_ms >= BATT_CHARGED_MS;
}
// How long the battery has been critical (0 = not)
uint32_t batt_critical_for(const batt_t *b, uint32_t now_ms);

// Backlight percent: brightness while active, a fifth of it (at least 5) after dim_s without activity, off after off_s
// (0 = never dims / never goes off), capped at BATT_DIM_PCT when the battery is low or critical
uint8_t batt_backlight_pct(uint8_t brightness, uint16_t dim_s, uint16_t off_s, uint32_t idle_ms, uint8_t level);
// The keypad light (hal_display_t.set_key_light): on only while the backlight is at the set brightness, so off when it
// dims, goes off or is capped on a low battery
bool batt_key_light(uint8_t pct, uint8_t brightness);

#endif
