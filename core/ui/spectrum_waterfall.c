// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "ui/spectrum_waterfall.h"
#if CONFIG_SPECTRUM_WATERFALL
#include <string.h>

void spectrum_waterfall_clear(spectrum_waterfall_t *w)
{
	memset(w, 0, sizeof *w);
}

#define FLOOR_COARSE_SHIFT 3u	// 32 buckets of 8 dB over the 256 levels, then the median's bucket exactly
#define FLOOR_COARSE (256u >> FLOOR_COARSE_SHIFT)

// Two counting passes over the row with 40 bytes of stack: no sorting, no copy of the row.
uint8_t spectrum_waterfall_row_floor(const uint8_t *row, unsigned bins)
{
	uint8_t coarse[FLOOR_COARSE] = { 0 };
	unsigned read = 0;
	for (unsigned i = 0; i < bins; i++) {
		if (row[i] == SPECTRUM_EMPTY)
			continue;
		coarse[row[i] >> FLOOR_COARSE_SHIFT]++;
		read++;
	}
	if (read < SPECTRUM_WATERFALL_FLOOR_MIN_READ)
		return SPECTRUM_EMPTY;
	unsigned rank = (read - 1u) / 2u, below = 0, bucket = 0;	// the lower median's place in the sorted readings
	while (below + coarse[bucket] <= rank)
		below += coarse[bucket++];
	uint8_t fine[1u << FLOOR_COARSE_SHIFT] = { 0 };
	for (unsigned i = 0; i < bins; i++)
		if (row[i] != SPECTRUM_EMPTY && (row[i] >> FLOOR_COARSE_SHIFT) == bucket)
			fine[row[i] & ((1u << FLOOR_COARSE_SHIFT) - 1u)]++;
	unsigned slot = 0;
	while (below + fine[slot] <= rank)
		below += fine[slot++];
	return (uint8_t)((bucket << FLOOR_COARSE_SHIFT) | slot);
}

static unsigned slot_of(const spectrum_waterfall_t *w, unsigned age)
{
	return (w->head + SPECTRUM_WATERFALL_ROWS - age) % SPECTRUM_WATERFALL_ROWS;
}

// Keeps each reading under its frequency, as the radio's own history does on a pan: a bin the window moved past is
// gone, a newly exposed one is unread. Floors are computed again (a pan is rare).
static void shift_rows(spectrum_waterfall_t *w, int bins_moved)
{
	unsigned moved = (unsigned)(bins_moved < 0 ? -bins_moved : bins_moved);
	for (unsigned age = 0; age < w->count; age++) {
		unsigned slot = slot_of(w, age);
		uint8_t *levels = w->row[slot];
		if (bins_moved > 0) {
			memmove(levels, levels + moved, w->bins - moved);
			memset(levels + w->bins - moved, SPECTRUM_EMPTY, moved);
		} else {
			memmove(levels + moved, levels, w->bins - moved);
			memset(levels, SPECTRUM_EMPTY, moved);
		}
		w->floor[slot] = spectrum_waterfall_row_floor(levels, w->bins);
	}
}

static void start_window(spectrum_waterfall_t *w, const spectrum_view_t *v)
{
	spectrum_waterfall_clear(w);
	w->valid = true;
	w->center_hz = v->center_hz;
	w->step_hz = v->step_hz;
	w->bins = v->bins;
	w->sweeps = v->sweeps;
}

bool spectrum_waterfall_update(spectrum_waterfall_t *w, const spectrum_view_t *v)
{
	if (!v->active) {
		spectrum_waterfall_clear(w);
		return false;
	}
	bool same_grid = w->valid && w->step_hz == v->step_hz && w->bins == v->bins && v->sweeps >= w->sweeps;
	if (same_grid && w->center_hz != v->center_hz) {
		int64_t delta = (int64_t)v->center_hz - (int64_t)w->center_hz;
		bool whole = v->step_hz != 0 && delta % (int64_t)v->step_hz == 0;
		int64_t k = whole ? delta / (int64_t)v->step_hz : 0;
		if (whole && k > -(int64_t)v->bins && k < (int64_t)v->bins) {
			shift_rows(w, (int)k);
			w->center_hz = v->center_hz;
		} else {
			same_grid = false;
		}
	}
	if (!same_grid) {	// the first frame, a jump, new spacing or point count, or a restart: start the history over
		start_window(w, v);
		return false;
	}
	if (v->sweeps == w->sweeps)
		return false;
	w->head = (uint8_t)((w->head + 1u) % SPECTRUM_WATERFALL_ROWS);
	memcpy(w->row[w->head], v->level, v->bins);
	memset(w->row[w->head] + v->bins, SPECTRUM_EMPTY, SPECTRUM_BINS - v->bins);
	w->floor[w->head] = spectrum_waterfall_row_floor(w->row[w->head], v->bins);
	if (w->count < SPECTRUM_WATERFALL_ROWS)
		w->count++;
	w->sweeps = v->sweeps;
	return true;
}

unsigned spectrum_waterfall_count(const spectrum_waterfall_t *w)
{
	return w->count;
}

const uint8_t *spectrum_waterfall_row(const spectrum_waterfall_t *w, unsigned age)
{
	if (age >= w->count)
		return NULL;
	return w->row[(w->head + SPECTRUM_WATERFALL_ROWS - age) % SPECTRUM_WATERFALL_ROWS];
}

uint8_t spectrum_waterfall_floor(const spectrum_waterfall_t *w, unsigned age)
{
	return age < w->count ? w->floor[slot_of(w, age)] : SPECTRUM_EMPTY;
}

unsigned spectrum_waterfall_step(uint8_t level, uint8_t floor, int16_t squelch_dbm)
{
	if (level == SPECTRUM_EMPTY)
		return 0;
	bool hot = squelch_dbm > -160 && spectrum_level_dbm(level) >= squelch_dbm;
	if (floor == SPECTRUM_EMPTY)	// no noise reference: only what reaches the squelch
		return hot ? SPECTRUM_WATERFALL_STEPS - 1u : 0;
	unsigned above = level > floor ? (unsigned)(level - floor) : 0;
	if (above < SPECTRUM_WATERFALL_DB_WEAK)
		return 0;
	if (hot)
		return SPECTRUM_WATERFALL_STEPS - 1u;
	return above < SPECTRUM_WATERFALL_DB_MID ? 1u : above < SPECTRUM_WATERFALL_DB_STRONG ? 2u : 3u;
}
#endif