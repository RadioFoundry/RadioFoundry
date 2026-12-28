// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// dmrSlotTest.c's cases on the HR_C6000 / HR_C5000 slot engine. The chip runs slots of its own clock. Bench facts of
// the model (docs/spec/modem-hrc6000.md 4.2, 5.3): an HR_C6000 receiver started from FM runs up to a slot off the repeater and
// stays there, a restart takes the repeater's timing; a burst's report comes REPORT_US after its slot's end (VOICE_US for
// voice; the HR_C5000 reports none); 0x52 has a burst's TC from TC_EARLY_US before its report on (the HR_C5000: from the
// report on), and holds junk after a slot not received and with no repeater on the air. When the bursts stop, the
// HR_C6000 goes on reporting voice with no sync in every slot, its color code and TC junk, until it is restarted. The
// HR_C5000 takes a repeater's timing with its first burst, no restart needed. The HR_C6000's first burst after a restart
// reads TC 0 in either slot
#include <string.h>
#include "dmrSlotTest.h"
#include "modem/hrc_common/hrc6000_dmr.h"
#ifdef SLOT_HRC5000
#include "modem/hrc5000/hrc5000.h"
#define CFG_PAGE	0
#define REPORT_US	3850
#define VOICE_US	0	// no report
#define FALSE_REPORTS	false
#define TC_EARLY_US	0
#define FOLLOWS		true
#define FIRST_TC_0	false	// not measured
static hrc5000_t c5;
#else
#include "modem/hrc6000/hrc6000.h"
#define CFG_PAGE	4
#define REPORT_US	4300
#define VOICE_US	3400
#define FALSE_REPORTS	true
#define TC_EARLY_US	8500
#define FOLLOWS		false
#define FIRST_TC_0	true
static hrc_t c6;
#endif

#ifdef SLOT_ANY_CC
#define CC_FILTER	(-1)	// digital monitor
#else
#define CC_FILTER	1
#endif

static uint8_t rd[8][256];
static uint8_t ctl_wr;		// the last 0x41 written
static int64_t t_now, t_next;
static uint8_t ctl_next, ctl_now, ctl_ended, ctl_before;
static uint32_t restarts;
static bool hunting, rf_due, feed, miss;
static bool synced;		// a burst came since the last restart
static int8_t air_ts;		// the slot of the burst reported, 0 none
static uint8_t air_cc;		// the repeater's color code
static int late;
static int false_n;		// strict: false reports since the last burst
static int fed;
static hrc6000_dmr_t eng;

static bool transfer(void *ctx, const uint8_t *hdr, uint8_t hdr_len, const uint8_t *tx, uint8_t *rx, uint16_t len)
{
	uint8_t page = hdr[0] & 7u;
	(void)ctx;
	(void)hdr_len;
	if ((hdr[0] & 0x80u) != 0) {
		for (uint16_t i = 0; rx != NULL && i < len; i++) {
			rx[i] = rd[page][(uint8_t)(hdr[1] + i)];
		}
	} else if (page == CFG_PAGE && hdr[1] == 0x41 && len >= 1 && tx != NULL) {
		ctl_wr = tx[0];
	}
	return true;
}

static bool voice(void *ctx, bool write, uint8_t *buf, uint8_t len)
{
	(void)ctx;
	if (!write) {
		memset(buf, 0, len);
	}
	return true;
}
static void no_delay(uint32_t v) { (void)v; }
static bool rf(void *ctx, bool tx) { (void)ctx; (void)tx; return true; }
static uint32_t now(void *ctx) { (void)ctx; return (uint32_t)t_now; }
static void nop(void *ctx) { (void)ctx; }

static const hrc_bus_t bus = { transfer, no_delay, no_delay, NULL, voice };
static const hrc6000_dmr_ops_t ops = {
	.rf = rf, .now_us = now, .lock = nop, .unlock = nop, .notify = nop,
#ifdef SLOT_COMMIT
	.tx_slot_found = nop,
#endif
};

// The burst whose report comes in (t, t + a slot], and when; false: none on the air or not heard
static bool report_after(int64_t t, int64_t *at, uint8_t *tc, uint8_t *voice_nr, int64_t *burst)
{
	int64_t start;
	if (!air_at(t - REPORT_US, &start, tc)) {
		return false;
	}
	*burst = start;
	*voice_nr = air_voice(start, *tc);
	*at = start + SLOT_US + (*voice_nr > 0 ? VOICE_US : REPORT_US);
	return air_heard(start) && (*voice_nr == 0 || VOICE_US > 0);
}

