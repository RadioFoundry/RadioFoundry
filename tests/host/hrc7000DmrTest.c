// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// HR_C7000 DMR engine (drivers/modem/hrc7000/hrc7000_dmr.c) on plain arrays standing in for the modem registers and
// buffers: RX_TYPE_INFO decode, send types, the receive path (events, slot numbers, voice access flag, CRC policy,
// late entry), the transmit schedule (one burst every other tick, PA one-shot, RF switch, drain, TX_DONE), polite
// access, underrun fill, abort and the stall watchdog (docs/spec/modem-hrc7000.md 2-6)
#include <stdio.h>
#include <string.h>
#include "dmr/call/dmr_lc.h"
#include "fec/crc16.h"
#include "modem/hrc7000/hrc7000_dmr.h"
#include "dmr/fec/dmrFec.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static uint32_t regs[0x600 / 4];
static uint8_t buf[0xA00];
static hrc7000_t dev;
static hrc7000_dmr_t eng;

static uint32_t now;
static int rf_on_calls, rf_off_calls, pa_arms, lock_depth, lock_max, notifies;
static bool rf_state;

#define REG(off)	regs[(off) / 4]
#define LOCAL_CC_ANY	0x100u		// LOCAL_CC cc_opt 1: every color code deframed
#define SYNC_AUTO	(1u << 12)	// RF_MODE dynamic sync threshold, off with cc_opt 1

static void op_rf(void *ctx, bool tx)
{
	if (tx) {
		rf_on_calls++;
	} else {
		rf_off_calls++;
	}
	rf_state = tx;
}
static void op_pa_arm(void *ctx) { pa_arms++; }
static uint32_t op_now(void *ctx) { return now; }
static void op_lock(void *ctx) { if (++lock_depth > lock_max) lock_max = lock_depth; }
static void op_unlock(void *ctx) { lock_depth--; }
// The chip clears SYS_INTERP_LIST when the CPU writes the bits back; an array can't, so the event hook does it
static void op_notify(void *ctx) { notifies++; REG(C7_SYS_INTERP_LIST) = 0; }

static const hrc7000_dmr_ops_t ops = {
	.rf = op_rf, .pa_arm = op_pa_arm, .now_us = op_now, .lock = op_lock, .unlock = op_unlock, .notify = op_notify,
};

// RX_TYPE_INFO: voice burst number vb (1..6, 0 none), data type, CC, sync family index (0 MS, 1 BS, 2 TS1, 3 TS2),
// sync type (2 = data / voice sync), chip slot, TC
static uint32_t rti(uint8_t vb, uint8_t dt, uint8_t cc, uint8_t fam, uint8_t chip_slot, uint8_t tc)
{
	return (uint32_t)vb << 12 | (uint32_t)dt << 8 | (uint32_t)cc << 4 | (uint32_t)fam << 2 | 2u |
	       (uint32_t)chip_slot << 19 | (uint32_t)tc << 22;
}

static void setup(void)
{
	memset(regs, 0, sizeof regs);
	memset(buf, 0, sizeof buf);
	now = 1000000;
	rf_on_calls = rf_off_calls = pa_arms = lock_depth = lock_max = notifies = 0;
	rf_state = false;
	hrc7000_attach(&dev, regs, buf);
	hrc7000_dmr_init(&eng, &dev, &ops);
}

static int drain(dmr_event_t *evs, dmr_burst_t *bursts, int max)
{
	int n = 0;
	dmr_event_t ev;
	dmr_burst_t b;
	while (hrc7000_dmr_pop(&eng, &ev, &b)) {
		if (n < max) {
			evs[n] = ev;
			bursts[n] = b;
			n++;
		}
	}
	return n;
}

// Events of one kind left in the queue (the queue is emptied)
static int count_kind(uint8_t kind, dmr_burst_t *last)
{
	dmr_event_t evs[32];
	static dmr_burst_t bs[32];
	int n = drain(evs, bs, 32), c = 0;
	for (int i = 0; i < n; i++) {
		if (evs[i].kind == kind) {
			c++;
			if (last != NULL) {
				*last = bs[i];
			}
		}
	}
	return c;
}

static void deframe(uint32_t info)
{
	REG(C7_RX_TYPE_INFO) = info;
	REG(C7_SYS_INTERP_LIST) = 1u << 3;
	hrc7000_dmr_isr_sys(&eng);
	REG(C7_SYS_INTERP_LIST) = 0;
}

static void tick(bool tx_vector)
{
	now += 30000;
	hrc7000_dmr_isr_timeslot(&eng, tx_vector);
}

static void test_pure(void)
{
	CHECK(hrc7000_mod_dc(0) == 381);
	CHECK(hrc7000_mod_dc(128) == 512);
	CHECK(hrc7000_mod_dc(255) == 641);
	CHECK(hrc7000_sig_center_dc(128) == 0x80800000u);
	CHECK(hrc7000_sig_center_dc(0) == (381u & 0xFF) * 0x0101u);
	CHECK(hrc7000_mod_bias_dc(128, 45) == (512u << 16 | 45u));
	CHECK(hrc7000_mod_bias_dc(255, 0x4D4D) == (641u << 16 | 0x4D4Du));
	// The DB25-D owner's page: TX center 106 = 1.577 V = 489 (0x1E9), modulation balance 0x21 at the test frequency: the two
	// words the stock firmware writes at every receive set-up (hardware-db25d.md 4.6)
	CHECK(hrc7000_mod_dc(106) == 489);
	CHECK(hrc7000_sig_center_dc(106) == 0x6A6AE9E9u);
	CHECK(hrc7000_mod_bias_dc(106, 0x21) == 0x01E90021u);
	hrc7000_rx_status_t s;
	hrc7000_dmr_decode(rti(2, 0, 5, 0, 1, 0), &s);
	CHECK(s.kind == DMR_BURST_VOICE && s.voice_index == 1 && s.cc == 5 && s.sync == DMR_SYNC_MS && s.chip_slot == 1 && s.crc_ok);
	hrc7000_dmr_decode(rti(2, 0, 5, 0, 1, 0) | (1u << 28), &s);	// QR error in the EMB
	CHECK(s.kind == DMR_BURST_VOICE && !s.crc_ok);
	hrc7000_dmr_decode(rti(1, 0, 5, 0, 0, 0) | (1u << 28), &s);	// burst A has no EMB to check
	CHECK(s.crc_ok);
	hrc7000_dmr_decode(rti(0, DMR_BURST_VOICE_LC_HEADER, 1, 1, 0, 1), &s);
	CHECK(s.kind == DMR_BURST_VOICE_LC_HEADER && s.sync == DMR_SYNC_BS && s.tc == 1 && s.crc_ok);
	hrc7000_dmr_decode(rti(0, DMR_BURST_VOICE_LC_HEADER, 1, 1, 0, 1) | (1u << 25), &s);	// RS error
	CHECK(!s.crc_ok);
	hrc7000_dmr_decode(rti(0, DMR_BURST_CSBK, 1, 2, 0, 0) | (1u << 26), &s);		// CRC-16 error
	CHECK(s.kind == DMR_BURST_CSBK && s.sync == DMR_SYNC_TS1 && !s.crc_ok);
	hrc7000_dmr_decode((rti(0, DMR_BURST_CSBK, 1, 0, 0, 0) & ~3u) | 1u, &s);		// RC sync: unusable
	CHECK(s.kind == HRC7000_KIND_NONE);
	hrc7000_dmr_decode(rti(0, 0xB, 1, 0, 0, 0), &s);					// reserved type
	CHECK(s.kind == HRC7000_KIND_NONE);

	// 0x08 + (n << 4) + LCSS (2.6). The user guide's example gives F as 0x50; the formula gives 0x58 (open item)
	static const uint8_t voice_types[6] = { 0x08, 0x19, 0x2B, 0x3B, 0x4A, 0x58 };
	for (uint8_t i = 0; i < 6; i++) {
		CHECK(hrc7000_dmr_send_type(DMR_BURST_VOICE, i, true) == voice_types[i]);
		CHECK(hrc7000_dmr_send_type(DMR_BURST_VOICE, i, false) == (uint32_t)(0x08 | i << 4));
	}
	CHECK(hrc7000_dmr_send_type(DMR_BURST_VOICE_LC_HEADER, 0, true) == 0x10);
	CHECK(hrc7000_dmr_send_type(DMR_BURST_TERMINATOR_LC, 0, true) == 0x20);
	CHECK(hrc7000_dmr_send_type(DMR_BURST_CSBK, 0, false) == 0x30);
	CHECK(hrc7000_dmr_payload_len(DMR_BURST_VOICE) == 27 && hrc7000_dmr_payload_len(DMR_BURST_RATE_34_DATA) == 18 &&
	      hrc7000_dmr_payload_len(DMR_BURST_RATE_1_DATA) == 24 && hrc7000_dmr_payload_len(DMR_BURST_CSBK) == 12);
	const uint8_t lc[9] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x01 };
	CHECK(hrc7000_dmr_emb_checksum(lc) == 10);
	const uint8_t lc2[9] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
	CHECK(hrc7000_dmr_emb_checksum(lc2) == (9 * 255) % 31);
}

static void test_rx(void)
{
	setup();
	hrc7000_dmr_run(&eng);
	CHECK(lock_depth == 0 && lock_max == 1);
	CHECK(REG(C7_LAYER2_CONTROL) == 0xC0 && REG(C7_LAYER2_SLOTON) == 0x05 && REG(C7_LAYER2_TXRX_CTRL) == 0x40);
	CHECK(REG(C7_VOICE_EMB_CTRL) == 0x02 && REG(C7_LOCAL_CC) == (LOCAL_CC_ANY | 1u));
	const dmr_config_t cfg = { .own_id = 1234, .cc = 3, .access = DMR_ACCESS_POLITE_CC, .repeater = false };
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_set_cc_filter(&eng, cfg.cc);
	CHECK(REG(C7_LOCAL_CC) == 3 && (REG(C7_RF_MODE) & SYNC_AUTO));

	// A voice LC header from the RX RAM, MS sync, chip slot 1: TS label 2
	for (int i = 0; i < 12; i++) {
		buf[C7_RX_RAM + i] = (uint8_t)(0x10 + i);
	}
	tick(false);
	deframe(rti(0, DMR_BURST_VOICE_LC_HEADER, 3, 0, 1, 0));
	dmr_burst_t b;
	CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1);
	CHECK(b.kind == DMR_BURST_VOICE_LC_HEADER && b.lc_valid && b.lc[0] == 0x10 && b.lc[8] == 0x18 && b.len == 12);
	CHECK(b.cc == 3 && b.ts == 2 && b.crc_ok && b.in_step);
	CHECK(eng.st.rx_lc_header == 1);

	// Voice A on chip slot 1: the next decision for chip slot 1 gets the voice access flag
	for (int i = 0; i < 27; i++) {
		buf[C7_VOICE_RAM + i] = (uint8_t)i;
	}
	deframe(rti(1, 0, 3, 0, 1, 0));
	CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1);
	CHECK(b.kind == DMR_BURST_VOICE && b.voice_index == 0 && b.len == 27 && b.payload[26] == 26);
	// The flag goes on the slot LAYER2_STATUS b30 shows at the interrupt (HRC7000_RX_NEXT_SLOT_XOR 0, every HR_C7000
	// radio measured). The old default 1 put it on the other slot: one radio played silence (2026-10-22)
	REG(C7_LAYER2_STATUS) = 1u << 30;
	tick(false);
	CHECK(REG(C7_LAYER2_TXRX_CTRL) == 0x8040);
	REG(C7_LAYER2_STATUS) = 0;
	tick(false);
	CHECK(REG(C7_LAYER2_TXRX_CTRL) == 0x40);
	count_kind(DMR_EV_SLOT_TICK, NULL);

	// Late entry: the embedded LC from the RX RAM goes out with the next voice burst
	for (int i = 0; i < 9; i++) {
		buf[C7_RX_RAM + i] = (uint8_t)(0xA0 + i);
	}
	REG(C7_RX_TYPE_INFO) = rti(6, 0, 3, 0, 1, 0);
	REG(C7_SYS_INTERP_LIST) = (1u << 2) | (1u << 3);
	hrc7000_dmr_isr_sys(&eng);
	REG(C7_SYS_INTERP_LIST) = 0;
	CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1);
	CHECK(b.kind == DMR_BURST_VOICE && b.voice_index == 5 && b.lc_valid && b.lc[0] == 0xA0 && b.lc[8] == 0xA8);
	CHECK(eng.st.late_entry == 1);

	// A voice LC header with a bad RS goes up flagged, its LC not valid and no call started on its slot; a voice burst
	// with a bad EMB is delivered, flagged
	uint8_t slots = eng.voice_slots;
	uint32_t crc_errs = eng.st.rx_crc_err, lc_headers = eng.st.rx_lc_header;
	deframe(rti(0, DMR_BURST_VOICE_LC_HEADER, 3, 0, 0, 0) | (1u << 25));
	CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && !b.crc_ok && !b.lc_valid && eng.st.rx_crc_err == ++crc_errs);
	CHECK(eng.voice_slots == slots && eng.st.rx_lc_header == lc_headers);
	deframe(rti(3, 0, 3, 0, 1, 0) | (1u << 28));
	CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && !b.crc_ok && eng.st.rx_crc_err == crc_errs + 1);

	// Simplex: a BS burst's TC is no slot number until the TC lock (no CACH on air, issue 928)
	deframe(rti(0, DMR_BURST_IDLE, 3, 1, 0, 1));
	CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && b.ts == 0 && b.sync == DMR_SYNC_BS);
	CHECK(eng.tc_slot[0] == 0 && eng.tc_slot[1] == 0);
	// Repeater: BS sync with TC teaches the chip slots their TS numbers
	eng.cfg.repeater = true;
	deframe(rti(0, DMR_BURST_IDLE, 3, 1, 0, 1));
	CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && b.ts == 2 && b.sync == DMR_SYNC_BS);
	eng.cfg.repeater = false;
	deframe(rti(0, DMR_BURST_IDLE, 3, 0, 1, 0));	// MS sync on the other chip slot: TS 1 learned
	CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && b.ts == 1);
	// TDMA direct mode sync names the slot too, and the voice after it on the same chip slot keeps that number (an SFR
	// user tells the talker's copy from the repeat on bursts B-F, which carry no sync)
	deframe(rti(1, 0, 3, 3, 0, 0));			// voice A, TS2 sync, chip slot 0
	CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && b.ts == 2 && b.sync == DMR_SYNC_TS2);
	deframe(rti(2, 0, 3, 0, 0, 0));			// voice B, no sync of its own
	CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && b.ts == 2);
	deframe(rti(0, DMR_BURST_IDLE, 3, 0, 1, 0));	// the other chip slot: TS 1
	CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && b.ts == 1);
	// Slot lock
	hrc7000_dmr_rx_lock_slot(&eng, 2);
	deframe(rti(0, DMR_BURST_IDLE, 3, 0, 1, 0));
	CHECK(count_kind(DMR_EV_BURST_RX, NULL) == 0);
	hrc7000_dmr_rx_lock_slot(&eng, 0);

	// Voice lost after about 390 ms without voice on the call's slot
	deframe(rti(2, 0, 3, 0, 1, 0));
	count_kind(DMR_EV_BURST_RX, NULL);
	for (int i = 0; i < 15; i++) {
		tick(false);
	}
	CHECK(count_kind(DMR_EV_VOICE_LOST, NULL) == 1);
	// RC / no type bursts are counted and dropped; TX vector ticks are ignored while receiving
	deframe((rti(0, 0, 3, 0, 0, 0) & ~3u) | 1u);
	CHECK(count_kind(DMR_EV_BURST_RX, NULL) == 0 && eng.st.rx_unusable >= 1);
	uint32_t t = eng.tick;
	tick(true);
	CHECK(eng.tick == t);
}

// An SFR user hears every call twice: the talker's copy on one chip slot, the repeat three slots (90 ms) later on the
// other. The chip writes the voice RAM only for a slot decided with the voice-access flag, else the burst reads the
// bytes of the last one decoded. Each burst here carries its own payload when the chip decodes it: every voice burst
// of both copies must come out with its own bytes (the flag once followed the last voice burst, so it was always on
// the other slot and the listener played one burst over and over, 2026-10-20)
static void test_rx_sfr_both_copies(void)
{
	setup();
	const dmr_config_t cfg = { .own_id = 1234, .cc = 2, .access = DMR_ACCESS_POLITE_CC, .repeater = false };
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_set_cc_filter(&eng, cfg.cc);
	hrc7000_dmr_run(&eng);
	count_kind(DMR_EV_SLOT_TICK, NULL);

	enum { BURSTS = 3 + 12 };	// 3 headers, two superframes
	unsigned fresh = 0, stale = 0, voice = 0;

	for (int n = 0; n < 2 * BURSTS + 3; n++) {
		uint8_t cs = (uint8_t)(n & 1);

		// The interrupt decides the slot LAYER2_STATUS b30 shows (gotchas 14.16): chip slot cs comes next
		REG(C7_LAYER2_STATUS) = (uint32_t)cs << 30;
		tick(false);
		bool flag = REG(C7_LAYER2_TXRX_CTRL) == 0x8040;
		int k = cs == 0 ? n / 2 : (n - 3) / 2;	// direct copy on chip slot 0, the repeat on chip slot 1

		if (k < 0 || (cs == 1 && n < 3) || k >= BURSTS) {
			count_kind(DMR_EV_SLOT_TICK, NULL);
			continue;
		}
		uint8_t fam = cs == 0 ? 2 : 3;	// TS1 sync on the talker's copy, TS2 on the repeat
		if (k < 3) {
			deframe(rti(0, DMR_BURST_VOICE_LC_HEADER, 2, fam, cs, 0));
			count_kind(DMR_EV_BURST_RX, NULL);
			continue;
		}
		int v = (k - 3) % 6;
		uint8_t mark = (uint8_t)(0x40 + (k - 3) * 2 + cs);	// burst and copy

		if (flag) {
			memset(&buf[C7_VOICE_RAM], mark, 27);
		}
		deframe(rti((uint8_t)(v + 1), 0, 2, v == 0 ? fam : 0, cs, 0));
		dmr_burst_t b;

		CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && b.kind == DMR_BURST_VOICE && b.voice_index == v);
		CHECK(b.ts == (cs == 0 ? 1 : 2));
		voice++;
		if (b.payload[0] == mark && b.payload[26] == mark) {
			fresh++;
		} else {
			stale++;
		}
	}
	CHECK(voice == 24 && fresh == 24 && stale == 0);
	// One copy ends with its terminator: its slot loses the flag, the other keeps it
	REG(C7_LAYER2_STATUS) = 0;
	tick(false);
	deframe(rti(0, DMR_BURST_TERMINATOR_LC, 2, 2, 0, 0));
	count_kind(DMR_EV_BURST_RX, NULL);
	REG(C7_LAYER2_STATUS) = 1u << 30;
	tick(false);
	CHECK(REG(C7_LAYER2_TXRX_CTRL) == 0x8040);	// chip slot 1, the repeat still running
	REG(C7_LAYER2_STATUS) = 0;
	tick(false);
	CHECK(REG(C7_LAYER2_TXRX_CTRL) == 0x40);	// chip slot 0, the talker's copy over
	// And with nothing more, the repeat's slot loses it too after the voice-lost time
	for (int i = 0; i < 16; i++) {
		REG(C7_LAYER2_STATUS) = (uint32_t)(i & 1) << 30;
		tick(false);
	}
	CHECK(REG(C7_LAYER2_TXRX_CTRL) == 0x40);
}

