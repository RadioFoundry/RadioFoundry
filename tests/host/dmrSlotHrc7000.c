// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// dmrSlotTest.c's cases on the HR_C7000 slot engine. Bench facts of the model (docs/spec/modem-hrc7000.md 2.5): the
// receiver takes the repeater's timing; a burst is reported 3.6 to 4.7 ms after the timeslot interrupt that ends its slot
// (1 to 10 ms here); the first burst after the receiver starts reads TC 0 in either slot. A repeater that stops in a call
// leaves 4 to 8 voice reports with no sync in the call's slots, color code and TC junk, unless the receiver restarts. The first TX-vector interrupt comes a slot after the last receive one, or 5 ms after it in the same slot
#include <string.h>
#include "dmrSlotTest.h"
#include "modem/hrc7000/hrc7000_dmr.h"

static volatile uint32_t regs[0x2000 / 4];
static volatile uint8_t buf[0x2000];
static hrc7000_t dev;
static hrc7000_dmr_t eng;
static int64_t t_now, t_next;
static uint32_t restarts, tx_bursts;
static bool hunting, first, feed, tx_vector, same_slot, follows;
static int32_t deframe_us;
static int fed;
static int64_t t_voice;		// the last voice burst's slot
static uint32_t junk;		// voice reports to come if the repeater stops now
static int8_t air_ts;		// the slot of the burst reported
static bool miss;		// the next timeslot interrupt is lost
static int late;		// ... or this late, us
#define REG(off)	regs[(off) / 4]

static void rf(void *ctx, bool tx) { (void)ctx; (void)tx; }
static void nop(void *ctx) { (void)ctx; }
// Asked while a system interrupt is served: its list, write-1-clear on the chip, is empty from then on
static uint32_t now(void *ctx)
{
	(void)ctx;
	REG(C7_SYS_INTERP_LIST) = 0;
	return (uint32_t)t_now;
}
static const hrc7000_dmr_ops_t ops = { .rf = rf, .pa_arm = nop, .now_us = now, .lock = nop, .unlock = nop,
				       .notify = nop };

static void events(void)
{
	dmr_event_t ev;
	dmr_burst_t b;
	while (hrc7000_dmr_pop(&eng, &ev, &b)) {
		if (ev.kind == DMR_EV_BURST_RX || ev.kind == DMR_EV_ACTIVITY) {
			heard_as(ev.ts, air_ts);
		}
	}
}

static void bursts(void)
{
	while (feed && hrc7000_dmr_tx_queue_space(&eng) > 0) {
		dmr_tx_burst_t b;
		memset(&b, 0, sizeof(b));
		b.kind = fed == 0 ? DMR_BURST_VOICE_LC_HEADER : DMR_BURST_VOICE;
		b.voice_index = (uint8_t)(fed > 0 ? (fed - 1) % 6 : 0);
		b.len = fed == 0 ? 9 : 27;
		if (!hrc7000_dmr_tx_queue(&eng, &b)) {
			return;
		}
		fed++;
	}
}

static void report(int64_t t, uint32_t rti)
{
	t_now = t;
	REG(C7_RX_TYPE_INFO) = rti;
	REG(C7_SYS_INTERP_LIST) = 1u << 3;
	hrc7000_dmr_isr_sys(&eng);
	REG(C7_SYS_INTERP_LIST) = 0;
}

// The burst of the slot that started at the interrupt at t, deframed deframe_us after it
static void deframe(int64_t t)
{
	int64_t start;
	uint8_t tc;
	if (tx_vector) {
		return;
	}
	if (!air_at(t + SLOT_US - 1000, &start, &tc)) {
		if (junk > 0 && (t - t_voice + SLOT_US / 2) / SLOT_US % 2 == 0) {
			junk--;
			air_ts = 0;
			report(t + deframe_us, (1u + slot_rand() % 6u) << 12 | (slot_rand() & 15u) << 4 | 1u << 2 | (slot_rand() & 1u) << 22);
		}
		return;
	}
	int64_t whole;
	uint8_t same;
	if (start > t + 1000 || !air_heard(start) || !air_at(start + SLOT_US - 1, &whole, &same)) {
		return;
	}
	air_ts = (int8_t)(tc + 1);
	uint8_t nr = air_voice(start, tc);
	if (nr > 0) {
		t_voice = t;
		junk = 4u + slot_rand() % 5u;
	}
	if (first) {
		tc = 0;
		first = false;
	} else {
		tc ^= air_misread(start);
	}
	// CC 1, BS sync: idle, or voice, A with a sync
	report(t + deframe_us, 1u << 4 | 1u << 2 | (uint32_t)tc << 22 | (nr == 0 ? 9u << 8 | 2u : (uint32_t)nr << 12 | (nr == 1)));
}

