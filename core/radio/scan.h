// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The scan engine (docs/spec/radio-features.md 2): when to move on, where to go next, nuisance delete. No hardware and
// no channel reading here: the radio core (radio_sm.c) tunes, reads the codeplug and tells the engine what it hears.
//
// Kinds: ZONE (the current zone's channels), ALL (every zone in turn, CONFIG_SCAN_ALL_ZONES), VFO (a frequency
// range) and DUAL (dual watch's two channels).
//
// Phases on each stop: LISTEN (settle, then listen for the dwell time) -> PROBE (a carrier but nothing to stop for
// yet: waiting for the RX tone on FM or a call on DMR; longer while the signal is of the channel's own kind, "sync":
// DMR bursts with its color code) -> HOLD (stopped on a signal) -> RESUME (the signal ended: waiting the resume delay
// before moving on). Resume modes: TIME also moves on after the hold time while the signal
// lasts; CARRIER waits for the signal to end; STOP ends the scan on the first signal.
#ifndef RADIO_SCAN_H
#define RADIO_SCAN_H

#include <stdint.h>
#include <stdbool.h>
#include "codeplug/codeplug.h"
#include "config.h"

// SCAN_ALL is last: the debug link's scan kind names and a history entry's scan_kind go by this order
typedef enum { SCAN_OFF, SCAN_ZONE, SCAN_VFO, SCAN_DUAL, SCAN_ALL } scan_kind_t;
typedef enum { SCAN_PH_LISTEN, SCAN_PH_PROBE, SCAN_PH_HOLD, SCAN_PH_RESUME, SCAN_PH_PAUSED } scan_phase_t;
typedef enum { SCAN_RESUME_TIME, SCAN_RESUME_CARRIER, SCAN_RESUME_STOP } scan_resume_t;
typedef enum { SCAN_ACT_NONE, SCAN_ACT_NEXT, SCAN_ACT_STOP } scan_act_t;

#define SCAN_SETTLE_MS		50	// readings right after a retune belong to the last stop
#define SCAN_PRIORITY_EVERY	2	// with priority on: the start channel again after this many others
#define SCAN_VFO_NUISANCE_MAX	8	// frequencies a VFO scan can skip
#if CONFIG_SCAN_ALL_ZONES
#define SCAN_ALL_NUISANCE_MAX	8	// stops an all-zones scan can skip, each a zone and a position
// A skipped stop, packed: the zone in the high byte, the position in the low one. 0xFFFF is a free slot, so it is
// not a stop (zone 255 is past CODEPLUG_ZONES_MAX)
#define SCAN_ALL_SKIP(zone, pos)	((uint16_t)(((uint16_t)(zone) << 8) | ((pos) & 0xFFu)))
#define SCAN_ALL_SKIP_FREE		0xFFFFu
#endif
#define SCAN_FLOOR_STOPS	8	// the signal strength floor: the lowest reading of the last this many stops

typedef struct {
	uint16_t dwell_ms;	// listen time per stop with nothing heard (from the retune)
	uint16_t probe_ms;	// a carrier without a tone match (FM) or a call (DMR): wait this long for one
	uint16_t sync_ms;	// ... and this long (from the probe's start) once sync was heard on this stop (0 = probe_ms)
	uint16_t carrier_hold_ms;	// a carrier (or sync) heard this recently still counts: DMR direct mode is on air
				// 30 ms in every 60, and the noise reading follows the bursts (0 = only the reading now)
	uint16_t hold_ms;	// TIME: move on after this long on a signal, 0 = never
	uint16_t delay_ms;	// after the signal ends, move on after this long
	uint8_t resume;		// scan_resume_t
	bool priority;		// revisit the start channel (zone scans)
} scan_cfg_t;