// The receiver drops its slot timing when it stops giving bursts: at the end of a reception and when the chip keeps
// the timing of a sender that left, reporting only unusable slots (bench: no later call was taken)
static void test_rx_resync(void)
{
	setup();
	const dmr_config_t cfg = { .own_id = 1234, .cc = 2, .access = DMR_ACCESS_POLITE_CC, .repeater = false };
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_set_cc_filter(&eng, cfg.cc);
	hrc7000_dmr_run(&eng);
	uint32_t rs = eng.st.rx_restarts;

	// A call: no restart while bursts come in, one about 390 ms after the last
	for (int i = 0; i < 40; i++) {
		tick(false);
		deframe(rti((uint8_t)(i % 6 + 1), 0, 2, 0, 0, 0));
	}
	CHECK(eng.st.rx_restarts == rs);
	for (int i = 0; i < 13; i++) {
		tick(false);
	}
	CHECK(eng.st.rx_restarts == rs && eng.st.rx_lost == 0);
	tick(false);
	CHECK(eng.st.rx_restarts == rs + 1 && eng.st.rx_lost == 1 && !eng.rx_any);
	CHECK(REG(C7_LAYER2_SLOTON) == 0x05 && REG(C7_LAYER2_CONTROL) == 0xC0);

	// Stale timing: ticks and unusable bursts only, a restart every 600 ms
	for (int i = 0; i < 20; i++) {
		tick(false);
		deframe((rti(0, 0, 2, 0, 0, 0) & ~3u) | 1u);
	}
	CHECK(eng.st.rx_stale == 0);
	tick(false);
	CHECK(eng.st.rx_stale == 1 && eng.st.rx_restarts == rs + 2);
	for (int i = 0; i < 21; i++) {
		tick(false);
	}
	CHECK(eng.st.rx_stale == 2);

	// A new call is taken and holds the receiver
	for (int i = 0; i < 30; i++) {
		tick(false);
		deframe(rti((uint8_t)(i % 6 + 1), 0, 2, 0, 0, 0));
	}
	CHECK(eng.st.rx_stale == 2 && eng.st.rx_lost == 1);

	// A restart after a transmission starts the count again (no restart at the first tick after it)
	count_kind(0xFF, NULL);
	for (int i = 0; i < 14; i++) {
		tick(false);
	}
	CHECK(eng.st.rx_lost == 2);
	hrc7000_dmr_rx_restart(&eng);
	tick(false);
	CHECK(eng.st.rx_stale == 2);
	count_kind(0xFF, NULL);

	// A long silence after a restart (no slot interrupts), then a call: its first interrupts don't restart the
	// receiver, the 600 ms count starts with them
	hrc7000_dmr_rx_restart(&eng);
	rs = eng.st.rx_restarts;
	now += 2000000u;
	hrc7000_dmr_poll(&eng);
	tick(false);
	CHECK(eng.st.rx_restarts == rs);
	deframe(rti(1, 0, 2, 0, 0, 0));
	tick(false);
	CHECK(eng.st.rx_restarts == rs && eng.st.rx_stale == 2);
	count_kind(0xFF, NULL);
}

// A voice call that stops without a terminator: the restart after it resets the protocol layer, once. A call that ended
// with one, or no call, doesn't
static void test_rx_call_left_open(void)
{
	setup();
	const dmr_config_t cfg = { .own_id = 1234, .cc = 2, .access = DMR_ACCESS_POLITE_CC, .repeater = false };
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_set_cc_filter(&eng, cfg.cc);
	REG(C7_SYS_SOFT_RSTN) = 0x190;
	hrc7000_dmr_run(&eng);
	CHECK(eng.st.rx_call_resets == 0);
	static const struct { uint8_t bursts; bool numbered, end, crc; uint8_t end_slot; uint32_t resets; } t[] = {
		{ 12, true, false, false, 0, 1 },	// faded
		{ 12, true, true, true, 0, 0 },		// ended
		{ 12, true, true, false, 0, 1 },	// a terminator with a bad CRC
		{ 12, true, true, true, 1, 1 },		// the other slot's terminator
		{ 1, false, false, false, 0, 1 },	// a burst A alone, not numbered yet (joined late)
		{ 0, false, true, true, 0, 0 },		// a terminator alone
	};
	for (unsigned k = 0; k < sizeof t / sizeof t[0]; k++) {
		uint32_t was = eng.st.rx_call_resets;
		for (int i = 0; i < t[k].bursts; i++) {
			tick(false);
			uint32_t info = rti(t[k].numbered ? (uint8_t)(i % 6 + 1) : 0, 0, 2, 0, 0, 0);
			deframe(t[k].numbered ? info : (info & ~3u) | 1u);
		}
		if (t[k].end) {
			tick(false);
			deframe(rti(0, 2, 2, 0, t[k].end_slot, 0) | (t[k].crc ? 0u : 1u << 25));
		}
		CHECK(eng.st.rx_call_resets == was);	// not while the call may go on
		uint32_t restarts = eng.st.rx_restarts;
		for (int i = 0; i < 22; i++) {
			tick(false);
		}
		CHECK(eng.st.rx_restarts > restarts);
		CHECK(eng.st.rx_call_resets == was + t[k].resets);
		CHECK(REG(C7_SYS_SOFT_RSTN) == 0x190 && REG(C7_WORK_MODE) == C7_WORK_MODE_DMR);
		CHECK(REG(C7_LAYER2_SLOTON) == 0x05 && REG(C7_LAYER2_TXRX_CTRL) != 0);
		count_kind(0xFF, NULL);
	}
}

static void test_cc_any(void)
{
	// No filter: cc_opt 1 deframes every code, with the fixed sync threshold. Nothing steps through the codes
	setup();
	REG(C7_RF_MODE) = 0x03269860u;
	hrc7000_dmr_run(&eng);
	CHECK(REG(C7_LOCAL_CC) == (LOCAL_CC_ANY | 1u) && REG(C7_RF_MODE) == (0x03269860u & ~SYNC_AUTO));
	for (int i = 0; i < 300; i++) {
		tick(false);
	}
	CHECK(REG(C7_LOCAL_CC) == (LOCAL_CC_ANY | 1u));
	count_kind(0xFF, NULL);
	tick(false);
	deframe(rti(0, DMR_BURST_IDLE, 9, 0, 0, 0));
	dmr_burst_t b;
	CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && b.cc == 9);
	// The end of that reception restarts the receiver, as with a filter (5.2)
	uint32_t lost = eng.st.rx_lost;
	for (int i = 0; i < 20; i++) {
		tick(false);
	}
	CHECK(eng.st.rx_lost == lost + 1 && REG(C7_LOCAL_CC) == (LOCAL_CC_ANY | 1u));
	count_kind(0xFF, NULL);

	// A filter: only its code, dynamic threshold back. Off again: no restart, a call on that code goes on
	hrc7000_dmr_set_cc_filter(&eng, 7);
	CHECK(REG(C7_LOCAL_CC) == 7 && REG(C7_RF_MODE) == 0x03269860u);
	for (int i = 0; i < 300; i++) {
		tick(false);
	}
	CHECK(REG(C7_LOCAL_CC) == 7);
	uint32_t rs = eng.st.rx_restarts;
	hrc7000_dmr_set_cc_filter(&eng, -1);
	CHECK(REG(C7_LOCAL_CC) == (LOCAL_CC_ANY | 7u) && !(REG(C7_RF_MODE) & SYNC_AUTO) && eng.st.rx_restarts == rs);
	hrc7000_dmr_set_cc_filter(&eng, 7);
	CHECK(REG(C7_LOCAL_CC) == 7 && (REG(C7_RF_MODE) & SYNC_AUTO) && eng.st.rx_restarts == rs);
	count_kind(0xFF, NULL);
}

static dmr_tx_burst_t voice(uint8_t idx, uint8_t fill)
{
	dmr_tx_burst_t b = { .kind = DMR_BURST_VOICE, .voice_index = idx, .len = 27 };
	memset(b.payload, fill, 27);
	return b;
}

// While an SFR transmits on TS2, the chip can lose burst A's sync on TS1, report it as F, then report B-F as
// sync-less EMB-only bursts. Their voice RAM is fresh until the caller leaves; after that it repeats the last burst.
static void test_keyed_voice_status(void)
{
	setup();
	const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_IMPOLITE };
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_run(&eng);
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 2, DMR_ACCESS_IMPOLITE));
	dmr_tx_burst_t out = voice(0, 0x11);
	CHECK(hrc7000_dmr_tx_queue(&eng, &out));
	hrc7000_dmr_tx_listen(&eng);
	tick(true);
	tick(true);
	deframe(rti(0, DMR_BURST_VOICE_LC_HEADER, 1, 2, 0, 0));
	CHECK(count_kind(DMR_EV_BURST_RX, NULL) == 1);

	for (uint8_t n = 0; n < 12; n++) {
		uint8_t index = (uint8_t)(n % 6u);
		uint8_t mark = (uint8_t)(0x40u + n);
		uint32_t info;

		tick(true);
		tick(true);
		memset(&buf[C7_VOICE_RAM], mark, DMR_VOICE_BYTES);
		if (n < 6) {
			info = rti((uint8_t)(index + 1u), 0, 1, index == 0 ? 2 : 0, 0, 0);
		} else if (index == 0) {
			info = rti(6, 0, 5, 2, 0, 0); // fresh A with F's stale number and color code
		} else {
			info = rti(0, 0, index & 1u ? 2 : 1, 2, 0, 0) & ~3u; // no number or sync type
		}
		deframe(info);
		dmr_burst_t b;
		CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && b.kind == DMR_BURST_VOICE &&
		      b.voice_index == index && b.payload[0] == mark && b.payload[26] == mark);
	}

	uint32_t voice_tick = eng.voice_tick;
	for (int i = 0; i < 6; i++) {
		tick(true);
		tick(true);
		memset(&buf[C7_VOICE_RAM], 0x4B, DMR_VOICE_BYTES);
		deframe(rti(0, 0, 1, 2, 0, 0) & ~3u); // stale voice RAM: still the last fresh F
		CHECK(count_kind(DMR_EV_BURST_RX, NULL) == 0);
	}
	CHECK(eng.voice_tick == voice_tick);
}

// Voice heard while we send, from a call whose burst A the chip lost: the unnumbered B starts the count as A. The next A
// the chip finds by its sync puts the count right, on an encrypted call the positions the keystream needs. A burst lost
// later doesn't move it, and an A's number left over on the B after it doesn't either
static void test_keyed_voice_number_restarts(void)
{
	setup();
	const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_IMPOLITE };
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_run(&eng);
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 2, DMR_ACCESS_IMPOLITE));
	dmr_tx_burst_t out = voice(0, 0x11);
	CHECK(hrc7000_dmr_tx_queue(&eng, &out));
	hrc7000_dmr_tx_listen(&eng);
	tick(true);
	tick(true);
	deframe(rti(0, DMR_BURST_VOICE_LC_HEADER, 1, 2, 0, 0));
	CHECK(count_kind(DMR_EV_BURST_RX, NULL) == 1);
	tick(true);
	tick(true);	// burst A: no report
	for (uint8_t n = 1; n < 24; n++) {
		uint8_t index = (uint8_t)(n % 6u), want = n < 6 ? (uint8_t)(index - 1u) : index;
		dmr_burst_t b;

		tick(true);
		tick(true);
		if (n == 15 || n == 16) {	// D and E lost
			continue;
		}
		memset(&buf[C7_VOICE_RAM], 0x40 + n, DMR_VOICE_BYTES);
		deframe(index == 0 ? rti(1, 0, 1, 2, 0, 0) - 1u :	// found by its voice sync (1)
			rti(n == 13 || n == 14 ? 1 : 0, 0, 1, 2, 0, 0) & ~3u);	// 13, 14: B and C with A's number
		CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && b.kind == DMR_BURST_VOICE && b.payload[0] == 0x40 + n);
		CHECK(b.voice_index == want);
	}
}

// A voice burst reported as a PI header with a bad CRC while we send: the count goes on
static void test_keyed_voice_misread_pi(void)
{
	setup();
	const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_IMPOLITE };
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_run(&eng);
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 2, DMR_ACCESS_IMPOLITE));
	dmr_tx_burst_t out = voice(0, 0x11);
	CHECK(hrc7000_dmr_tx_queue(&eng, &out));
	hrc7000_dmr_tx_listen(&eng);
	tick(true);
	tick(true);
	deframe(rti(0, DMR_BURST_VOICE_LC_HEADER, 1, 2, 0, 0));
	CHECK(count_kind(DMR_EV_BURST_RX, NULL) == 1);
	for (uint8_t n = 0; n < 6; n++) {
		dmr_burst_t b;

		tick(true);
		tick(true);
		memset(&buf[C7_VOICE_RAM], 0x40 + n, DMR_VOICE_BYTES);
		deframe(n == 0 ? rti(1, 0, 1, 2, 0, 0) - 1u : n == 2 ? rti(0, DMR_BURST_PI_HEADER, 1, 2, 0, 0) | (1u << 26) :
			rti(0, 0, 1, 2, 0, 0) & ~3u);
		CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1);
		CHECK(b.kind == (n == 2 ? DMR_BURST_PI_HEADER : DMR_BURST_VOICE) && (n == 2 || b.voice_index == n));
	}
}

static void put_pi_header(void)
{
	uint8_t pi[12] = { 0x25, 0x10, 0xA5, 1, 2, 3, 4, 0, 0, 9 };
	uint16_t crc = fec_crc_ccitt(pi, 10) ^ DMR_CRC_MASK_PI;

	pi[10] = (uint8_t)(crc >> 8);
	pi[11] = (uint8_t)crc;
	memcpy(&buf[C7_RX_RAM], pi, sizeof pi);
}

// A PI header heard while we send, good by its own CRC, opens the slot for the call's voice whatever the chip says of it
static void test_keyed_pi_good(void)
{
	setup();
	const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_IMPOLITE };
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_run(&eng);
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 2, DMR_ACCESS_IMPOLITE));
	dmr_tx_burst_t out = voice(0, 0x11);
	CHECK(hrc7000_dmr_tx_queue(&eng, &out));
	hrc7000_dmr_tx_listen(&eng);
	tick(true);
	tick(true);
	for (int bad = 1; bad >= 0; bad--) {
		put_pi_header();
		buf[C7_RX_RAM + 4] ^= (uint8_t)bad;
		deframe(rti(0, DMR_BURST_PI_HEADER, 1, 2, 0, 0) | (1u << 26));
		CHECK(eng.listen_voice == (bad == 0));
	}
}

static void test_tx_color_code(void)
{
	setup();
	const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_IMPOLITE };
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_set_cc_filter(&eng, cfg.cc);
	hrc7000_dmr_run(&eng);
	hrc7000_dmr_set_cc_filter(&eng, 5);
	hrc7000_dmr_set_cc_filter(&eng, -1);
	CHECK(REG(C7_LOCAL_CC) == (LOCAL_CC_ANY | 5u));
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	dmr_tx_burst_t h = { .kind = DMR_BURST_VOICE_LC_HEADER, .len = 9 };
	dmr_tx_burst_t a = voice(0, 0x11);
	CHECK(hrc7000_dmr_tx_queue(&eng, &h) && hrc7000_dmr_tx_queue(&eng, &a));
	for (int i = 0; i < 68; i++) {
		tick(false);	// a receive interrupt must not change CC during TX
		tick(true);
		if (REG(C7_LAYER2_TXRX_CTRL) == 0x80) {
			CHECK((REG(C7_LOCAL_CC) & 0xFu) == 1);
		}
		count_kind(0xFF, NULL);
	}
	dmr_tx_burst_t term = { .kind = DMR_BURST_TERMINATOR_LC, .len = 9 };
	CHECK(hrc7000_dmr_tx_queue(&eng, &term));
	hrc7000_dmr_tx_end(&eng);
	tick(true);
	CHECK(REG(C7_LAYER2_SEND_TYPE) == 0x20 && (REG(C7_LOCAL_CC) & 0xFu) == 1);
	for (int i = 0; i < 3; i++) {
		tick(true);
	}
	CHECK(!hrc7000_dmr_is_transmitting(&eng));
	CHECK(eng.cc_filter == -1 && REG(C7_LOCAL_CC) == (LOCAL_CC_ANY | 5u));
}

static void test_cc_restore(void)
{
	for (int end = 0; end < 4; end++) {
		setup();
		const dmr_config_t cfg = { .cc = 1 };
		hrc7000_dmr_configure(&eng, &cfg);
		hrc7000_dmr_set_cc_filter(&eng, cfg.cc);
		hrc7000_dmr_run(&eng);
		hrc7000_dmr_set_cc_filter(&eng, 5);
		hrc7000_dmr_set_cc_filter(&eng, -1);
		CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
		CHECK((REG(C7_LOCAL_CC) & 0xFu) == 1);
		// A new receive filter takes effect after TX; it never changes the current transmission's CC.
		if (end == 0)
			hrc7000_dmr_set_cc_filter(&eng, 7);
		CHECK((REG(C7_LOCAL_CC) & 0xFu) == 1);
		if (end == 0) {
			hrc7000_dmr_tx_end(&eng);	// no queued bursts
		} else if (end == 1) {
			hrc7000_dmr_tx_abort(&eng);
			tick(true);
		} else if (end == 2) {
			now += 250000;
			hrc7000_dmr_poll(&eng);
		} else {
			hrc7000_dmr_halt(&eng);
			hrc7000_dmr_run(&eng);
		}
		CHECK(!hrc7000_dmr_is_transmitting(&eng));
		CHECK(REG(C7_LOCAL_CC) == (end == 0 ? 7u : LOCAL_CC_ANY | 5u));
		CHECK(eng.cc_filter == (end == 0 ? 7 : -1));
		hrc7000_dmr_rx_restart(&eng);
		CHECK(REG(C7_LOCAL_CC) == (end == 0 ? 7u : LOCAL_CC_ANY | 5u));
		deframe(rti(0, DMR_BURST_IDLE, end == 0 ? 7 : 5, 0, 0, 0));
		dmr_burst_t b;
		CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && b.cc == (end == 0 ? 7 : 5));
	}

	// An aligned start still runs receive ticks while waiting for TC: they never change its code.
	setup();
	const dmr_config_t cfg = { .cc = 1, .repeater = true };
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_set_cc_filter(&eng, cfg.cc);
	hrc7000_dmr_run(&eng);
	hrc7000_dmr_set_cc_filter(&eng, -1);
	deframe(rti(0, DMR_BURST_IDLE, 1, 1, 0, 0));
	for (int i = 0; i < 166; i++) {
		tick(false);
		count_kind(0xFF, NULL);
	}
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_IMPOLITE));
	for (int i = 0; i < 4; i++) {
		tick(false);
		CHECK((REG(C7_LOCAL_CC) & 0xFu) == 1);
	}
	hrc7000_dmr_tx_abort(&eng);
	tick(false);
	CHECK(!hrc7000_dmr_is_transmitting(&eng));
}

// Voice burst F's embedded field, always from the TX RAM: a null message from key-up, the call's ALG and key ID once
// its PI header is sent, and a null message again with the next LC header
static void test_tx_burst_f(void)
{
	static const uint8_t field[4] = { 0x44, 0x42, 0x88, 0x81 }, null_f[4];	// ALG 0x25, key ID 1, as measured on air
	const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = false };
	const dmr_tx_burst_t h = { .kind = DMR_BURST_VOICE_LC_HEADER, .len = 12 };
	const dmr_tx_burst_t p = { .kind = DMR_BURST_PI_HEADER, .len = 12, .payload = { 0x25, 0x10, 1 } };
	const uint8_t *f = &buf[C7_TX_RAM + 0x29];

	setup();
	hrc7000_dmr_run(&eng);
	hrc7000_dmr_configure(&eng, &cfg);
	tick(false);
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	CHECK(REG(C7_VOICE_EMB_CTRL) == 0x00 && memcmp(f, null_f, 4) == 0);

	// The PI header names the key, and the voice after it doesn't touch the field: two superframes
	CHECK(hrc7000_dmr_tx_queue(&eng, &h) && hrc7000_dmr_tx_queue(&eng, &p));
	for (int i = 0; i < 6 && memcmp(f, field, 4) != 0; i++)
		tick(true);
	CHECK(memcmp(f, field, 4) == 0);
	for (int i = 0; i < 12; i++) {
		dmr_tx_burst_t v = voice((uint8_t)(i % 6), 0x11);

		CHECK(hrc7000_dmr_tx_queue(&eng, &v));
		tick(true);
		tick(true);
		CHECK(REG(C7_VOICE_EMB_CTRL) == 0x00 && memcmp(f, field, 4) == 0);
	}

	// The next call in the same transmission (a repeater's hang time): its LC header ends the key
	CHECK(hrc7000_dmr_tx_queue(&eng, &h));
	for (int i = 0; i < 4; i++)
		tick(true);
	CHECK(memcmp(f, null_f, 4) == 0);

	// A new transmission starts without a key, also with no header sent (a repeat of a call joined late)
	CHECK(hrc7000_dmr_tx_queue(&eng, &p));
	for (int i = 0; i < 4; i++)
		tick(true);
	CHECK(memcmp(f, field, 4) == 0);
	hrc7000_dmr_tx_abort(&eng);
	for (int i = 0; i < 8 && hrc7000_dmr_is_transmitting(&eng); i++)
		tick(true);
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	CHECK(REG(C7_VOICE_EMB_CTRL) == 0x00 && memcmp(f, null_f, 4) == 0);
}

