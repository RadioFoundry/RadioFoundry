// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#pragma once
#include <stdbool.h>
#include "hal_traits.h"
#include <stdint.h>

#define PAGER_DEFAULT_HZ 439987500u
#define PAGER_RICS 8
#define PAGER_MESSAGES 3
#define PAGER_SOUND 1u
#define PAGER_LED 2u
#define PAGER_VIBE 4u

typedef struct {
	uint32_t hz, ric[PAGER_RICS];
	char code[17];
	uint8_t alerts, plays, color;
} pager_config_t;

#define PAGER_MAX_PLAYS 5
static inline uint8_t pager_plays(uint8_t n)
{
	return n && n <= PAGER_MAX_PLAYS ? n : 1;
}

typedef struct {
	uint32_t ric, date, time;
	char text[81];
	uint8_t unread, id, responded;
} pager_message_t;

typedef struct {
	uint32_t hz, voice_rx, voice_tx;
	uint16_t zone, pos, number;
	uint8_t source, mode, vfo, valid;
	int8_t offset;	// signed 15-minute units, UTC by default
	uint8_t time_rx; // 0 UTC, 1 Quebec wall time
} pager_resume_t;

typedef struct {
	pager_config_t config;
	pager_message_t messages[PAGER_MESSAGES];
	pager_resume_t resume;
} pager_store_t;

#define PAGER_MONITOR_DEPTH 3
typedef struct {
	uint32_t ric;
	char text[81];
} pager_monitor_item_t;

typedef struct {
	bool monitor;
	uint8_t monitor_count, monitor_pos, monitor_seq;
	pager_monitor_item_t observed;
	uint32_t hz, pages, ric, syncs;
	uint32_t signal_date, signal_time;
	uint8_t preview_id;
	uint32_t date, time;
	uint8_t alerts;
	bool receiving, selected;
	int16_t last_dbm;
	bool samples, ringing, flashing;
	bool callback;
	char text[81];
	bool active, failed, paused;
} pager_view_t;

// No personal address means a session-local, silent All view. Leave stored settings alone.
static inline void pager_start_monitor(pager_view_t *v)
{
	v->monitor = v->active && !v->ric;
	v->monitor_pos = v->monitor ? 1 : 0;
	v->monitor_count = 0;
	if (v->monitor)
		v->alerts = 0;
}

// Position zero is Self. All starts at slot one even before the first monitored page.
static inline void pager_monitor_nav(pager_view_t *v, const pager_monitor_item_t *items, int step)
{
	if (!v->active || !v->monitor || (!step && !v->ric))
		return;
	if (!step)
		v->monitor_pos = v->monitor_pos ? 0 : 1;
	else if (v->monitor_pos && v->monitor_count)
		v->monitor_pos = 1 + (v->monitor_pos - 1 + v->monitor_count + step) % v->monitor_count;
	if (v->monitor_pos && v->monitor_count)
		v->observed = items[v->monitor_pos - 1];
}

typedef struct {
	pager_config_t config;
	uint32_t shift, next_us, last_ms, address;
#if RFOUNDRY_SLOPE_TAP
	int32_t integral, baseline, peak;
	bool half;
#endif
	int phase;
	uint8_t bits, slot, used, partial, length;
	bool beacon, addressed, observed;
	uint32_t observed_ric;
	uint32_t beacon_date, beacon_time;
	bool traffic, measured, level, locked, inverted, collecting, timed, ended;
	char text[81];
} pocsag_t;

// One signed sample at 8 kHz. Returns true on a newly accepted page.
bool pager_beacon_utc(uint32_t *date, uint32_t *time, bool quebec, unsigned elapsed);
bool pocsag_sample(pocsag_t *p, int16_t sample, uint32_t ms, pager_view_t *v);