// 0x52 at the tick: with no burst, the color code is junk too
static uint8_t cc_tc_reg(int64_t t)
{
	int64_t start;
	uint8_t tc;
	bool heard = air_at(t - SLOT_US - REPORT_US + TC_EARLY_US, &start, &tc) && air_heard(start);
	tc = !heard || (ctl_ended & ctl_before & 0x40u) == 0 ? (uint8_t)(slot_rand() & 1u) : tc ^ air_misread(start);
	uint8_t cc = heard ? air_cc : (uint8_t)(slot_rand() & 15u);
	return (uint8_t)(cc << 4 | tc << 2);
}

static void events(void)
{
	dmr_event_t ev;
	dmr_burst_t b;
	while (hrc6000_dmr_pop(&eng, &ev, &b)) {
		if (ev.kind == DMR_EV_BURST_RX || ev.kind == DMR_EV_ACTIVITY) {
			heard_as(ev.ts, air_ts);
		}
	}
}

static void bursts(void)
{
	while (feed && hrc6000_dmr_tx_queue_space(&eng) > 0) {
		dmr_tx_burst_t b;
		memset(&b, 0, sizeof(b));
		b.kind = fed == 0 ? DMR_BURST_VOICE_LC_HEADER : DMR_BURST_VOICE;
		b.voice_index = (uint8_t)(fed > 0 ? (fed - 1) % 6 : 0);
		b.len = fed == 0 ? 9 : 27;
		if (!hrc6000_dmr_tx_queue(&eng, &b)) {
			return;
		}
		fed++;
	}
}

static void follow_restart(void)
{
	if (eng.st.rx_restarts != restarts) {
		hunting = true;
		synced = false;
	}
	restarts = eng.st.rx_restarts;
}

// The HR_C5000's slots move to a burst with a sync as it hears its middle: the tick at its end is the first on its slots
static void follow(void)
{
	int64_t start;
	uint8_t tc;
	if (!FOLLOWS || (ctl_now & 0x40u) == 0 || !air_at(t_next, &start, &tc)) {
		return;
	}
	if (t_next - start >= SLOT_US / 2) {	// past its middle: the next one starts within half a slot
		if (air_heard(start) && air_voice(start, tc) <= 1) {
			t_next = start + SLOT_US;
		}
	} else if (air_at(start - 1, &start, &tc) && air_heard(start) && air_voice(start, tc) <= 1) {
		t_next = start + SLOT_US;
	}
}

static int64_t step(void)
{
	int64_t start, at;
	uint8_t tc, nr;
	follow_restart();
	if (slot_strict && hunting) {
		// No slot interrupt after a restart until a burst with a sync, whole since the restart, has ended (recorded:
		// 40-118 ms after a wake-up). Until then only time passes, and the board's poll
		int64_t q = t_now, lim = t_now + SLOT_US;
		while (q < lim && !(air_at(q, &start, &tc) && start >= t_now && air_heard(start) && air_voice(start, tc) <= 1)) {
			q += 1000;
		}
		if (q >= lim) {
			t_now = lim;
			hrc6000_dmr_poll(&eng);
			events();
			return t_next = t_now;
		}
		t_next = start + SLOT_US;
		hunting = false;
		ctl_now = 0x50;		// that burst is reported, also right after a transmission, whatever slot control was last
	} else if (hunting && air_at(t_next, &start, &tc)) {	// a search takes two slots, then the repeater's timing
		t_next = start + 3 * SLOT_US;
		hunting = false;
	}
	follow();
	int64_t t = t_next;
	if (rf_due) {
		t_now = t - 1500;
		hrc6000_dmr_isr_rftx(&eng);
	}
	bursts();
	t_now = t;
	rd[CFG_PAGE][0x52] = cc_tc_reg(t);
	t_now += late;
	if (!miss) {		// lost: the chip goes on with the last slot control written
		hrc6000_dmr_isr_timeslot(&eng);
	}
	miss = false;
	late = 0;
	ctl_before = ctl_ended;
	ctl_ended = ctl_now;
	ctl_now = ctl_next;
	ctl_next = ctl_wr;
	rf_due = ctl_next == 0x80u;
	if (rf_due) {
		air_sent(t + SLOT_US);
	}
	follow_restart();	// a restart at the tick: the burst that came in is dropped
	int64_t burst = 0;
	bool heard = !hunting && (ctl_ended & 0x40u) != 0 && report_after(t, &at, &tc, &nr, &burst);
	air_ts = heard ? (int8_t)(tc + 1) : 0;
	if (FOLLOWS && heard && at - t > REPORT_US) {
		heard = false;	// the tick moves to that burst first: its report comes REPORT_US after it
	}
	false_n = heard ? 0 : false_n + 1;
	if (heard || (FALSE_REPORTS && synced && !(slot_strict && false_n > 13) && (ctl_ended & 0x40u) != 0)) {
		uint8_t cc = air_cc;
		bool first = heard && !synced;
		if (heard) {
			synced = true;
			rd[CFG_PAGE][0x51] = (uint8_t)(nr == 0 ? 0x92 : nr << 4 | (nr == 1));	// idle; voice, A with a sync
		} else {
			at = t + VOICE_US;
			cc = (uint8_t)(slot_rand() & 15u);
			rd[CFG_PAGE][0x51] = (uint8_t)(slot_rand() & 0xF8u);
		}
		t_now = at > t_now ? at : t_now;
		rd[CFG_PAGE][0x82] = 0x08;
		rd[CFG_PAGE][0x5F] = 0x01;	// base station sync
		if (FIRST_TC_0 && first && (slot_strict || (ctl_before & 0x40u) != 0)) {
			tc = 0;
		} else if (!heard || (ctl_before & 0x40u) == 0) {
			tc = (uint8_t)(slot_rand() & 1u);
		} else {
			tc ^= air_misread(burst);
		}
		rd[CFG_PAGE][0x52] = (uint8_t)(cc << 4 | tc << 2);
		hrc6000_dmr_isr_sys(&eng);
		rd[CFG_PAGE][0x82] = 0;
	}
	events();
	hrc6000_dmr_poll(&eng);
	t_next = t + SLOT_US;
	return t;
}