static void test_tx(void)
{
	setup();
	hrc7000_dmr_run(&eng);
	const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = false };
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_set_cc_filter(&eng, cfg.cc);
	tick(false);
	count_kind(0xFF, NULL);

	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	CHECK(hrc7000_dmr_is_transmitting(&eng));
	CHECK(REG(C7_LAYER2_CONTROL) == 0xC3 && REG(C7_LAYER2_TXRX_CTRL) == 0 && REG(C7_AUDIO_BUFFER_CLR) == 0x03);
	CHECK(!hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));	// already sending

	dmr_tx_burst_t h = { .kind = DMR_BURST_VOICE_LC_HEADER, .len = 9, .payload = { 0, 0, 0, 0, 0, 9, 0, 0, 1 } };
	CHECK(hrc7000_dmr_tx_queue(&eng, &h));
	dmr_tx_burst_t a = voice(0, 0x11), bb = voice(1, 0x22);
	CHECK(hrc7000_dmr_tx_queue(&eng, &a) && hrc7000_dmr_tx_queue(&eng, &bb));
	CHECK(hrc7000_dmr_tx_queue_space(&eng) == HRC7000_DMR_TXQ_DEPTH - 1 - 3);

	// RX vector ticks don't drive a transmission
	uint32_t t = eng.tick;
	tick(false);
	CHECK(eng.tick == t && REG(C7_INTERP_CLEAR) == C7_INT_TS_RX);

	// Tick 1: the header is armed (TX RAM: 9 LC bytes and 3 zeros), PA one-shot started
	tick(true);
	CHECK(REG(C7_LAYER2_TXRX_CTRL) == 0x80 && REG(C7_LAYER2_SEND_TYPE) == 0x10 && pa_arms == 1);
	CHECK(REG(C7_INTERP_CLEAR) == C7_INT_TS_TX);
	CHECK(buf[C7_TX_RAM + 5] == 9 && buf[C7_TX_RAM + 8] == 1 && buf[C7_TX_RAM + 9] == 0);
	// The RF TX interrupt switches the RF chip to TX
	hrc7000_dmr_isr_rftx(&eng);
	CHECK(rf_on_calls == 1 && rf_state);
	CHECK(count_kind(DMR_EV_TX_SLOT_STARTED, NULL) == 1);
	// Tick 2: the other slot, nothing; the PA stays (3 ms after the RF TX interrupt is less than 20 ms)
	now += 0;
	hrc7000_dmr_isr_timeslot(&eng, true);
	CHECK(REG(C7_LAYER2_TXRX_CTRL) == 0 && rf_state);
	// Tick 3: voice A, with the call's LC and its checksum in the TX RAM for the embedded LC; PA off (> 20 ms)
	tick(true);
	CHECK(!rf_state && rf_off_calls == 1);
	CHECK(REG(C7_LAYER2_TXRX_CTRL) == 0x80 && REG(C7_LAYER2_SEND_TYPE) == 0x08 && pa_arms == 2);
	CHECK(buf[C7_VOICE_RAM] == 0x11 && buf[C7_VOICE_RAM + 26] == 0x11);
	CHECK(buf[C7_TX_RAM + 5] == 9 && buf[C7_TX_RAM + 9] == 10);
	CHECK(count_kind(DMR_EV_TX_SLOT_ENDED, NULL) == 1);
	tick(true);
	tick(true);	// voice B
	CHECK(REG(C7_LAYER2_SEND_TYPE) == 0x19 && buf[C7_VOICE_RAM] == 0x22);
	// Underrun: silence for voice C, counted
	tick(true);
	tick(true);
	CHECK(REG(C7_LAYER2_SEND_TYPE) == 0x2B && buf[C7_VOICE_RAM] == 0xB9 && eng.st.tx_underrun == 1);

	// End: a terminator queued, then tx_end; it goes out, then the drain, then TX_DONE and the post-TX hold
	dmr_tx_burst_t term = { .kind = DMR_BURST_TERMINATOR_LC, .len = 9 };
	CHECK(hrc7000_dmr_tx_queue(&eng, &term));
	hrc7000_dmr_tx_end(&eng);
	CHECK(hrc7000_dmr_is_transmitting(&eng));
	tick(true);
	tick(true);
	CHECK(REG(C7_LAYER2_SEND_TYPE) == 0x20);
	uint32_t underruns = eng.st.tx_underrun;
	tick(true);	// other slot
	tick(true);	// our slot, nothing left and the end asked for: drain
	CHECK(hrc7000_dmr_is_transmitting(&eng) && eng.st.tx_underrun == underruns);
	uint32_t rs = eng.st.rx_restarts;
	tick(true);
	CHECK(!hrc7000_dmr_is_transmitting(&eng));
	CHECK(count_kind(DMR_EV_TX_DONE, NULL) == 1);
	CHECK(REG(C7_LAYER2_CONTROL) == 0xC0 && REG(C7_LAYER2_TXRX_CTRL) == 0x40 && REG(C7_LAYER2_SLOTON) == 0x05);
	CHECK(eng.st.rx_holds == 1 && eng.st.rx_restarts == rs);
	CHECK(lock_depth == 0);
}

// The end of a direct transmission holds the receiver on our slot timing instead of restarting it (5.2a): the restart
// came in the middle of an answer 30 ms after our terminator, which the chip then reported with BS sync. The answer is
// taken; with none, the restart comes once the channel has been quiet for the hold
static void test_tx_end_hold(void)
{
	for (int answer = 0; answer < 2; answer++) {
		setup();
		hrc7000_dmr_run(&eng);
		const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = false };
		hrc7000_dmr_configure(&eng, &cfg);
		hrc7000_dmr_set_cc_filter(&eng, cfg.cc);
		tick(false);
		count_kind(0xFF, NULL);
		CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
		dmr_tx_burst_t d = { .kind = DMR_BURST_DATA_HEADER, .len = 10 };
		CHECK(hrc7000_dmr_tx_queue(&eng, &d));
		for (int i = 0; i < 8 && hrc7000_dmr_is_transmitting(&eng); i++) {
			tick(true);
		}
		uint32_t rs = eng.st.rx_restarts;
		CHECK(!hrc7000_dmr_is_transmitting(&eng) && eng.st.rx_holds == 1 && eng.st.rx_restarts == rs);
		CHECK(REG(C7_LAYER2_CONTROL) == 0xC0 && REG(C7_LAYER2_TXRX_CTRL) == 0x40);
		count_kind(0xFF, NULL);
		tick(false);
		if (answer) {
			// The answer: an MS data header, taken; the reception then ends as any other (390 ms)
			deframe(rti(0, DMR_BURST_DATA_HEADER, 1, 0, 0, 0));
			CHECK(count_kind(DMR_EV_BURST_RX, NULL) == 1 && eng.st.rx_restarts == rs);
			for (int i = 0; i < 13; i++) {
				tick(false);
			}
			CHECK(eng.st.rx_restarts == rs);
			tick(false);
			CHECK(eng.st.rx_restarts == rs + 1 && eng.st.rx_lost == 1);
		} else {
			// None: the restart after the hold, then the stale timing rule as before
			for (int i = 0; i < 4; i++) {
				tick(false);
			}
			CHECK(eng.st.rx_restarts == rs);
			tick(false);
			CHECK(eng.st.rx_restarts == rs + 1 && eng.st.rx_stale == 1);
			CHECK(REG(C7_LAYER2_SLOTON) == 0x05 && REG(C7_LAYER2_CONTROL) == 0xC0);
			for (int i = 0; i < 20; i++) {
				tick(false);
			}
			CHECK(eng.st.rx_stale == 1);
			tick(false);
			CHECK(eng.st.rx_stale == 2);
		}
		count_kind(0xFF, NULL);
	}
}

// The receive slot sync is released as the last burst of an own-timing direct transmission goes on air: timing taken from
// the channel between the key-up and our first burst came back after it, and the answer was lost. Kept where the timing
// is a sender's we follow: through a repeater (released at the restart there) and while listening between our bursts
static void test_tx_end_releases_rx_slot(void)
{
	for (int c = 0; c < 3; c++) {
		bool repeater = c == 1, listen = c == 2;
		setup();
		hrc7000_dmr_run(&eng);
		const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = repeater };
		hrc7000_dmr_configure(&eng, &cfg);
		CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
		if (listen) {
			hrc7000_dmr_tx_listen(&eng);
		}
		dmr_tx_burst_t d = { .kind = DMR_BURST_DATA_HEADER, .len = 10 };
		CHECK(hrc7000_dmr_tx_queue(&eng, &d));
		tick(true);
		CHECK(REG(C7_LAYER2_TXRX_CTRL) == 0x80);
		tick(true);
		CHECK((REG(C7_LAYER2_TXRX_CTRL) & 0x800000u) == 0);
		tick(true);	// nothing left
		CHECK(hrc7000_dmr_is_transmitting(&eng));
		CHECK(REG(C7_LAYER2_TXRX_CTRL) == (repeater || listen ? 0u : 0x800000u));
		tick(true);
		CHECK(!hrc7000_dmr_is_transmitting(&eng) && REG(C7_LAYER2_TXRX_CTRL) == 0x40);
		count_kind(0xFF, NULL);
	}
}

static void test_tx_edges(void)
{
	// tx_end with nothing queued and nothing sent finishes at once
	setup();
	hrc7000_dmr_run(&eng);
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	hrc7000_dmr_tx_end(&eng);
	CHECK(!hrc7000_dmr_is_transmitting(&eng) && count_kind(DMR_EV_TX_DONE, NULL) == 1);

	// A data list: the bursts go out, then the list end drains by itself
	dmr_tx_burst_t d = { .kind = DMR_BURST_DATA_HEADER, .len = 10 };
	dmr_tx_burst_t r12 = { .kind = DMR_BURST_RATE_12_DATA, .len = 12 };
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	hrc7000_dmr_tx_queue(&eng, &d);
	hrc7000_dmr_tx_queue(&eng, &r12);
	for (int i = 0; i < 8; i++) {
		tick(true);
	}
	CHECK(!hrc7000_dmr_is_transmitting(&eng) && eng.st.tx_bursts == 2 && count_kind(DMR_EV_TX_DONE, NULL) == 1);

	// Abort
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	dmr_tx_burst_t a = voice(0, 1);
	hrc7000_dmr_tx_queue(&eng, &a);
	tick(true);
	hrc7000_dmr_tx_abort(&eng);
	tick(true);
	CHECK(!hrc7000_dmr_is_transmitting(&eng) && count_kind(DMR_EV_TX_DONE, NULL) == 1);

	// Stall: no timeslot interrupt for 200 ms while sending
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	now += 250000;
	hrc7000_dmr_poll(&eng);
	CHECK(!hrc7000_dmr_is_transmitting(&eng) && eng.st.stalls == 1);
	dmr_burst_t b;
	CHECK(count_kind(DMR_EV_SYNC_LOST, &b) == 1);

	// Halt while sending: TX_DONE, RF off
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	hrc7000_dmr_tx_queue(&eng, &a);
	tick(true);
	hrc7000_dmr_isr_rftx(&eng);
	CHECK(rf_state);
	hrc7000_dmr_halt(&eng);
	CHECK(!rf_state && REG(C7_LAYER2_TXRX_CTRL) == 0 && count_kind(DMR_EV_TX_DONE, NULL) == 1);
	// Halted: interrupts do nothing
	{
		uint32_t t = eng.tick;
		tick(false);
		CHECK(eng.tick == t);
	}
}

// Wall time advances while the receive timeslot vector is silent, even across clock wrap.
static void test_polite_without_ticks(void)
{
	for (int wrap = 0; wrap < 2; wrap++) {
		for (int policy = DMR_ACCESS_POLITE_CC; policy <= DMR_ACCESS_POLITE_ALL; policy++) {
			setup();
			if (wrap) now = UINT32_MAX - 200000u;
			const dmr_config_t cfg = { .cc = 1 };
			hrc7000_dmr_configure(&eng, &cfg);
			hrc7000_dmr_run(&eng);
			for (int i = 0; i < 3; i++) {
				deframe(rti(1, 0, 1, 0, 0, 0));
				now += 300000u;
				hrc7000_dmr_poll(&eng);
				CHECK(!hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, policy));
				count_kind(0xFF, NULL);
			}
			now += 59999u;
			CHECK(!hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, policy));
			now++;
			CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, policy));
			hrc7000_dmr_tx_end(&eng);
			for (int i = 0; i < 3; i++) {
				now += 33000000u;
				hrc7000_dmr_poll(&eng);
				CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, policy));
				hrc7000_dmr_tx_end(&eng);
				count_kind(0xFF, NULL);
			}
			CHECK(eng.tick == 0 && !rf_state);
		}
	}
}

// A call stopped with the slot interrupts: the poll's restart still reports the lost voice (the call layer conceals it)
static void test_resync_voice_lost(void)
{
	setup();
	const dmr_config_t cfg = { .cc = 1 };
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_set_cc_filter(&eng, cfg.cc);	// as the call stack does after configure
	hrc7000_dmr_run(&eng);
	deframe(rti(1, 0, 1, 3, 0, 0));	// voice A, TS2 sync, chip slot 0
	count_kind(0xFF, NULL);
	CHECK(eng.voice_chip_slot == 0);
	now += 391000u;
	hrc7000_dmr_poll(&eng);
	CHECK(eng.st.rx_lost == 1 && eng.voice_chip_slot < 0);
	CHECK(count_kind(DMR_EV_VOICE_LOST, NULL) == 1);
	CHECK(eng.tick == 0);
}

static void test_resync_without_ticks(void)
{
	setup();
	const dmr_config_t cfg = { .cc = 1 };
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_set_cc_filter(&eng, cfg.cc);	// as the call stack does after configure
	hrc7000_dmr_run(&eng);
	deframe(rti(1, 0, 1, 0, 0, 0));
	uint32_t rs = eng.st.rx_restarts;
	now += 390000u;
	hrc7000_dmr_poll(&eng);
	CHECK(eng.st.rx_restarts == rs);
	now++;
	hrc7000_dmr_poll(&eng);
	CHECK(eng.st.rx_restarts == rs + 1 && !eng.rx_any && eng.st.rx_lost == 1);
	CHECK(REG(C7_INTERP_CLEAR) == (C7_INT_TS_TX | C7_INT_TS_RX | C7_INT_RF_TX));
	// A silent receiver needs no repeated restart.
	now += 1000000u;
	hrc7000_dmr_poll(&eng);
	CHECK(eng.st.rx_restarts == rs + 1);
	// System interrupts with only unusable bursts must not hold stale timing forever, but the count starts with the
	// first of them, not at the restart a second ago (that would restart under a new call's first burst)
	deframe((rti(0, 0, 1, 0, 0, 0) & ~3u) | 1u);
	hrc7000_dmr_poll(&eng);
	CHECK(eng.st.rx_restarts == rs + 1);
	for (int i = 0; i < 20; i++) {
		now += 30000u;
		deframe((rti(0, 0, 1, 0, 0, 0) & ~3u) | 1u);
		hrc7000_dmr_poll(&eng);
	}
	CHECK(eng.st.rx_restarts == rs + 2 && eng.st.rx_stale == 1);
	CHECK(eng.tick == 0);
}

static void test_polite_and_repeater(void)
{
	setup();
	hrc7000_dmr_run(&eng);
	const dmr_config_t cfg = { .own_id = 1, .cc = 1, .access = DMR_ACCESS_POLITE_CC, .repeater = true };
	hrc7000_dmr_configure(&eng, &cfg);
	for (uint8_t tc = 0; tc < 4; tc++) {	// own color code heard just now, the TC locked (test_tx_repeater_lock)
		tick(false);
		deframe(rti(1, 0, 1, 1, tc & 1u, tc & 1u));
	}
	CHECK(!hrc7000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_POLITE_CC));
	CHECK(count_kind(DMR_EV_TX_REJECTED, NULL) == 1 && eng.st.tx_rejected == 1);
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_IMPOLITE));
	hrc7000_dmr_tx_end(&eng);
	count_kind(0xFF, NULL);
	for (int i = 0; i < 13; i++) {
		tick(false);
	}
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_POLITE_CC));	// quiet for 390 ms
	CHECK(REG(C7_LAYER2_TXRX_CTRL) != 0);	// the TC lock went stale with the quiet: still receiving, waiting
	hrc7000_dmr_tx_abort(&eng);
	tick(false);
	CHECK(!hrc7000_dmr_is_transmitting(&eng));

	// Repeater end of transmission: the receiver restarts as stock does (both slot syncs released, 0xC4, receive), and
	// the next transmission waits for a new TC lock
	count_kind(0xFF, NULL);
	for (uint8_t tc = 0; tc < 4; tc++) {
		tick(false);
		deframe(rti(1, 0, 1, 1, tc & 1u, tc & 1u));
		count_kind(0xFF, NULL);		// a full event queue would leave the interrupt list set
	}
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_IMPOLITE));
	tick(false);				// locked: armed
	dmr_tx_burst_t c = { .kind = DMR_BURST_CSBK, .len = 10 };
	hrc7000_dmr_tx_queue(&eng, &c);
	for (int i = 0; i < 6 && hrc7000_dmr_is_transmitting(&eng); i++) {
		tick(true);
	}
	CHECK(!hrc7000_dmr_is_transmitting(&eng));
	CHECK(REG(C7_LAYER2_CONTROL) == 0xC4 && REG(C7_LAYER2_TXRX_CTRL) == 0x40 && REG(C7_LAYER2_SLOTON) == 0x05);
	CHECK(eng.tc_agree == 0);
	count_kind(0xFF, NULL);
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_IMPOLITE));
	tick(false);
	CHECK(REG(C7_LAYER2_TXRX_CTRL) != 0 && !rf_state);	// waiting for the lock, still receiving
	hrc7000_dmr_tx_abort(&eng);
	tick(false);
	count_kind(0xFF, NULL);
}

// A receiver restart forgets what was heard: an empty channel gives no timeslot interrupts after it, so a station
// heard just before stayed "busy" for good and every polite start was refused. Seen after an aligned one-burst data
// response (the restart at the end of the transmission) and after a frequency change (rx_restart)
static void test_polite_after_restart(void)
{
	for (int via_tx = 0; via_tx < 2; via_tx++) {
		setup();
		hrc7000_dmr_run(&eng);
		const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_POLITE_CC, .repeater = false };
		hrc7000_dmr_configure(&eng, &cfg);
		tick(false);
		deframe(rti(0, DMR_BURST_DATA_HEADER, 1, 2, 0, 0));	// own color code, TS1 sync: the SMS to us
		count_kind(0xFF, NULL);
		if (via_tx) {
			CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_IMPOLITE));
			dmr_tx_burst_t r = { .kind = DMR_BURST_DATA_HEADER, .len = 10 };	// the one-burst response
			CHECK(hrc7000_dmr_tx_queue(&eng, &r));
			hrc7000_dmr_tx_end(&eng);
			REG(C7_LAYER2_STATUS) = 0;
			for (int i = 0; i < 8 && hrc7000_dmr_is_transmitting(&eng); i++) {
				tick(true);
			}
			CHECK(!hrc7000_dmr_is_transmitting(&eng) && eng.st.tx_bursts == 1);
		} else {
			hrc7000_dmr_rx_restart(&eng);
		}
		CHECK(eng.tick - eng.rx_tick < 12u);	// the busy window hasn't run out in ticks: none come any more
		count_kind(0xFF, NULL);
		now += 5000000;
		hrc7000_dmr_poll(&eng);
		CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_POLITE_CC));
		CHECK(count_kind(DMR_EV_TX_REJECTED, NULL) == 0 && eng.st.tx_rejected == 0);
		hrc7000_dmr_tx_abort(&eng);
		tick(true);
		count_kind(0xFF, NULL);
	}
}

