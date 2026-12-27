// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Which slot of a repeater is TS1 and which TS2, from the CACH TC of its own bursts (docs/spec/dmr-modem.md). The only
// slot numbers a driver keeps for a repeater. They are known once SLOT_CLOCK_LOCK bursts in a row agreed with the one
// before. After a burst that doesn't, a start waits. A second in a row forgets them (a TC can be misread).
// Slots are the driver's own count, one every 30 ms, also across a receiver restart. The driver gives it only bursts whose
// TC it can trust, and clears it on another channel or when the count stops. Each driver has one function that turns what
// its chip reports into these calls. A chip that picks the slot itself needs none of this
#ifndef SLOT_CLOCK_H
#define SLOT_CLOCK_H

#include <stdbool.h>
#include <stdint.h>

#define SLOT_CLOCK_US		30000u
#define SLOT_CLOCK_EARLY_US	8000u	// room for the slots moved by late interrupts before
#define SLOT_CLOCK_LOCK		2u
#define SLOT_CLOCK_SURE		(SLOT_CLOCK_LOCK + 2u)	// run once a burst agreed with known numbers
#define SLOT_CLOCK_UP_SLOTS	4u	// not heard for longer: the repeater may have dropped, so no start

typedef struct {
	uint32_t heard;	// the last slot that showed the repeater up, or where the search for it began
	uint32_t slot;	// the last burst's
	uint8_t tc;	// ... and its TC: 0 TS1, 1 TS2
	uint8_t ok;	// bursts in a row that agreed since the receiver last restarted, up to SLOT_CLOCK_LOCK
	uint8_t run;	// 0 none heard, then 1 more for each burst that agreed: known above SLOT_CLOCK_LOCK
	int8_t late;	// the last slot interrupt after its time, in 256 us
} slot_clock_t;

static inline void slot_clock_clear(slot_clock_t *c)
{
	c->run = 0;
}

// tc: 0 TS1, 1 TS2. Only a burst in the other slot than the last counts: a direct mode sender with BS sync (a simplex
// hotspot) keys one slot, with no CACH
static inline void slot_clock_burst(slot_clock_t *c, uint32_t slot, uint8_t tc)
{
	uint32_t n = slot - c->slot;
	uint8_t want = (uint8_t)((c->tc ^ n) & 1u);	// the TC the last burst says this one has
	if (c->run != 0 && n == 0) {
		return;	// the same burst reported again
	}
	if (c->run != 0 && tc == want) {
		c->ok = (uint8_t)(c->ok + (c->ok < SLOT_CLOCK_LOCK));
		c->run = (uint8_t)(c->run > SLOT_CLOCK_LOCK ? SLOT_CLOCK_SURE : c->run + (n & 1u));
	} else {
		c->ok = 0;
		c->run = c->run == SLOT_CLOCK_SURE ? SLOT_CLOCK_SURE - 1u : 1u;
		tc = c->run > 1u ? want : tc;	// a misread TC, or the first of new numbers: the next burst tells
	}
	c->slot = slot;
	c->tc = tc;
}

// The receiver starts over: the numbers stay for naming what is received, a start waits until bursts confirm them
static inline void slot_clock_restart(slot_clock_t *c, uint32_t slot)
{
	c->ok = 0;
	c->heard = slot;	// the search begins
}

// A sign that the repeater is up, whether its TC can be trusted or not
static inline void slot_clock_heard(slot_clock_t *c, uint32_t slot)
{
	c->heard = slot;
}

// Slots gone by at a slot interrupt, us after the one before. Known slots stay where they are: an interrupt can be served
// late, never early, so one off its time moves them only by an eighth of that, and counts for the slot that began before it
static inline uint32_t slot_clock_tick(slot_clock_t *c, uint32_t us)
{
	bool known = c->run > SLOT_CLOCK_LOCK;
	uint32_t t = us + (uint32_t)(known ? c->late * 256 : 0);
	uint32_t n = (t + (known ? SLOT_CLOCK_EARLY_US : SLOT_CLOCK_US / 2u)) / SLOT_CLOCK_US;
	c->late = known ? (int8_t)((int32_t)(t - n * SLOT_CLOCK_US) * 7 / 2048) : 0;
	return n;
}

// 1, 2, or 0 not known. It says nothing of whether the repeater is still up (slot_clock_next)
static inline int8_t slot_clock_ts(const slot_clock_t *c, uint32_t slot)
{
	return c->run <= SLOT_CLOCK_LOCK ? 0 : (int8_t)(1u + ((c->tc ^ slot ^ c->slot) & 1u));
}

// The number of the slot after this one if a transmission may start there: 0 if not known, or the repeater not heard lately
static inline int8_t slot_clock_next(const slot_clock_t *c, uint32_t slot)
{
	return c->ok < SLOT_CLOCK_LOCK || slot - c->heard > SLOT_CLOCK_UP_SLOTS ? 0 : slot_clock_ts(c, slot + 1u);
}

#endif
