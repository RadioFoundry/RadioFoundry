// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The spectrum analyzer's waterfall: the last sweeps' readings, one row per completed sweep, newest first. UI task
// display history only: pure data, no RTOS and no drawing (docs/spec/spectrum.md, Waterfall).
#ifndef RFOUNDRY_SPECTRUM_WATERFALL_H
#define RFOUNDRY_SPECTRUM_WATERFALL_H

#include "config.h"
#if CONFIG_SPECTRUM_WATERFALL
#include <stdbool.h>
#include <stdint.h>
#include "radio/spectrum.h"

#ifndef SPECTRUM_WATERFALL_ROWS		// each row costs SPECTRUM_BINS bytes of RAM
#define SPECTRUM_WATERFALL_ROWS 24u
#endif
// Color steps a reading maps to: 0 nothing (unread, or within the row's noise), then weak to strong, the last one at
// or above the squelch
#define SPECTRUM_WATERFALL_STEPS 5u
// A row's noise floor is the median of its read bins; fewer read bins than this give no floor
#define SPECTRUM_WATERFALL_FLOOR_MIN_READ 8u
// Steps by dB over the row's floor (levels are dBm + 160, so a difference of levels is a difference in dB)
#define SPECTRUM_WATERFALL_DB_WEAK 6u
#define SPECTRUM_WATERFALL_DB_MID 12u
#define SPECTRUM_WATERFALL_DB_STRONG 20u

typedef struct {
	uint32_t center_hz, step_hz, sweeps;	// the window the rows belong to, and the sweep counter last seen
	uint8_t bins, count, head;		// head: the newest row's slot
	bool valid;				// the window is recorded
	uint8_t floor[SPECTRUM_WATERFALL_ROWS];	// each row's noise floor, same encoding; SPECTRUM_EMPTY: none
	uint8_t row[SPECTRUM_WATERFALL_ROWS][SPECTRUM_BINS];	// spectrum_view_t level encoding, SPECTRUM_EMPTY unread
} spectrum_waterfall_t;

void spectrum_waterfall_clear(spectrum_waterfall_t *w);
// Call with each frame's snapshot. Pushes one row when the sweep counter moved (several sweeps between two calls
// make one row). A pan by a whole number of steps (fewer than the point count) with the same spacing and point count
// shifts the rows with it, as the radio shifts its peak history; any other window change, a restart (the counter
// fell) or an inactive analyzer clears. True when a row was pushed.
bool spectrum_waterfall_update(spectrum_waterfall_t *w, const spectrum_view_t *v);
unsigned spectrum_waterfall_count(const spectrum_waterfall_t *w);
// The row `age` sweeps back (0 newest): bins readings. NULL past the rows held.
const uint8_t *spectrum_waterfall_row(const spectrum_waterfall_t *w, unsigned age);
// The row at `age`: its noise floor (the median of its read bins), SPECTRUM_EMPTY when it has none
uint8_t spectrum_waterfall_floor(const spectrum_waterfall_t *w, unsigned age);
// The median of a row's read bins; SPECTRUM_EMPTY when fewer than SPECTRUM_WATERFALL_FLOOR_MIN_READ were read
uint8_t spectrum_waterfall_row_floor(const uint8_t *row, unsigned bins);
// The color step of a reading against its row's floor. Without a floor only readings at or above the squelch show.
// A squelch of -160 dBm (open) highlights nothing.
unsigned spectrum_waterfall_step(uint8_t level, uint8_t floor, int16_t squelch_dbm);
#endif
#endif