// A call that ended with its terminator leaves the channel free: a reply keyed within the busy window, aligned to that
// call (the call stack does so within DMR_CALL_ALIGN_MS, 300 ms), was refused as busy until 360 ms after the terminator
static void polite_try(bool admit)
{
	count_kind(0xFF, NULL);
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_POLITE_CC) == admit);
	CHECK(count_kind(DMR_EV_TX_REJECTED, NULL) == (admit ? 0 : 1));
	if (admit) {
		hrc7000_dmr_tx_abort(&eng);
		tick(true);
		CHECK(!hrc7000_dmr_is_transmitting(&eng));
	}
	count_kind(0xFF, NULL);
}

static void test_polite_after_terminator(void)
{
	for (int repeater = 0; repeater < 2; repeater++) {
		setup();
		hrc7000_dmr_run(&eng);
		const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_POLITE_CC, .repeater = repeater };
		hrc7000_dmr_configure(&eng, &cfg);
		hrc7000_dmr_set_cc_filter(&eng, cfg.cc);
		tick(false);
		deframe(rti(1, 0, 1, 2, 0, 0));	// voice, own color code
		count_kind(0xFF, NULL);
		polite_try(false);		// the call is on
		tick(false);
		deframe(rti(0, DMR_BURST_TERMINATOR_LC, 1, 2, 0, 0) | (1u << 25));	// a bad CRC ends nothing
		polite_try(false);
		tick(false);
		deframe(rti(0, DMR_BURST_TERMINATOR_LC, 1, 2, 0, 0));
		now += 100000u;
		// Direct mode: the call is over, the reply admitted. A repeater's terminator is its hang: still busy
		polite_try(!repeater);
		if (repeater) {
			continue;
		}
		tick(false);
		deframe(rti(0, DMR_BURST_TERMINATOR_LC, 1, 2, 0, 0));
		tick(false);
		deframe(rti(1, 0, 1, 2, 0, 0));	// a new call after the terminator: busy again
		polite_try(false);
		CHECK(eng.st.tx_rejected == 3);
	}
}

// A terminator on one chip slot while the other slot's call runs leaves the channel busy
static void test_polite_other_slot_terminator(void)
{
	setup();
	hrc7000_dmr_run(&eng);
	const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_POLITE_CC };
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_set_cc_filter(&eng, cfg.cc);
	tick(false);
	deframe(rti(1, 0, 1, 2, 0, 0));	// call A: voice on chip slot 0
	tick(false);
	deframe(rti(0, DMR_BURST_TERMINATOR_LC, 1, 2, 1, 0));	// call B ends on chip slot 1
	now += 10000u;
	count_kind(0xFF, NULL);
	polite_try(false);		// call A is still on
	tick(false);
	deframe(rti(0, DMR_BURST_TERMINATOR_LC, 1, 2, 0, 0));	// then A ends too
	now += 10000u;
	polite_try(true);
}

static void test_event_overflow(void)
{
	setup();
	hrc7000_dmr_run(&eng);
	for (int i = 0; i < HRC7000_DMR_EVQ_DEPTH + 5; i++) {
		tick(false);
	}
	CHECK(eng.st.ev_overflow == 6);
	dmr_event_t evs[32];
	static dmr_burst_t bs[32];
	CHECK(drain(evs, bs, 32) == HRC7000_DMR_EVQ_DEPTH - 1);
	CHECK(evs[0].kind == DMR_EV_SLOT_TICK && evs[0].arg == 1 && evs[1].arg == 2);
}

// Retuning FM receive keeps a running PCM stream's bits: a beep's stream stalled when fm_rx cleared the mic PCM bit
static void test_fm_rx_keeps_pcm(void)
{
	setup();
	hrc7000_audio_bits(&dev, C7_AUDIO_PCM_MIC | C7_AUDIO_PCM_SPK, 0);
	hrc7000_fm_rx(&dev, false);
	CHECK((REG(C7_AUDIO_CONTROL) & (C7_AUDIO_PCM_MIC | C7_AUDIO_PCM_SPK)) == (C7_AUDIO_PCM_MIC | C7_AUDIO_PCM_SPK));
	CHECK(REG(C7_AUDIO_CONTROL) & C7_AUDIO_FM_PLAY);
}

// The AUDIO_CONTROL shadow changes only under the lock (hrc7000_set_crit): the FM and DMR entries too, so an
// interrupt (the PCM mic meter clearing b4) that comes at the unlock is never undone. The "interrupt" here runs in
// the exit hook, as a pending one does when the CPU's interrupts come back on
static int crit_depth, crit_enters, crit_unlocked_changes, crit_unwritten;
static uint32_t crit_seen;
static bool irq_pending;

static uint32_t crit_enter(void)
{
	if (crit_depth == 0 && dev.audio_ctl != crit_seen) {
		crit_unlocked_changes++;
	}
	crit_enters++;
	return (uint32_t)crit_depth++;
}

static void crit_exit(uint32_t s)
{
	if (REG(C7_AUDIO_CONTROL) != dev.audio_ctl) {
		crit_unwritten++;	// the register must hold the shadow before the lock goes
	}
	crit_depth = (int)s;
	crit_seen = dev.audio_ctl;
	if (crit_depth == 0 && irq_pending) {
		irq_pending = false;
		hrc7000_audio_bits(&dev, 0, C7_AUDIO_PCM_MIC);	// the meter's interrupt, nested in its own lock
	}
}

static void test_audio_lock(void)
{
	setup();
	CHECK(dev.crit_enter == NULL && dev.crit_exit == NULL);
	hrc7000_audio_bits(&dev, C7_AUDIO_PCM_MIC, 0);	// no lock set: plain update
	CHECK(REG(C7_AUDIO_CONTROL) & C7_AUDIO_PCM_MIC);
	hrc7000_set_crit(&dev, crit_enter, crit_exit);
	crit_depth = crit_enters = crit_unlocked_changes = crit_unwritten = 0;
	crit_seen = dev.audio_ctl;

	irq_pending = true;
	hrc7000_fm_rx(&dev, false);
	CHECK(!irq_pending && (REG(C7_AUDIO_CONTROL) & C7_AUDIO_PCM_MIC) == 0);	// the meter's clear stays
	CHECK(REG(C7_AUDIO_CONTROL) & C7_AUDIO_FM_PLAY);
	hrc7000_audio_bits(&dev, C7_AUDIO_PCM_MIC, 0);
	irq_pending = true;
	hrc7000_fm_tx(&dev, true);
	CHECK((REG(C7_AUDIO_CONTROL) & (C7_AUDIO_PCM_MIC | C7_AUDIO_FM_PLAY)) == 0);
	hrc7000_fm_idle(&dev);
	hrc7000_dmr_enter(&dev, 0, 11);
	uint32_t outer = crit_enter();	// a caller that holds the lock already: the nested update leaves it held
	hrc7000_audio_bits(&dev, C7_AUDIO_RING_PLAY, 0);
	CHECK(crit_depth == 1);
	crit_exit(outer);
	CHECK(crit_depth == 0 && crit_enters >= 7);
	CHECK(crit_unlocked_changes == 0 && crit_unwritten == 0);
	CHECK(REG(C7_AUDIO_CONTROL) == dev.audio_ctl && (dev.audio_ctl & C7_AUDIO_RING_PLAY));
}

// Mic gain: the board's value plus the user's offset, clamped to GCR_ADCL's 0..42 dB, written with bit 7 (shared)
static void test_mic_gain(void)
{
	setup();
	CHECK(hrc7000_mic_db(11, 0) == 11 && hrc7000_mic_db(11, 10) == 21 && hrc7000_mic_db(11, -10) == 1);
	CHECK(hrc7000_mic_db(5, -10) == 0 && hrc7000_mic_db(40, 10) == HRC7000_MIC_GAIN_MAX_DB);
	hrc7000_set_mic_gain(&dev, hrc7000_mic_db(11, 4));
	CHECK(buf[C7_CODEC + C7_CODEC_GCR_ADCL] == 0x8Fu);
	hrc7000_set_mic_gain(&dev, 60);
	CHECK(buf[C7_CODEC + C7_CODEC_GCR_ADCL] == (0x80u | HRC7000_MIC_GAIN_MAX_DB));
	hrc7000_dmr_enter(&dev, 0, hrc7000_mic_db(11, -6));
	CHECK(buf[C7_CODEC + C7_CODEC_GCR_ADCL] == 0x85u);
}

// Line out gain (GCR_DACL bits 5:0, bit 7 shared): dB to code both ways of 0 dB and clamped; a soft volume's steps (0 dB
// at the default step, 3 dB a step below, top_db spread above); the gain survives power-on init and FM receive, which
// wrote 0 dB over it before (the DB25-D's DMR voice ignored its volume)
static void test_dac_gain(void)
{
	CHECK(hrc7000_dac_code(0) == 0 && hrc7000_dac_code(-7) == 7 && hrc7000_dac_code(-31) == 31);
	CHECK(hrc7000_dac_code(-40) == 31 && hrc7000_dac_code(1) == 63 && hrc7000_dac_code(16) == 48);
	CHECK(hrc7000_dac_code(32) == 32 && hrc7000_dac_code(50) == 32);
	CHECK(hrc7000_volume_db(8, 8, 16, 12) == 0 && hrc7000_volume_db(7, 8, 16, 12) == -3);
	CHECK(hrc7000_volume_db(1, 8, 16, 12) == -21 && hrc7000_volume_db(0, 8, 16, 12) == HRC7000_VOL_MIN_DB);
	CHECK(hrc7000_volume_db(12, 8, 16, 12) == 6 && hrc7000_volume_db(16, 8, 16, 12) == 12);
	CHECK(hrc7000_volume_db(40, 8, 16, 12) == 12 && hrc7000_volume_db(1, 16, 16, 0) == -45);
	// Below the DAC's floor the samples take the rest: 1 at or above it, half 6 dB below, a quarter 12 dB below
	CHECK(hrc7000_sample_gain_q15(0) == 32768u && hrc7000_sample_gain_q15(HRC7000_DAC_MIN_DB) == 32768u);
	CHECK(hrc7000_sample_gain_q15(HRC7000_DAC_MIN_DB - 6) == 16384u && hrc7000_sample_gain_q15(HRC7000_DAC_MIN_DB - 12) == 8192u);
	CHECK(hrc7000_sample_gain_q15(HRC7000_DAC_MIN_DB - 1) == 29205u && hrc7000_sample_gain_q15(-200) > 0u);
	for (int db = HRC7000_DAC_MIN_DB; db > HRC7000_VOL_MIN_DB; db--) {
		CHECK(hrc7000_sample_gain_q15(db - 1) < hrc7000_sample_gain_q15(db));	// every dB is quieter
	}
	for (unsigned s = 2; s <= 16; s++) {
		CHECK(hrc7000_volume_db(s, 8, 16, 12) > hrc7000_volume_db(s - 1u, 8, 16, 12));	// every step is louder
	}
	setup();
	CHECK(dev.dac_gain == 0);
	hrc7000_set_dac_gain(&dev, hrc7000_dac_code(-9));
	CHECK(buf[C7_CODEC + C7_CODEC_GCR_DACL] == 0x89u && dev.dac_gain == 9);
	buf[C7_CODEC + C7_CODEC_GCR_DACL] = 0;
	hrc7000_power_on_init(&dev, 128, 20);
	CHECK(buf[C7_CODEC + C7_CODEC_GCR_DACL] == 0x89u);
	buf[C7_CODEC + C7_CODEC_GCR_DACL] = 0;
	hrc7000_fm_rx(&dev, false);
	CHECK(buf[C7_CODEC + C7_CODEC_GCR_DACL] == 0x89u);
	hrc7000_set_dac_gain(&dev, hrc7000_dac_code(12));
	CHECK(buf[C7_CODEC + C7_CODEC_GCR_DACL] == (0x80u | 52u));
}

// Codec mixer route for CPU-made FM TX audio: the last mixer write on is MIX_2 mix_rec (MIX_3 went first), the mic
// mute bit is left alone (the mix zeroes the ADC's input instead), and off leaves the mixer disabled
static void test_codec_dac_to_tx(void)
{
	setup();
	buf[C7_CODEC + C7_CODEC_CR_ADC] = 0x00;
	hrc7000_codec_dac_to_tx(&dev, true);
	CHECK(buf[C7_CODEC + C7_CODEC_CR_MIX] == 0xC2u && buf[C7_CODEC + C7_CODEC_DR_MIX] == 0x01u);
	CHECK(buf[C7_CODEC + C7_CODEC_CR_ADC] == 0x00);
	hrc7000_codec_dac_to_tx(&dev, false);
	CHECK(buf[C7_CODEC + C7_CODEC_CR_MIX] == 0x00 && buf[C7_CODEC + C7_CODEC_DR_MIX] == 0x00);
}

// FM TX limiter: the KP value unless the board set one, per bandwidth
static void test_fm_tx_limit(void)
{
	setup();
	hrc7000_fm_tx(&dev, true);
	CHECK(REG(C7_FM_DEV_COEF) == 0x40A20u);
	hrc7000_fm_tx(&dev, false);
	CHECK(REG(C7_FM_DEV_COEF) == 0x40A25u);
	dev.fm_tx_limit[0] = 5;
	dev.fm_tx_limit[1] = 0x0F;
	hrc7000_fm_tx(&dev, true);
	CHECK(REG(C7_FM_DEV_COEF) == 0xF0A20u);
	hrc7000_fm_tx(&dev, false);
	CHECK(REG(C7_FM_DEV_COEF) == 0x50A25u);
	dev.fm_tx_limit[0] = dev.fm_tx_limit[1] = 0;
}

// RF_CONTROL: the RF TX interrupt 3.1 ms ahead unless the board set its lead, the other fields unchanged. The setter
// reaches the chip after power-on (a board once set the field after it, and kept 3.1 ms), and power-on keeps it
static void test_rf_tx_lead(void)
{
	setup();
	hrc7000_power_on_init(&dev, 128, 20);
	CHECK(REG(C7_RF_CONTROL) == 0x00041F1Au);
	hrc7000_set_rf_tx_lead(&dev, 4);	// a board's 0.4 ms
	CHECK(REG(C7_RF_CONTROL) == 0x0004041Au);
	hrc7000_power_on_init(&dev, 128, 20);
	CHECK(REG(C7_RF_CONTROL) == 0x0004041Au);
	hrc7000_set_rf_tx_lead(&dev, 0);
	CHECK(REG(C7_RF_CONTROL) == 0x00041F1Au);
}

// RF_CONTROL b20:16: the board's TX data advance from power-on, the chip's 0.4 ms when it set none, the other fields kept
static void test_tx_pre_on(void)
{
	setup();
	dev.tx_pre_on = 11;
	hrc7000_power_on_init(&dev, 128, 20);
	CHECK(REG(C7_RF_CONTROL) == 0x000B1F1Au);
	hrc7000_set_rf_tx_lead(&dev, 6);
	CHECK(REG(C7_RF_CONTROL) == 0x000B061Au);
	dev.tx_pre_on = 0;
	hrc7000_power_on_init(&dev, 128, 20);
	CHECK(REG(C7_RF_CONTROL) == 0x0004061Au);
	dev.tx_pre_on = 0xFF;			// out of range: held to the 5-bit field, nothing above b20 set
	hrc7000_set_rf_tx_lead(&dev, 6);
	CHECK(REG(C7_RF_CONTROL) == 0x001F061Au);
	dev.tx_pre_on = 0;
	hrc7000_set_rf_tx_lead(&dev, 0);
}

// FM TX tone: DTMF digit 1 with both tones at the step for hz, the DTMF deviation while it plays, everything back after
static void test_tx_tone(void)
{
	setup();
	REG(C7_SUBVOICE_COEF) = 0x07D00930u;
	hrc7000_tx_tone(&dev, 1750, hrc7000_dtmf_dev(453625000u, false));
	CHECK(REG(C7_FM_TONE1) >> 16 == 3584u && REG(C7_FM_TONE3) >> 16 == 3584u);	// round(1750 x 2.048)
	CHECK((REG(C7_FM_TONE1) & 0xFFFFu) == 0x0629u && (REG(C7_FM_TONE3) & 0xFFFFu) == 0x0AB0u);
	CHECK(REG(C7_SUBVOICE_COEF) == 0x07D0FF30u);
	CHECK(REG(C7_FM_MOD) & 0x2u);
	CHECK(REG(C7_TONE_SEND_CTRL) == 0x81u);	// digit 1 on, voice muted
	hrc7000_tx_tone(&dev, 1200, 0xC0);	// a new tone keeps the saved deviation
	hrc7000_tx_tone_key(&dev, false);
	CHECK(REG(C7_TONE_SEND_CTRL) == 0x01u);
	hrc7000_tx_tone_key(&dev, true);
	CHECK(REG(C7_TONE_SEND_CTRL) == 0x81u);
	hrc7000_fm_idle(&dev);
	CHECK(REG(C7_TONE_SEND_CTRL) == 0 && (REG(C7_FM_MOD) & 0x2u) == 0);
	CHECK(REG(C7_FM_TONE1) == 0x05930629u && REG(C7_FM_TONE3) == 0x09AC0AB0u);
	CHECK(REG(C7_SUBVOICE_COEF) == 0x07D00930u && !dev.tone_on);
	hrc7000_tx_tone_key(&dev, true);	// no tone: nothing
	CHECK(REG(C7_TONE_SEND_CTRL) == 0);
	CHECK(hrc7000_dtmf_dev(446000000u, false) == 0xFFu && hrc7000_dtmf_dev(446000000u, true) == 0xFFu);
	CHECK(hrc7000_dtmf_dev(146000000u, false) == 0xFFu && hrc7000_dtmf_dev(146000000u, true) == 0xFFu);

	// DTMF (radio-features.md 3.7): the low tone's step in FM_TONE1, the high one's in FM_TONE3, digit 1 sent with
	// the voice muted (b6 = 0) while it sounds; another digit retunes; 0 ends it with the microphone back and the
	// defaults restored; a digit outside the table changes nothing
	setup();
	REG(C7_SUBVOICE_COEF) = 0x07D00930u;
	CHECK(hrc7000_tx_dtmf(&dev, 'D', 0xC0));
	CHECK(REG(C7_FM_TONE1) >> 16 == 1927u && REG(C7_FM_TONE3) >> 16 == 3344u);	// round(941 / 1633 x 2.048)
	CHECK(REG(C7_TONE_SEND_CTRL) == 0x81u && (REG(C7_FM_MOD) & 0x2u) && REG(C7_SUBVOICE_COEF) == 0x07D0C030u);
	CHECK(hrc7000_tx_dtmf(&dev, '1', 0xC0));
	CHECK(REG(C7_FM_TONE1) >> 16 == 1427u && REG(C7_FM_TONE3) >> 16 == 2476u && REG(C7_TONE_SEND_CTRL) == 0x81u);
	CHECK(!hrc7000_tx_dtmf(&dev, 'E', 0xC0) && REG(C7_FM_TONE1) >> 16 == 1427u && dev.tone_on);
	CHECK(hrc7000_tx_dtmf(&dev, 0, 0));
	CHECK(REG(C7_TONE_SEND_CTRL) == 0 && (REG(C7_FM_MOD) & 0x2u) == 0 && !dev.tone_on);
	CHECK(REG(C7_FM_TONE1) == 0x05930629u && REG(C7_FM_TONE3) == 0x09AC0AB0u && REG(C7_SUBVOICE_COEF) == 0x07D00930u);
	CHECK(hrc7000_tx_dtmf(&dev, 0, 0) && REG(C7_TONE_SEND_CTRL) == 0);	// no tone: nothing

	// DCS goes off for a tone (the chip reads the deviation as signed with DCS on) and back on after; CTCSS stays
	setup();
	hrc7000_set_subtone(&dev, true, HRC7000_TONE_DCS, 0023);
	hrc7000_tx_tone(&dev, 1750, 0xFF);
	CHECK((REG(C7_FM_MOD) & 0x4u) == 0 && (REG(C7_FM_MOD) & 0x2u));
	hrc7000_tx_tone(&dev, 1200, 0xFF);	// a second tone keeps the saved state
	hrc7000_tx_tone(&dev, 0, 0);
	CHECK((REG(C7_FM_MOD) & 0x4u) && (REG(C7_FM_MOD) & 0x2u) == 0);
	hrc7000_set_subtone(&dev, true, HRC7000_TONE_CTCSS, 1000);
	hrc7000_tx_tone(&dev, 1750, 0xFF);
	CHECK((REG(C7_FM_MOD) & 0x8u) && (REG(C7_FM_MOD) & 0x4u) == 0);
	hrc7000_tx_tone(&dev, 0, 0);
	CHECK((REG(C7_FM_MOD) & 0x8u) && (REG(C7_FM_MOD) & 0x4u) == 0);
}

