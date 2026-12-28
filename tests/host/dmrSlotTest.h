// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The transmit slot through a repeater, one set of cases for every DMR modem driver (dmrSlotTest.c): a repeater on
// the air with its own slot timing and numbering, and per chip a model of when the driver hears what
#ifndef DMR_SLOT_TEST_H
#define DMR_SLOT_TEST_H

#include <stdbool.h>
#include <stdint.h>

#define SLOT_US		30000

// The repeater's slot that is on the air at t: false while the repeater is off. start: when the slot began; tc: its
// number (0 TS1, 1 TS2)
bool air_at(int64_t t, int64_t *start, uint8_t *tc);
// ... and its burst was heard (no fade)
bool air_heard(int64_t start);
// Its TC read wrong (1), as at the limit of reception
uint8_t air_misread(int64_t start);
// The voice burst it carries, 1-6 for A-F; 0: idle
uint8_t air_voice(int64_t start, uint8_t tc);
// The driver put a burst of ours on the air, its slot starting at t
void air_sent(int64_t t);
// The driver reported a burst as this slot's, 0 not known, and it came in slot air_ts, 0 no burst on the air
void heard_as(int8_t ts, int8_t air_ts);
uint32_t slot_rand(void);
// The wake-up case: a restarted HR_C6000 as recorded in full. No slot interrupt until a burst with a sync has ended, and that
// one is reported although the slot control before it was TX
extern bool slot_strict;

// One driver and its chip
typedef struct {
	const char *name;
	int variants;			// ways the chip can start or report, each tested
	void (*start)(int64_t t, int variant);	// receiving on a repeater channel from t on
	int64_t (*step)(void);		// the next slot of the chip's clock; returns its time
	void (*retune)(void);		// another channel's repeater: the receiver starts again
	void (*lock)(int8_t ts);	// receive this slot only, 0 both
	bool (*key)(int8_t ts);		// an aligned start, with bursts queued until unkey()
	void (*wake)(int8_t ts);	// one wake-up CSBK on our own timing
	void (*unkey)(void);
	bool (*keyed)(void);
	void (*miss)(int late_us);	// the next slot interrupt is served this late, 0 lost; NULL: not modeled
	int commit;			// slots before its first burst the driver stops listening
	bool misnames;			// names the first burst after a restart by its TC
	int refused;			// starts it may refuse, per 100, with calls on both slots and bursts lost
} slot_chip_t;

extern const slot_chip_t slot_chip;

#endif
