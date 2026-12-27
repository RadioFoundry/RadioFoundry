// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Turns the ADC reading of a volume potentiometer into a knob position from 0 to 100 % (docs/spec/radio-features.md 4.2).
// The potentiometer is logarithmic, so one straight line doesn't fit it. Two do: from the reading at the bottom to the
// reading at mid-rotation is 0 to 50 %, and from there to the reading at the top is 50 to 100 %. The board supplies the
// readings; nothing here touches hardware.
#ifndef RADIO_VOLUME_POT_H
#define RADIO_VOLUME_POT_H

#include <stdint.h>
#include <stdbool.h>

// A silent knob has to be turned this many counts past the mute zone before it counts as turned up. Without that gap,
// noise on a knob left at the edge would switch the position between 0 and 1
#define VOLUME_POT_HYSTERESIS	5
// For mute: this radio's knob doesn't silence the speaker at the bottom (or nobody has checked), so never report 0
#define VOLUME_POT_NO_MUTE	(-1)

typedef struct {
	int16_t min, mid, max;	// ADC readings with the knob at the bottom, at mid-rotation and at the top
	int16_t mute;		// readings up to min + mute are silent (0 %), or VOLUME_POT_NO_MUTE
} volume_pot_cal_t;

typedef struct {
	bool turned_up;		// the knob is above the silent zone. Zero it at start-up: the knob counts as silent
	uint8_t level;		// volume_pot_step_percent: the step in force. Zero at start-up
} volume_pot_t;

int8_t volume_pot_percent(volume_pot_t *s, const volume_pot_cal_t *cal, int32_t raw);

// A knob measured at more points, read in steps. The readings at evenly spaced points of the turn (the stops and, say,
// the quarters: 0, 1/(n-1), ... 1), rising; linear between them, so each part of the turn moves the volume as much
// whatever the taper. The turn is then one of levels steps, and a step holds while the position stays within hyst_pct
// of its edges, so a knob resting on a boundary doesn't flicker between two. The stops always give the end steps.
// No mute zone: the bottom step is 0 %
#define VOLUME_POT_POINTS_MAX	8u
typedef struct {
	const uint16_t *points;	// n readings, n from 2 to VOLUME_POT_POINTS_MAX
	uint8_t n;
	uint8_t levels;		// steps over the turn, 2 or more (21: 5 % each)
	uint8_t hyst_pct;
} volume_pot_steps_t;

// The step's percent (level x 100 / (levels - 1)); s->level holds the step
int8_t volume_pot_step_percent(volume_pot_t *s, const volume_pot_steps_t *cal, int32_t raw);
// The knob's position, 0 to 100 % along the turn, before the steps
int32_t volume_pot_position(const volume_pot_steps_t *cal, int32_t raw);

// The knob's position over time, for noisy readings: a potentiometer in the audio path carries the receive audio (a few
// percent on single readings), and its supply steps when the transmitter keys. How far the readings are off the
// position adds up on each side, less VOLUME_KNOB_SLACK a reading, and a sum of VOLUME_KNOB_LIMIT is a turn. The new
// position is the average of those readings. A steady reading d percent off counts after LIMIT / (d - SLACK) readings:
// with the values here 20 % off at the first, 6 % after 4, 3 % after 9, 1 % never. An end counts after VOLUME_KNOB_END
// readings in a row, for the last percent; near an end noise gives several such readings in a row with the knob at rest. The values suit a measured 1.8 % rms of noise. A radio that needs others sets them in its board.mk
// (radio-features.md 4.2)
#ifndef VOLUME_KNOB_SLACK
#define VOLUME_KNOB_SLACK	1	// percent: a steady error up to this is never a turn
#endif
#ifndef VOLUME_KNOB_LIMIT
#define VOLUME_KNOB_LIMIT	18	// percent, summed: higher is steadier and slower
#endif
#ifndef VOLUME_KNOB_END
#define VOLUME_KNOB_END		20	// readings
#endif

typedef struct {
	int16_t sum[2];		// readings above the position, and below
	uint8_t n[2];		// how many readings each sum holds
	uint8_t end;		// readings in a row at an end
} volume_knob_t;		// zero it with the position

// The position after the reading percent (0 to 100), with seen the position before it (-1: none yet, taken at once)
int8_t volume_knob_follow(volume_knob_t *k, int seen, int percent);

#endif
