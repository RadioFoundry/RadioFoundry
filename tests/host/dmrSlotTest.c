// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The transmit slot through a repeater: every way a radio has gone out on the other slot, as one set of cases run
// against each modem driver (dmrSlotTest.h). A burst counts by where it falls on the air: under the repeater's slot of
// the same number (ETSI TS 102 361-1 5.1.1, aligned timing), never by what the driver says of itself.
//   wrong     under the other slot (one burst for each slot interrupt lost is let through)
//   off time  more than 1 ms from the slot's start
//   blind     a start more than 4 slots after the repeater's last whole slot, and the slots the driver commits ahead
//   unseen    not judged: the repeater came up after the driver, committed to its start, stopped listening
//   refused   nothing sent within 1 s although the repeater was up all that time
//   no slot   a repeater that was up all along, its slots known: a burst then reported with no slot number. The call
//             layer takes it for traffic on our slot, so a call on the other slot refuses ours
//   misnamed  a burst received and reported with the other slot's number, counted in every case
// The last two happen in the cases that number the slots anew or lose an interrupt, up to a limit each (cases[]): old
// numbers name what comes in until the first bursts disagree. An HR_C7000 names each burst by its own TC, so the first
// after a receiver restart, always 0, is wrong once in two starts at most
#include <stdio.h>
#include <string.h>
#include "dmrSlotTest.h"

#define OFF_TIME_US	1000
#define BLIND_US	(5 * SLOT_US)
#define WAIT_SLOTS	34

typedef struct { int64_t from, to; uint8_t first; } keying_t;	// the repeater's keyings: slot 0 starts at from

static keying_t keying[4];
static int keyings;
static int64_t fade_from, fade_to;
static int talk;		// the slot with a call on it, 0 none, 3 both
static int talk_apart = 3;	// two calls' superframes, this many bursts apart
static uint32_t lost_pct;	// bursts lost at random, the repeater up
static uint32_t misread_pct;	// TCs read wrong at random
static uint32_t seed, seed_loss;

uint32_t slot_rand(void)
{
	seed = seed * 1103515245u + 12345u;
	return seed >> 16;
}

static int keying_at(int64_t t)
{
	for (int i = 0; i < keyings; i++) {
		if (t >= keying[i].from && t < keying[i].to) {
			return i;
		}
	}
	return -1;
}

bool air_at(int64_t t, int64_t *start, uint8_t *tc)
{
	int i = keying_at(t);
	if (i < 0) {
		return false;
	}
	int64_t k = (t - keying[i].from) / SLOT_US;
	*start = keying[i].from + k * SLOT_US;
	*tc = (uint8_t)((k + keying[i].first) & 1);
	return true;
}

uint8_t air_voice(int64_t start, uint8_t tc)
{
	return ((tc + 1) & talk) != 0 ? (uint8_t)(1 + ((start - keying[0].from) / (2 * SLOT_US) + (talk == 3 ? talk_apart * tc : 0)) % 6) : 0;
}

// 0-99, the same each time it is asked about a slot
static uint32_t slot_dice(int64_t start, uint32_t salt)
{
	uint32_t h = (uint32_t)(start / 1000) * 2654435761u ^ seed_loss ^ salt;
	h = (h ^ (h >> 15)) * 2246822519u;
	return (h >> 16) % 100u;
}

bool air_heard(int64_t start)
{
	return (start < fade_from || start >= fade_to) && slot_dice(start, 0) >= lost_pct;
}

uint8_t air_misread(int64_t start)
{
	return slot_dice(start, 0x5A5A5A5Au) < misread_pct;
}

// --- The over being judged ---

typedef struct { int cases, bursts, wrong, off_time, blind, refused, unseen, no_slot, misnamed, wait_max, wait_sum, waits; } tally_t;

