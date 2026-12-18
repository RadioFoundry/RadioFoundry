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
// Color steps a reading maps to: 0 nothing (unread, or below the plot's floor), then weak to strong, the last one at
// or above the squelch
#define SPECTRUM_WATERFALL_STEPS 5u

typedef struct {
	uint32_t center_hz, step_hz, sweeps;	// the window the rows belong to, and the sweep counter last seen
	uint8_t bins, count, head;		// head: the newest row's slot
	bool valid;				// the window is recorded
	uint8_t row[SPECTRUM_WATERFALL_ROWS][SPECTRUM_BINS];	// spectrum_view_t level encoding, SPECTRUM_EMPTY unread
} spectrum_waterfall_t;

void spectrum_waterfall_clear(spectrum_waterfall_t *w);
// Call with each frame's snapshot. Pushes one row when the sweep counter moved (several sweeps between two calls
// make one row). Clears when the analyzer is inactive, restarted (the counter fell) or its window changed (center,
// spacing or point count). True when a row was pushed.
bool spectrum_waterfall_update(spectrum_waterfall_t *w, const spectrum_view_t *v);
unsigned spectrum_waterfall_count(const spectrum_waterfall_t *w);
// The row `age` sweeps back (0 newest): bins readings. NULL past the rows held.
const uint8_t *spectrum_waterfall_row(const spectrum_waterfall_t *w, unsigned age);
// The color step of a reading, through the plot's dBm window (-130 + scale_db .. -30 + scale_db)
unsigned spectrum_waterfall_step(uint8_t level, int8_t scale_db, int16_t squelch_dbm);
#endif
#endif