static void restarted(void)
{
	if (eng.st.rx_restarts != restarts) {
		restarts = eng.st.rx_restarts;
		hunting = true;
		junk = 0;
	}
}

static void tick(int64_t t, bool vector)
{
	t_now = t;
	hrc7000_dmr_isr_timeslot(&eng, vector);
	restarted();
}

static int64_t step(void)
{
	int64_t start;
	uint8_t tc;
	restarted();
	if (hunting && air_at(t_next, &start, &tc)) {
		t_next = start + 3 * SLOT_US;
		hunting = false;
		first = true;
	}
	// Not measured: a repeater back on another timing before the receiver restarts. The slots move to its first burst, or
	// nothing is taken from it until then
	if (follows && !hunting && !tx_vector && air_at(t_next, &start, &tc) && start != t_next && air_heard(start)) {
		t_next = start + SLOT_US;
	}
	int64_t t = t_next;
	bursts();
	bool after = deframe_us >= SLOT_US + late;
	if (!after) {
		deframe(t - SLOT_US);
	}
	if (!miss) {
		tick(t + late, tx_vector);
	}
	if (after) {
		deframe(t - SLOT_US);
	}
	// A driver's transmit states after the lock wait tick on the TX vector
	bool sending = hrc7000_dmr_is_transmitting(&eng) && (REG(C7_LAYER2_TXRX_CTRL) & 0xFFu) != 0x40u;	// 0x8000: voice expected
	if (sending && !tx_vector && same_slot) {
		tick(t + (late > 5000 ? late : 5000), true);
	}
	// Lost: the chip goes on with the last slot control written (not measured; the HR_C6000 does)
	bool again = miss && tx_vector && REG(C7_LAYER2_TXRX_CTRL) == 0x80u;
	miss = false;
	late = 0;
	tx_vector = sending;
	if (eng.st.tx_bursts != tx_bursts || again) {
		tx_bursts = eng.st.tx_bursts;
		air_sent(t + SLOT_US);
		t_now = t + SLOT_US - 3000 > t_now ? t + SLOT_US - 3000 : t_now;
		hrc7000_dmr_isr_rftx(&eng);
	}
	hrc7000_dmr_poll(&eng);
	events();
	t_next = t + SLOT_US;
	return t;
}

static void start(int64_t t, int variant)
{
	static const int32_t deframes[] = { 31000, 33600, 34500, 36000, 40000 };
	memset((void *)regs, 0, sizeof(regs));
	t_now = t;
	t_next = t;
	feed = tx_vector = miss = false;
	late = 0;
	junk = 0;
	deframe_us = variant == 0 ? 29000 : deframes[variant % 5];	// 0: not measured, served before the interrupt
	same_slot = variant % 10 >= 5;
	follows = variant >= 10;
	hrc7000_attach(&dev, regs, buf);
	hrc7000_dmr_init(&eng, &dev, &ops);
	hrc7000_dmr_run(&eng);
	const dmr_config_t cfg = { .own_id = 9990001, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_set_cc_filter(&eng, 1);
	events();
	restarts = eng.st.rx_restarts;
	tx_bursts = eng.st.tx_bursts;
	hunting = true;
}

static bool key(int8_t ts)
{
	fed = 0;
	feed = hrc7000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, ts, DMR_ACCESS_IMPOLITE);
	return feed;
}

// A repeater's wake-up: one CSBK
static void wake(int8_t ts)
{
	dmr_tx_burst_t b;
	memset(&b, 0, sizeof(b));
	b.kind = DMR_BURST_CSBK;
	b.len = 10;
	feed = false;
	(void)hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, ts, DMR_ACCESS_IMPOLITE);
	(void)hrc7000_dmr_tx_queue(&eng, &b);
	hrc7000_dmr_tx_end(&eng);
}

static void unkey(void)
{
	feed = false;
	hrc7000_dmr_tx_abort(&eng);
}

static bool keyed(void) { return hrc7000_dmr_is_transmitting(&eng); }
static void retune(void) { hrc7000_dmr_rx_restart(&eng); }
static void lock(int8_t ts) { hrc7000_dmr_rx_lock_slot(&eng, ts); }

static void miss_next(int late_us)
{
	miss = late_us == 0;
	late = late_us;
}

const slot_chip_t slot_chip = { "HR_C7000", 20, start, step, retune, lock, key, wake, unkey, keyed, miss_next, 1, true, 0 };
