// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Step lines (steplines.h)
#include "steplines.h"

void steplines_init(steplines_t *s, uint8_t lines, uint8_t levels)
{
	s->lines = lines < STEPLINES_MAX ? lines : STEPLINES_MAX;
	s->last = s->level = levels;
	s->divide = 1;
	for (uint8_t i = 0; i < STEPLINES_MAX; i++) {
		s->pending[i] = 0;
		s->phase[i] = 0;
		s->count[i] = 0;
		s->idle[i] = STEPLINES_DIVIDE_IDLE;
	}
}

void steplines_set_divide(steplines_t *s, uint8_t changes)
{
	s->divide = changes != 0 ? changes : 1;
	for (uint8_t i = 0; i < STEPLINES_MAX; i++) {
		s->count[i] = 0;
	}
}

uint8_t steplines_scan(steplines_t *s, uint8_t levels)
{
	uint8_t changed = 0;
	if (levels == s->last) {
		changed = (uint8_t)(levels ^ s->level);
		s->level = levels;
	}
	s->last = levels;
	uint8_t out = 0;
	for (uint8_t i = 0; i < s->lines; i++) {
		if (changed & (1u << i)) {
			s->idle[i] = 0;
			if (++s->count[i] >= s->divide) {
				s->count[i] = 0;
				if (s->pending[i] < STEPLINES_BACKLOG) {
					s->pending[i]++;
				}
			}
		} else if (s->idle[i] < STEPLINES_DIVIDE_IDLE && ++s->idle[i] == STEPLINES_DIVIDE_IDLE) {
			s->count[i] = 0;	// the roll stopped short of a press
		}
		if (s->phase[i] == 0 && s->pending[i] > 0) {
			s->pending[i]--;
			s->phase[i] = STEPLINES_PRESS_SCANS + STEPLINES_GAP_SCANS;
		}
		if (s->phase[i] > 0) {
			if (s->phase[i] > STEPLINES_GAP_SCANS) {
				out |= (uint8_t)(1u << i);
			}
			s->phase[i]--;
		}
	}
	return out;
}