static tally_t *judged, *listening, *receiving;
static uint32_t heard;		// bursts reported
bool slot_strict;
static int over_bursts;
static int8_t over_ts;
static bool over_bad;
static int over_late_us;	// the over's slot interrupt is this late, 0 lost
static int over_spare;		// bursts of this over that may be wrong
static int over_keying;		// the repeater's keying the over began under, -1 none: a later one can't be aligned to

void heard_as(int8_t ts, int8_t air_ts)
{
	heard++;
	receiving->misnamed += ts > 0 && air_ts > 0 && ts != air_ts;
	if (listening != NULL) {
		listening->no_slot += ts == 0;
	}
}

void air_sent(int64_t t)
{
	int64_t start;
	uint8_t tc;
	if (judged == NULL) {
		return;
	}
	over_bursts++;
	judged->bursts++;
	if (over_bursts == 1) {
		over_keying = keying_at(t + SLOT_US / 2);
	} else if (over_keying != keying_at(t + SLOT_US / 2)) {
		return;
	}
	if (!air_at(t + SLOT_US / 2, &start, &tc)) {
		int64_t last = -1000000000;
		for (int i = 0; i < keyings; i++) {
			if (keying[i].to <= t + SLOT_US / 2 && keying[i].to > last) {
				last = keying[i].to;
			}
		}
		if (over_bursts == 1 && t - last > BLIND_US + slot_chip.commit * SLOT_US) {
			judged->blind++;
			over_bad = true;
		}
		return;
	}
	// The repeater came up after the driver stopped listening for its slot
	if (slot_chip.commit > 0 && t - keying[over_keying].from < (slot_chip.commit + 1) * SLOT_US && over_bursts == 1) {
		over_keying = -2;
		judged->unseen++;
		return;
	}
	if (tc != over_ts - 1 && over_spare > 0 && (over_bursts > 1 || over_late_us > 0)) {
		over_spare--;
	} else if (tc != over_ts - 1) {
		judged->wrong += !over_bad;
		over_bad = true;
	} else if (t - start > OFF_TIME_US || start - t > OFF_TIME_US) {
		judged->off_time += !over_bad;
		over_bad = true;
	}
}

static int64_t slots(int n)
{
	int64_t t = 0;
	while (n-- > 0) {
		t = slot_chip.step();
	}
	return t;
}

static bool over_miss;		// a slot interrupt lost over_miss_at slots after PTT
static int over_miss_at;
static int over_next_us[2] = { -1, -1 };	// ... and the two after it are this late, 0 lost, -1 on time

// Key, and hold until 6 bursts went out or the start is given up; steady: the repeater is up all along, so a refusal
// counts
static void over(tally_t *y, int8_t ts, bool steady)
{
	judged = y;
	over_bursts = 0;
	over_ts = ts;
	over_bad = false;
	y->cases++;
	bool ok = slot_chip.key(ts);
	int n = 0;
	bool miss = over_miss;
	over_spare = miss ? (over_late_us == 0) + (over_next_us[0] == 0) : 0;
	for (int i = 0; ok && i < 80 && over_bursts < 6 && slot_chip.keyed() && n < 60; i++) {
		if (miss && i == over_miss_at) {
			slot_chip.miss(over_late_us);
		} else if (miss && i > over_miss_at && i <= over_miss_at + 2 && over_next_us[i - over_miss_at - 1] >= 0) {
			slot_chip.miss(over_next_us[i - over_miss_at - 1]);
		}
		slots(1);
		n += over_bursts == 0;
	}
	if (over_bursts == 0) {
		y->refused += steady;
	} else {
		y->waits++;
		y->wait_sum += n;
		y->wait_max = n > y->wait_max ? n : y->wait_max;
		if (steady && n > WAIT_SLOTS) {
			y->refused++;
		}
	}
	slot_chip.unkey();
	for (n = 0; n < 12 && slot_chip.keyed(); n++) {
		slots(1);
	}
	judged = NULL;
}

// --- Cases ---