// Sub-audio: DCS TX code in CDCSS_ADDR b8:0 and RX in b24:16 (the guide); the sub-audio deviation doubles at 25 kHz
static void test_subtone(void)
{
	setup();
	hrc7000_set_subtone(&dev, true, HRC7000_TONE_DCS, 0023);
	CHECK(REG(C7_CDCSS_ADDR) == 0023u && (REG(C7_FM_MOD) & 0x4u));
	hrc7000_set_subtone(&dev, false, HRC7000_TONE_DCS, 0754);
	CHECK(REG(C7_CDCSS_ADDR) == ((0754u << 16) | 0023u));
	hrc7000_set_subtone(&dev, true, HRC7000_TONE_DCS_INV, 0023);
	CHECK(REG(C7_FM_MOD) & (1u << 11));
	// The turn-off tail: b9 on with DCS; FM_PTT off for the tail, on again for PTT again. None without DCS
	CHECK(REG(C7_FM_MOD) & (1u << 9));
	REG(C7_FM_PTT) = 1;
	CHECK(hrc7000_tx_tail(&dev, true) && REG(C7_FM_PTT) == 0);
	CHECK(hrc7000_tx_tail(&dev, false) && REG(C7_FM_PTT) == 1);
	hrc7000_set_subtone(&dev, true, HRC7000_TONE_CTCSS, 1000);
	CHECK(!hrc7000_tx_tail(&dev, true) && REG(C7_FM_PTT) == 1);
	hrc7000_fm_idle(&dev);			// the end and receive leave CTCSS on: cleared here, the receive copy stops
	hrc7000_fm_rx(&dev, false);
	CHECK((REG(C7_FM_MOD) & 0x8u) && REG(C7_FM_PTT) == 0);
	hrc7000_set_subtone(&dev, true, HRC7000_TONE_NONE, 0);	// off for a transmission without a tone, on after it
	hrc7000_fm_tx(&dev, false);
	CHECK((REG(C7_FM_MOD) & 0x8u) == 0 && REG(C7_FM_PTT) == 1);
	hrc7000_fm_idle(&dev);
	CHECK((REG(C7_FM_MOD) & 0x8u) && REG(C7_FM_PTT) == 0);
	setup();				// no CTCSS sent: the bit stays off
	hrc7000_set_subtone(&dev, true, HRC7000_TONE_NONE, 0);
	hrc7000_fm_idle(&dev);
	CHECK((REG(C7_FM_MOD) & 0x8u) == 0);
	hrc7000_set_subtone(&dev, true, HRC7000_TONE_DCS_INV, 0023);
	// DCS gets three times the CTCSS value (the field sends it at a third of the deviation, 100 Hz at 0x28), up to
	// 0x7F: DCS reads the field as signed, and 0xF0 sent the code inverted
	dev.subaudio_dev = 0x28;
	REG(C7_SUBVOICE_COEF) = 0x07D02810u;
	hrc7000_fm_tx(&dev, true);
	CHECK(REG(C7_SUBVOICE_COEF) == 0x07D07F10u);
	hrc7000_fm_tx(&dev, false);
	CHECK(REG(C7_SUBVOICE_COEF) == 0x07D07810u);
	hrc7000_set_subtone(&dev, true, HRC7000_TONE_CTCSS, 1000);
	hrc7000_fm_tx(&dev, true);
	CHECK(REG(C7_SUBVOICE_COEF) == 0x07D05010u);
	hrc7000_fm_tx(&dev, false);
	CHECK(REG(C7_SUBVOICE_COEF) == 0x07D02810u);
	dev.subaudio_dev = 0x90;
	hrc7000_fm_tx(&dev, true);	// capped at the field's top
	CHECK(REG(C7_SUBVOICE_COEF) == 0x07D0FF10u);
	// A warm restart finds the last 25 kHz value in the register: the init sets 375 Hz (0x32), not that
	hrc7000_power_on_init(&dev, 128, 20);
	CHECK(dev.subaudio_dev == 0x32 && REG(C7_SUBVOICE_COEF) == 0x07D03210u);
	hrc7000_fm_tx(&dev, false);
	CHECK(REG(C7_SUBVOICE_COEF) == 0x07D03210u);
	hrc7000_fm_tx(&dev, true);
	CHECK(REG(C7_SUBVOICE_COEF) == 0x07D06410u);
}

// FM receive audio (8.5): the half FM_ADDR_SW names, high byte first; the interrupt bit in the mask; the engine's
// system interrupt calls the hook for bit 14 and clears it, running or not
static int fm_hook_calls;
static void fm_hook(void) { fm_hook_calls++; REG(C7_SYS_INTERP_LIST) = 0; }	// the chip clears it on the write back

static void test_fm_rx_audio(void)
{
	setup();
	int16_t out[HRC7000_FM_RX_SAMPLES];
	for (uint32_t i = 0; i < HRC7000_FM_RX_SAMPLES; i++) {
		uint16_t a = (uint16_t)(i * 100u), b = (uint16_t)(0x8000u + i);
		buf[C7_FM_RX_AUDIO + 2u * i] = (uint8_t)(a >> 8);
		buf[C7_FM_RX_AUDIO + 2u * i + 1u] = (uint8_t)a;
		buf[C7_FM_RX_AUDIO + 512u + 2u * i] = (uint8_t)(b >> 8);
		buf[C7_FM_RX_AUDIO + 512u + 2u * i + 1u] = (uint8_t)b;
	}
	CHECK(C7_FM_RX_AUDIO == 0x4E0u && C7_FM_RX_AUDIO + 1024u == 0x8E0u);	// the datasheet's 0x160004E0..0x160008DF
	REG(C7_FM_ADDR_SW) = 0;
	CHECK(hrc7000_fm_rx_audio(&dev, out) == 0);
	REG(C7_FM_ADDR_SW) = 1;
	CHECK(hrc7000_fm_rx_audio(&dev, out) == HRC7000_FM_RX_SAMPLES);
	CHECK(out[0] == 0 && out[1] == 100 && out[255] == 25500);
	REG(C7_FM_ADDR_SW) = 2;
	CHECK(hrc7000_fm_rx_audio(&dev, out) == HRC7000_FM_RX_SAMPLES);
	CHECK(out[0] == -32768 && out[255] == -32768 + 255);
	REG(C7_FM_ADDR_SW) = 3;
	CHECK(hrc7000_fm_rx_audio(&dev, out) == 0);

	REG(C7_SYS_INTERP_MASK) = 0x1187Fu;
	hrc7000_fm_rx_audio_irq(&dev, true);
	CHECK(REG(C7_SYS_INTERP_MASK) == (0x1187Fu | C7_SYS_FM_RX));
	hrc7000_fm_rx_audio_irq(&dev, false);
	CHECK(REG(C7_SYS_INTERP_MASK) == 0x1187Fu);

	fm_hook_calls = 0;
	REG(C7_SYS_INTERP_LIST) = C7_SYS_FM_RX;
	hrc7000_dmr_isr_sys(&eng);	// no hook: cleared, nothing else
	CHECK(REG(C7_SYS_INTERP_CLEAR) == C7_SYS_FM_RX && fm_hook_calls == 0);
	eng.fm_rx = fm_hook;
	REG(C7_SYS_INTERP_LIST) = C7_SYS_FM_RX;
	REG(C7_SYS_INTERP_CLEAR) = 0;
	hrc7000_dmr_isr_sys(&eng);	// engine not running (FM): the hook still runs
	CHECK(fm_hook_calls == 1 && REG(C7_SYS_INTERP_CLEAR) == C7_SYS_FM_RX);
	REG(C7_SYS_INTERP_LIST) = 1u << 5;
	hrc7000_dmr_isr_sys(&eng);	// another bit: no call
	CHECK(fm_hook_calls == 1);
}

// Prompt FIFO push (8.4): 32 samples low byte first while AUDIO_CONTROL b31 is clear; nothing written when full
static void test_prompt_push(void)
{
	setup();
	int16_t s[C7_PROMPT_CHUNK];
	for (uint32_t i = 0; i < C7_PROMPT_CHUNK; i++) {
		s[i] = (int16_t)(0x1234 + (int32_t)i - 0x1000 * (int32_t)(i & 1u));
	}
	CHECK(hrc7000_prompt_push(&dev, s));
	CHECK(buf[C7_PROMPT_FIFO] == 0x34 && buf[C7_PROMPT_FIFO + 1] == 0x12);
	CHECK(buf[C7_PROMPT_FIFO + 2] == (uint8_t)(s[1] & 0xFF) && buf[C7_PROMPT_FIFO + 3] == (uint8_t)((uint16_t)s[1] >> 8));
	CHECK(buf[C7_PROMPT_FIFO + 62] == (uint8_t)(s[31] & 0xFF));
	memset(&buf[C7_PROMPT_FIFO], 0, 64);
	REG(C7_AUDIO_CONTROL) = C7_AUDIO_RING_FULL;
	CHECK(!hrc7000_prompt_push(&dev, s) && buf[C7_PROMPT_FIFO] == 0);
}

// A call heard before we key (an SFR keys after an AES call's PI header): its voice comes while we send, and its slot has
// the voice-access flag from our first listen slot on. Not after a call that ended, nor through a repeater
static void test_listen_to_a_call_heard_before(void)
{
	static const struct {
		uint8_t kind[2];
		bool repeater;
		uint32_t ctl;
	} cases[] = {
		{ { DMR_BURST_VOICE_LC_HEADER, DMR_BURST_PI_HEADER }, false, 0x8040 },
		{ { DMR_BURST_CSBK, DMR_BURST_PI_HEADER }, false, 0x8040 },	// its voice headers heard before a restart
		{ { DMR_BURST_VOICE_LC_HEADER, DMR_BURST_TERMINATOR_LC }, false, 0x40 },
		{ { DMR_BURST_CSBK, DMR_BURST_CSBK }, false, 0x40 },
		{ { DMR_BURST_VOICE_LC_HEADER, DMR_BURST_PI_HEADER }, true, 0x40 },
	};

	for (unsigned c = 0; c < sizeof cases / sizeof cases[0]; c++) {
		setup();
		const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = cases[c].repeater };
		hrc7000_dmr_configure(&eng, &cfg);
		hrc7000_dmr_run(&eng);
		for (int n = 0; n < 2; n++) {
			tick(false);
			tick(false);
			put_pi_header();
			deframe(rti(0, cases[c].kind[n], 1, 2, 0, 0));
		}
		CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 2, DMR_ACCESS_IMPOLITE));
		dmr_tx_burst_t h = { .kind = DMR_BURST_VOICE_LC_HEADER, .len = 9, .sync_override = DMR_SYNC_TS2 };
		CHECK(hrc7000_dmr_tx_queue(&eng, &h));
		hrc7000_dmr_tx_listen(&eng);
		tick(true);
		tick(true);
		if (REG(C7_LAYER2_TXRX_CTRL) != cases[c].ctl) {
			printf("FAIL a call heard before we key, case %u: TXRX_CTRL %x\n", c, (unsigned)REG(C7_LAYER2_TXRX_CTRL));
			failures++;
		}
	}
}

// An SFR's repeat: the send sync follows each burst's family (MS when none is asked), and with tx_listen the other
// slot is received between our bursts; without it, nothing is taken while sending
static void test_tx_sync_and_listen(void)
{
	setup();
	hrc7000_dmr_run(&eng);
	const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = false };
	hrc7000_dmr_configure(&eng, &cfg);
	tick(false);
	count_kind(0xFF, NULL);

	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_IMPOLITE));
	dmr_tx_burst_t h = { .kind = DMR_BURST_VOICE_LC_HEADER, .len = 9, .sync_override = DMR_SYNC_TS2 };
	dmr_tx_burst_t a = voice(0, 0x11);
	CHECK(hrc7000_dmr_tx_queue(&eng, &h) && hrc7000_dmr_tx_queue(&eng, &a));
	tick(true);
	CHECK(REG(C7_SEND_DATA_SYNC_H) == 0xD7557F && REG(C7_SEND_DATA_SYNC_L) == 0x5FF7F5);
	// The other slot: closed, and a burst heard there is not taken
	tick(true);
	CHECK(REG(C7_LAYER2_TXRX_CTRL) == 0);
	deframe(rti(0, DMR_BURST_VOICE_LC_HEADER, 1, 2, 0, 0));
	CHECK(count_kind(DMR_EV_BURST_RX, NULL) == 0);
	// Voice A without an override: MS sync again
	tick(true);
	CHECK(REG(C7_SEND_DATA_SYNC_H) == 0xD5D7F7 && REG(C7_SEND_DATA_SYNC_L) == 0x7FD757);

	CHECK(REG(C7_LAYER2_CONTROL) == 0xC3);	// aligned with nothing received: our own timing
	hrc7000_dmr_tx_listen(&eng);
	CHECK(REG(C7_LAYER2_CONTROL) == 0xCB);	// the receiver follows the other station's slot edges
	tick(true);
	CHECK(REG(C7_LAYER2_TXRX_CTRL) == 0x40);
	deframe(rti(0, DMR_BURST_VOICE_LC_HEADER, 1, 2, 0, 0));
	dmr_burst_t b;
	CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && b.ts == 1 && b.sync == DMR_SYNC_TS1);
	// The call's voice follows: its slot gets the voice-access flag (0x40 alone loses bursts B-F), until the terminator
	tick(true);
	tick(true);
	CHECK(REG(C7_LAYER2_TXRX_CTRL) == 0x8040);
	// Its terminator with the chip's RS flag (wrong at times while we send, gotchas 14.1): passed on, marked bad
	deframe(rti(0, DMR_BURST_TERMINATOR_LC, 1, 2, 0, 0) | (1u << 25));
	CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && b.kind == DMR_BURST_TERMINATOR_LC && !b.crc_ok);
	tick(true);
	tick(true);
	CHECK(REG(C7_LAYER2_TXRX_CTRL) == 0x40);

	// A new transmission listens only when asked again, and writes its first sync even if unchanged
	hrc7000_dmr_tx_abort(&eng);
	tick(true);
	CHECK(!hrc7000_dmr_is_transmitting(&eng));
	REG(C7_SEND_DATA_SYNC_H) = 0;
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	CHECK(REG(C7_LAYER2_CONTROL) == 0xC3);
	CHECK(hrc7000_dmr_tx_queue(&eng, &a));
	tick(true);
	CHECK(REG(C7_SEND_DATA_SYNC_H) == 0xD5D7F7);
	tick(true);
	CHECK(REG(C7_LAYER2_TXRX_CTRL) == 0);
	hrc7000_dmr_tx_listen(&eng);
	CHECK(REG(C7_LAYER2_CONTROL) == 0xCB);	// own timing: the receiver follows the other station's slot edges
	hrc7000_dmr_tx_abort(&eng);
	tick(true);
	hrc7000_dmr_tx_listen(&eng);	// not sending: ignored
	CHECK(!eng.tx_listen);
	count_kind(0xFF, NULL);
}

// A burst heard right after one of ours, on a board whose receiver settles in it (BOARD_RX_SETTLES, modem-hrc7000.md
// 5.4): through its first half the symbols grow and the caller's frequency offset fades out of them, so the chip
// slices some wrong. The tap's second area holds the soft values
#define SETTLE_SYMS	54	// those before the middle field
static uint8_t settle_air[27];	// the voice sent

// Symbol k's soft value: an inner one 1.5 growing to 6.4 (8 if the receiver settled before the burst: size under 0), an
// outer one three times that, all of it size percent; ofs at the burst's start falls to 0 at the middle field. Some of the last bit is noise
static int settle_value(int k, int size, int ofs, unsigned seed)
{
	int dibit = (settle_air[k / 4] >> (6 - 2 * (k % 4))) & 3;
	int inner = size < 0 ? 8 * 32 * -size / 100 : k >= SETTLE_SYMS ? 8 * 32 : (48 + 3 * k) * size / 100;
	int x = ((dibit & 1) ? 3 : 1) * inner * ((dibit & 2) ? 1 : -1);
	if (k < SETTLE_SYMS && size > 0) {
		x += ofs * 32 * (SETTLE_SYMS - k) / SETTLE_SYMS;
	}
	x += (int)((seed * 2654435761u + (unsigned)k * 40503u) >> 16) % 33 - 16;
	return x < 0 ? -((16 - x) / 32) : (x + 16) / 32;
}

// Both areas hold those before the middle field, the first with six bits a value; the chip's reading into chip
static void settle_put(uint8_t chip[27], int size, int ofs, unsigned seed)
{
	memcpy(chip, settle_air, 27);
	for (int k = 0; k < SETTLE_SYMS; k++) {
		int x = settle_value(k, size, ofs, seed), sh = 6 - 2 * (k % 4);
		uint8_t v = (uint8_t)(x > 0 ? 0x40 | (-x & 0x3F) : -x);
		buf[C7_RX_RAM + 0x1C8 + 48 + 2 * k] = v;
		buf[C7_RX_RAM + 0x48 + 48 + 2 * k] = v & 0x3F;
		chip[k / 4] = (uint8_t)((chip[k / 4] & ~(3 << sh)) | ((x > 0 ? 2 : 0) | (x > 16 || x < -16)) << sh);
	}
}

static int settle_wrong(const uint8_t *voice)
{
	int n = 0;
	for (int i = 0; i < 27; i++) {
		n += __builtin_popcount((unsigned)(voice[i] ^ settle_air[i]));
	}
	return n;
}

// The engine sending for ticks (0: not), our second burst left empty or not, ready to report a voice burst
static void settle_setup(int ticks, bool gap)
{
	setup();
	hrc7000_dmr_run(&eng);
	const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = false };
	hrc7000_dmr_configure(&eng, &cfg);
	tick(false);
	tick(false);
	if (ticks != 0) {
		CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_IMPOLITE));
		dmr_tx_burst_t h = { .kind = DMR_BURST_VOICE_LC_HEADER, .len = 9 };
		dmr_tx_burst_t empty = { .kind = DMR_BURST_EMPTY };
		CHECK(hrc7000_dmr_tx_queue(&eng, &h) && hrc7000_dmr_tx_queue(&eng, gap ? &empty : &h) &&
		      hrc7000_dmr_tx_queue(&eng, &h));
		hrc7000_dmr_tx_listen(&eng);
		for (int i = 0; i < ticks; i++) {
			tick(true);
		}
	}
	count_kind(0xFF, NULL);
}

// The voice reported for the chip's reading, whether it was sliced again
static bool settle_report(const uint8_t chip[27], dmr_burst_t *b)
{
	memcpy(&buf[C7_VOICE_RAM], chip, 27);
	deframe(rti(1, 0, 1, 2, 1, 0));
	CHECK(count_kind(DMR_EV_BURST_RX, b) == 1 && b->kind == DMR_BURST_VOICE);
	bool again = eng.st.rx_settle != 0u;
	hrc7000_dmr_tx_abort(&eng);
	tick(true);
	count_kind(0xFF, NULL);
	return again;
}

