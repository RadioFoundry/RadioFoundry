// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Step lines: inputs that change level once per step, one line per direction (a navigation ring or a trackball whose
// lines toggle instead of pulsing), independent of the board's pins. The board samples every line on each key scan
// and passes the levels in, one bit per line.
//
// A level counts once two scans in a row agree, so a bounce never counts. Each counted change, either edge, is one
// step. A step comes out as a press STEPLINES_PRESS_SCANS scans long, then STEPLINES_GAP_SCANS scans up: the input
// engine takes a key down or up only when two scans in a row agree, so a shorter press or gap would be lost. Steps
// that arrive faster wait, up to a backlog, and a fast roll beyond it is dropped rather than run on.
//
// Lines that change several times in a small roll: steplines_set_divide makes one press of every N counted changes on a
// line. A part count is dropped after STEPLINES_DIVIDE_IDLE scans without a change, so it never adds to the next roll.
#ifndef STEPLINES_H
#define STEPLINES_H

#include <stdint.h>

#define STEPLINES_MAX		8
#define STEPLINES_BACKLOG	4	// steps kept per line while presses are paced out
#define STEPLINES_PRESS_SCANS	2	// scans a press lasts
#define STEPLINES_GAP_SCANS	2	// scans up before the next one
#define STEPLINES_DIVIDE_IDLE	50	// scans without a change that drop a line's part count

typedef struct {
	uint8_t lines;			// lines in use, up to STEPLINES_MAX
	uint8_t last;			// the last sample
	uint8_t level;			// the last level counted
	uint8_t divide;			// counted changes per press, at least 1
	uint8_t pending[STEPLINES_MAX];	// steps not yet reported
	uint8_t phase[STEPLINES_MAX];	// scans left of the press and gap going out, 0 at rest
	uint8_t count[STEPLINES_MAX];	// counted changes toward the next step
	uint8_t idle[STEPLINES_MAX];	// scans since the last counted change, up to STEPLINES_DIVIDE_IDLE
} steplines_t;

// lines = how many; levels = the lines now, which count as at rest. One press per change until steplines_set_divide
void steplines_init(steplines_t *s, uint8_t lines, uint8_t levels);
// changes = counted changes on a line per press (0 counts as 1)
void steplines_set_divide(steplines_t *s, uint8_t changes);
// One key scan; returns the lines pressed for this scan, one bit per line
uint8_t steplines_scan(steplines_t *s, uint8_t levels);

#endif