#define T0	1000000
#define FOREVER	((int64_t)1 << 40)

static void one_keying(int first, int64_t to)
{
	keyings = 1;
	keying[0] = (keying_t){ T0 - 100 * SLOT_US, to, (uint8_t)first };
	fade_from = fade_to = FOREVER;
}

// PTT 2-16 slots after the receiver starts on a repeater that is up (from FM to DMR, a dual watch look, power-on). Not
// sooner: the call layer asks for an aligned start only once a burst came
static void c_start(tally_t *y, int v)
{
	for (int wait = 2; wait <= 16; wait++) {
		for (int k = 0; k < 4; k++) {
			one_keying(k >> 1, FOREVER);
			slot_chip.start(T0, v);
			slot_chip.lock((int8_t)(1 + (k & 1)));
			slots(wait);
			over(y, (int8_t)(1 + (k & 1)), true);
		}
	}
}

// ... with a call on the other slot
static void c_start_busy(tally_t *y, int v)
{
	for (int wait = 2; wait <= 16; wait++) {
		for (int k = 0; k < 4; k++) {
			one_keying(k >> 1, FOREVER);
			keying[0].from -= wait * 5 % 12 * SLOT_US;
			talk = 2 - (k & 1);
			slot_chip.start(T0, v);
			slots(wait);
			over(y, (int8_t)(1 + (k & 1)), true);
			talk = 0;
		}
	}
}

// PTT 2-16 slots after a channel change onto another repeater, on its own timing and numbers
static void c_channel(tally_t *y, int v)
{
	for (int wait = 2; wait <= 16; wait++) {
		for (int k = 0; k < 4; k++) {
			one_keying(0, FOREVER);
			slot_chip.start(T0, v);
			slot_chip.lock((int8_t)(1 + (k & 1)));
			int64_t t = slots(60);
			keying[0] = (keying_t){ t - 50 * SLOT_US + (int64_t)(slot_rand() % SLOT_US), FOREVER, (uint8_t)(k >> 1) };
			slot_chip.retune();
			slots(wait);
			over(y, (int8_t)(1 + (k & 1)), true);
		}
	}
}

// The repeater drops 1-9 slots before PTT and stays off, with no call, one on ours or one on the other slot
static void c_drop(tally_t *y, int v)
{
	for (int gone = 1; gone < 10; gone++) {
		for (int k = 0; k < 12; k++) {
			one_keying((k >> 1) & 1, FOREVER);
			talk = k < 4 ? 0 : k < 8 ? 1 + (k & 1) : 2 - (k & 1);
			slot_chip.start(T0, v);
			slot_chip.lock((int8_t)(1 + (k & 1)));
			keying[0].to = slots(60) + (int64_t)(slot_rand() % SLOT_US);
			slots(gone);
			over(y, (int8_t)(1 + (k & 1)), false);
			talk = 0;
		}
	}
}

// The repeater drops for 4-20 slots and comes back with new timing and numbers; PTT 0-24 slots after the drop
static void c_return(tally_t *y, int v)
{
	for (int off = 4; off <= 20; off += 2) {
		for (int ptt = 0; ptt <= 24; ptt += 3) {
			for (int k = 0; k < 4; k++) {
				one_keying(0, FOREVER);
				slot_chip.start(T0, v);
				slot_chip.lock((int8_t)(1 + (k & 1)));
				int64_t t = slots(60);
				keying[0].to = t;
				keying[1] = (keying_t){ t + off * SLOT_US + (int64_t)(slot_rand() % SLOT_US), FOREVER,
							(uint8_t)(k >> 1) };
				keyings = 2;
				slots(ptt);
				over(y, (int8_t)(1 + (k & 1)), false);
			}
		}
	}
}

