// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "ui/spectrum_waterfall.h"
#if CONFIG_SPECTRUM_WATERFALL
#include <string.h>

void spectrum_waterfall_clear(spectrum_waterfall_t *w)
{
	memset(w, 0, sizeof *w);
}

bool spectrum_waterfall_update(spectrum_waterfall_t *w, const spectrum_view_t *v)
{
	if (!v->active) {
		spectrum_waterfall_clear(w);
		return false;
	}
	bool same = w->valid && w->center_hz == v->center_hz && w->step_hz == v->step_hz && w->bins == v->bins &&
		    v->sweeps >= w->sweeps;
	if (!same) {	// the first frame, a pan, new spacing or point count, or a restart: start the history over
		spectrum_waterfall_clear(w);
		w->valid = true;
		w->center_hz = v->center_hz;
		w->step_hz = v->step_hz;
		w->bins = v->bins;
		w->sweeps = v->sweeps;
		return false;
	}
	if (v->sweeps == w->sweeps)
		return false;
	w->head = (uint8_t)((w->head + 1u) % SPECTRUM_WATERFALL_ROWS);
	memcpy(w->row[w->head], v->level, v->bins);
	memset(w->row[w->head] + v->bins, SPECTRUM_EMPTY, SPECTRUM_BINS - v->bins);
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

unsigned spectrum_waterfall_step(uint8_t level, int8_t scale_db, int16_t squelch_dbm)
{
	if (level == SPECTRUM_EMPTY)
		return 0;
	int dbm = spectrum_level_dbm(level);
	int above = dbm - (-130 + scale_db);	// dB above the plot's floor, the same 100 dB window as the graph
	if (above < 20)				// the noise floor and below stay background
		return 0;
	if (dbm >= squelch_dbm)
		return SPECTRUM_WATERFALL_STEPS - 1u;
	return above < 40 ? 1u : above < 60 ? 2u : 3u;
}
#endif
