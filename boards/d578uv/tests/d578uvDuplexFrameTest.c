// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The AT-D578UV as a single frequency repeater (duplex_frame.h) together with the PA's gate (pa_gate.h), on a
// microsecond clock through a call's bursts: our symbols go out whole and with the PA on, nothing of ours is on the
// air or in side B's front end when the talker's burst begins, and the baseband has side B for the talker's. Also with
// a task on the RF chips' lines whenever a step falls due
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "duplex_frame.h"
#include "pa_gate.h"

static int failures, checks;

#define CHECK(cond) do { checks++; if (!(cond)) { if (failures++ < 20) printf("FAIL %s:%d: %s (%ld us, burst %d)\n", __FILE__, \
	__LINE__, #cond, now - rise, burst); } } while (0)

#define FRAME_US	60000
#define LINE_HIGH_US	30000	// the burst line
#define OURS_FROM	7000	// our symbols
#define OURS_TO		34500
#define TALKER_FROM	36520	// the talker's, in our frame (measured)
#define TALKER_TO	4020	// ... of the frame after
#define BB_SETTLE_US	830	// four of the talker's first symbols may be missed: the error correction covers them

static long now, rise;
static int burst;
static bool tx_chip, b_front, bb_on_b, pa;	// what is on
static long busy_until;				// a task has the lines
static int busy_pct;
static int steps[FRAME_STEPS];
static bool cross;				// crossband: the talker is on the other band

static bool todo(frame_step_t s)
{
	bool lines = s != FRAME_PA_DOWN && s != FRAME_PA_OFF;	// the PA's are pins of their own

	if (lines && now < busy_until)
		return false;
	if (lines && rand() % 100 < busy_pct) {
		busy_until = now + 5 + rand() % 40;	// a register write or two
		return false;
	}
	CHECK(now - rise >= (cross && s == FRAME_TX_OFF ? (long)FRAME_CROSS_OFF_US : (long)frame_at_us[s]));
	steps[s]++;
	switch (s) {
	case FRAME_TX_ON: tx_chip = true; break;
	case FRAME_B_OFF: b_front = false; break;
	case FRAME_BB_AWAY: bb_on_b = false; break;
	case FRAME_PA_DOWN: break;
	case FRAME_PA_OFF: pa = false; break;
	case FRAME_TX_OFF: tx_chip = false; break;
	case FRAME_B_ON: b_front = true; break;
	case FRAME_BB_BACK: bb_on_b = true; break;
	case FRAME_STEPS: break;
	}
	return true;
}

static void run(int bursts, int pct)
{
	duplex_frame_t f;
	pa_phase_t ph = PA_IDLE;
	long frame_due = -1, gate_due = -1;

	memset(&f, 0, sizeof(f));
	f.cross = cross;
	memset(steps, 0, sizeof(steps));
	busy_pct = pct;
	busy_until = -1;
	tx_chip = pa = false;		// the key-up leaves chip 0 off until the first burst
	b_front = bb_on_b = true;
	rise = -FRAME_US;
	for (now = 0; now < (long)(bursts + 2) * FRAME_US; now++) {
		pa_step_t st = { PA_GATE_NONE, 0 };
		bool gate = false;

		burst = (int)(now / FRAME_US);
		if (now % FRAME_US == 0 && burst < bursts) {
			rise = now;
			frame_due = now + frame_rise(&f);
			st = pa_gate_edge(&ph, true, true);
			gate = true;
		} else if (now % FRAME_US == LINE_HIGH_US && burst < bursts) {
			st = pa_gate_edge(&ph, true, false);
			gate = true;
		} else if (now == gate_due) {
			st = pa_gate_timer(&ph, true);
			gate = true;
		}
		if (gate) {
			gate_due = st.timer_us != 0 ? now + st.timer_us : -1;
			if (st.act == PA_GATE_ON)
				pa = true;
			else if (st.act == PA_GATE_OFF)
				pa = false;
		}
		if (now == frame_due) {
			uint16_t next = frame_run(&f, (uint32_t)(now - rise), todo);

			frame_due = next != 0 ? now + next : -1;
		}
		long t = now - rise;

		if (burst < bursts && t >= OURS_FROM && t < OURS_TO)
			CHECK(pa && tx_chip);			// our symbols, whole
		CHECK(!pa || (tx_chip && (cross || !b_front)));	// never the PA without its signal, nor into side B
		if (cross) {
			CHECK(b_front && bb_on_b);		// side B hears the other band all along
			CHECK(burst < 1 || t < 40000 || !tx_chip);	// chip 0 is off the air between our bursts
			continue;
		}
		if (!tx_chip)
			CHECK(!pa);
		if ((burst > 0 && burst <= bursts && t % FRAME_US < TALKER_TO) || (t >= TALKER_FROM && t < FRAME_US)) {
			CHECK(b_front && !pa && (t >= TALKER_FROM ? !tx_chip : true));
			if (t < TALKER_TO || t >= TALKER_FROM + BB_SETTLE_US)
				CHECK(bb_on_b);
		}
	}
	for (int i = 0; i < FRAME_STEPS; i++)
		CHECK(steps[i] == (cross && i != FRAME_TX_ON && i != FRAME_TX_OFF ? 0 : bursts));
	CHECK(frame_due == -1 && b_front && bb_on_b && !tx_chip && !pa);	// after the last burst: receiving
	printf("lines busy %2d %% of the time asked: a step waited %u us at most\n", pct, f.late_us);
	CHECK(pct != 0 || f.late_us == 0);
	CHECK(f.late_us < 400);
}

int main(void)
{
	for (int i = 1; i < FRAME_STEPS; i++)
		CHECK(frame_at_us[i] > frame_at_us[i - 1]);
	CHECK(frame_at_us[FRAME_TX_ON] + 2000u <= PA_ON_DELAY_US);	// the transmitter settled before the PA
	CHECK(frame_at_us[FRAME_PA_DOWN] >= OURS_TO && frame_at_us[FRAME_B_ON] < TALKER_FROM - 1000);
	run(1, 0);
	run(20, 0);
	run(100, 10);
	run(100, 25);	// on a radio a step waited 0.13 ms at most
	CHECK(FRAME_CROSS_OFF_US > LINE_HIGH_US + PA_OFF_DELAY_US + PA_TAIL_US);
	cross = true;
	run(20, 0);
	run(100, 25);
	printf("d578uvDuplexFrameTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