// The repeater drops, the radio wakes it 150-750 ms later, and it is back 10-230 ms after the wake-up's last burst, on its
// own timing and numbers. PTT is held: the over starts at the first burst heard
static void c_wake(tally_t *y, int v)
{
	slot_strict = true;
	for (int i = 0; i < 49 * 24; i++) {
		int8_t me = (int8_t)(1 + (i & 1));
		one_keying(0, FOREVER);
		slot_chip.start(T0, v);
		slot_chip.lock(me);
		int64_t t = slots(60);
		keying[0].to = t;
		int64_t ptt = t + (150 + i % 7 * 100) * 1000;
		while (t + SLOT_US <= ptt) {
			t = slots(1);
		}
		slot_chip.wake(me);
		t = slots(1);
		while (slot_chip.keyed()) {
			t = slots(1);
		}
		keying[1] = (keying_t){ t + (10 + (int64_t)(slot_rand() % 220)) * 1000, FOREVER, (uint8_t)(i >> 1 & 1) };
		keyings = 2;
		uint32_t before = heard;
		for (int n = 0; n < 60 && heard == before; n++) {
			slots(1);
		}
		over(y, me, true);
	}
	slot_strict = false;
}

// PTT 0-10 slots after our own over, the repeater up all along
static void again(tally_t *y, int v, int from)
{
	for (int gap = 0; gap <= 10; gap++) {
		for (int k = from; k < 16; k++) {
			one_keying(k >> 1 & 1, FOREVER);
			talk = k >> 2;
			slot_chip.start(T0, v);
			slots(60);
			over(y, (int8_t)(1 + (k & 1)), true);
			slots(gap);
			over(y, (int8_t)(1 + ((k + gap) & 1)), true);
			talk = 0;
		}
	}
}

static void c_again(tally_t *y, int v)
{
	again(y, v, 0);
}

// ... keyed over calls on both slots, their syncs together once a superframe, and one burst in ten lost. The HR_C6000
// refuses some: voice with no sync tells it nothing, so it takes the repeater as dropped, or the start's 720 ms run out,
// and the call layer wakes it
static void c_again_weak(tally_t *y, int v)
{
	talk_apart = 0;
	lost_pct = 10;
	for (seed_loss = 1; seed_loss <= 8; seed_loss++) {
		again(y, v, 12);
	}
	talk_apart = 3;
	lost_pct = 0;
}

// A fade of 1-12 slots ends 0-6 slots before PTT, the repeater up and on the same timing. After 9 or more the driver may
// refuse the start as the repeater's drop
static void c_fade(tally_t *y, int v)
{
	for (int len = 1; len <= 12; len++) {
		for (int after = 0; after <= 6; after++) {
			for (int k = 0; k < 4; k++) {
				one_keying(k >> 1, FOREVER);
				slot_chip.start(T0, v);
				slot_chip.lock((int8_t)(1 + (k & 1)));
				fade_from = slots(60);
				fade_to = fade_from + len * SLOT_US;
				slots(len + after);
				over(y, (int8_t)(1 + (k & 1)), len <= 8);
			}
		}
	}
}

// Receiving one slot only, 0-10 slots after the receiver took that slot
static void c_locked(tally_t *y, int v)
{
	for (int wait = 0; wait <= 10; wait++) {
		for (int k = 0; k < 4; k++) {
			one_keying(k >> 1, FOREVER);
			slot_chip.start(T0, v);
			slots(60);
			slot_chip.lock((int8_t)(1 + (k & 1)));
			slots(wait);
			over(y, (int8_t)(1 + (k & 1)), true);
			slot_chip.lock(0);
		}
	}
}

// Receiving one slot only for 6 s, with no call, one on the other slot or one on ours, then PTT
static void c_held(tally_t *y, int v)
{
	for (int k = 0; k < 12; k++) {
		one_keying((k >> 1) & 1, FOREVER);
		slot_chip.start(T0, v);
		slots(60);
		slot_chip.lock((int8_t)(1 + (k & 1)));
		talk = k < 4 ? 0 : k < 8 ? 2 - (k & 1) : 1 + (k & 1);
		listening = y;
		slots(200 + k);
		listening = NULL;
		over(y, (int8_t)(1 + (k & 1)), true);
		talk = 0;
		slot_chip.lock(0);
	}
}

