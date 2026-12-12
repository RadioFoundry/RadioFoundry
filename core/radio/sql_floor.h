// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The receiver's floor: the signal strength it reads with no carrier, learned per band (VHF, UHF) from idle polls.
// One set of rules for every user, so that two floors on one radio can't drift apart: the radio core's voice-peak
// hold (radio_sm.c, track_floor) and a driver's squelch value that gives credit for strength over the floor
// (fd6818_fm_sql_noise). The caller decides which polls are idle; this file only learns from them.
//
// A higher reading is safe (less credit, no hold): the band's first idle reading at or over start_dbm sets the floor at
// once, and later ones raise it 1 dB every rise_polls idle polls over it. A lower reading gives credit, so the floor
// goes down only after SQL_FLOOR_FALL_POLLS idle polls on one frequency read under it, to the highest of them. A floor
// that went down at once would follow one bad reading (-160 dBm is a strength register read as 0) to the bottom and
// give every empty channel full credit until it crept back up (docs/spec/gotchas.md 17.5). Readings under
// SQL_FLOOR_RSSI_MIN_DBM are never taken. Until a band has learned, its floor is start_dbm: INT16_MAX for a user that
// wants "not known" (no credit, no hold), or a value it would rather start from.
//
// Threading: one task per sql_floor_t (each user keeps its own; the rules are what they share).
#ifndef RADIO_SQL_FLOOR_H
#define RADIO_SQL_FLOOR_H

#include <stdint.h>
#include <stdbool.h>

#define SQL_FLOOR_UHF_HZ	300000000u	// a frequency at or over it is UHF
#define SQL_FLOOR_RSSI_MIN_DBM	(-130)		// under it a reading is a bad one, never a floor
#define SQL_FLOOR_FALL_POLLS	4u		// idle polls under the floor, on one frequency, before it goes down

typedef struct {
	int16_t start_dbm;	// a band's floor until it learns
	uint8_t rise_polls;	// idle polls over the floor for each dB up
	uint32_t fall_hz;	// the frequency the fall count is on
	int16_t floor_dbm[2];	// VHF, UHF
	int16_t fall_dbm[2];	// the highest of the readings under the floor so far
	uint8_t rise[2];
	uint8_t fall[2];
	bool learned[2];	// the band has had an idle poll that set its floor
} sql_floor_t;

static inline unsigned sql_floor_band(uint32_t hz) { return hz >= SQL_FLOOR_UHF_HZ ? 1u : 0u; }

void sql_floor_init(sql_floor_t *f, int16_t start_dbm, uint8_t rise_polls);
void sql_floor_idle(sql_floor_t *f, uint32_t hz, int16_t rssi_dbm);	// one idle poll on hz
void sql_floor_retune(sql_floor_t *f);	// a tune: a fall starts its count again (a new frequency does too)

static inline int16_t sql_floor_dbm(const sql_floor_t *f, uint32_t hz) { return f->floor_dbm[sql_floor_band(hz)]; }
static inline bool sql_floor_learned(const sql_floor_t *f, uint32_t hz) { return f->learned[sql_floor_band(hz)]; }

#endif
