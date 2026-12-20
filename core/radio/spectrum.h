// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The spectrum sweep (CONFIG_SPECTRUM): while the UI's spectrum screen holds the receiver (radio_req_spectrum), the
// radio task steps it over a range of points, reads the signal strength on each and keeps the last reading per point.
// With listen on (a hybrid squelch, as Karina's spectrum on the UV-K5 does) the sweep stops on a point whose signal
// passes the threshold and plays it in FM until it has been quiet for the hold time, then sweeps on. Frequencies the user
// blacklisted are swept but never stopped on.
// The UI task sets the range and reads the levels; the radio task runs the sweep (spectrum_run) with the board in FM,
// tuning only the RF chip's frequency between points (hal_radio_t.sweep_tune).
#ifndef RADIO_SPECTRUM_H
#define RADIO_SPECTRUM_H

#include <stdint.h>
#include <stdbool.h>

#define SPEC_POINTS_MAX		160	// one point per column on a 160 px panel
#define SPEC_BL_MAX		16	// blacklisted frequencies
#define SPEC_LVL_NONE		0u	// a level not read: out of band, or not swept yet
#define SPEC_LISTEN_POLL_MS	25	// while listening, the signal is read this often

// A level as stored: dBm + 160, 1..255 (SPEC_LVL_NONE: no reading)
static inline int16_t spec_lvl_dbm(uint8_t l) { return (int16_t)((int16_t)l - 160); }

typedef struct {
	uint32_t start_hz;	// the first point
	uint32_t step_hz;	// between points
	uint16_t points;	// 2..SPEC_POINTS_MAX
	uint8_t settle_ms;	// after a retune, before the reading
	uint8_t bw;		// radio_bw_t: the receiver's filter for the sweep and for listening
	bool listen;		// stop and play where a signal passes sq_dbm
	int16_t sq_dbm;		// the listen threshold
	uint16_t hold_ms;	// listen on this long after the signal drops under the threshold
} spec_cfg_t;

typedef struct {
	uint32_t sweeps;	// sweeps completed since the screen took the receiver
	uint16_t pos;		// the point being read now
	uint32_t listen_hz;	// the frequency played now, 0 = sweeping
	int16_t listen_dbm;
	bool running;		// the radio task has the receiver for the sweep
} spec_state_t;

// UI task: a new range or setting; the sweep starts over with it at the next step
void spectrum_set(const spec_cfg_t *c);
// UI task: the state and the last level of each point (n of them, from point 0)
void spectrum_get(spec_state_t *s, uint8_t *lvl, uint16_t n);
// UI task: leave the frequency being played (the sweep goes on from the next point)
void spectrum_skip(void);
// UI task: never stop on hz again (until spectrum_blacklist_clear). False when the list is full
bool spectrum_blacklist(uint32_t hz);
void spectrum_blacklist_clear(void);
uint8_t spectrum_blacklist_count(void);

// Radio task (radio_sm.c): the core has the board in FM and gives the receiver to the sweep; spectrum_end: before it
// takes it back (the speaker is closed)
void spectrum_begin(uint32_t now_ms);
void spectrum_end(void);
// Radio task, while the sweep has the receiver: one step when due. Returns the ms until the next step
uint32_t spectrum_run(uint32_t now_ms);

#endif