static void start(int64_t t, int variant)
{
	memset(rd, 0, sizeof(rd));
	t_now = t;
	feed = rf_due = hunting = miss = synced = false;
	late = 0;
	ctl_wr = ctl_next = ctl_now = ctl_ended = ctl_before = 0x50;
#ifdef SLOT_HRC5000
	hrc5000_attach(&c5, &bus, false);
	hrc_t *dev = hrc5000_hrc(&c5);
#else
	hrc6000_attach(&c6, &bus);
	hrc_t *dev = &c6;
#endif
	hrc6000_dmr_init(&eng, dev, &ops);
	hrc6000_dmr_run(&eng);
	air_cc = CC_FILTER < 0 ? (uint8_t)(1u + (slot_rand() & 4u)) : 1u;	// digital monitor: another code half the time
	const dmr_config_t cfg = { .own_id = 9990001, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	hrc6000_dmr_configure(&eng, &cfg);
	hrc6000_dmr_set_cc_filter(&eng, CC_FILTER);
	events();
	restarts = eng.st.rx_restarts;
	int64_t at;
	uint8_t tc;
	(void)air_at(t, &at, &tc);
	t_next = at + 2 * SLOT_US - variant * 500;	// variant: how much too late the reports come, half ms
}

static bool key(int8_t ts)
{
	fed = 0;
	feed = hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, ts, DMR_ACCESS_IMPOLITE);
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
	if (slot_strict && hunting) {
		hunting = false;	// a transmission runs on the chip's own slots
		t_next = t_now + 3000;
	}
	(void)hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, ts, DMR_ACCESS_IMPOLITE);
	(void)hrc6000_dmr_tx_queue(&eng, &b);
	if (slot_strict) {
		(void)hrc6000_dmr_tx_queue(&eng, &b);	// the call layer sends two
	}
	hrc6000_dmr_tx_end(&eng);
}

static void unkey(void)
{
	feed = false;
	hrc6000_dmr_tx_abort(&eng);
}

static bool keyed(void) { return hrc6000_dmr_is_transmitting(&eng); }

// The next channel's repeater has another color code
static void retune(void)
{
	air_cc = (uint8_t)(air_cc % 15 + 1);
	const dmr_config_t cfg = { .own_id = 9990001, .cc = (int8_t)air_cc, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	hrc6000_dmr_configure(&eng, &cfg);
	hrc6000_dmr_set_cc_filter(&eng, CC_FILTER < 0 ? -1 : cfg.cc);
	hrc6000_dmr_rx_restart(&eng);
}

static void lock(int8_t ts) { hrc6000_dmr_rx_lock_slot(&eng, ts); }

static void miss_next(int late_us)
{
	miss = late_us == 0;
	late = late_us;
}

#ifdef SLOT_COMMIT
#define COMMIT	2
#else
#define COMMIT	0
#endif
#ifdef SLOT_HRC5000
const slot_chip_t slot_chip = { "HR_C5000", 1, start, step, retune, lock, key, wake, unkey, keyed, miss_next, COMMIT, false, 0 };
#else
const slot_chip_t slot_chip = { "HR_C6000", 60, start, step, retune, lock, key, wake, unkey, keyed, miss_next, COMMIT, false, 11 };
#endif