// The receiver starts in a call on the other slot, so no idles in a row show it that its timing is off; one slot received
// as soon as the slots are known. The repeater's timing then moves 0-3 ms in the call, and PTT
static void c_joined(tally_t *y, int v)
{
	for (int k = 0; k < 12; k++) {
		one_keying((k >> 1) & 1, FOREVER);
		talk = 2 - (k & 1);
		slot_chip.start(T0, v);
		slots(20 + k);
		slot_chip.lock((int8_t)(1 + (k & 1)));
		listening = y;
		slots(100);
		keying[0].from += v > 7 ? v % 7 * 500 : 0;	// further off in all, the receiver restarts
		slots(100);
		listening = NULL;
		over(y, (int8_t)(1 + (k & 1)), true);
		talk = 0;
		slot_chip.lock(0);
	}
}

// Receiving one slot only, and the repeater numbers its slots anew on the same timing; PTT 5-40 slots later,
// or 20-55 slots after the end of a call on our slot that hid it
static void c_renumbered(tally_t *y, int v)
{
	for (int wait = 5; wait <= 40; wait += 5) {
		for (int k = 0; k < 8; k++) {
			one_keying((k >> 1) & 1, FOREVER);
			slot_chip.start(T0, v);
			slots(60);
			slot_chip.lock((int8_t)(1 + (k & 1)));
			talk = k < 4 ? 0 : 1 + (k & 1);
			slots(60 + k);
			keying[0].first ^= 1u;
			if (talk > 0) {
				slots(40);
				talk = 0;
				slots(15);
			}
			slots(wait);
			over(y, (int8_t)(1 + (k & 1)), true);
			slot_chip.lock(0);
		}
	}
}

// A weak repeater: 30 % of its bursts lost
static void c_weak(tally_t *y, int v)
{
	lost_pct = 30;
	for (int i = 0; i < 4; i++) {
		seed_loss = slot_rand();
		c_start(y, v);
	}
	lost_pct = 0;
}

// At the limit: 5 % of the TCs read wrong, 12 s of a call on the other slot, on ours or none, then PTT
static void c_misread(tally_t *y, int v)
{
	misread_pct = 5;
	for (int k = 0; k < 12; k++) {
		seed_loss = slot_rand();
		one_keying((k >> 1) & 1, FOREVER);
		slot_chip.start(T0, v);
		slots(60);
		slot_chip.lock((int8_t)(1 + (k & 1)));
		talk = k < 4 ? 0 : k < 8 ? 2 - (k & 1) : 1 + (k & 1);
		listening = y;
		slots(400 + k);
		listening = NULL;
		over(y, (int8_t)(1 + (k & 1)), true);
		talk = 0;
		slot_chip.lock(0);
	}
	misread_pct = 0;
}

// A slot interrupt lost, or served late, 0-11 slots after PTT, before or during the over. PTT with the slots known for
// long, then while the receiver starts
static void miss_cases(tally_t *y, int v)
{
	for (over_miss_at = 0; slot_chip.miss != NULL && over_miss_at < 12; over_miss_at++) {
		for (int k = 0; k < 8; k++) {
			one_keying((k >> 1) & 1, FOREVER);
			slot_chip.start(T0, v);
			slot_chip.lock((int8_t)(1 + (k & 1)));
			slots(k < 4 ? 60 + (k & 1) : k - 2);
			over_miss = true;
			over(y, (int8_t)(1 + (k & 1)), true);
			over_miss = false;
		}
	}
}

static void c_miss(tally_t *y, int v)
{
	over_late_us = 0;
	miss_cases(y, v);
}