static void test_tx_listen_settle(void)
{
	static const struct {
		const char *what;
		int ticks;		// since our transmission began: our first burst is on air from tick 1 to 2; 0 not sending
		// What the second area holds. TAP_GAP: this burst, and the slot after our first burst was left empty
		enum { TAP_THIS, TAP_OTHER, TAP_OTHER_END, TAP_SETTLED, TAP_STRONG, TAP_EMPTY, TAP_RESIDUE, TAP_GAP } tap;
		bool again;
		bool steady;		// dev.rx_settles left off
	} cases[] = {
		{ "right after ours", 4, TAP_THIS, true, false },
		{ "after an empty slot of ours", 4, TAP_GAP, true, false },
		{ "another burst in the second area", 4, TAP_OTHER, false, false },
		{ "another burst from the second voice frame on", 4, TAP_OTHER_END, false, false },
		{ "nothing in the second area", 4, TAP_EMPTY, false, false },
		{ "only noise in the second area", 4, TAP_RESIDUE, false, false },
		{ "settled", 4, TAP_SETTLED, false, false },
		{ "soft values over 31", 4, TAP_STRONG, true, false },
		{ "before our first burst", 2, TAP_THIS, false, false },
		{ "nothing being sent", 0, TAP_THIS, false, false },
		{ "an RF section not known to settle", 4, TAP_THIS, false, true },
	};
	uint8_t chip[27];
	dmr_burst_t b;

	for (unsigned c = 0; c < sizeof cases / sizeof cases[0]; c++) {
		settle_setup(cases[c].ticks, cases[c].tap == TAP_GAP);
		dev.rx_settles = !cases[c].steady;
		for (int i = 0; i < 27; i++) {
			settle_air[i] = (uint8_t)(0x9Au + 0x47u * (unsigned)i);
		}
		settle_put(chip, cases[c].tap == TAP_SETTLED ? -100 : cases[c].tap == TAP_STRONG ? 170 : 100, 0, c);
		for (int i = 0; i < 9 && cases[c].tap == TAP_OTHER; i++) {
			chip[i] ^= 0x88u;
		}
		if (cases[c].tap == TAP_OTHER_END) {
			chip[9] ^= 0x88u;
		}
		if (cases[c].tap == TAP_EMPTY || cases[c].tap == TAP_RESIDUE) {	// 2: too small to check a sign
			memset(&buf[C7_RX_RAM + 0x1C8], cases[c].tap == TAP_EMPTY ? 0 : 2, 264);
		}
		bool again = settle_report(chip, &b);
		if (again != cases[c].again || memcmp(b.payload, again ? settle_air : chip, 27) != 0) {
			printf("FAIL settling receiver, %s: sliced again %d, %d bits wrong\n", cases[c].what, again,
			       settle_wrong(b.payload));
			failures++;
		}
	}

	// Callers off frequency by up to 1.2 kHz (1 at the burst's start for each 100 Hz) and with less or more deviation:
	// silence, the same frame three times, and other voice
	static const int sizes[] = { 75, 90, 100, 110, 133 };
	static const uint8_t silence[9] = { 0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, 0x00, 0x2A, 0x6B };
	for (int at = 0; at < 25 * 5; at++) {
		int wrong = 0, most = 0, read = 0, ofs = at / 5 - 12, size = sizes[at % 5];
		for (unsigned n = 0; n < 40; n++) {
			settle_setup(4, false);
			dev.rx_settles = true;
			for (unsigned i = 0; i < 27; i++) {
				settle_air[i] = n < 8 ? silence[i % 9] : (uint8_t)(((n * 27u + i + 1u) * 2654435761u) >> 21);
			}
			settle_put(chip, size, ofs, n);
			CHECK(settle_report(chip, &b));
			int w = settle_wrong(b.payload);
			wrong += w;
			most = w > most ? w : most;
			read += settle_wrong(chip);
		}
		if (most > 3 || read < 40 * 8) {
			printf("FAIL settling receiver, offset %d, size %d: %d bits wrong in 40 bursts, %d in one; the chip's reading "
			       "%d\n", ofs, size, wrong, most, read);
			failures++;
		}
	}
	// A receiver that settled before the burst: never worse than the chip's reading, and right with little deviation too,
	// where the chip reads outer symbols as inner ones
	static const int settled[] = { 65, 70, 75, 90, 100, 110, 133 };
	for (unsigned n = 0; n < 7 * 40; n++) {
		settle_setup(4, false);
		dev.rx_settles = true;
		for (unsigned i = 0; i < 27; i++) {
			settle_air[i] = n < 40 ? silence[i % 9] : (uint8_t)(((n * 27u + i + 1u) * 2654435761u) >> 21);
		}
		settle_put(chip, -settled[n % 7], 0, n);
		(void)settle_report(chip, &b);
		if (settle_wrong(b.payload) != 0) {
			printf("FAIL settled receiver, size %d: %d bits wrong, the chip's reading %d\n", settled[n % 7],
			       settle_wrong(b.payload), settle_wrong(chip));
			failures++;
		}
	}
	dev.rx_settles = false;
}

// A BS's outbound RC burst heard while we send (ETSI TS 102 361-1 6.4.2): no sync, so the chip reports nothing. The
// receive tap is read before each of our bursts: the first area's field after the CACH, or the second's from its soft
// values. One DMR_EV_RC per RC burst, DMR_RC_WEAK when it had many bit errors or only its symbols match (the timing
// off); none for unchanged areas, another color code or a burst that isn't an RC; one when both areas changed with an
// RC. None for the cease both areas still hold from the last transmission
static void soft_field(uint8_t *soft, const uint8_t field[6], uint8_t mark)
{
	for (int i = 0; i < 96; i++) {
		bool bit = i < 48 ? (field[i / 8] >> (7 - i % 8)) & 1 : (mark >> (i % 8)) & 1;
		soft[i] = bit ? (uint8_t)(0x7F - (i % 31)) : (uint8_t)(i % 31);	// 7-bit signed soft values, negative = 1
	}
}

// An area as the receiver leaves it some half symbols late (odd): each soft value halfway between two symbols'
// (0 outside the field), the hard bits from them, over the first 6 symbols' soft values. The field's first symbols are
// then in the 6 burst symbols before it, where the area keeps them; the rest of the burst is voice. hard NULL: the
// second area, soft values only
static void late_field(uint8_t *hard, const uint8_t field[6], int halves)
{
	int8_t x[24];
	uint8_t *soft = &buf[C7_RX_RAM + (hard != NULL ? 0x48 : 0x1C8)];

	dmrFecFieldSymbols(field, x);
	for (int k = 24; k < 34 + 98; k++) {	// the rest of the burst: voice-like symbols, outer ones
		soft[2 * k] = (uint8_t)((((k * 37) >> 2) & 1 ? 21 : -21) & 0x7F);
	}
	if (hard != NULL) {
		memset(hard, 0, 6);
	}
	for (int i = -6; i < 24; i++) {
		int j = i + halves / 2;
		int v = ((j >= 0 && j < 24 ? x[j] : 0) + (j >= -1 && j < 23 ? x[j + 1] : 0)) * 7 / 2;
		if (i < 0) {	// burst symbols 48-53: the info bits' last, then the slot type's (modem-hrc6000.md 5.8)
			soft[2 * (i == -6 ? 34 + 48 : 24 + 5 + i)] = (uint8_t)(v & 0x7F);
			continue;
		}
		if (hard == NULL) {
			soft[2 * i] = (uint8_t)(v & 0x7F);
			continue;
		}
		uint8_t dibit = (uint8_t)((v < 0 ? 2 : 0) | (v < -14 || v > 14 ? 1 : 0));

		hard[i / 4] |= (uint8_t)(dibit << (6 - 2 * (i % 4)));
		if (i >= 6) {
			soft[2 * i] = (uint8_t)(v & 0x7F);
		}
	}
}

static void test_tx_listen_rc(void)
{
	setup();
	hrc7000_dmr_run(&eng);
	const dmr_config_t cfg = { .own_id = 1234, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_set_cc_filter(&eng, 2);
	tick(false);
	count_kind(0xFF, NULL);
	uint8_t field[6];
	static const uint8_t sync[6] = { 0x75, 0x5F, 0xD7, 0xDF, 0x75, 0xF7 };
	int listened = 0, rcs = 0;
	dmrFecRcField(2, DMR_RC_CEASE, field);	// the last transmission's cease, in both areas
	memcpy(&buf[C7_RX_RAM + 0x30 + 3], field, 6);
	soft_field(&buf[C7_RX_RAM + 0x1C8], field, 9);
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	hrc7000_dmr_tx_listen(&eng);
	for (int k = 0; k < 64 && listened < 16; k++) {
		if (hrc7000_dmr_tx_queue_space(&eng) > 0) {
			dmr_tx_burst_t v = voice((uint8_t)(k % 6), 0x11);
			CHECK(hrc7000_dmr_tx_queue(&eng, &v));
		}
		tick(true);
		if ((REG(C7_LAYER2_TXRX_CTRL) & 0xFFu) != 0x40u) {	// receive (TXRX_RX)
			continue;
		}
		listened++;	// a listen slot: what the BS sends lands in the tap
		uint8_t *hard = &buf[C7_RX_RAM + 0x30 + 3], *soft = &buf[C7_RX_RAM + 0x1C8];
		switch (listened) {
		case 1:	// nothing new: the areas hold the last transmission's cease
			break;
		case 2:	// a cease with 5 bit errors, first area
			dmrFecRcField(2, DMR_RC_CEASE, field);
			field[1] ^= 0x92;
			field[3] ^= 0x11;
			memcpy(hard, field, 6);
			hard[6] = 2;
			break;
		case 3:	// another color code
			dmrFecRcField(3, DMR_RC_CEASE, field);
			memcpy(hard, field, 6);
			hard[6] = 3;
			break;
		case 4:	// a cease, second area (soft values)
			dmrFecRcField(2, DMR_RC_CEASE, field);
			soft_field(soft, field, 4);
			break;
		case 5:	// a voice sync, first area
			memcpy(hard, sync, 6);
			hard[6] = 5;
			break;
		case 6:	// both areas changed, each with a cease: one RC
			dmrFecRcField(2, DMR_RC_CEASE, field);
			memcpy(hard, field, 6);
			hard[6] = 6;
			soft_field(soft, field, 6);
			break;
		case 7:	// a cease half a symbol late: too many bit errors, but its symbols match
			dmrFecRcField(2, DMR_RC_CEASE, field);
			late_field(hard, field, 1);
			hard[6] = 7;
			break;
		case 8:	// and 3.5 symbols late, as after a minute
			late_field(hard, field, 7);
			hard[6] = 8;
			break;
		case 9:	// the same in the second area: the receiver came up with its slots the other way round
			late_field(NULL, field, 7);
			break;
		case 10:	// a new voice byte, the soft values still case 8's cease: none
			hard[6] = 10;
			break;
		case 11:	// in one read a cease only the first area's symbols fit and one whole in the second: not weak
			late_field(hard, field, 3);
			hard[6] = 11;
			soft_field(soft, field, 11);
			break;
		case 12:	// in one read a cease with 4 bit errors in the first area and one whole in the second: not weak
			dmrFecRcField(2, DMR_RC_CEASE, field);
			memcpy(hard, field, 6);
			hard[1] ^= 0x81;
			hard[4] ^= 0x18;
			hard[6] = 12;
			soft_field(soft, field, 12);
			break;
		case 13:	// a cease only the first area's symbols fit, and something else new in the second: weak
			late_field(hard, field, 5);
			hard[6] = 13;
			soft_field(soft, sync, 13);
			break;
		case 14: {	// a late cease in the second area with strong symbols, over 32: 7-bit values while we send
			late_field(NULL, field, 9);
			int bumped = 0;
			for (int i = 8; i < 24 && bumped < 2; i++) {
				int v = soft[2 * i] & 0x7F;
				v = v >= 64 ? v - 128 : v;
				if (v >= 17 || v <= -17) {
					soft[2 * i] = (uint8_t)((v > 0 ? 33 : -33) & 0x7F);
					bumped++;
				}
			}
			CHECK(bumped == 2);
			break;
		}
		case 15: {	// a weak other command in the first area's bits, a late cease in the second: the cease
			uint8_t other[6];
			dmrFecRcField(2, 2, other);
			other[2] ^= 0x1F;
			memcpy(hard, other, 6);
			hard[6] = 15;
			late_field(NULL, field, 5);
			break;
		}
		}
		dmr_event_t evs[32];
		static dmr_burst_t bs[32];
		int n = drain(evs, bs, 32);
		for (int i = 0; i < n; i++) {
			if (evs[i].kind == DMR_EV_RC) {
				CHECK(evs[i].arg == dmrFecRcInfo(DMR_RC_CEASE));
				CHECK(evs[i].flags == (rcs == 0 || (rcs >= 3 && rcs <= 5) || rcs >= 8 ? DMR_RC_WEAK : 0));
				rcs++;
			}
		}
	}
	tick(true);	// the read after the last listen slot
	dmr_event_t evs[32];
	static dmr_burst_t bs[32];
	int n = drain(evs, bs, 32);
	for (int i = 0; i < n; i++) {
		rcs += evs[i].kind == DMR_EV_RC;
	}
	CHECK(listened >= 15);
	CHECK(rcs == 11 && eng.st.rc_tap == 11);
	hrc7000_dmr_tx_abort(&eng);
	tick(true);
	count_kind(0xFF, NULL);
}

// A fresh cease in the first slot listened to counts, though the tap held the last transmission's cease when it began
static void test_tx_listen_rc_first(void)
{
	setup();
	hrc7000_dmr_run(&eng);
	const dmr_config_t cfg = { .own_id = 1234, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_set_cc_filter(&eng, 2);
	tick(false);
	count_kind(0xFF, NULL);
	uint8_t field[6];
	uint8_t *hard = &buf[C7_RX_RAM + 0x30 + 3];
	dmrFecRcField(2, DMR_RC_CEASE, field);
	memcpy(hard, field, 6);
	hard[6] = 1;
	soft_field(&buf[C7_RX_RAM + 0x1C8], field, 1);
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	hrc7000_dmr_tx_listen(&eng);
	int listened = 0, rcs = 0, due = -1;
	for (int k = 0; k < 12 && listened < 3; k++) {
		if (hrc7000_dmr_tx_queue_space(&eng) > 0) {
			dmr_tx_burst_t v = voice((uint8_t)(k % 6), 0x11);
			CHECK(hrc7000_dmr_tx_queue(&eng, &v));
		}
		tick(true);
		if (k == due) {
			hard[6] = 2;	// the site's cease again, a new burst, in the first slot listened to
		}
		dmr_event_t evs[32];
		static dmr_burst_t bs[32];
		int n = drain(evs, bs, 32);
		for (int i = 0; i < n; i++) {
			if (evs[i].kind == DMR_EV_RC) {
				CHECK(evs[i].arg == dmrFecRcInfo(DMR_RC_CEASE) && evs[i].flags == 0);
				rcs++;
			}
		}
		if ((REG(C7_LAYER2_TXRX_CTRL) & 0xFFu) == 0x40u && ++listened == 1) {
			due = k + 1;	// set up now, received in the slot after
		}
	}
	CHECK(listened >= 3);
	CHECK(rcs == 1 && eng.st.rc_tap == 1);
	hrc7000_dmr_tx_abort(&eng);
	tick(true);
	count_kind(0xFF, NULL);
}

// An aligned start (an SFR's repeat): LAYER2_CONTROL left passive so the receiver keeps its slot sync, the TX slot
// built from the receive slot (SLOTON b5), and our slot picked by its number in LAYER2_STATUS b31: the other chip slot
// than the received bursts' for another TS, the same one for the same TS
static void test_tx_aligned(void)
{
	for (int same_ts = 0; same_ts < 2; same_ts++) {
		setup();
		hrc7000_dmr_run(&eng);
		const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = false };
		hrc7000_dmr_configure(&eng, &cfg);
		tick(false);
		deframe(rti(0, DMR_BURST_VOICE_LC_HEADER, 1, 2, 1, 0));	// TS1 sync, chip slot 1
		dmr_burst_t b;
		CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && b.ts == 1);
		count_kind(0xFF, NULL);
		REG(C7_LAYER2_CONTROL) = 0xC0;
		REG(C7_LAYER2_SLOTON) = 0;
		CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, same_ts ? 1 : 2, DMR_ACCESS_IMPOLITE));
		CHECK(REG(C7_LAYER2_CONTROL) == 0xC0 && REG(C7_LAYER2_SLOTON) == 0x25);
		CHECK(REG(C7_LAYER2_TXRX_CTRL) == 0);
		hrc7000_dmr_tx_listen(&eng);
		CHECK(REG(C7_LAYER2_CONTROL) == 0xC0 && REG(C7_LAYER2_TXRX_CTRL) == 0x8040);	// the next inbound slot is heard
		dmr_tx_burst_t a = voice(0, 0x11);
		CHECK(hrc7000_dmr_tx_queue(&eng, &a));
		REG(C7_LAYER2_STATUS) = 1u << 31;	// the coming slot: chip slot 1, the received one
		tick(true);
		CHECK(REG(C7_LAYER2_TXRX_CTRL) == (same_ts ? 0x80u : 0x8040u));
		// What the HIL test reads (diag txh): the first TX tick a slot after the last receive one, b31 and whether
		// the next slot was ours
		CHECK(eng.st.txa_rx_us == 300 && eng.st.txa_est == (same_ts ? 3u : 1u));
		tick(true);
		CHECK(REG(C7_LAYER2_TXRX_CTRL) == (same_ts ? 0x8040u : 0x80u));
		hrc7000_dmr_tx_abort(&eng);
		tick(true);
		count_kind(0xFF, NULL);
	}
}

// Through a repeater (BS-sourced bursts): the TX slot comes from the CACH TC, locked over TC_LOCK bursts that
// alternate; an aligned start before the lock keeps receiving and arms once locked, and is refused (nothing sent)
// when the lock never comes. A single burst's TC is not trusted (issue 72)
static void deframe_at(uint32_t info, uint32_t us)	// us after the last timeslot interrupt
{
	now += us;
	deframe(info);
	now -= us;
}

// A repeater start that listens: what the tap took while it waited for the lock (a cease the site sent before we
// keyed), or in the slot before our first burst, isn't this transmission's; a cease after our first burst counts
static void test_tx_listen_rc_lock_wait(void)
{
	setup();
	hrc7000_dmr_run(&eng);
	const dmr_config_t cfg = { .own_id = 1234, .cc = 5, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_set_cc_filter(&eng, 5);
	uint8_t field[6];
	uint8_t *hard = &buf[C7_RX_RAM + 0x30 + 3];
	dmrFecRcField(5, DMR_RC_CEASE, field);
	REG(C7_LAYER2_SLOTON) = 0;
	for (int k = 0; k < 4; k++) {		// four bursts, TC alternating: locked with the last
		tick(false);
		deframe_at(rti(0, 9, 5, 1, 0, (uint8_t)(k & 1)), 25000);
		if (k == 0) {
			CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_IMPOLITE));
			hrc7000_dmr_tx_listen(&eng);
		}
		if (k == 2) {			// the site's cease, heard in the wait
			memcpy(hard, field, 6);
			hard[6] = 1;
		}
		count_kind(0xFF, NULL);
	}
	CHECK(hrc7000_dmr_is_transmitting(&eng));
	// The tap is read where a listened slot gives way to ours, from the second time (the first was still arming). A
	// tick sets up the slot after it: a write between two ticks is what the slot in progress received
	int rcs = 0, turns = 0, reads = 0, before = -1;
	uint32_t last = 0;
	for (int k = 0; k < 16 && reads < 2; k++) {
		if (hrc7000_dmr_tx_queue_space(&eng) > 0) {
			dmr_tx_burst_t v = voice((uint8_t)(k % 6), 0x11);
			CHECK(hrc7000_dmr_tx_queue(&eng, &v));
		}
		tick(k > 0);
		rcs += count_kind(DMR_EV_RC, NULL);
		count_kind(0xFF, NULL);
		uint32_t txrx = REG(C7_LAYER2_TXRX_CTRL) & 0xFFu;
		bool turn = last == 0x40u && txrx == 0x80u;
		last = txrx;
		if (turn && ++turns == 1) {
			hard[6] = 3;	// the site's cease again, in the slot before our first burst
		} else if (turn && ++reads == 1) {
			before = rcs;
			hard[6] = 2;	// and in the slot after it
		}
	}
	CHECK(reads == 2 && before == 0);
	CHECK(rcs == 1 && eng.st.rc_tap == 1);
	hrc7000_dmr_tx_abort(&eng);
	tick(true);
	count_kind(0xFF, NULL);
}

