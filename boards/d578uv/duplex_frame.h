// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV DMR repeater: what is switched within each 60 ms frame, so side B hears the talker between the bursts chip 0
// sends on the same band, on the same frequency or another one. With side B on the other band (crossband repeat) it hears all along: chip 0 alone is
// switched, off the air between its bursts. Pure, so the host tests check it; radio_d578uv.c runs it from a one-shot
// timer, beside the PA's own gate (pa_gate.h).
//
// Times are from the rise of the baseband's burst line. The PA is on from 5.75 ms and our symbols go from 7.0 to
// 34.5 ms. The baseband sends in step with the talker (DMR_CALL_SLOT bit 6), whose last symbol is at 4.0 ms and the
// first of the next burst at 36.5 ms: 2 ms to hear again. Measured on a WX4818N radio:
//   - side B with its front end on through our burst takes 5 ms to get over it;
//   - with the front end off the baseband hears noise in our burst's time, and lost up to 0.4 s of the talker as we
//     began to send: it takes chip 0's demodulator meanwhile, which is silent;
//   - with the PA off, chip 0 still leaks enough of the carrier to cover the talker's first 2 ms: every third voice
//     frame was lost, on 2 m. It is off between our bursts.
#ifndef D578UV_DUPLEX_FRAME_H
#define D578UV_DUPLEX_FRAME_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
	FRAME_TX_ON,	// chip 0 transmits, 2.25 ms ahead of the PA
	FRAME_B_OFF,	// side B's front end off, the talker's burst over
	FRAME_BB_AWAY,	// the baseband takes chip 0's demodulator, the talker's last symbol through the filters
	FRAME_PA_DOWN,	// the PA's level to 0 right after our last symbol, ahead of the PA gate
	FRAME_PA_OFF,
	FRAME_TX_OFF,	// chip 0 off
	FRAME_B_ON,	// side B's front end on
	FRAME_BB_BACK,	// the baseband takes side B again, settled on the talker's carrier
	FRAME_STEPS
} frame_step_t;

static const uint16_t frame_at_us[FRAME_STEPS] = { 3500, 4500, 6200, 34600, 34700, 34750, 35000, 37000 };

#define FRAME_CROSS_OFF_US 36200u	// crossband: chip 0 off, once the PA's own gate has ended the burst (35.8 ms)
#define FRAME_OURS_US	37000u	// a level reading before this may be our own burst, or side B still getting over it
#define FRAME_RETRY_US	15u	// a step whose lines a task is using: about one register write

typedef struct {
	uint8_t next;		// the next step
	bool cross;		// crossband: side B is on the other band, so only chip 0 is switched
	uint16_t late_us;	// the longest a step has waited
} duplex_frame_t;

static inline bool frame_has(const duplex_frame_t *f, uint8_t s)
{
	return !f->cross || s == FRAME_TX_ON || s == FRAME_TX_OFF;
}

static inline uint16_t frame_at(const duplex_frame_t *f, uint8_t s)
{
	return f->cross && s == FRAME_TX_OFF ? FRAME_CROSS_OFF_US : frame_at_us[s];
}

// A burst begins: from the first step again. Returns the time to it
static inline uint16_t frame_rise(duplex_frame_t *f)
{
	f->next = 0;
	return frame_at_us[0];
}

// t_us after the rise: the steps due by now, in their order. todo switches one, or returns false while a task is using
// its lines. Returns the time to the next call, 0 once the frame is done
static inline uint16_t frame_run(duplex_frame_t *f, uint32_t t_us, bool (*todo)(frame_step_t s))
{
	for (; f->next < FRAME_STEPS; f->next++) {
		if (!frame_has(f, f->next)) {
			continue;
		}
		if (frame_at(f, f->next) > t_us) {
			return (uint16_t)(frame_at(f, f->next) - t_us);
		}
		if (!todo((frame_step_t)f->next)) {
			return FRAME_RETRY_US;
		}
		uint32_t late = t_us - frame_at(f, f->next);

		if (late > f->late_us) {
			f->late_us = late > UINT16_MAX ? UINT16_MAX : (uint16_t)late;
		}
	}
	return 0;
}

#endif