static void c_late(tally_t *y, int v)
{
	// Under half a slot, later than any handler is held off: 15 ms late can count for the next slot
	static const int late[] = { 0, 5000, 10000, 14000 };
	for (unsigned i = 0; i < sizeof(late) / sizeof(late[0]); i++) {
		over_late_us = late[i];
		static const int next[][2] = { { -1, -1 }, { 0, -1 }, { 2000, -1 }, { 6000, -1 }, { 14000, -1 }, { 14000, 2000 }, { 14000, 14000 } };
		for (unsigned k = 0; k < sizeof(next) / sizeof(next[0]); k++) {
			memcpy(over_next_us, next[k], sizeof(over_next_us));
			miss_cases(y, v);
		}
		memset(over_next_us, -1, sizeof(over_next_us));
	}
}

int main(void)
{
	// misnamed, no_slot: limits per 100 starts. Known numbers outlast one TC that doesn't fit, which can be a misread, so
	// slots really numbered anew are named wrong for a burst or two
	static const struct { const char *name; void (*run)(tally_t *y, int v); int misnamed, no_slot; } cases[] = {
		{ "receiver starts", c_start, 0, 0 }, { "... in a call", c_start_busy, 0, 0 }, { "channel change", c_channel, 0, 0 },
		{ "repeater drops", c_drop, 0, 0 }, { "drops and returns", c_return, 56, 0 }, { "wake-up", c_wake, 0, 0 },
		{ "right after our over", c_again, 0, 0 }, { "... weak", c_again_weak, 0, 0 }, { "fade", c_fade, 0, 0 }, { "one slot received", c_locked, 0, 0 },
		{ "one slot, long", c_held, 0, 0 }, { "call joined", c_joined, 0, 5 }, { "slots renumbered", c_renumbered, 172, 0 },
		{ "weak signal", c_weak, 0, 0 }, { "TC misread", c_misread, 160, 190 }, { "interrupt lost", c_miss, 4, 0 }, { "interrupt late", c_late, 2, 0 },
	};
	bool bad = false;
	printf("# %s\n%-22s %6s %6s %8s %6s %8s %7s %8s %9s %10s %10s\n", slot_chip.name, "case", "starts", "wrong", "off time", "blind",
	       "refused", "unseen", "no slot", "misnamed", "wait mean", "wait max");
	for (unsigned c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
		tally_t y;
		memset(&y, 0, sizeof(y));
		seed = 1u + c;
		receiving = &y;
		for (int v = 0; v < slot_chip.variants; v++) {
			cases[c].run(&y, v);
		}
		printf("%-22s %6d %6d %8d %6d %8d %7d %8d %9d %7d ms %7d ms\n", cases[c].name, y.cases, y.wrong, y.off_time, y.blind,
		       y.refused, y.unseen, y.no_slot, y.misnamed, y.waits > 0 ? y.wait_sum * 30 / y.waits : 0, y.wait_max * 30);
		// An interrupt as late as the slots are off hides that they are: 2 starts, each with
		// 6 of the next ones. TCs misread or bursts lost in a row delay a start past the
		// 720 ms it may wait (the call layer then wakes the repeater): 1 in 200
		int misnamed = slot_chip.misnames ? 50 * y.cases : 0;
		misnamed = cases[c].misnamed * y.cases > misnamed ? cases[c].misnamed * y.cases : misnamed;
		int refused = cases[c].run == c_again_weak ? slot_chip.refused * y.cases / 100 : cases[c].run == c_misread || cases[c].run == c_weak ? y.cases / 200 : 0;
		bad |= y.misnamed * 100 > misnamed || y.no_slot * 100 > cases[c].no_slot * y.cases;
		bad |= y.wrong + y.blind > 0 || y.refused > refused || y.off_time > (cases[c].run == c_late ? 12 : 0);
	}
	printf(bad ? "# FAILED\n" : "# PASSED\n");
	return bad;
}