static void test_tx_repeater_lock(void)
{
	// The repeater's slots: slot n (started at the n-th tick from here) carries TC n & 1. Its burst's deframe comes
	// late in slot n, or just after the interrupt that starts slot n + 1; the first TX-vector interrupt a slot after
	// the last receive one, or 5 ms after it in the same slot: every way the same lock and TX slot. A start that
	// listens receives in every slot from the arming that isn't ours
	for (int mode = 0; mode < 8; mode++) {
		int early = mode & 1, same = (mode >> 1) & 1;
		uint32_t other = mode >> 2 ? 0x40u : 0u;
		for (int ts = 1; ts <= 2; ts++) {
			setup();
			hrc7000_dmr_run(&eng);
			const dmr_config_t cfg = { .own_id = 1234, .cc = 5, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
			hrc7000_dmr_configure(&eng, &cfg);
			hrc7000_dmr_set_cc_filter(&eng, 1);
			hrc7000_dmr_set_cc_filter(&eng, -1);
			hrc7000_dmr_configure(&eng, &cfg);
			CHECK(eng.cc_filter == -1 && REG(C7_LOCAL_CC) == (LOCAL_CC_ANY | 1u));
			CHECK(REG(C7_LAYER2_CONTROL) == 0xC4);	// through a repeater: TX slots follow the receiver
			int n = -1;
			REG(C7_LAYER2_SLOTON) = 0;
			for (int k = 0; k < 4; k++) {		// four bursts, TC alternating: locked with the last
				CHECK(REG(C7_LOCAL_CC) == (LOCAL_CC_ANY | 1u));	// the lock wait hears every code
				tick(false);
				n++;
				if (early) {
					if (k > 0) {
						deframe_at(rti(0, 9, 1, 1, 0, (uint8_t)((k - 1) & 1)), 2000);
					}
				} else {
					deframe_at(rti(0, 9, 1, 1, 0, (uint8_t)(k & 1)), 25000);
				}
				if (k == early) {	// the call starts after the first burst: it waits, receiving, for the lock
					CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, (int8_t)ts, DMR_ACCESS_IMPOLITE));
					if (other != 0) {
						hrc7000_dmr_tx_listen(&eng);
					}
					dmr_tx_burst_t a = voice(0, 0x11);
					CHECK(hrc7000_dmr_tx_queue(&eng, &a));
				}
				count_kind(0xFF, NULL);
			}
			if (early) {
				CHECK(REG(C7_LOCAL_CC) == (LOCAL_CC_ANY | 1u));
				tick(false);
				n++;
				deframe_at(rti(0, 9, 1, 1, 0, 1), 2000);
			}
			CHECK(eng.st.rx_lc_header == 0 && hrc7000_dmr_is_transmitting(&eng) && REG(C7_LAYER2_SLOTON) == 0);
			tick(false);				// arms: no LAYER2 write but TXRX
			n++;
			CHECK(REG(C7_LAYER2_SLOTON) == 0 && REG(C7_LAYER2_CONTROL) == 0xC4 && REG(C7_LAYER2_TXRX_CTRL) == other);
			CHECK((REG(C7_LOCAL_CC) & 0xFu) == 5 && eng.st.tx_rejected == 0);
			REG(C7_LAYER2_STATUS) = 1u << 31;	// not used through a repeater
			for (int i = 0; i < 2; i++) {		// the TX slot decided at each tick is the next one, n + 1
				if (i == 0 && same) {
					now -= 25000;		// 5 ms after the receive tick: the same slot
				} else {
					n++;
				}
				tick(true);
				CHECK(REG(C7_LAYER2_TXRX_CTRL) == (((n + 1) & 1) == ts - 1 ? 0x80u : other));
			}
			hrc7000_dmr_tx_abort(&eng);
			tick(true);
			count_kind(0xFF, NULL);
		}
	}

	// No lock (TC stuck): refused after the wait, nothing armed
	setup();
	hrc7000_dmr_run(&eng);
	const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	hrc7000_dmr_configure(&eng, &cfg);
	tick(false);
	deframe(rti(0, 9, 1, 1, 0, 0));
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_IMPOLITE));
	int rejected = 0;
	for (int i = 0; i < 40 && hrc7000_dmr_is_transmitting(&eng); i++) {
		tick(false);
		deframe(rti(0, 9, 1, 1, (uint8_t)(i & 1), 0));
		rejected += count_kind(DMR_EV_TX_REJECTED, NULL);
	}
	CHECK(!hrc7000_dmr_is_transmitting(&eng) && eng.st.tx_rejected == 1 && rf_on_calls == 0 && rejected == 1);

	// The repeater fades in the wait: the receiver restarts, and burst F's field still comes from our RAM
	setup();
	hrc7000_dmr_run(&eng);
	hrc7000_dmr_configure(&eng, &cfg);
	tick(false);
	deframe(rti(0, 9, 1, 1, 0, 0));
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_IMPOLITE));
	uint32_t restarts = eng.st.rx_restarts;
	for (int i = 0; i < 18; i++) {
		tick(false);
	}
	CHECK(eng.st.rx_restarts != restarts);
	CHECK(hrc7000_dmr_is_transmitting(&eng) && REG(C7_VOICE_EMB_CTRL) == 0x00);
}

// A direct mode station with BS sync (a simplex hotspot) keys every other slot with no CACH, so the TC the chip reports
// is junk. Its bursts go up with no slot number (the call layer takes them on any TS) and an aligned reply keys in the
// other chip slot than theirs, as after MS sync, with no wait for a TC lock that never comes (issue 928). A base
// station on both slots with the TC alternating gets slot numbers once locked, and a repeater channel always does
static void test_rx_bs_direct_call(void)
{
	for (int tc = 0; tc < 2; tc++) {
		setup();
		hrc7000_dmr_run(&eng);
		const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = false };
		hrc7000_dmr_configure(&eng, &cfg);
		int bursts = 0, labeled = 0;
		for (int k = 0; k < 12; k++) {		// a header and voice A-F every other slot, chip slot 1, TC constant
			tick(false);
			tick(false);
			deframe_at(rti(k == 0 ? 0 : (uint8_t)((k - 1) % 6 + 1), k == 0 ? DMR_BURST_VOICE_LC_HEADER : 0, 1, 1,
				       1, (uint8_t)tc), 25000);
			dmr_burst_t b = { 0 };
			bursts += count_kind(DMR_EV_BURST_RX, &b);
			labeled += b.ts != 0;
		}
		CHECK(bursts == 12 && labeled == 0 && eng.st.last_ts == 0);
		CHECK(eng.tc_slot[0] == 0 && eng.tc_slot[1] == 0);
		// An aligned reply on TS1 (the station's chip slot counts as TS2, as after MS sync): armed at once, no lock wait
		REG(C7_LAYER2_SLOTON) = 0;
		CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_IMPOLITE));
		CHECK(!eng.tx_bs && REG(C7_LAYER2_SLOTON) == 0x25 && eng.tx_chip_slot == 0);
		dmr_tx_burst_t a = voice(0, 0x11);
		CHECK(hrc7000_dmr_tx_queue(&eng, &a));
		for (int i = 0; i < 40; i++) {		// past TC_LOCK_WAIT_TICKS: still sending
			tick(true);
		}
		CHECK(eng.st.tx_rejected == 0 && hrc7000_dmr_is_transmitting(&eng));
		hrc7000_dmr_tx_abort(&eng);
		tick(true);
		count_kind(0xFF, NULL);
	}
	// A base station on a simplex channel: both slots, TC alternating. Numbered from the burst that locks, and on
	// through a missed burst (k == 6): unnumbered there, the other slot's bursts would be taken as ours
	for (int rpt = 0; rpt < 2; rpt++) {
		setup();
		hrc7000_dmr_run(&eng);
		const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = rpt != 0 };
		hrc7000_dmr_configure(&eng, &cfg);
		for (int k = 0; k < 10; k++) {
			tick(false);
			if (k == 6) {
				continue;
			}
			deframe_at(rti(0, 9, 1, 1, (uint8_t)(k & 1), (uint8_t)(k & 1)), 25000);
			dmr_burst_t b = { 0 };
			CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1);
			CHECK(b.ts == (rpt || k >= 3 ? (k & 1) + 1 : 0));
		}
	}
}

// A BS signal on both slots, as a control channel sends. Once the TC lock holds, each slot tick
// names the TS starting there and carries the AT bit of the last CACH naming it; the short LC is reported when it
// changes, only from a BS signal, task-side; an MBC continuation is delivered whatever the chip's CRC flag, a CSBK with
// one is not
static void test_rx_control_channel(void)
{
	setup();
	hrc7000_dmr_run(&eng);
	const dmr_config_t cfg = { .own_id = 1234, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	hrc7000_dmr_configure(&eng, &cfg);
	count_kind(0xFF, NULL);
	// Slot k carries TC k & 1, its CSBK deframed late in the slot; TS2's inbound is busy (AT 1), TS1's free
	int good = 0, unknown = 0, bad = 0;
	for (int k = 0; k < 12; k++) {
		tick(false);
		dmr_event_t evs[8];
		dmr_burst_t bs[8];
		int n = drain(evs, bs, 8);
		for (int i = 0; i < n; i++) {
			if (evs[i].kind != DMR_EV_SLOT_TICK) {
				continue;
			}
			if (k < 4) {
				// Before the lock (four alternating TCs: slots 0-3) no slot is named
				unknown += evs[i].ts == 0 && evs[i].flags == 0;
				continue;
			}
			int8_t want = (int8_t)((k & 1) + 1);
			uint8_t fl = want == 2 ? (DMR_TICK_AT_KNOWN | DMR_TICK_AT_BUSY) : DMR_TICK_AT_KNOWN;
			if (evs[i].ts == want && evs[i].flags == fl) {
				good++;
			} else {
				bad++;
			}
		}
		uint8_t tc = (uint8_t)(k & 1);
		deframe_at(rti(0, DMR_BURST_CSBK, 2, 1, (uint8_t)(k & 1), tc) | (tc ? (1u << 23) : 0u), 25000);
	}
	CHECK(unknown == 4 && good == 8 && bad == 0);
	count_kind(0xFF, NULL);

	// The short LC at RX RAM 0x2B: 28 bits, the CRC-8, 4 unused bits. Read task-side once per new one, reported once
	// per change
	dmr_event_t ev;
	CHECK(!hrc7000_dmr_short_lc(&eng, &ev));	// none yet
	uint32_t slc = 0x2345678u;
	uint8_t crc = 0xA5;
	uint64_t v = (((uint64_t)slc << 8) | crc) << 4;
	for (int i = 0; i < 5; i++) {
		buf[C7_RX_RAM + 0x2B + i] = (uint8_t)(v >> (32 - 8 * i));
	}
	buf[C7_RX_RAM + 0x2F] |= 0x0F;		// the unused bits are ignored
	REG(C7_SYS_INTERP_LIST) = 1u << 4;
	hrc7000_dmr_isr_sys(&eng);
	CHECK(count_kind(0xFF, NULL) == 0);	// nothing from the interrupt
	CHECK(hrc7000_dmr_short_lc(&eng, &ev) && ev.kind == DMR_EV_SHORT_LC && ev.arg == slc && ev.flags == crc &&
	      ev.ts == 0 && ev.burst == NULL && eng.st.slc_reads == 1);
	CHECK(!hrc7000_dmr_short_lc(&eng, &ev));	// once
	REG(C7_SYS_INTERP_LIST) = 1u << 4;
	hrc7000_dmr_isr_sys(&eng);
	CHECK(!hrc7000_dmr_short_lc(&eng, &ev));	// unchanged
	// A direct mode signal has no CACH: the RAM's short LC is an old one
	deframe(rti(1, 0, 2, 0, 0, 0));
	buf[C7_RX_RAM + 0x2B] ^= 0x10;
	REG(C7_SYS_INTERP_LIST) = 1u << 4;
	hrc7000_dmr_isr_sys(&eng);
	CHECK(!hrc7000_dmr_short_lc(&eng, &ev) && eng.st.slc_reads == 1);
	deframe(rti(0, DMR_BURST_IDLE, 2, 1, 0, 0));
	REG(C7_SYS_INTERP_LIST) = 1u << 4;
	hrc7000_dmr_isr_sys(&eng);
	CHECK(hrc7000_dmr_short_lc(&eng, &ev) && ev.arg == (slc ^ 0x1000000u) && eng.st.slc_reads == 2);
	count_kind(0xFF, NULL);

	// CRC-16 flag: a CSBK goes up with crc_ok false (the receivers check it; Accept invalid CRC takes it), and so does
	// an MBC continuation (its CRC is the MBC's)
	dmr_burst_t b;
	deframe(rti(0, DMR_BURST_CSBK, 2, 1, 0, 0) | (1u << 26));
	CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && b.kind == DMR_BURST_CSBK && !b.crc_ok && b.len == 12);
	deframe(rti(0, DMR_BURST_MBC_CONT, 2, 1, 0, 0) | (1u << 26));
	CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && b.kind == DMR_BURST_MBC_CONT && !b.crc_ok && b.len == 12);
}

// An SFR's gap: a queued DMR_BURST_EMPTY leaves our slot empty and received (nothing armed, no PA), still counts as
// our slot for the caller, and tx_fill puts a burst in the oldest placeholder (gotchas 14.4, 14.10)
static void test_tx_empty_and_fill(void)
{
	setup();
	hrc7000_dmr_run(&eng);
	const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = false };
	hrc7000_dmr_configure(&eng, &cfg);
	tick(false);
	count_kind(0xFF, NULL);

	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_IMPOLITE));
	hrc7000_dmr_tx_listen(&eng);
	dmr_tx_burst_t a = voice(0, 0x11), b = voice(1, 0x22), c = voice(2, 0x33);
	dmr_tx_burst_t empty = { .kind = DMR_BURST_EMPTY };
	CHECK(hrc7000_dmr_tx_queue(&eng, &a));
	tick(true);	// A armed
	CHECK(REG(C7_LAYER2_TXRX_CTRL) == 0x80);
	uint32_t bursts = eng.st.tx_bursts;
	tick(true);	// the other slot
	CHECK(hrc7000_dmr_tx_queue(&eng, &empty) && hrc7000_dmr_tx_queue(&eng, &empty));
	CHECK(hrc7000_dmr_tx_fill(&eng, &b) == 1);	// the first placeholder taken, one queued after it
	tick(true);	// B armed in it
	CHECK(REG(C7_LAYER2_TXRX_CTRL) == 0x80 && eng.st.tx_bursts == bursts + 1);
	tick(true);
	count_kind(0xFF, NULL);
	tick(true);	// the second placeholder: received, not sent, still a slot of ours
	CHECK(REG(C7_LAYER2_TXRX_CTRL) == 0x40 || REG(C7_LAYER2_TXRX_CTRL) == 0x8040);
	CHECK(eng.st.tx_bursts == bursts + 1 && eng.st.tx_empty == 1);
	CHECK(count_kind(DMR_EV_TX_SLOT_STARTED, NULL) == 1);
	CHECK(hrc7000_dmr_tx_fill(&eng, &c) == -1);	// no placeholder left
	CHECK(hrc7000_dmr_is_transmitting(&eng));
	hrc7000_dmr_tx_abort(&eng);
	tick(true);
	count_kind(0xFF, NULL);
}

// Through a repeater with a call on each slot, an embedded LC goes with the next voice burst of its own chip slot: the
// next burst heard is the other call's, and an LC given to it changed the talker of the call being heard
static void late_lc(uint8_t chip_slot, uint8_t first)
{
	for (int i = 0; i < 9; i++) {
		buf[C7_RX_RAM + i] = (uint8_t)(first + i);
	}
	REG(C7_RX_TYPE_INFO) = rti(6, 0, 1, 1, chip_slot, 0);
	REG(C7_SYS_INTERP_LIST) = 1u << 2;
	hrc7000_dmr_isr_sys(&eng);
	REG(C7_SYS_INTERP_LIST) = 0;
}

static void voice_burst(uint8_t chip_slot, uint8_t vb, dmr_burst_t *b)
{
	REG(C7_RX_TYPE_INFO) = rti(vb, 0, 1, 1, chip_slot, 0);
	REG(C7_SYS_INTERP_LIST) = 1u << 3;
	hrc7000_dmr_isr_sys(&eng);
	REG(C7_SYS_INTERP_LIST) = 0;
	CHECK(count_kind(DMR_EV_BURST_RX, b) == 1);
}

static void test_rx_emb_lc_per_slot(void)
{
	setup();
	hrc7000_dmr_run(&eng);
	dmr_burst_t b;

	// Slot 0's LC, then the other slot's burst F: it takes nothing
	late_lc(0, 0xA0);
	voice_burst(1, 6, &b);
	CHECK(!b.lc_valid);
	// Slot 1's LC comes in before slot 0's next burst: neither overwrites the other
	late_lc(1, 0xB0);
	voice_burst(0, 1, &b);
	CHECK(b.lc_valid && b.lc[0] == 0xA0 && b.lc[8] == 0xA8);
	voice_burst(1, 1, &b);
	CHECK(b.lc_valid && b.lc[0] == 0xB0 && b.lc[8] == 0xB8);
	// Each is handed over once
	voice_burst(0, 2, &b);
	CHECK(!b.lc_valid);
	voice_burst(1, 2, &b);
	CHECK(!b.lc_valid);
}

// A received burst's arg is the tick of the slot after its own (hrc7000_dmr.h): a deframe late in a slot belongs to
// that slot, one early in a slot to the one before. The split duplex RX half times its labels from it; the slot clock
// gives the last boundary
static void test_rx_slot_arg(void)
{
	setup();
	hrc7000_dmr_run(&eng);
	uint32_t c, t;
	int8_t ts;
	CHECK(!hrc7000_dmr_slot_clock(&eng, &c, &t, &ts));	// no slot clock before the first tick
	tick(false);
	tick(false);
	CHECK(hrc7000_dmr_slot_clock(&eng, &c, &t, &ts) && c == 2 && t == now && ts == 0);
	count_kind(DMR_EV_SLOT_TICK, NULL);
	dmr_event_t evs[4];
	dmr_burst_t bs[4];
	now += 3000;			// 3 ms into slot 2: the burst of slot 1
	deframe(rti(1, 0, 1, 0, 0, 0));
	int n = drain(evs, bs, 4);
	CHECK(n == 1 && evs[0].kind == DMR_EV_BURST_RX && evs[0].arg == 2);
	now += 24000;			// 27 ms into slot 2: its own burst
	deframe(rti(2, 0, 1, 0, 0, 0));
	n = drain(evs, bs, 4);
	CHECK(n == 1 && evs[0].arg == 3);
}

// A late-entry report for chip slot cs: its LC (9 bytes from base) in the RX RAM, bad_cs sets cs_check_flag
static void late_report(uint8_t cs, uint8_t base, bool bad_cs)
{
	for (int i = 0; i < 9; i++) {
		buf[C7_RX_RAM + i] = (uint8_t)(base + i);
	}
	REG(C7_RX_TYPE_INFO) = rti(6, 0, 3, 0, cs, 0) | (bad_cs ? 1u << 27 : 0u);
	REG(C7_SYS_INTERP_LIST) = 1u << 2;
	hrc7000_dmr_isr_sys(&eng);
	REG(C7_SYS_INTERP_LIST) = 0;
}