typedef struct {
	uint8_t kind;		// scan_kind_t
	uint8_t phase;		// scan_phase_t
	uint32_t phase_ms;	// when the phase began
	uint32_t tuned_ms;	// when the current stop was tuned
	uint32_t heard_ms;	// this stop: the last poll with a carrier or sync (heard: one since the settle)
	bool heard;
	bool synced;		// this stop: sync heard
	scan_cfg_t cfg;
	// Where the scan started (CANCEL goes back there; priority revisits it). Dual watch keeps its two channels
	// in the radio core, which alternates between them on SCAN_ACT_NEXT
	uint16_t origin_pos;
	uint32_t origin_hz;
	bool origin_vfo;
	uint16_t sweep_pos;	// the zone sweep's last position (priority revisits don't move it)
#if CONFIG_SCAN_ALL_ZONES
	uint16_t zone_at;	// SCAN_ALL: the zone the sweep is in
	uint16_t origin_zone;	// ... and the zone the scan started in (CANCEL goes back to it)
#endif
	uint8_t since_priority;	// stops since the start channel
	// Nuisance delete: zone positions, or VFO frequencies, left out until the scan stops
	uint8_t skip[(CODEPLUG_ZONE_MAX + 7) / 8];
	uint32_t skip_hz[SCAN_VFO_NUISANCE_MAX];
#if CONFIG_SCAN_ALL_ZONES
	uint16_t skip_zpos[SCAN_ALL_NUISANCE_MAX];	// SCAN_ALL: SCAN_ALL_SKIP entries, SCAN_ALL_SKIP_FREE when free
#endif
	uint8_t skipped;
	// VFO range (inclusive)
	uint32_t lo_hz, hi_hz;
	// The signal strength floor (scan_level): each stop's lowest reading past the settle, for the last stops
	int16_t stop_min_dbm;
	bool stop_min_ok;
	int16_t floor_dbm[SCAN_FLOOR_STOPS];
	uint8_t floor_n, floor_at;
	// Statistics for the debug link
	uint32_t steps;
	uint32_t holds;
	uint32_t probes;	// stops probed
	uint32_t stats_synced;	// stops with sync heard
} scan_t;

// Whether a zone position can be scanned (readable, not scan_skip); supplied by the radio core
typedef bool (*scan_usable_fn)(uint16_t pos, void *ctx);

void scan_begin(scan_t *s, uint8_t kind, const scan_cfg_t *cfg, uint32_t now_ms);
void scan_end(scan_t *s);
static inline bool scan_on(const scan_t *s) { return s->kind != SCAN_OFF; }

// The radio core tuned a new stop
void scan_tuned(scan_t *s, uint32_t now_ms);
// Every poll while scanning (not while paused). active: a signal worth stopping for (FM: the squelch is open with
// the right tone; DMR: a call that passes the filters is playing). carrier: something on the frequency. sync: a
// signal of the channel's own kind (DMR: bursts with its color code; it counts as a carrier too)
scan_act_t scan_poll(scan_t *s, uint32_t now_ms, bool active, bool carrier, bool sync);
// A signal strength reading on this stop (every poll): past the settle, it counts toward the floor
void scan_level(scan_t *s, uint32_t now_ms, int16_t dbm);
// The lowest reading of the last SCAN_FLOOR_STOPS stops before this one (what the receiver reads on an empty
// channel, give or take a signal on every one of them). False before a stop has been read
bool scan_floor(const scan_t *s, int16_t *dbm);
// Monitor held, or anything else that stops the stepping for a while; resume restarts the current stop's listen
void scan_pause(scan_t *s, bool paused, uint32_t now_ms);
// Our own transmission on this stop (dual watch keeps going through PTT): every poll while it lasts. After it, the
// stop waits as after a signal (RESUME: the delay, or a reply holds it)
void scan_talked(scan_t *s, uint32_t now_ms);

// The next zone position of count, skipping nuisance-deleted and unusable ones, with priority revisits (SCAN_ZONE).
// -1 when nothing can be scanned
int scan_next_pos(scan_t *s, uint16_t count, scan_usable_fn usable, void *ctx);
// The next VFO frequency after hz by step inside [lo_hz, hi_hz], wrapping, skipping nuisance frequencies. 0 if none
uint32_t scan_next_hz(const scan_t *s, uint32_t hz, uint32_t step);

// Leave this stop out until the scan ends. False if it was already left out or the list is full
bool scan_nuisance_pos(scan_t *s, uint16_t pos);
bool scan_nuisance_hz(scan_t *s, uint32_t hz);
bool scan_pos_skipped(const scan_t *s, uint16_t pos);

#if CONFIG_SCAN_ALL_ZONES
// --- SCAN_ALL: the sweep crosses zones, so a position alone does not name a stop. The engine walks one zone at a
// time and the radio core enters the next, since reading a zone is a flash read (radio_sm.c) ---

// The next usable position of the zone the sweep is in, after the one it is on, without wrapping. -1 at the end of
// the zone: the caller then enters the next zone and asks again. count is this zone's channel count. Priority
// revisits are a zone scan's only (cfg.priority is ignored here)
int scan_next_in_zone(scan_t *s, uint16_t count, scan_usable_fn usable, void *ctx);
// The sweep enters zone z, before its first position
void scan_enter_zone(scan_t *s, uint16_t z);
// Nuisance delete by zone and position. False if the stop was already left out or the list is full
bool scan_nuisance_zpos(scan_t *s, uint16_t zone, uint16_t pos);
bool scan_zpos_skipped(const scan_t *s, uint16_t zone, uint16_t pos);
#endif

#endif