// The LC a voice A on chip slot cs carries: its first byte, or 0 when it carries none
static uint8_t voice_lc(uint8_t cs)
{
	dmr_burst_t b;
	deframe(rti(1, 0, 3, 0, cs, 0));
	if (count_kind(DMR_EV_BURST_RX, &b) != 1 || b.kind != DMR_BURST_VOICE) {
		return 0xFF;
	}
	return b.lc_valid ? b.lc[0] : 0;
}

// A pending late-entry LC belongs to its chip slot until a voice burst there takes it: everything that says the call
// it came from is over discards it, on that slot only (issue 495)
static void test_rx_late_entry_slots(void)
{
	setup();
	hrc7000_dmr_run(&eng);
	const dmr_config_t cfg = { .own_id = 1234, .cc = 3, .access = DMR_ACCESS_POLITE_CC, .repeater = false };
	hrc7000_dmr_configure(&eng, &cfg);
	tick(false);
	count_kind(0xFF, NULL);

	// A bad late-entry checksum drops only its own slot's LC
	late_report(0, 0xA0, false);
	late_report(1, 0xB0, false);
	late_report(0, 0xC0, true);
	CHECK(voice_lc(0) == 0);
	CHECK(voice_lc(1) == 0xB0);

	// A slot filter change drops both; the same filter again keeps them
	late_report(1, 0xB0, false);
	hrc7000_dmr_rx_lock_slot(&eng, 2);
	CHECK(voice_lc(1) == 0);
	late_report(1, 0xB0, false);
	hrc7000_dmr_rx_lock_slot(&eng, 2);
	CHECK(voice_lc(1) == 0xB0);
	hrc7000_dmr_rx_lock_slot(&eng, 0);

	// Any non-voice burst on the slot drops it, a header with a bad CRC included (that one is never delivered)
	const uint32_t others[] = {
		rti(0, DMR_BURST_VOICE_LC_HEADER, 3, 0, 0, 0) | (1u << 25),
		rti(0, DMR_BURST_CSBK, 3, 0, 0, 0),
		rti(0, DMR_BURST_DATA_HEADER, 3, 0, 0, 0),
	};
	for (unsigned i = 0; i < sizeof others / sizeof others[0]; i++) {
		late_report(0, 0xA0, false);
		late_report(1, 0xB0, false);
		deframe(others[i]);
		count_kind(0xFF, NULL);
		CHECK(voice_lc(0) == 0);
		CHECK(voice_lc(1) == 0xB0);
	}

	// A call that fades after its LC came: once its slot ages out, the next headerless caller there doesn't get it.
	// Bursts go on on the other slot, so the receiver isn't restarted (that drops it anyway)
	CHECK(voice_lc(0) == 0);
	late_report(0, 0xA0, false);
	uint32_t restarts = eng.st.rx_restarts;
	for (int i = 0; i < 15; i++) {
		tick(false);
		deframe(rti(0, DMR_BURST_IDLE, 3, 0, 1, 0));
	}
	count_kind(0xFF, NULL);
	CHECK(eng.st.rx_restarts == restarts);
	CHECK(voice_lc(0) == 0);

	// A receiver restart drops both
	late_report(0, 0xA0, false);
	late_report(1, 0xB0, false);
	hrc7000_dmr_rx_restart(&eng);
	CHECK(voice_lc(0) == 0 && voice_lc(1) == 0);

	// So does the receive hold after a direct transmission
	const dmr_config_t own = { .own_id = 1234, .cc = 3, .access = DMR_ACCESS_IMPOLITE, .repeater = false };
	hrc7000_dmr_configure(&eng, &own);
	tick(false);
	count_kind(0xFF, NULL);
	uint32_t holds = eng.st.rx_holds;
	late_report(0, 0xA0, false);
	late_report(1, 0xB0, false);
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	dmr_tx_burst_t d = { .kind = DMR_BURST_DATA_HEADER, .len = 10 };
	CHECK(hrc7000_dmr_tx_queue(&eng, &d));
	for (int i = 0; i < 8 && hrc7000_dmr_is_transmitting(&eng); i++) {
		tick(true);
	}
	CHECK(!hrc7000_dmr_is_transmitting(&eng) && eng.st.rx_holds == holds + 1);
	count_kind(0xFF, NULL);
	CHECK(voice_lc(0) == 0 && voice_lc(1) == 0);
}

// A whole call through a chip model: the chip writes a burst's voice into the voice RAM only when the voice-access flag
// (LAYER2_TXRX_CTRL b15) was set at the timeslot interrupt that decided that burst's slot, the one LAYER2_STATUS b30
// shows then. Every burst's payload must be the voice the chip wrote for it. With the flag on the other slot
// (HRC7000_RX_NEXT_SLOT_XOR 1, one board's old default) the RAM keeps the bytes it had and every burst of
// the call reads them again: silence with every counter clean
static void test_rx_voice_ram_call(void)
{
	setup();
	hrc7000_dmr_run(&eng);
	const dmr_config_t cfg = { .own_id = 1234, .cc = 3, .access = DMR_ACCESS_POLITE_CC, .repeater = false };
	hrc7000_dmr_configure(&eng, &cfg);
	memset(buf + C7_VOICE_RAM, 0xA5, 27);		// burst A's voice: the chip takes it with the sync, no flag needed
	tick(false);
	deframe(rti(1, 0, 3, 0, 1, 0));			// voice A on chip slot 1 opens the call
	dmr_burst_t b;
	CHECK(count_kind(DMR_EV_BURST_RX, &b) == 1 && b.payload[0] == 0xA5);
	int fresh = 0, bursts = 0;
	for (int k = 1; k < 12; k++) {			// B-F, then a whole superframe more
		REG(C7_LAYER2_STATUS) = 1u << 30;	// chip slot 1 starts: the decision for it
		tick(false);
		bool flag = (REG(C7_LAYER2_TXRX_CTRL) & 0x8000u) != 0;
		if (flag) {
			memset(buf + C7_VOICE_RAM, k, 27);	// the chip writes this burst's voice
		}
		deframe(rti((uint8_t)(k % 6 + 1), 0, 3, 0, 1, 0));
		if (count_kind(DMR_EV_BURST_RX, &b) == 1) {
			bursts++;
			fresh += b.len == 27 && b.payload[0] == k && b.payload[26] == k;
		}
		REG(C7_LAYER2_STATUS) = 0;		// chip slot 0 starts: nothing for us there
		tick(false);
		CHECK((REG(C7_LAYER2_TXRX_CTRL) & 0x8000u) == 0);
		count_kind(DMR_EV_SLOT_TICK, NULL);
	}
	CHECK(bursts == 11);
	CHECK(fresh == 11);	// every burst's own voice, never the RAM's old bytes
	if (fresh != 11) {
		printf("  voice RAM call: %d of %d bursts carried their own voice (the flag on the wrong slot?)\n", fresh,
		       bursts);
	}
}

// The receive tap as the chip fills it for a voice burst of one byte value (modem-hrc7000.md 5.4)
static void tap_fill(uint8_t chip_slot, uint8_t v)
{
	memset(buf + C7_RX_RAM + 0x30, 0x55, 0x54);
	for (int i = 0; i < 264; i++) {
		buf[C7_RX_RAM + 0x48 + i] = i >= 48 && (v & (0x80u >> (i & 7))) ? 0x3F : 0x01;
	}
	if (chip_slot == 1) {
		memset(buf + C7_RX_RAM + 0x60 + 9, v, 27);
	}
}

// One voice burst report, two slots after the last: its event, or false
static bool voice_report(uint32_t info, uint8_t cs, dmr_burst_t *b)
{
	tick(false);
	tick(false);
	deframe((info & ~(1u << 19)) | (uint32_t)cs << 19);
	return count_kind(DMR_EV_BURST_RX, b) == 1 && b->kind == DMR_BURST_VOICE;
}

// After one misread burst the chip gave a good call no voice numbers and left the voice RAM as it was: the bursts were
// dropped until the 390 ms loss and its restart, 0.5-1 s without voice. The reports are a DM-32UV's (2026-12-29)
static void test_rx_voice_by_count(void)
{
	static const uint32_t good[6] = { 0x000C1011, 0x000CA010, 0x000DB010, 0x000DC010, 0x000D5010, 0x000C6010 };
	static const uint32_t bare[6] = { 0x000C0001, 0x000C8010, 0x000D8010, 0x000D8010, 0x000D0010, 0x000C0010 };
	static const uint32_t noise[] = { 0x10CE80A0, 0x00AD00C0, 0x008D0010, 0x10BC0030, 0x000D8080, 0x100E00D0, 0x10BC0030 };
	const dmr_config_t cfg = { .own_id = 1234, .cc = 1, .access = DMR_ACCESS_POLITE_CC, .repeater = false };
	dmr_burst_t b;

	for (uint8_t cs = 0; cs < 2; cs++) {
		setup();
		hrc7000_dmr_configure(&eng, &cfg);
		hrc7000_dmr_run(&eng);
		uint32_t restarts = eng.st.rx_restarts;
		for (int i = 0; i < 12; i++) {
			memset(buf + C7_VOICE_RAM, 0x10 + i, 27);
			CHECK(voice_report(good[i % 6], cs, &b) && b.voice_index == i % 6 && b.payload[26] == 0x10 + i);
		}
		CHECK(eng.st.rx_counted == 0);
		// A's sync missed: its EMB is junk. Then no numbers, the voice RAM as it was: the voice comes from the tap
		tap_fill(cs, 0x77);
		CHECK(voice_report(0x100F8030, cs, &b) && b.voice_index == 0 && b.payload[0] == 0x77 && b.payload[26] == 0x77);
		for (int i = 1; i < 60; i++) {
			tap_fill(cs, (uint8_t)(0x80 + i));
			CHECK(voice_report(bare[i % 6], cs, &b) && b.voice_index == i % 6 && b.crc_ok && b.cc < 2 &&
			      b.payload[0] == 0x80 + i && b.payload[26] == 0x80 + i);
			CHECK((REG(C7_LAYER2_TXRX_CTRL) & 0x40u) != 0);
		}
		// The RAM written again: it is the one read
		memset(buf + C7_VOICE_RAM, 0x3C, 27);
		CHECK(voice_report(bare[0], cs, &b) && b.voice_index == 0 && b.payload[0] == 0x3C);
		CHECK(eng.st.rx_counted == 61 && eng.st.rx_restarts == restarts);
		// The sender gone without a terminator: one burst at most, then the loss
		int n = 0;
		for (unsigned i = 0; i < sizeof noise / sizeof noise[0]; i++) {
			n += voice_report(noise[i], cs, &b);
		}
		CHECK(n == 1);
		tick(false);
		tick(false);
		CHECK(eng.st.rx_restarts == restarts + 1);
		count_kind(0xFF, NULL);
	}

	// The slot timing lost: only the bursts A are found, by their sync. They must not keep the call open (a call lost
	// 5.5 s that way, 2026-12-29): the loss and its restart come within two superframes
	setup();
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_run(&eng);
	uint32_t before = eng.st.rx_restarts;
	for (int i = 0; i < 18; i++) {
		CHECK(voice_report(bare[i % 6] | (i < 6 ? good[i % 6] : 0u), 1, &b));
	}
	CHECK(eng.st.rx_restarts == before);
	int heard_a = 0;
	for (int i = 0; i < 14; i++) {
		heard_a += voice_report(i % 6 == 0 ? bare[0] : 0x100F8030, 1, &b) && b.voice_index == 0;
	}
	CHECK(heard_a == 1);
	CHECK(eng.st.rx_restarts == before + 1);
	count_kind(0xFF, NULL);

	// One burst with a wrong number, or a color code that isn't the call's: the count's number, the call's code
	setup();
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_run(&eng);
	for (int i = 0; i < 9; i++) {
		CHECK(voice_report(good[i % 6], 1, &b) && b.voice_index == i % 6);
	}
	CHECK(voice_report(0x000C6090, 1, &b) && b.voice_index == 3 && b.cc == 1 && !b.crc_ok);
	CHECK(voice_report(good[4], 1, &b) && b.voice_index == 4 && b.cc == 1 && b.crc_ok);
	// Another station's call, on another code: after that one burst it goes up as the chip has it
	CHECK(voice_report(0x000C6090, 1, &b) && b.voice_index == 5 && b.cc == 1);
	CHECK(voice_report(0x000C1091, 1, &b) && b.voice_index == 0);
	CHECK(voice_report(0x000CA090, 1, &b) && b.cc == 1);
	CHECK(voice_report(0x000DB090, 1, &b) && b.voice_index == 2 && b.cc == 9);
	// A superframe of its own: the numbered A starts the count again
	CHECK(voice_report(good[0], 1, &b) && b.voice_index == 0);
	CHECK(voice_report(good[1], 1, &b) && b.voice_index == 1);

	// A header, then a call the chip never numbers: the voice sync starts the count. Not before it
	setup();
	hrc7000_dmr_configure(&eng, &cfg);
	hrc7000_dmr_run(&eng);
	tick(false);
	deframe(rti(0, DMR_BURST_VOICE_LC_HEADER, 1, 0, 1, 0));
	CHECK(count_kind(DMR_EV_BURST_RX, NULL) == 1);
	CHECK(!voice_report(bare[1], 1, &b));
	tap_fill(1, 0x42);
	CHECK(voice_report(bare[0], 1, &b) && b.voice_index == 0);
	CHECK(voice_report(bare[1], 1, &b) && b.voice_index == 1);
	// After the terminator nothing is counted
	tick(false);
	tick(false);
	deframe(rti(0, DMR_BURST_TERMINATOR_LC, 1, 0, 1, 0));
	count_kind(0xFF, NULL);
	CHECK(!voice_report(bare[3], 1, &b) && !voice_report(bare[0], 1, &b));
}

// LAYER2_BS_MODE survives a chip reset (modem-hrc7000.md 2.9): the power-on set-up writes it back to its reset value
// Lost interrupts (gotchas 2.9): a receiver restart drops every pending modem request but the board's and the
// audio's, and the poll drops a system request left pending with no handler run
static void test_lost_requests(void)
{
	setup();
	REG(C7_SYS_INTERP_MASK) = 0x1187Fu;
	REG(C7_SYS_INTERP_LIST) = 1u << 3;
	hrc7000_dmr_run(&eng);
	CHECK(REG(C7_INTERP_CLEAR) == (C7_INT_TS_TX | C7_INT_TS_RX | C7_INT_RF_TX));
	CHECK(REG(C7_SYS_INTERP_CLEAR) == (1u << 3));

	// Still pending (the array keeps it), no handler run: dropped once it has waited 50 ms, counted once
	REG(C7_SYS_INTERP_CLEAR) = 0;
	hrc7000_dmr_poll(&eng);
	CHECK(eng.st.sys_stuck == 0 && REG(C7_SYS_INTERP_CLEAR) == 0);
	now += 30000;
	hrc7000_dmr_poll(&eng);
	CHECK(eng.st.sys_stuck == 0 && REG(C7_SYS_INTERP_CLEAR) == 0);
	now += 30000;
	hrc7000_dmr_poll(&eng);
	CHECK(eng.st.sys_stuck == 1 && REG(C7_SYS_INTERP_CLEAR) == (1u << 3));
	now += 30000;
	hrc7000_dmr_poll(&eng);
	CHECK(eng.st.sys_stuck == 1);	// the next 50 ms start from the drop

	// A handler ran between the polls: the request is a new one each time
	REG(C7_SYS_INTERP_CLEAR) = 0;
	for (int i = 0; i < 6; i++) {
		now += 30000;
		eng.st.sys_ints++;
		hrc7000_dmr_poll(&eng);
	}
	CHECK(eng.st.sys_stuck == 1 && REG(C7_SYS_INTERP_CLEAR) == 0);

	// A late poll (the one before, 80 ms ago, saw nothing pending): a request pending now is a new one, not lost
	REG(C7_SYS_INTERP_LIST) = 0;
	hrc7000_dmr_poll(&eng);
	now += 80000;
	REG(C7_SYS_INTERP_LIST) = 1u << 3;
	hrc7000_dmr_poll(&eng);
	CHECK(eng.st.sys_stuck == 1 && REG(C7_SYS_INTERP_CLEAR) == 0);

	// A cause the chip doesn't interrupt for (its mask bit off) is never a lost interrupt
	REG(C7_SYS_INTERP_LIST) = C7_SYS_FM_RX;
	for (int i = 0; i < 6; i++) {
		now += 30000;
		hrc7000_dmr_poll(&eng);
	}
	CHECK(eng.st.sys_stuck == 1);

	// Halted (FM receive owns the system interrupt): not checked
	REG(C7_SYS_INTERP_LIST) = 1u << 3;
	hrc7000_dmr_halt(&eng);
	for (int i = 0; i < 6; i++) {
		now += 30000;
		hrc7000_dmr_poll(&eng);
	}
	CHECK(eng.st.sys_stuck == 1);

	// A run long after: the check starts over rather than counting the time halted
	now += 10000000;
	REG(C7_SYS_INTERP_LIST) = 1u << 3;
	hrc7000_dmr_run(&eng);
	REG(C7_SYS_INTERP_LIST) = 1u << 3;	// came again just after the restart
	hrc7000_dmr_poll(&eng);
	CHECK(eng.st.sys_stuck == 1);

	// A stalled transmission drops the pending requests too (the restart after it)
	CHECK(hrc7000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	REG(C7_INTERP_CLEAR) = 0;
	REG(C7_SYS_INTERP_LIST) = 0;
	now += 250000;
	hrc7000_dmr_poll(&eng);
	CHECK(eng.st.stalls == 1 && REG(C7_INTERP_CLEAR) == (C7_INT_TS_TX | C7_INT_TS_RX | C7_INT_RF_TX));
}

static void test_bs_mode_cleared(void)
{
	setup();
	REG(C7_LAYER2_BS_MODE) = 0x904;	// BS TX left on by an earlier build
	REG(C7_BS_CACH) = 3;
	hrc7000_power_on_init(&dev, 128, 0);
	CHECK(REG(C7_LAYER2_BS_MODE) == C7_BS_MODE_RESET);
	CHECK(REG(C7_BS_CACH) == 0);
}

int main(void)
{
	test_pure();
	test_rx();
	test_rx_sfr_both_copies();
	test_rx_emb_lc_per_slot();
	test_rx_slot_arg();
	test_rx_voice_ram_call();
	test_rx_voice_by_count();
	test_rx_late_entry_slots();
	test_bs_mode_cleared();
	test_rx_resync();
	test_rx_call_left_open();
	test_cc_any();
	test_keyed_voice_status();
	test_keyed_voice_number_restarts();
	test_keyed_voice_misread_pi();
	test_keyed_pi_good();
	test_tx_color_code();
	test_cc_restore();
	test_tx();
	test_tx_burst_f();
	test_tx_end_hold();
	test_tx_end_releases_rx_slot();
	test_tx_edges();
	test_lost_requests();
	test_tx_sync_and_listen();
	test_listen_to_a_call_heard_before();
	test_tx_listen_settle();
	test_tx_listen_rc();
	test_tx_listen_rc_first();
	test_tx_listen_rc_lock_wait();
	test_tx_aligned();
	test_tx_repeater_lock();
	test_rx_bs_direct_call();
	test_rx_control_channel();
	test_tx_empty_and_fill();
	test_polite_without_ticks();
	test_resync_without_ticks();
	test_resync_voice_lost();
	test_polite_and_repeater();
	test_polite_after_restart();
	test_polite_after_terminator();
	test_polite_other_slot_terminator();
	test_event_overflow();
	test_fm_rx_keeps_pcm();
	test_mic_gain();
	test_dac_gain();
	test_codec_dac_to_tx();
	test_audio_lock();
	test_fm_tx_limit();
	test_rf_tx_lead();
	test_tx_pre_on();
	test_tx_tone();
	test_subtone();
	test_fm_rx_audio();
	test_prompt_push();
	if (failures) {
		printf("hrc7000DmrTest: %d failures\n", failures);
		return 1;
	}
	printf("hrc7000DmrTest: all passed\n");
	return 0;
}
