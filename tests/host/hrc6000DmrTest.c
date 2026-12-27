// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// HR_C6000 DMR: register sequences, burst status decode, receive de-duplication, and the TX queue / slot scheduling of
// the slot engine, against a fake config port, voice port and RF switch with a fake microsecond clock
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "modem/hrc_common/hrc6000_dmr.h"
#include "modem/hrc6000/hrc6000.h"
#include "dmr/fec/dmrFec.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// --- Fake buses ---

typedef struct {
	uint8_t page, reg, n;
	bool read;
	uint8_t data[32];
} xfer_t;

static xfer_t xlog[4096];
static int nx;
static uint8_t rd[8][256];	// what reads return (page 4 status registers, page 2 RX RAM)
static uint8_t voice_rx[27];
static uint8_t voice_tx_last[27];
static int voice_writes, voice_reads;
static int p2_torn;	// page 2 LC reads still to come back torn, each with another bit of neither LC

static bool fake_transfer(void *ctx, const uint8_t *hdr, uint8_t hdr_len, const uint8_t *tx, uint8_t *rx, uint16_t len)
{
	uint8_t page = hdr[0] & 7u, reg = hdr[1];
	bool read = (hdr[0] & 0x80u) != 0;
	if (nx < (int)(sizeof(xlog) / sizeof(xlog[0]))) {
		xfer_t *x = &xlog[nx];
		x->page = page;
		x->reg = reg;
		x->n = (uint8_t)len;
		x->read = read;
		if (!read && tx != NULL) {
			memcpy(x->data, tx, len < 32 ? len : 32);
		}
	}
	nx++;
	if (read && rx != NULL) {
		for (uint16_t i = 0; i < len; i++) {
			rx[i] = rd[page][(uint8_t)(reg + i)];
		}
		if (page == 2 && reg == 0 && len == 9 && p2_torn > 0) {
			p2_torn--;
			rx[8] ^= (uint8_t)(1u << (p2_torn % 8));
		}
	}
	return true;
}

static bool fake_voice(void *ctx, bool write, uint8_t *buf, uint8_t len)
{
	if (write) {
		memcpy(voice_tx_last, buf, len);
		voice_writes++;
	} else {
		memcpy(buf, voice_rx, len);
		voice_reads++;
	}
	return true;
}

static void no_delay(uint32_t v) { (void)v; }

static const hrc_bus_t bus = { fake_transfer, no_delay, no_delay, NULL, fake_voice };
static hrc_t dev;

static uint32_t t_us;
static int rf_on_calls, rf_off_calls, locks, unlocks, notifies;
static bool rf_ok = true;

static bool fake_rf(void *ctx, bool tx)
{
	if (tx) {
		rf_on_calls++;
	} else {
		rf_off_calls++;
	}
	return rf_ok;
}
static uint32_t fake_now(void *ctx) { return t_us; }
static void fake_lock(void *ctx) { locks++; }
static void fake_unlock(void *ctx) { unlocks++; }
static void fake_notify(void *ctx) { notifies++; }

static const hrc6000_dmr_ops_t ops = { fake_rf, fake_now, fake_lock, fake_unlock, fake_notify, NULL, NULL, NULL, NULL };
// The board's carrier detector (hrc6000_dmr_ops_t.carrier): a carrier from carrier_from_us on
static uint32_t carrier_from_us = UINT32_MAX;
static bool fake_carrier(void *ctx);
static const hrc6000_dmr_ops_t ops_carrier = { fake_rf, fake_now, fake_lock, fake_unlock, fake_notify, NULL, NULL, NULL,
					       fake_carrier };
static const hrc6000_dmr_ops_t *fresh_ops = &ops;
static hrc6000_dmr_t eng;

static void log_reset(void)
{
	nx = 0;
}

// Values written to a page-4 register in log order; returns how many, fills out[]
static int writes_of(uint8_t reg, uint8_t *out, int max)
{
	int n = 0;
	for (int i = 0; i < nx && i < (int)(sizeof(xlog) / sizeof(xlog[0])); i++) {
		if (!xlog[i].read && xlog[i].page == 4 && xlog[i].reg == reg && xlog[i].n == 1) {
			if (n < max) {
				out[n] = xlog[i].data[0];
			}
			n++;
		}
	}
	return n;
}

static int last_write(uint8_t page, uint8_t reg)
{
	int v = -1;
	for (int i = 0; i < nx; i++) {
		if (!xlog[i].read && xlog[i].page == page && xlog[i].reg == reg) {
			v = xlog[i].data[0];
		}
	}
	return v;
}

// Index of the first write to page/reg in the log, -1 if none
static int first_write_at(uint8_t page, uint8_t reg)
{
	for (int i = 0; i < nx; i++) {
		if (!xlog[i].read && xlog[i].page == page && xlog[i].reg == reg) {
			return i;
		}
	}
	return -1;
}

// --- Events ---

static dmr_event_t evs[1024];
static dmr_burst_t bursts[1024];
static int nev;

static void drain(void)
{
	dmr_event_t ev;
	dmr_burst_t b;
	while (hrc6000_dmr_pop(&eng, &ev, &b)) {
		if (nev < 1024) {
			evs[nev] = ev;
			if (ev.kind == DMR_EV_BURST_RX) {
				bursts[nev] = b;
			}
			nev++;
		}
	}
}

static int count_ev(uint8_t kind)
{
	int n = 0;
	for (int i = 0; i < nev; i++) {
		n += evs[i].kind == kind;
	}
	return n;
}

static const dmr_burst_t *last_burst(void)
{
	for (int i = nev - 1; i >= 0; i--) {
		if (evs[i].kind == DMR_EV_BURST_RX) {
			return &bursts[i];
		}
	}
	return NULL;
}

static void fresh_engine(void)
{
	memset(rd, 0, sizeof(rd));
	p2_torn = 0;
	t_us = 1000000;
	rf_on_calls = rf_off_calls = 0;
	rf_ok = true;
	hrc6000_dmr_init(&eng, &dev, fresh_ops);
	hrc6000_dmr_run(&eng);
	drain();
	nev = 0;
	log_reset();
}

static void ts_at(uint32_t t)
{
	t_us = t;
	hrc6000_dmr_isr_timeslot(&eng);
}

static void report_at(uint32_t t, uint8_t r51, uint8_t r52, uint8_t r5f)
{
	t_us = t;
	rd[4][0x82] = 0x08;
	rd[4][0x51] = r51;
	rd[4][0x52] = r52;
	rd[4][0x5F] = r5f;
	hrc6000_dmr_isr_sys(&eng);
	rd[4][0x82] = 0;
}

// --- Tests ---

static void test_chip_sequences(void)
{
	log_reset();
	CHECK(hrc6000_dmr_enter(&dev, 0x11, 0x22, 7));
	CHECK(last_write(4, 0x01) == 0xF0);
	CHECK(last_write(4, 0x45) == 0x11 && last_write(4, 0x46) == 0x22);
	CHECK(last_write(4, 0x10) == 0x6E);	// operation value, not the init 0x6B
	CHECK(last_write(4, 0xE0) == 0xC9);
	CHECK(last_write(4, 0xE4) == 0x27);
	CHECK(last_write(4, 0x26) == 0xFD);

	log_reset();
	CHECK(hrc6000_dmr_chip_rx_restart(&dev, 0));
	uint8_t v[8];
	CHECK(writes_of(0x40, v, 8) == 1 && v[0] == 0xC3);
	CHECK(writes_of(0x41, v, 8) == 4 && v[0] == 0x20 && v[1] == 0x00 && v[2] == 0x20 && v[3] == 0x50);
	CHECK(first_write_at(4, 0x40) < first_write_at(4, 0x41));

	log_reset();
	hrc6000_dmr_set_cc(&dev, 2);
	CHECK(last_write(4, 0x1F) == 0x20);
	log_reset();
	hrc6000_dmr_set_sync(&dev, DMR_SYNC_TS2);
	CHECK(nx == 1 && xlog[0].page == 1 && xlog[0].reg == 0x04 && xlog[0].n == 6 && xlog[0].data[0] == 0xD7
	      && xlog[0].data[5] == 0xF5);

	CHECK(hrc6000_dmr_access_reg(DMR_ACCESS_POLITE_CC) == 0xA2);
	CHECK(hrc6000_dmr_access_reg(DMR_ACCESS_IMPOLITE) == 0x02);
	CHECK(hrc6000_dmr_reg50(DMR_BURST_VOICE, 0) == 0x08 && hrc6000_dmr_reg50(DMR_BURST_VOICE, 5) == 0x58);
	CHECK(hrc6000_dmr_reg50(DMR_BURST_VOICE_LC_HEADER, 0) == 0x10);
	CHECK(hrc6000_dmr_reg50(DMR_BURST_TERMINATOR_LC, 0) == 0x20);
	CHECK(hrc6000_dmr_reg50(DMR_BURST_CSBK, 0) == 0x30);
	CHECK(hrc6000_dmr_payload_len(DMR_BURST_RATE_34_DATA) == 18 && hrc6000_dmr_payload_len(DMR_BURST_RATE_1_DATA) == 24);
	CHECK(hrc6000_dmr_payload_len(DMR_BURST_CSBK) == 12 && hrc6000_dmr_payload_len(DMR_BURST_VOICE) == 27);
}

// Mic gain with the user's offset (hrc6000_mic_gain, radio-features.md 3.6): 3 dB a step, rounded, kept in 0..15
// (above 15 the register's first stage stays at -12 dB and the steps start again), and the code where FM TX and DMR
// entry write it
static void test_mic_gain(void)
{
	CHECK(hrc6000_mic_gain(7, 0) == 7);
	// Mic gain steps 0..10 are -10..+10 dB in 2 dB steps: -3 -3 -2 -1 -1 0 1 1 2 3 3 codes
	static const int8_t want[11] = { 4, 4, 5, 6, 6, 7, 8, 8, 9, 10, 10 };
	for (int i = 0; i <= 10; i++) {
		CHECK(hrc6000_mic_gain(7, (int8_t)((i - 5) * 2)) == want[i]);
	}
	CHECK(hrc6000_mic_gain(1, -10) == 0 && hrc6000_mic_gain(14, 10) == HRC6000_MIC_GAIN_MAX);
	CHECK(hrc6000_mic_gain(31, 0) == HRC6000_MIC_GAIN_MAX && hrc6000_mic_gain(7, -128) == 0);

	hrc6000_fm_tx_t fm = { .uhf = true, .wide = false, .mic_gain = hrc6000_mic_gain(7, -10) };
	log_reset();
	CHECK(hrc6000_set_mode_fm_tx(&dev, &fm));
	CHECK(last_write(4, 0xE4) == 0x24);
	log_reset();
	CHECK(hrc6000_dmr_enter(&dev, 0x11, 0x22, hrc6000_mic_gain(7, 6)));
	CHECK(last_write(4, 0xE4) == 0x29);
	log_reset();
	CHECK(hrc_set_mic_gain(&dev, 20));	// clamped: 0x34 would be gain 4
	CHECK(last_write(4, 0xE4) == 0x2F);
}

static void test_decode(void)
{
	hrc6000_rx_status_t s;
	hrc6000_dmr_decode(0x91, 0x24, 0x00, &s);	// voice A, voice sync, CC 2, TC 1, MS
	CHECK(s.kind == DMR_BURST_VOICE && s.voice_index == 0 && s.crc_ok && !s.pi && s.cc == 2 && s.tc == 1);
	CHECK(s.sync == DMR_SYNC_MS && s.sync_class == 1);
	hrc6000_dmr_decode(0xE0, 0x10, 0x01, &s);	// voice F, no sync (EMB), BS
	CHECK(s.kind == DMR_BURST_VOICE && s.voice_index == 5 && s.sync == DMR_SYNC_BS);
	hrc6000_dmr_decode(0x60, 0x20, 0xF0, &s);	// class 0, type 6 with bit 7 clear: voice F candidate, MS (bits 1-0 only)
	CHECK(s.kind == DMR_BURST_VOICE && s.voice_index == 5 && s.sync == DMR_SYNC_MS);
	hrc6000_dmr_decode(0x00, 0x20, 0x00, &s);	// class 0 without a number
	CHECK(s.kind == DMR_BURST_VOICE && s.voice_index == HRC6000_INDEX_UNKNOWN);
	hrc6000_dmr_decode(0x92, 0x00, 0x00, &s);	// 0x9 with data sync is idle, not voice A
	CHECK(s.kind == DMR_BURST_IDLE);
	hrc6000_dmr_decode(0x36, 0x00, 0x02, &s);	// CSBK, CRC error, TS1 direct
	CHECK(s.kind == DMR_BURST_CSBK && !s.crc_ok && s.sync == DMR_SYNC_TS1);
	hrc6000_dmr_decode(0x1A, 0x00, 0x03, &s);	// voice header, PI, TS2 direct
	CHECK(s.kind == DMR_BURST_VOICE_LC_HEADER && s.pi && s.sync == DMR_SYNC_TS2);
	hrc6000_dmr_decode(0x83, 0x00, 0x00, &s);	// reverse channel
	CHECK(s.kind == HRC6000_KIND_NONE);
	hrc6000_dmr_decode(0x82, 0x00, 0x00, &s);	// rate 3/4 with data sync
	CHECK(s.kind == DMR_BURST_RATE_34_DATA);
	hrc6000_dmr_decode(0xD2, 0x00, 0x00, &s);	// reserved data type 13 with data sync
	CHECK(s.kind == HRC6000_KIND_NONE);
	hrc6000_dmr_decode(0xF0, 0x00, 0x00, &s);	// class 0, low bits 7: a voice candidate without a number
	CHECK(s.kind == DMR_BURST_VOICE && s.voice_index == HRC6000_INDEX_UNKNOWN);
	// Bench 2026-10-09 (MMDVM modem board, MS sync): voice F read 0xE8, class 0 with bit 3 set; it is not privacy
	hrc6000_dmr_decode(0xE8, 0x20, 0x00, &s);
	CHECK(s.kind == DMR_BURST_VOICE && s.voice_index == 5 && !s.pi && s.crc_ok);
	// Data types only with data sync (bench 2026-10-10): types 1-6 in class 0 are voice numbers, never data
	hrc6000_dmr_decode(0x12, 0x20, 0x00, &s);
	CHECK(s.kind == DMR_BURST_VOICE_LC_HEADER);
	hrc6000_dmr_decode(0x22, 0x20, 0x00, &s);
	CHECK(s.kind == DMR_BURST_TERMINATOR_LC);
	hrc6000_dmr_decode(0x30, 0x00, 0x00, &s);
	CHECK(s.kind == DMR_BURST_VOICE && s.voice_index == 2);
	hrc6000_dmr_decode(0x11, 0x20, 0x00, &s);	// voice sync: A whatever the type says
	CHECK(s.kind == DMR_BURST_VOICE && s.voice_index == 0);
	hrc6000_dmr_decode(0x13, 0x20, 0x00, &s);	// reverse channel class: dropped
	CHECK(s.kind == HRC6000_KIND_NONE);
}

static void test_rx(void)
{
	fresh_engine();
	CHECK(eng.running);
	uint32_t t = 2000000;
	ts_at(t);
	CHECK(last_write(4, 0x41) == 0x58);	// receive the next slot, any color code (filter off)
	drain();
	CHECK(count_ev(DMR_EV_SLOT_TICK) == 1);

	for (int i = 0; i < 27; i++) {
		voice_rx[i] = (uint8_t)i;
	}
	// The LC buffer holds the previous call's LC when this reception starts
	static const uint8_t old_lc[9] = { 0, 0, 0, 0, 0, 9, 0, 0, 1 };
	static const uint8_t new_lc[9] = { 0, 0, 0, 0, 0, 91, 0x31, 0x00, 0x01 };
	memcpy(&rd[2][0], old_lc, 9);

	// Voice A reported 4 ms after the timeslot interrupt: in step. Nothing before it on its slot (a late entry):
	// held back until its B proves it is a call
	report_at(t + 4000, 0x91, 0x20, 0x00);
	drain();
	const dmr_burst_t *b = last_burst();
	CHECK(b == NULL && eng.st.rx_voice == 0);
	CHECK(last_write(4, 0x83) == 0x08);	// flags cleared with the value read
	CHECK(eng.st.last_report_ms == 4);

	// Its EMB report mid-slot: dropped
	int before = count_ev(DMR_EV_BURST_RX);
	report_at(t + 16000, 0xA0, 0x20, 0x00);
	drain();
	CHECK(count_ev(DMR_EV_BURST_RX) == before);
	CHECK(eng.st.rx_dup >= 1);

	// B..F, one per 60 ms, each with an EMB report 12 ms later
	memcpy(&rd[2][0], new_lc, 9);
	for (int k = 1; k <= 5; k++) {
		t += 30000;
		ts_at(t);
		t += 30000;
		ts_at(t);
		report_at(t + 3500, (uint8_t)(((0x8 | (k + 1)) << 4) | 0), 0x20, 0x00);
		report_at(t + 15500, (uint8_t)(((0x8 | (k + 1)) << 4) | 0), 0x20, 0x00);
	}
	drain();
	int voices = 0, last_idx = -1;
	bool in_order = true, f_lc = false;
	for (int i = 0; i < nev; i++) {
		if (evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE) {
			if (bursts[i].voice_index != (uint8_t)(last_idx + 1)) {
				in_order = false;
			}
			last_idx = bursts[i].voice_index;
			voices++;
			if (bursts[i].voice_index == 5) {
				f_lc = bursts[i].lc_valid && memcmp(bursts[i].lc, new_lc, 9) == 0;
			}
		}
	}
	CHECK(voices == 6 && in_order);
	b = NULL;
	for (int i = 0; i < nev && b == NULL; i++) {
		if (evs[i].kind == DMR_EV_BURST_RX) {
			b = &bursts[i];
			CHECK(evs[i].arg == 1);	// A's own tick, delivered with B
		}
	}
	CHECK(b != NULL && b->kind == DMR_BURST_VOICE && b->voice_index == 0 && b->in_step && b->crc_ok);
	CHECK(b != NULL && b->cc == 2 && b->len == 27 && b->payload[26] == 26 && b->ts == 1);
	CHECK(f_lc);	// the embedded LC differs from the stale one: valid at F
	CHECK(eng.st.rx_voice == 6);

	// A voice header heard: its LC, valid
	t += 30000;
	ts_at(t);
	t += 30000;
	ts_at(t);
	memcpy(&rd[2][0], new_lc, 9);
	report_at(t + 4000, 0x12, 0x20, 0x00);
	drain();
	b = last_burst();
	CHECK(b != NULL && b->kind == DMR_BURST_VOICE_LC_HEADER && b->lc_valid && b->len == 12
	      && memcmp(b->lc, new_lc, 9) == 0);

	// Rate 3/4 block: 18 bytes from page 2
	t += 30000;
	ts_at(t);
	report_at(t + 4000, 0x82, 0x20, 0x00);
	drain();
	b = last_burst();
	CHECK(b != NULL && b->kind == DMR_BURST_RATE_34_DATA && b->len == 18);

	// Silence: after 13 more ticks without a burst the receiver is restarted
	uint32_t restarts = eng.st.rx_restarts;
	for (int k = 0; k < 15; k++) {
		t += 30000;
		ts_at(t);
	}
	CHECK(eng.st.rx_restarts == restarts + 1);
}

// One late entry on a chip still holding old_lc in page 2: 12 voice bursts (two superframes) from burst A, page 2
// becoming new_lc (NULL: never) after `after` bursts. bad_f: the F of the first superframe flags a CRC error. Returns
// the voice index and number (1-based) of the first burst whose LC is valid, -1 if none
// Voice burst idx (B-F) of a superframe carrying lc into the receive tap's area (the EMB around its 32 embedded
// bits), the two areas in turn as the chip fills them
static uint8_t tap_cc = 2;	// the color code on air

static void tap_put_cs(int idx, const uint8_t lc[9], int cs)
{
	uint8_t frag[4][4];
	dmr_emb_lc_encode_cs(lc, cs >= 0 ? (uint8_t)cs : dmr_emb_lc_checksum(lc), frag);
	uint16_t emb = dmrFecEmbEncode(tap_cc, false, dmr_emb_lcss((uint8_t)idx));
	uint8_t *f = &rd[2][(idx % 2 != 0 ? 0x30 : 0x60) + 3];
	f[0] = (uint8_t)(emb >> 8);
	memcpy(&f[1], idx <= 4 ? frag[idx - 1] : (const uint8_t[4]){ 0 }, 4);
	f[5] = (uint8_t)emb;
}

static void tap_put(int idx, const uint8_t lc[9])
{
	tap_put_cs(idx, lc, -1);
}

static int8_t tap_filter = -1;	// the engine's color code filter, -1 any (digital monitor)

// Page 2 holding old_lc for 12 voice bursts of a late entry, the tap carrying tap_lc with checksum cs (none: the tap
// never changes). Returns the first burst with a valid LC (-1: none); bad: bursts flagged lc_bad with tap_lc.
// torn: page 2 reads torn from the first burst on; blank_e: every E comes with its 32 bits cleared
static int tap_stale_entry_x(const uint8_t *old_lc, const uint8_t *tap_lc, int cs, int *bad, int torn, bool blank_e)
{
	fresh_engine();
	if (tap_filter >= 0) {
		hrc6000_dmr_set_cc_filter(&eng, tap_filter);
	}
	memcpy(&rd[2][0], old_lc, 9);
	p2_torn = torn;
	uint32_t t = 3000000;
	int first = -1, voices = 0;
	*bad = 0;
	for (int n = 0; n < 12; n++) {
		ts_at(t);
		t += 30000;
		ts_at(t);
		if (tap_lc != NULL && n % 6 != 0) {
			tap_put_cs(n % 6, tap_lc, cs);
			if (blank_e && n % 6 == 4) {
				memset(&rd[2][0x60 + 4], 0, 4);
			}
		}
		report_at(t + 4000, (uint8_t)(((0x8 | (n % 6 + 1)) << 4) | (n % 6 == 0 ? 1 : 0)), 0x20, 0x00);
		t += 30000;
		drain();
		for (int i = 0; i < nev; i++) {
			if (evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE) {
				voices++;
				if (bursts[i].lc_valid && first < 0) {
					first = voices;
				}
				*bad += bursts[i].lc_bad && memcmp(bursts[i].lc, tap_lc, 9) == 0;
			}
		}
		nev = 0;
	}
	return first;
}

static int tap_stale_entry(const uint8_t *old_lc, const uint8_t *tap_lc, int cs, int *bad)
{
	return tap_stale_entry_x(old_lc, tap_lc, cs, bad, 0, false);
}

static int stale_lc_entry(const uint8_t *old_lc, const uint8_t *new_lc, int after, bool bad_f, int *at)
{
	fresh_engine();
	memcpy(&rd[2][0], old_lc, 9);
	uint32_t t = 3000000;
	int first = -1, voices = 0;
	*at = -1;
	for (int n = 0; n < 12; n++) {
		if (new_lc != NULL && n == after) {
			memcpy(&rd[2][0], new_lc, 9);
		}
		ts_at(t);
		t += 30000;
		ts_at(t);
		uint8_t r51 = (uint8_t)(((0x8 | (n % 6 + 1)) << 4) | (n % 6 == 0 ? 1 : 0));
		if (n % 6 != 0) {
			tap_put(n % 6, new_lc != NULL && n >= after ? new_lc : old_lc);
		}
		if (bad_f && n == 5) {
			r51 |= 0x04;
		}
		report_at(t + 4000, r51, 0x20, 0x00);
		t += 30000;
		drain();
		for (int i = 0; i < nev; i++) {
			if (evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE) {
				voices++;
				if (bursts[i].lc_valid && first < 0) {
					first = bursts[i].voice_index;
					*at = voices;
				}
			}
		}
		nev = 0;
	}
	return first;
}

// A voice burst delivered carries want as a valid LC
static bool got_lc(const uint8_t want[9])
{
	bool got = false;
	for (int i = 0; i < nev; i++) {
		got |= evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE && bursts[i].lc_valid &&
		       memcmp(bursts[i].lc, want, 9) == 0;
	}
	return got;
}

static bool lc_other;	// lc_burst: the LC delivered was another

// One voice burst n of a call (A-F by n % 6), page 2 holding lc for its report. pa: the slot before it reports the
// late entry flag (the post-access read), page 2 holding pa for that report only. Returns whether a burst delivered
// carries want as a valid LC
static bool lc_burst(uint32_t *t, int n, const uint8_t *lc, const uint8_t *pa, const uint8_t want[9])
{
	ts_at(*t);
	if (pa != NULL) {
		memcpy(&rd[2][0], pa, 9);
		t_us = *t + 4000;
		rd[4][0x82] = 0x18;
		rd[4][0x51] = 0x00;
		rd[4][0x52] = 0x20;
		rd[4][0x5F] = 0x00;
		hrc6000_dmr_isr_sys(&eng);
	}
	memcpy(&rd[2][0], lc, 9);
	*t += 30000;
	ts_at(*t);
	t_us = *t + 4000;
	rd[4][0x82] = 0x08;
	rd[4][0x51] = (uint8_t)(((0x8 | (n % 6 + 1)) << 4) | (n % 6 == 0 ? 1 : 0));
	rd[4][0x52] = 0x20;
	rd[4][0x5F] = 0x00;
	hrc6000_dmr_isr_sys(&eng);
	rd[4][0x82] = 0;
	*t += 30000;
	drain();
	bool got = got_lc(want);
	lc_other = false;
	for (int i = 0; i < nev; i++) {
		lc_other |= evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE && bursts[i].lc_valid;
	}
	lc_other = lc_other && !got;
	nev = 0;
	return got;
}

// A direct call that fades for 26 ticks and comes back, the receiver restarted meanwhile: two post-access reads of its
// LC a superframe apart name it (modem-hrc6000.md 5.6), with nothing from the tap
static void test_resume_after_restart(void)
{
	static const uint8_t a[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 };
	uint8_t hdr[12];
	fresh_engine();
	dmr_lc_encode_full(a, DMR_RS_MASK_VOICE_HEADER, hdr);
	uint32_t t = 3000000;
	ts_at(t);
	memcpy(&rd[2][0], hdr, 12);
	report_at(t + 4000, 0x12, 0x20, 0x00);
	t += 30000;
	for (int n = 0; n < 12; n++) {
		(void)lc_burst(&t, n, a, NULL, a);
	}
	uint32_t restarts = eng.st.rx_restarts;
	for (int n = 0; n < 26; n++, t += 30000) {
		ts_at(t);
	}
	CHECK(eng.st.rx_restarts > restarts);
	int at = -1;
	for (int n = 0; n < 12 && at < 0; n++) {
		at = lc_burst(&t, n, a, n % 6 == 0 ? a : NULL, a) ? n : -1;
	}
	CHECK(at >= 6 && at <= 7 && eng.st.lc_resumed == 1);
}

// The chip has the next caller's LC before the call's first burst is taken, and the idle restart comes between: the LC
// is still new, not the last call's
static void test_idle_restart_keeps_new_lc(void)
{
	static const uint8_t a[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 }, b[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x68 };
	fresh_engine();
	uint32_t t = 3000000;
	for (int n = 0; n < 12; n++) {
		(void)lc_burst(&t, n, a, NULL, a);
	}
	for (int n = 0; n < 16; n++, t += 30000) {
		ts_at(t);
	}
	memcpy(&rd[2][0], b, 9);
	t_us = t - 26000;
	rd[4][0x82] = 0x10;	// the late entry flag alone
	hrc6000_dmr_isr_sys(&eng);
	rd[4][0x82] = 0;
	eng.restart_pending = true;
	eng.restart_why = HRC6000_RS_IDLE;
	ts_at(t);
	t += 30000;
	int at = -1;
	for (int n = 0; n < 6 && at < 0; n++) {
		at = lc_burst(&t, n, b, n == 0 ? b : NULL, b) ? n : -1;
	}
	CHECK(at == 0 || at == 1);
}

// A call that sends a talker alias block in every other superframe, ended by the stack mid-call (rx_call_ended,
// issue 1759): page 2 holds the alias block at the new look's capture and at its F, the call's LC only for the
// post-access read in the slot before that F. Returns the first burst after the change handed over with an LC, -1
// none (lc_burst checks that LC is the call's). block_first: that read saw another alias block instead, and the
// call's LC comes at the read before the next A
static int forget_alias_entry(bool block_first)
{
	static const uint8_t ta[9] = { 0x04, 0x00, 0x4E, 0x34, 0x4E, 0x51, 0x56, 0x20, 0x20 };	// FLCO 4
	static const uint8_t ta1[9] = { 0x05, 0x00, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20 };	// FLCO 5
	static const uint8_t call[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 };
	fresh_engine();
	uint32_t t = 3000000;
	bool joined = false;
	for (int n = 0; n < 12; n++) {		// the call heard, its LC at the first F
		joined |= lc_burst(&t, n, n >= 2 && n < 6 ? call : ta, NULL, call);
	}
	CHECK(joined);
	hrc6000_dmr_rx_call_ended(&eng);
	int at = -1;
	for (int n = 12; n < 24 && at < 0; n++) {
		const uint8_t *pa = n == 17 ? (block_first ? ta1 : call) : n == 18 && block_first ? call : NULL;
		if (lc_burst(&t, n, ta, pa, call)) {
			at = n;
		}
	}
	printf("  alias in page 2 after rx_call_ended%s: LC at burst %d, trace", block_first ? ", a block kept first" : "",
	       at);
	for (unsigned i = 0; i < eng.st.lc_n; i++) {
		printf(" %c%c@%u", eng.st.lc_tr[i].ev, eng.st.lc_tr[i].res, eng.st.lc_tr[i].tk);
	}
	printf("\n");
	return at;
}

// The alias block in page 2 at F is no LC of the call: the call's LC kept from the post-access read is handed over
// instead. Before, the alias block ended the look and the call was never joined (bench: digital monitor slot change on
// the HR_C6000). A voice LC also takes the place of an alias block kept first
static void test_call_ended_alias_in_page2(void)
{
	int at = forget_alias_entry(false);
	CHECK(at >= 12 && at <= 17);		// by the F after the change (burst 17)
	CHECK(eng.st.lc_pa_new >= 1 && eng.st.lc_kept >= 1);
	at = forget_alias_entry(true);
	CHECK(at >= 12 && at <= 18);		// by the burst after the read that had the call's LC (burst 18)
}

// The HR_C6000 never puts an embedded LC whose checksum failed in page 2 (modem-hrc6000.md 5.2): page 2 unchanged is
// then the last call's. The tap shows the call's own: flagged up for Accept invalid CRC, never the last caller. Page 2
// unchanged counts only once the tap showed the capture's LC, so a tap that showed nothing takes no stale caller
static void test_rx_stale_lc_tap(void)
{
	static const uint8_t old_lc[9] = { 0, 0, 0, 0, 0, 9, 0x2F, 0x4E, 0x28 };
	static const uint8_t new_lc[9] = { 0, 0, 0, 0, 0, 9, 0x2F, 0x4E, 0x29 };
	int bad;
	CHECK(tap_stale_entry(old_lc, new_lc, (dmr_emb_lc_checksum(new_lc) + 1) % 31, &bad) < 0 && bad >= 1);
	CHECK(tap_stale_entry(old_lc, NULL, -1, &bad) < 0 && bad == 0);
	CHECK(tap_stale_entry(old_lc, old_lc, -1, &bad) == 7 && bad == 0);
}

// Reads taken while the chip rewrites page 2 or the tap (modem-hrc6000.md 5.2). A capture that never settled is
// retaken from the next settled read, so the last call's LC is not taken for a new one. A superframe whose E is
// unreadable gives its LC from B-D: both superframes are flagged
static void test_rx_unsettled_reads(void)
{
	static const uint8_t old_lc[9] = { 0, 0, 0, 0, 0, 9, 0x2F, 0x4E, 0x28 };
	static const uint8_t new_lc[9] = { 0, 0, 0, 0, 0, 9, 0x2F, 0x4E, 0x2A };
	int cs = (dmr_emb_lc_checksum(new_lc) + 1) % 31, bad;
	CHECK(tap_stale_entry_x(old_lc, new_lc, cs, &bad, 4, false) < 0 && bad >= 1);
	CHECK(tap_stale_entry_x(old_lc, new_lc, cs, &bad, 0, true) < 0 && bad == 2 && eng.st.tr_emb_bd == 2);
	CHECK(tap_stale_entry_x(old_lc, new_lc, cs, &bad, 0, false) < 0 && bad == 2 && eng.st.tr_emb_bd == 0);
}

// The stack ended a call and the tap shows no LC of the next one: page 2 keeps the ended call's, and the tap having
// shown that one before the end proves nothing after it
static void test_rx_stale_lc_call_ended(void)
{
	static const uint8_t old_lc[9] = { 0, 0, 0, 0, 0, 9, 0x2F, 0x4E, 0x28 };
	uint32_t t = 3000000;
	bool heard = false, stale = false;
	fresh_engine();
	for (int n = 0; n < 24; n++) {
		if (n == 12) {
			hrc6000_dmr_rx_call_ended(&eng);
		}
		if (n < 12 && n % 6 != 0) {
			tap_put(n % 6, old_lc);
		}
		bool got = lc_burst(&t, n, old_lc, NULL, old_lc);
		heard |= n < 12 && got;
		stale |= n >= 12 && got;
	}
	CHECK(heard && !stale);
}

// After a scan step page 2 may keep the last channel's LC through the whole next call (modem-hrc6000.md 5.2). The next
// call's own LC comes from the tap, once it repeats, and the last call's never comes. two: a call on the other slot
// too, its superframes aligned with ours, each slot's bursts in a tap area of their own: whose LC is whose can't be told
static int scan_step_entry(const uint8_t *a, const uint8_t *b, int voices, bool two)
{
	static const uint8_t other_lc[9] = { 0, 0, 0, 0, 0, 7, 0x2F, 0x4E, 0x33 };
	uint32_t t = 3000000;
	int first = -1;
	fresh_engine();
	for (int n = 0; n < 12; n++) {	// a's call
		if (n % 6 != 0) {
			tap_put(n % 6, a);
		}
		(void)lc_burst(&t, n, a, NULL, a);
	}
	hrc6000_dmr_rx_restart(&eng);
	t += 90000;
	for (int n = 0; n < voices; n++) {
		if (n % 6 != 0) {
			tap_put(n % 6, b);
			if (two) {
				memmove(&rd[2][0x60 + 3], &rd[2][(n % 2 != 0 ? 0x30 : 0x60) + 3], 6);
				uint8_t ours[6];
				memcpy(ours, &rd[2][0x60 + 3], 6);
				tap_put(n % 6, other_lc);
				memmove(&rd[2][0x30 + 3], &rd[2][(n % 2 != 0 ? 0x30 : 0x60) + 3], 6);
				memcpy(&rd[2][0x60 + 3], ours, 6);
			}
		}
		if (lc_burst(&t, n, a, NULL, b) && first < 0) {
			first = n + 1;
		}
		if (eng.lc_given && first < 0) {
			return 0;	// somebody else's
		}
	}
	return first;
}

static void test_rx_scan_step(void)
{
	static const uint8_t a[9] = { 0, 0, 0, 0, 0, 9, 0x2F, 0x4E, 0x28 };
	static const uint8_t b[9] = { 0, 0, 0, 0, 0, 9, 0x2F, 0x4E, 0x29 };
	CHECK(scan_step_entry(a, b, 24, false) == 12);	// the second superframe's F
	CHECK(scan_step_entry(a, b, 6, false) < 0);	// once isn't enough
	CHECK(scan_step_entry(a, b, 24, true) < 0);	// nobody's, neither the last call's nor the other slot's
}

// Digital monitor hears any color code: a call in a code the engine didn't follow yet is found all the same
static void test_rx_tap_other_cc(void)
{
	static const uint8_t old_lc[9] = { 0, 0, 0, 0, 0, 9, 0x2F, 0x4E, 0x28 };
	static const uint8_t new_lc[9] = { 0, 0, 0, 0, 0, 9, 0x2F, 0x4E, 0x29 };
	int bad;
	tap_cc = 7;
	CHECK(tap_stale_entry(old_lc, old_lc, -1, &bad) == 7);	// the same talker again
	CHECK(tap_stale_entry(old_lc, new_lc, -1, &bad) == 12);
	tap_filter = 2;
	CHECK(tap_stale_entry(old_lc, old_lc, -1, &bad) < 0);	// the channel's code only
	tap_filter = -1;
	tap_cc = 2;
}

static void test_rx_stale_lc(void)
{
	static const uint8_t old_lc[9] = { 0, 0, 0, 0, 0, 9, 0, 0, 1 };
	static const uint8_t new_lc[9] = { 0, 0, 0, 0, 0, 9, 0, 0, 2 };
	int at;
	// The same talker again: page 2 never changes. Not at the first F (page 2 may not hold this call's LC yet), but at
	// the A after it, a whole superframe of this reception having closed with a good F (HIL 2026-11-14: held back to
	// the second F, a late entry played 8 bursts instead of 12)
	CHECK(stale_lc_entry(old_lc, NULL, 0, false, &at) == 0 && at == 7);
	// The F before it flagged a CRC error: not at that A; the next F, after more than a superframe
	CHECK(stale_lc_entry(old_lc, NULL, 0, true, &at) == 5 && at == 12);
	// A new talker whose LC reaches page 2 only after the first F was read: taken at the A, as new
	CHECK(stale_lc_entry(old_lc, new_lc, 6, false, &at) == 0 && at == 7 && memcmp(&rd[2][0], new_lc, 9) == 0);
	// ... and before the first F: at that F
	CHECK(stale_lc_entry(old_lc, new_lc, 4, false, &at) == 5 && at == 6);
}

// The receiver's restarts and out-of-step count after three reports at late_us after the tick
static uint32_t late_reports(uint32_t late_us)
{
	fresh_engine();
	uint32_t t = 4000000;
	uint32_t restarts = eng.st.rx_restarts;
	for (int k = 0; k < 3; k++) {
		ts_at(t);
		report_at(t + late_us, 0x32, 0x20, 0x00);
		t += 60000;
		ts_at(t - 30000);
	}
	ts_at(t);
	return eng.st.rx_restarts - restarts;
}

static void test_out_of_step_resync(void)
{
	// 27 ms after the tick: the chip's timing is off the sender's
	CHECK(late_reports(27000) > 0 && eng.st.rx_out_of_step >= 2);
	drain();
	CHECK(count_ev(DMR_EV_SYNC_LOST) >= 1);
	// 15 ms: off too, and the TC read at the tick names the wrong slot (bench, a restart from FM)
	CHECK(late_reports(15000) > 0 && eng.st.rs_why[HRC6000_RS_OOS] >= 1);
	// 9 ms, the first late one
	CHECK(late_reports(9000) > 0);
	// The chip's normal 3-5 ms, and 5.9 ms: in step
	CHECK(late_reports(4000) == 0 && eng.st.rx_out_of_step == 0);
	CHECK(late_reports(5900) == 0 && eng.st.rx_out_of_step == 0);
}

// One data burst's report (type nibble type) with info in the receive buffer, dt after a tick at t
static void data_report(uint32_t t, uint32_t dt, uint8_t type, const uint8_t info[12])
{
	memcpy(&rd[2][0], info, 12);
	report_at(t + dt, (uint8_t)((type << 4) | 2u), 0x20, 0x00);
}

// A resynchronization between a call's headers moves its bursts to the other tick (bench). The superframe the first
// header opened on the old tick must not take the stale reports there: each came less than 28 ms before the call's own
// burst, which was then dropped as a repeat, and an encrypted call lost all of its voice
static void test_resync_between_headers(void)
{
	static const uint8_t call[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 };
	uint8_t hdr[12];
	fresh_engine();
	dmr_lc_encode_full(call, DMR_RS_MASK_VOICE_HEADER, hdr);
	uint32_t t = 4000000;
	ts_at(t);
	data_report(t, 4000, 1, hdr);
	t += 30000;
	ts_at(t);
	hrc6000_dmr_rx_restart(&eng);
	for (int k = 0; k < 2; k++) {
		t += 30000;
		ts_at(t);
	}
	data_report(t, 4000, 1, hdr);	// three ticks after the first
	drain();
	nev = 0;
	int own = 0, stale = 0;
	for (int n = 0; n < 12; n++) {
		t += 30000;
		ts_at(t);
		memset(voice_rx, 0x80 + (n + 5) % 6, 27);	// the slot between: the burst before again
		report_at(t + 7000, (uint8_t)((0x8 | ((n + 5) % 6 + 1)) << 4), 0x20, 0x00);
		t += 30000;
		ts_at(t);
		memset(voice_rx, 0x10 + n, 27);
		report_at(t + 4000, (uint8_t)(((0x8 | (n % 6 + 1)) << 4) | (n % 6 == 0 ? 1 : 0)), 0x20, 0x00);
		drain();
		for (int i = 0; i < nev; i++) {
			if (evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE) {
				own += bursts[i].payload[0] == 0x10 + n && bursts[i].voice_index == n % 6;
				stale += bursts[i].payload[0] >= 0x80;
			}
		}
		nev = 0;
	}
	printf("  resync between headers: %d of 12 bursts, %d stale\n", own, stale);
	CHECK(own == 12 && stale == 0);
}

// The same in a call's voice, after an out-of-step restart (lost false) or a lost sync one: the call goes on on the
// other tick, while the old one goes on reporting voice with no number
static void test_resync_in_voice(bool lost)
{
	static const uint8_t call[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 };
	uint8_t hdr[12];
	fresh_engine();
	dmr_lc_encode_full(call, DMR_RS_MASK_VOICE_HEADER, hdr);
	uint32_t t = 4000000;
	for (int n = 0; n < 20; n++) {
		t += 30000;
		ts_at(t);
	}
	data_report(t, 4000, 1, hdr);
	int before = lost ? 6 : 3;
	for (int n = 0; n < before; n++) {
		t += 30000;
		ts_at(t);
		t += 30000;
		ts_at(t);
		memset(voice_rx, 0x70 + n, 27);
		report_at(t + 4000, lost ? 0x00 : (uint8_t)(((0x8 | (n + 1)) << 4) | (n == 0 ? 1 : 0)), 0x20, 0x00);
	}
	if (!lost) {
		eng.restart_pending = true;
		eng.restart_why = HRC6000_RS_OOS;
	}
	t += 30000;
	ts_at(t);
	CHECK(eng.st.rs_why[lost ? HRC6000_RS_DEAF : HRC6000_RS_OOS] == 1);
	drain();
	nev = 0;
	int own = 0, stale = 0;
	for (int n = before; n < 30; n++) {
		t += 30000;
		ts_at(t);
		memset(voice_rx, 0x80 + n, 27);
		report_at(t + 7000, 0x00, 0x20, 0x00);
		t += 30000;
		ts_at(t);
		memset(voice_rx, 0x10 + n, 27);
		report_at(t + 4000, (uint8_t)(((0x8 | (n % 6 + 1)) << 4) | (n % 6 == 0 ? 1 : 0)), 0x20, 0x00);
		drain();
		for (int i = 0; i < nev; i++) {
			if (evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE) {
				int from = bursts[i].payload[0] - 0x10;	// a late entry's A comes with its B
				own += from >= before && from <= n && bursts[i].voice_index == from % 6;
				stale += bursts[i].payload[0] >= 0x80;
			}
		}
		nev = 0;
	}
	CHECK(own == 24 && stale == 0);	// all from the next voice sync on
}

// The core ends a call its receiver restart cut, and joins it again from the voice. The headers before the restart had
// given the driver the LC, so page 2 never changes: it must come with an F once the tap shows the same LC. It never
// did, and an encrypted call whose PI header was heard after the restart played nothing (bench)
static void test_lc_after_resync(void)
{
	static const uint8_t call[9] = { 0, 0, 0x40, 0, 0, 9, 0x23, 0x45, 0x67 };
	uint8_t hdr[12];
	fresh_engine();
	dmr_lc_encode_full(call, DMR_RS_MASK_VOICE_HEADER, hdr);
	uint32_t t = 4000000;
	ts_at(t);
	data_report(t, 4000, 1, hdr);
	t += 30000;
	ts_at(t);
	eng.restart_pending = true;	// the out-of-step rule's, at the next tick
	eng.restart_why = HRC6000_RS_OOS;
	t += 30000;
	ts_at(t);
	drain();
	nev = 0;
	int at = -1;
	for (int n = 0; n < 12 && at < 0; n++) {
		if (n % 6 != 0) {
			tap_put(n % 6, call);
		}
		if (lc_burst(&t, n, call, NULL, call)) {
			at = n;
		}
	}
	CHECK(at == 5);
	// The next talker right after the terminator, headers missed, page 2 still the last call's: no caller
	dmr_lc_encode_full(call, DMR_RS_MASK_TERMINATOR, hdr);
	for (int restart = 0; restart < 2; restart++) {
		ts_at(t);
		t += 30000;
		ts_at(t);
		data_report(t, 4000, 2, hdr);
		t += 30000;
		drain();
		nev = 0;
		if (restart) {
			eng.restart_pending = true;
			eng.restart_why = HRC6000_RS_OOS;
		}
		bool stale = false;
		for (int n = 0; n < 12; n++) {
			stale |= lc_burst(&t, n, call, NULL, call);
		}
		CHECK(!stale);
	}
}

// ... also when the tap's first LC after the restart fails its checksum
static void test_lc_after_resync_bad_cs(void)
{
	static const uint8_t call[9] = { 0, 0, 0x40, 0, 0, 9, 0x23, 0x45, 0x67 };
	uint8_t hdr[12];
	fresh_engine();
	dmr_lc_encode_full(call, DMR_RS_MASK_VOICE_HEADER, hdr);
	uint32_t t = 4000000;
	ts_at(t);
	data_report(t, 4000, 1, hdr);
	eng.restart_pending = true;
	eng.restart_why = HRC6000_RS_OOS;
	t += 60000;
	ts_at(t - 30000);
	ts_at(t);
	int at = -1;
	for (int n = 0; n < 24 && at < 0; n++) {
		if (n % 6 != 0) {
			tap_put_cs(n % 6, call, n < 6 ? dmr_emb_lc_checksum(call) ^ 1 : -1);
		}
		if (lc_burst(&t, n, call, NULL, call)) {
			at = n;
		}
	}
	CHECK(at == 11);
}

// A call joined late, its LC from the tap alone (page 2 stays on another call's), then cut by a restart: named again
static void test_lc_after_resync_late_entry(void)
{
	static const uint8_t old[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x68 }, call[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 };
	fresh_engine();
	memcpy(&rd[2][0], old, 9);
	uint32_t t = 4000000;
	int first = -1, again = -1;
	for (int n = 0; n < 48; n++) {
		if (n == 24) {
			eng.restart_pending = true;
			eng.restart_why = HRC6000_RS_OOS;
		}
		if (n % 6 != 0) {
			tap_put(n % 6, call);
		}
		if (lc_burst(&t, n, old, NULL, call)) {
			first = first < 0 ? n : first;
			again = n >= 24 && again < 0 ? n : again;
		}
	}
	CHECK(first == 11 && again == 35);
}

// ... and page 2 on it since: it names no caller for the next talker's first burst after a restart
static void test_lc_after_resync_late_entry_next(void)
{
	static const uint8_t old[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x68 }, call[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 };
	fresh_engine();
	memcpy(&rd[2][0], old, 9);
	uint32_t t = 4000000;
	bool named = false, stale = false;
	for (int n = 0; n < 12; n++) {
		named |= lc_burst(&t, n, n < 5 ? old : call, NULL, call);
	}
	eng.restart_pending = true;
	eng.restart_why = HRC6000_RS_OOS;
	for (int n = 0; n < 12; n++) {	// the tap shows nothing
		stale |= lc_burst(&t, n, call, NULL, call);
	}
	CHECK(named && !stale);
}

// The same restart, but the terminator was missed and it is the next talker's headers that were cut: the tap shows
// another LC than page 2, which still holds the last call's through the new call's first F. miss: the tap misses that
// burst of the first superframe (0: none). again: the call is heard for that many bursts first, then a second restart
static void test_lc_after_resync_new_talker(int again, int miss)
{
	static const uint8_t a[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 }, b[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x68 };
	uint8_t hdr[12];
	fresh_engine();
	dmr_lc_encode_full(a, DMR_RS_MASK_VOICE_HEADER, hdr);
	uint32_t t = 4000000;
	ts_at(t);
	data_report(t, 4000, 1, hdr);
	t += 30000;
	ts_at(t);
	eng.restart_pending = true;
	eng.restart_why = HRC6000_RS_OOS;
	t += 30000;
	ts_at(t);
	drain();
	nev = 0;
	for (int n = 0; n < again; n++) {
		tap_put(n % 6 != 0 ? n % 6 : 5, a);
		CHECK(lc_burst(&t, n, a, NULL, a) == (n == 5));
	}
	if (again) {
		eng.restart_pending = true;
		eng.restart_why = HRC6000_RS_OOS;
	}
	bool wrong = false;
	for (int n = 0; n < 6; n++) {
		if (n % 6 != 0 && n != miss) {
			tap_put(n % 6, b);
		}
		wrong |= lc_burst(&t, n, a, NULL, a);
	}
	CHECK(!wrong);
	bool named = false;
	for (int n = 6; n < 18; n++) {
		if (n % 6 != 0) {
			tap_put(n % 6, b);
		}
		named |= lc_burst(&t, n, b, NULL, b);	// page 2 follows after the first F
	}
	CHECK(named);
}

static bool fake_tick_voice(hrc_t *d, uint8_t out[27])
{
	memset(out, 0, 27);
	return true;
}

static void fake_tick_decode(hrc_t *d, bool on) {}

// Before the timing settles the chip can report type 0 for any data burst (gotchas 1.17, 1.18): the octets say which
static void test_header_as_type_0(void)
{
	static const uint8_t call[9] = { 0, 0, 0x40, 0, 0, 9, 0x23, 0x45, 0x67 };
	uint8_t hdr[12], term[12], pi[12] = { 0x25, 0x10, 0x05, 0xCD, 0x65, 0x54, 0xE0, 0, 0, 9 };
	dmr_lc_encode_full(call, DMR_RS_MASK_VOICE_HEADER, hdr);
	dmr_lc_encode_full(call, DMR_RS_MASK_TERMINATOR, term);
	uint16_t crc = (uint16_t)(fec_crc_ccitt(pi, 10) ^ DMR_CRC_MASK_PI);
	pi[10] = (uint8_t)(crc >> 8);
	pi[11] = (uint8_t)crc;
	const uint8_t *in[4] = { hdr, pi, term, hdr };
	static const uint8_t want[4] = { DMR_BURST_VOICE_LC_HEADER, DMR_BURST_PI_HEADER, DMR_BURST_PI_HEADER,
					 DMR_BURST_PI_HEADER };
	for (int k = 0; k < 4; k++) {
		fresh_engine();
		uint8_t info[12];
		memcpy(info, in[k], 12);
		if (k == 3) {
			info[5] ^= 1u;	// one octet wrong: not proof enough
		}
		ts_at(4000000);
		data_report(4000000, 1000, 0, info);
		drain();
		bool got = false;
		for (int i = 0; i < nev; i++) {
			got |= evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == want[k] &&
			       memcmp(bursts[i].payload, info, 12) == 0;
		}
		CHECK(got);
	}
	// The first header damaged, or junk in its place: the next one counts
	for (int k = 0; k < 2; k++) {
		fresh_engine();
		uint8_t info[12];
		memcpy(info, hdr, 12);
		info[k == 0 ? 5 : 0] ^= k == 0 ? 1u : 0xFFu;
		ts_at(4000000);
		data_report(4000000, 1000, 0, info);
		ts_at(4030000);
		ts_at(4060000);
		data_report(4060000, 1000, 0, hdr);
		drain();
		CHECK(last_burst() != NULL && last_burst()->kind == DMR_BURST_VOICE_LC_HEADER);
	}
	// Reported again 1 ms into the next slot, where another call has its voice: a repeat, which costs that call nothing
	static const uint8_t two[9] = { 0, 0, 0, 0, 0, 8, 0x23, 0x45, 0x68 };
	uint8_t hdr2[12];
	dmr_lc_encode_full(two, DMR_RS_MASK_VOICE_HEADER, hdr2);
	fresh_engine();
	uint32_t t = 4000000;
	ts_at(t);
	data_report(t, 4000, 1, hdr2);
	int voice = 0, pis = 0;
	for (int n = 0; n < 12; n++) {
		t += 30000;
		ts_at(t);
		if (n == 6) {
			data_report(t, 4000, 0, hdr);
		}
		t += 30000;
		ts_at(t);
		if (n == 6) {
			data_report(t, 1000, 0, hdr);
			continue;	// the slot's own report is lost
		}
		memset(voice_rx, 0x10 + n, 27);
		report_at(t + 4000, (uint8_t)(((0x8 | (n % 6 + 1)) << 4) | (n % 6 == 0 ? 1 : 0)), 0x20, 0x00);
		drain();
		for (int i = 0; i < nev; i++) {
			voice += evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE;
			pis += evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_PI_HEADER;
		}
		nev = 0;
	}
	CHECK(voice == 11 && pis == 0);
	// A chip whose voice is read at the ticks keeps its type 0: this engine doesn't know there when a call is in its voice
	hrc_chip_t ticks = *dev.chip;
	const hrc_chip_t *c6 = dev.chip;
	ticks.rx_voice_read = fake_tick_voice;
	ticks.rx_decode = fake_tick_decode;
	dev.chip = &ticks;
	fresh_engine();
	ts_at(4000000);
	data_report(4000000, 1000, 0, hdr);
	drain();
	CHECK(last_burst() == NULL || last_burst()->kind != DMR_BURST_VOICE_LC_HEADER);
	dev.chip = c6;
}

// A header taken, then nothing, no terminator either: page 2 keeps it. A stray type 0 report later is no new call, nor
// one after a retune, but another caller's header is one, and so is the same caller's after a terminator. The same
// caller's with no terminator between can't be told from the old one, however often it comes: a late entry
static void test_type_0_old_header(void)
{
	static const uint8_t a[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 }, b[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x68 };
	// Stray, stray after a retune, another caller, after a terminator, the same caller again, each burst reported twice,
	// one header missed, two strays with a retune between them
	for (int kind = 0; kind < 8; kind++) {
		uint8_t hdr[12], term[12];
		fresh_engine();
		dmr_lc_encode_full(a, DMR_RS_MASK_VOICE_HEADER, hdr);
		dmr_lc_encode_full(a, DMR_RS_MASK_TERMINATOR, term);
		uint32_t t = 4000000;
		ts_at(t);
		data_report(t, 4000, 1, hdr);
		if (kind == 3) {
			t += 60000;
			ts_at(t - 30000);
			ts_at(t);
			data_report(t, 4000, 2, term);
		}
		for (int n = 0; n < 40; n++) {
			t += 30000;
			ts_at(t);
			if (kind == 1 && n == 20) {
				hrc6000_dmr_rx_restart(&eng);
			}
		}
		drain();
		nev = 0;
		if (kind == 2) {
			dmr_lc_encode_full(b, DMR_RS_MASK_VOICE_HEADER, hdr);
		}
		int headers = 0;
		for (int n = 0; n < 2; n++) {
			data_report(t, 4000, 0, hdr);
			for (int k = 0; k < (kind == 6 ? 4 : kind >= 4 ? 2 : 20); k++) {
				t += 30000;
				ts_at(t);
				if (kind == 5 && k == 0) {
					data_report(t, 4000, 0, hdr);
				} else if (kind == 7 && n == 0 && k == 0) {
					hrc6000_dmr_rx_restart(&eng);
				}
			}
			drain();
			for (int i = 0; i < nev; i++) {
				headers += evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE_LC_HEADER;
			}
			nev = 0;
		}
		if ((headers > 0) != (kind == 2 || kind == 3)) {
			printf("FAIL old header %d: %d headers\n", kind, headers);
			failures++;
		}
	}
}

// The buffer can still hold a call's header during its voice: a stale type 0 report there is not a new header, which
// would open a superframe on the empty slot
static void test_type_0_in_voice(void)
{
	static const uint8_t call[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 };
	uint8_t hdr[12];
	fresh_engine();
	dmr_lc_encode_full(call, DMR_RS_MASK_VOICE_HEADER, hdr);
	uint32_t t = 4000000;
	ts_at(t);
	data_report(t, 4000, 1, hdr);
	int headers = 0;
	for (int n = 0; n < 3; n++) {
		t += 30000;
		ts_at(t);
		if (n == 2) {
			data_report(t, 4000, 0, hdr);
		}
		t += 30000;
		ts_at(t);
		memset(voice_rx, 0x10 + n, 27);
		report_at(t + 4000, (uint8_t)(((n + 1) << 4) | (n == 0 ? 1 : 0)), 0x20, 0x00);
		drain();
		for (int i = 0; i < nev; i++) {
			headers += evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE_LC_HEADER;
		}
		nev = 0;
	}
	CHECK(headers == 1);
	// The call stops with no terminator: its superframe no longer hides the next caller's header
	static const uint8_t next[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x68 };
	for (int n = 0; n < 15; n++) {
		t += 30000;
		ts_at(t);
	}
	drain();
	nev = 0;
	dmr_lc_encode_full(next, DMR_RS_MASK_VOICE_HEADER, hdr);
	data_report(t, 4000, 0, hdr);
	drain();
	const dmr_burst_t *b = last_burst();
	CHECK(b != NULL && b->kind == DMR_BURST_VOICE_LC_HEADER && b->lc_valid && memcmp(b->lc, next, 9) == 0);
}

// The same report where it must open nothing: 0: on the empty slot between the header and burst A; 1: after a restart
// in the voice; 2: twice on the call's own slot in its voice; 3: again and again after a call with no terminator;
// 4: another caller's, right after such a call, reported twice and then left over: counts once; 5: the same after a
// terminator
static void test_type_0_stale(int kind)
{
	static const uint8_t call[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 };
	uint8_t hdr[12];
	static const uint8_t next[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x68 };
	uint8_t hdr2[12], term[12];
	dmr_lc_encode_full(next, DMR_RS_MASK_VOICE_HEADER, hdr2);
	dmr_lc_encode_full(call, DMR_RS_MASK_TERMINATOR, term);
	fresh_engine();
	dmr_lc_encode_full(call, DMR_RS_MASK_VOICE_HEADER, hdr);
	uint32_t t = 4000000;
	ts_at(t);
	data_report(t, 4000, 1, hdr);
	int headers = 0, voice = 0;
	for (int k = 1; k < 60; k++) {	// burst n on every other tick from the fourth, stale reports between them
		t += 30000;
		ts_at(t);
		int n = (k - 4) / 2;
		if ((kind == 0 && k == 3) || (kind == 1 && k == 13) || (kind == 2 && (k == 10 || k == 12)) ||
		    (kind == 3 && n >= 6 && k % 2 == 0)) {
			data_report(t, 4000, 0, hdr);
		} else if (kind >= 4 && (k == 18 || k == 19 || k == 50)) {
			data_report(t, 4000, 0, hdr2);
		} else if (kind == 5 && k == 16) {
			data_report(t, 4000, 2, term);
		} else if (k >= 4 && k % 2 == 0 && (n < 6 || kind < 3)) {
			memset(voice_rx, 0x10 + n, 27);
			report_at(t + 4000, (uint8_t)(((0x8 | (n % 6 + 1)) << 4) | (n % 6 == 0 ? 1 : 0)), 0x20, 0x00);
		} else if (kind == 0 && k >= 5) {
			memset(voice_rx, 0x80 + k, 27);
			report_at(t + 7000, 0x00, 0x20, 0x00);
		}
		if (kind == 1 && k == 11) {
			eng.restart_pending = true;
			eng.restart_why = HRC6000_RS_OOS;
		}
		drain();
		for (int i = 0; i < nev; i++) {
			if (evs[i].kind == DMR_EV_BURST_RX) {
				headers += bursts[i].kind == DMR_BURST_VOICE_LC_HEADER;
				voice += bursts[i].kind == DMR_BURST_VOICE && bursts[i].payload[0] < 0x80;
			}
		}
		nev = 0;
	}
	if (headers != (kind >= 4 ? 2 : 1) || (kind == 0 && voice != 28)) {
		printf("FAIL stale type 0 %d: %d headers, %d voice bursts\n", kind, headers, voice);
		failures++;
	}
}

// A chip that lost the sync after a call's first header reported voice with no number and no voice sync at every burst
// until the call ended (bench): nothing of the call was decoded. A superframe of them restarts the receiver, but not
// once the call's voice sync was found (a fade)
static void test_lost_sync_restart(void)
{
	static const uint8_t call[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 };
	uint8_t hdr[12];
	static const uint8_t call2[9] = { 0, 0, 0, 0, 0, 8, 0x23, 0x45, 0x68 };
	uint8_t hdr2[12];
	dmr_lc_encode_full(call2, DMR_RS_MASK_VOICE_HEADER, hdr2);
	dmr_lc_encode_full(call, DMR_RS_MASK_VOICE_HEADER, hdr);
	// 1: burst A found, then a fade; 2: the same after an idle on the other slot; 3: no sync, but a call on the other slot;
	// 4: no sync, but data on the other slot; 5: no sync, and what isn't a PI header reported as one there; 6: no sync, and
	// the last call's number once; 7: no sync, but a call on the other slot joined in its voice; 8: the same number
	// one burst later; 9: no sync, and another call's header left over as type 0 on the other slot; 10: no sync, held off by
	// data on the other slot, which ends just before the call's own numbers come; 11: its voice comes, five bursts
	// late for the count; 12: as 9, from this slot's first burst on;
	// 13: its numbers two behind the count, every other burst blank; 14: B and D come, no report for A and C, then
	// a fade; 15: a fade with one number in it, two behind the count
	static const uint8_t restart_at[] = { 6, 0, 0, 0, 0, 6, 6, 0, 6, 9, 0, 0, 8, 0, 0, 0 };
	// 16: 7 with digital monitor on (any color code); 17: 6 with the old number reported late in its slot; 18: 6 with the
	// number of a call joined at its burst B, which then stopped; 19: 5 with the call's own PI header, left over;
	// 20: 6 with the old number in every report; 21: the same deframing any color code, where a call in another code
	// reads that way; 22: 0 with the header left over in every third report
	uint8_t pi[12] = { 0x25, 0x10, 0x05, 0xCD, 0x65, 0x54, 0xE0, 0, 0, 9 };
	uint16_t crc = (uint16_t)(fec_crc_ccitt(pi, 10) ^ DMR_CRC_MASK_PI);
	pi[10] = (uint8_t)(crc >> 8);
	pi[11] = (uint8_t)crc;
	for (int run = 0; run < 23; run++) {
		int faded = run < 16 ? run : run == 16 ? 7 : run == 19 ? 5 : run == 22 ? 0 : 6;
		fresh_engine();
		hrc6000_dmr_set_cc_filter(&eng, run != 16 && run != 21 ? 2 : -1);
		uint32_t t = 4000000;
		for (int n = 0; n < 20; n++) {
			ts_at(t);
			if (run == 18 && (n == 2 || n == 4)) {
				memset(voice_rx, 0x70 + n, 27);
				report_at(t + 4000, n == 2 ? 0x91 : 0xA0, 0x20, 0x00);
			}
			t += 30000;
		}
		if (run != 18 && (faded == 6 || faded == 8)) {	// the last call's number, stale on the empty slot
			t -= 30000;
			report_at(t + (run == 17 ? 23000 : 4000), 0xC0, 0x20, 0x00);
			t += 30000;
		}
		ts_at(t);
		data_report(t, 4000, 1, hdr);
		drain();
		nev = 0;
		uint32_t before = eng.st.rs_why[HRC6000_RS_DEAF];
		int at = 0;
		for (int n = 0; n < (faded == 10 ? 18 : 12); n++) {
			t += 30000;
			ts_at(t);
			if (faded == 2 && n == 1) {
				uint8_t idle[12] = { (uint8_t)n };
				data_report(t, 4000, 9, idle);
			} else if (faded == 4) {
				uint8_t csbk[12] = { 0x3D, (uint8_t)n };
				data_report(t, 4000, 3, csbk);
			} else if ((faded == 9 && n > 0) || faded == 12) {
				data_report(t, 4000, 0, hdr2);
			} else if (faded == 10 && n < 3) {
				uint8_t csbk[12] = { 0x3D, (uint8_t)n };
				data_report(t, 4000, 3, csbk);
			} else if (faded == 5) {
				uint8_t junk[12] = { 0xFF, 0x83, (uint8_t)n };
				data_report(t, 4000, 0, run == 19 ? pi : junk);
			} else if (faded == 7 && n % 6 != 5) {
				memset(voice_rx, 0x40 + n, 27);
				report_at(t + 4000, (uint8_t)((n % 6 + 2) << 4), 0x20, 0x00);
			} else if (faded == 3) {
				memset(voice_rx, 0x40 + n, 27);
				int k = n - 2;	// two bursts behind: the same number on both slots reads as a repeat
				if (n == 1) {
					data_report(t, 4000, 1, hdr2);
				} else if (n > 1) {
					report_at(t + 4000, (uint8_t)(((0x8 | (k % 6 + 1)) << 4) | (k % 6 == 0 ? 1 : 0)), 0x20, 0x00);
				}
			}
			t += 30000;
			ts_at(t);
			if (at == 0 && eng.st.rs_why[HRC6000_RS_DEAF] != before) {
				at = n;
			}
			memset(voice_rx, 0x10 + n, 27);
			if (run == 22 && n % 3 == 2) {
				data_report(t, 4000, 0, hdr);
				continue;
			}
			bool numbered = (faded == 1 || faded == 2) && n == 0;
			if (faded == 14 && (n == 0 || n == 2)) {
				continue;
			}
			report_at(t + 4000, numbered ? 0x91 : run == 18 && n == 0 ? 0xA0 :
				  (faded == 6 && n == 0) || run == 20 || run == 21 || (faded == 8 && n == 1) ? 0xC0 :
				  faded == 10 && n >= 9 && n % 6 != 0 ? (uint8_t)((n % 6 + 1) << 4) :
				  faded == 11 && n >= 5 && n != 10 ? (uint8_t)(((n + 1) % 6 + 2) << 4) :
				  (faded == 13 && n >= 3 && n % 2 != 0) || (faded == 14 && n < 4) || (faded == 15 && n == 2) ?
				  (uint8_t)(((n + (faded == 13 ? 4 : faded == 15 ? 5 : 0)) % 6 + 1) << 4) : 0x00, 0x20, 0x00);
			drain();
			nev = 0;
		}
		if (at != (run == 21 ? 0 : run == 22 ? 8 : restart_at[faded])) {
			printf("FAIL lost sync %d: restart at %d\n", run, at);
			failures++;
		}
	}
}

// A call on one slot, and the other slot's header alone decoded (an SFR's repeat): the reports after it, with no number,
// or an old one, are stale and no voice, before the call's burst A or after it
static void test_stale_after_header(void)
{
	static const uint8_t call[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 };
	uint8_t hdr[12];
	dmr_lc_encode_full(call, DMR_RS_MASK_VOICE_HEADER, hdr);
	for (int run = 0; run < 23; run++) {
		// The frame the other slot's header comes in; the call's burst A comes in 3. The last five: that header came
		// first, and one to five such reports, which count as voice until this call is heard
		int before = run < 18 ? 0 : run - 17;
		int at = run < 18 ? run % 6 : -1;
		fresh_engine();
		uint32_t t = 4000000;
		int voice = 0;
		ts_at(t - 30000);
		report_at(t - 26000, 0x40, 0x20, 0x00);	// left over from the last call
		for (int n = 0; before > 0 && n <= before; n++) {
			ts_at(t);
			t += 30000;
			ts_at(t);
			if (n == 0) {
				data_report(t, 4000, 1, hdr);
			} else {
				memset(voice_rx, 0x60 + n, 27);
				report_at(t + 4000, 0x00, 0x20, 0x00);
			}
			t += 30000;
		}
		for (int n = 0; n < 27; n++) {
			ts_at(t);
			if (n < 3) {
				data_report(t, 4000, 1, hdr);
			} else {
				memset(voice_rx, 0x10 + n, 27);
				report_at(t + 4000, (uint8_t)(((0x8 | ((n - 3) % 6 + 1)) << 4) | (n % 6 == 3 ? 1 : 0)), 0x20, 0x00);
			}
			t += 30000;
			ts_at(t);
			if (n == at) {
				data_report(t, 4000, 1, hdr);
			} else if (n > at) {
				memset(voice_rx, 0x80 + n, 27);
				// No number, the last call's, or the call's own again
				report_at(t + 4000, run < 6 || run >= 18 || (run >= 12 && n < 3) ? 0x00 : run < 12 ? 0x40 :
					  (uint8_t)(((n - 3) % 6 + 1) << 4), 0x20, 0x00);
			}
			t += 30000;
			drain();
			for (int i = 0; i < nev; i++) {
				voice += evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE;
			}
			nev = 0;
		}
		if (voice != 24 + before) {
			printf("FAIL stale after header %d: %d voice bursts\n", run, voice);
			failures++;
		}
	}
}

// A call right after one on the other slot phase, its first three bursts with no number: D-F keep the chip's numbers
static void test_blank_start_after_call(void)
{
	static const uint8_t a[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 }, b[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x68 };
	uint8_t hdr[12];
	fresh_engine();
	hrc6000_dmr_set_cc_filter(&eng, 2);
	uint32_t t = 4000000;
	ts_at(t);
	dmr_lc_encode_full(a, DMR_RS_MASK_VOICE_HEADER, hdr);
	data_report(t, 4000, 1, hdr);
	ts_at(t += 30000);
	ts_at(t += 30000);
	dmr_lc_encode_full(a, DMR_RS_MASK_TERMINATOR, hdr);
	data_report(t, 4000, 2, hdr);
	for (int n = 0; n < 9; n++) {
		ts_at(t += 30000);
	}
	dmr_lc_encode_full(b, DMR_RS_MASK_VOICE_HEADER, hdr);
	data_report(t, 4000, 1, hdr);
	drain();
	nev = 0;
	for (int n = 0; n < 6; n++) {
		ts_at(t += 30000);
		ts_at(t += 30000);
		memset(voice_rx, 0x10 + n, 27);
		report_at(t + 4000, n < 3 ? 0x00 : (uint8_t)((n + 1) << 4), 0x20, 0x00);
		drain();
		for (int i = 0; i < nev; i++) {
			CHECK(evs[i].kind != DMR_EV_BURST_RX || bursts[i].voice_index == n);
		}
		CHECK(n < 3 || nev > 0);
		nev = 0;
	}
}

// The same right after the terminator: nothing is decoded on the other phase any more, and no burst is dropped
static void test_blank_start_after_terminator(void)
{
	static const uint8_t a[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 }, b[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x68 };
	uint8_t hdr[12];
	int voice = 0;
	fresh_engine();
	hrc6000_dmr_set_cc_filter(&eng, 2);
	uint32_t t = 4000000;
	ts_at(t);
	dmr_lc_encode_full(a, DMR_RS_MASK_VOICE_HEADER, hdr);
	data_report(t, 4000, 1, hdr);
	ts_at(t += 30000);
	ts_at(t += 30000);
	dmr_lc_encode_full(a, DMR_RS_MASK_TERMINATOR, hdr);
	data_report(t, 4000, 2, hdr);
	for (int n = 0; n < 3; n++) {
		ts_at(t += 30000);
	}
	dmr_lc_encode_full(b, DMR_RS_MASK_VOICE_HEADER, hdr);
	data_report(t, 4000, 1, hdr);
	drain();
	nev = 0;
	for (int n = 0; n < 6; n++) {
		ts_at(t += 30000);
		ts_at(t += 30000);
		memset(voice_rx, 0x10 + n, 27);
		report_at(t + 4000, n < 3 ? 0x00 : (uint8_t)((n + 1) << 4), 0x20, 0x00);
		drain();
		for (int i = 0; i < nev; i++) {
			voice += evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE &&
				 bursts[i].voice_index == n;
		}
		nev = 0;
	}
	CHECK(voice == 6);
}

// An SFR's repeat, its reports with no number, a few frames longer than the talker's slot: no lost sync restart at the
// talker's terminator
static void test_repeat_after_terminator(void)
{
	static const uint8_t call[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 };
	uint8_t hdr[12], end[12];
	dmr_lc_encode_full(call, DMR_RS_MASK_VOICE_HEADER, hdr);
	dmr_lc_encode_full(call, DMR_RS_MASK_TERMINATOR, end);
	fresh_engine();
	uint32_t t = 4000000;
	ts_at(t - 30000);
	uint32_t before = eng.st.rs_why[HRC6000_RS_DEAF];
	for (int n = 0; n < 29; n++) {
		ts_at(t);
		if (n == 0 || n == 25) {
			data_report(t, 4000, n ? 2 : 1, n ? end : hdr);
		} else if (n < 25) {
			memset(voice_rx, 0x10 + n, 27);
			report_at(t + 4000, (uint8_t)(((0x8 | ((n - 1) % 6 + 1)) << 4) | (n % 6 == 1 ? 1 : 0)), 0x20, 0x00);
		}
		t += 30000;
		ts_at(t);
		if (n == 1) {
			data_report(t, 4000, 1, hdr);
		} else if (n > 1) {
			memset(voice_rx, 0x80 + n, 27);
			report_at(t + 4000, 0x00, 0x20, 0x00);
		}
		t += 30000;
		drain();
		nev = 0;
	}
	CHECK(eng.st.rs_why[HRC6000_RS_DEAF] == before);
}

// One call joined in its voice (from burst A or B) and moved to the other tick by a restart soon after: named by the next
// burst A taken once page 2 has its LC, its own voice from before not taken for another call's. term: right after another call's
// terminator. echo: each burst reported again a tick later. sync: the calls' (1 a simplex hotspot's, no CACH; 2 the
// same, after a scan step from a repeater's output)
static void test_late_entry_restart_other_tick(bool echo, int from, bool term, uint8_t sync)
{
	static const uint8_t old[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x68 }, call[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 };
	for (int rs = 2; rs < 7 + from; rs++) {
		int first = -1;
		fresh_engine();
		uint32_t t = 4000000;
		for (int k = 0; sync == 2 && k < 12; k++) {	// idles in every slot, the TC alternating
			ts_at(t += 30000);
			memset(&rd[2][0], 0xFF, 12);
			report_at(t + 4000, 0x92, (k & 1) ? 0x24 : 0x20, 1);
			drain();
			nev = 0;
		}
		if (sync == 2) {
			CHECK(slot_clock_ts(&eng.clock, eng.tick) != 0);
			hrc6000_dmr_rx_restart(&eng);
			ts_at(t += 30000);
		}
		memcpy(&rd[2][0], old, 9);
		for (int k = 0; term && k < 2; k++) {
			uint8_t full[12];
			dmr_lc_encode_full(old, k ? DMR_RS_MASK_TERMINATOR : DMR_RS_MASK_VOICE_HEADER, full);
			ts_at(t += 30000);
			memcpy(&rd[2][0], full, 12);
			report_at(t + 4000, (uint8_t)(((1 + k) << 4) | 2u), 0x20, sync != 0);
			ts_at(t += 30000);
		}
		drain();
		nev = 0;
		for (int n = from; n < 24; n++) {
			if (n == rs) {
				eng.restart_pending = true;
				eng.restart_why = HRC6000_RS_OOS;
				ts_at(t += 30000);
			}
			ts_at(t += 30000);
			if (n % 6 == 5) {
				memcpy(&rd[2][0], call, 9);
			}
			memset(voice_rx, 0x10 + n, 27);
			report_at(t + 4000, (uint8_t)(((0x8 | (n % 6 + 1)) << 4) | (n % 6 == 0 ? 1 : 0)), 0x20, sync != 0);
			ts_at(t += 30000);
			if (echo) {
				report_at(t + 4000, (uint8_t)((0x8 | (n % 6 + 1)) << 4), 0x20, sync != 0);
			}
			drain();
			for (int i = 0; i < nev; i++) {
				if (first < 0 && evs[i].kind == DMR_EV_BURST_RX && bursts[i].lc_valid) {
					first = n;
				}
			}
			nev = 0;
		}
		// 13: burst A at 6 held, and its B cut. 11: voice before the restart holds page 2 back, only F names it (none
		// was yet when B alone came before, nor with the repeats, which count as voice only from burst A on)
		bool held = term && (from == 0 || rs > (echo ? 5 : 2));
		int want = from == 0 && rs == 6 ? 5 : rs == 7 ? 13 : held ? 11 : 7;
		CHECK(first == want);
	}
}

// A call answers another right after its terminator, on the other tick, and a restart cuts it before its voice: heard as
// slot 1 now, it still gets its LC, the one kept for slot 2
static void test_restart_turns_slots(void)
{
	static const uint8_t a[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x68 }, b[9] = { 0, 0, 0x40, 0, 0, 9, 0x23, 0x45, 0x67 };
	for (int i = 0; i < 12; i++) {
		int gap = i / 2;
		uint8_t full[12];
		uint32_t t = 4000000;
		int at = -1;
		fresh_engine();
		for (int n = 0; n < 8; n++) {	// calls joined in their voice, long ago
			ts_at(t += 30000);
			memset(voice_rx, 0x10 + n, 27);
			report_at(t + 4000, (uint8_t)((0x8 | (n / 2 + 2)) << 4), 0x20, 0x00);
		}
		for (int n = 0; n < 100 + i % 2; n++) {	// on either tick
			ts_at(t += 30000);
			drain();
			nev = 0;
		}
		for (int k = 0; k < 3; k++) {
			dmr_lc_encode_full(k == 2 ? b : a, k == 1 ? DMR_RS_MASK_TERMINATOR : DMR_RS_MASK_VOICE_HEADER, full);
			for (int n = 0; n < (k == 2 ? 1 + gap : 1); n++) {
				ts_at(t += 30000);
			}
			data_report(t, 4000, k == 1 ? 2 : 1, full);
			ts_at(t += 30000);
			for (int n = 0; k == 0 && n < 6; n++) {
				ts_at(t += 30000);
				memset(voice_rx, 0x10 + n, 27);
				report_at(t + 4000, (uint8_t)(((0x8 | (n + 1)) << 4) | (n == 0 ? 1 : 0)), 0x20, 0x00);
				ts_at(t += 30000);
				drain();
			}
			drain();
		}
		memcpy(&rd[2][0], b, 9);
		eng.restart_pending = true;
		eng.restart_why = HRC6000_RS_OOS;
		ts_at(t += 30000);
		drain();
		nev = 0;
		t += 30000;
		for (int n = 0; n < 18 && at < 0; n++) {
			if (n % 6 != 0) {
				tap_put(n % 6, b);
			}
			if (lc_burst(&t, n, b, NULL, b)) {
				at = n;
			}
		}
		CHECK(at == 5);
	}
}

// Slot 2's call joined in its voice from frame start on, near a terminator on slot 1 (frame 7) and slot 1's next over,
// whose header was missed (from frame next), or near a restart in slot 1's call (frame rs, that call going on). Slot 2's
// LC in page 2 doesn't name slot 1's call. lost: a frame with no report on slot 2. before: another call on slot 2 earlier
static void test_other_slot_lc_in_look(int start, int next, int rs, int lost, bool before)
{
	static const uint8_t a[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 }, b[9] = { 0, 0, 0, 0, 0, 8, 0x23, 0x45, 0x68 };
	static const uint8_t c[9] = { 0, 0, 0, 0, 0, 8, 0x23, 0x45, 0x69 };
	static const uint8_t d[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x6A };
	uint8_t hdr[12], end[12], full[12];
	dmr_lc_encode_full(a, DMR_RS_MASK_VOICE_HEADER, hdr);
	dmr_lc_encode_full(a, DMR_RS_MASK_TERMINATOR, end);
	fresh_engine();
	uint32_t t = 4000000;
	bool wrong = false, named = false;
	ts_at(t);
	eng.direct_ts = (eng.tick & 1) ? 2 : 1;	// this slot is 1
	for (int k = 0; before && k < 2; k++) {	// a call on slot 2 before
		ts_at(t += 30000);
		ts_at(t += 30000);
		dmr_lc_encode_full(c, k ? DMR_RS_MASK_TERMINATOR : DMR_RS_MASK_VOICE_HEADER, full);
		data_report(t, 4000, 1 + k, full);
		memcpy(&rd[2][0], c, 9);
	}
	for (int k = 0; before && k < 60; k++) {
		ts_at(t += 30000);
	}
	drain();
	nev = 0;
	for (int n = 0; n < 42; n++) {
		int v1 = n < 7 || rs > 0 ? n - 1 : n - next, v2 = n - start;
		if (rs > 0 && n == rs) {
			eng.restart_pending = true;
			eng.restart_why = HRC6000_RS_OOS;
		}
		ts_at(t += 30000);
		if (n == 0 || (n == 7 && rs == 0)) {
			data_report(t, 4000, n ? 2 : 1, n ? end : hdr);
			memcpy(&rd[2][0], a, 9);
		} else if (v1 >= 0) {
			if (v1 % 6 == 5) {
				memcpy(&rd[2][0], n > 7 && rs == 0 ? d : a, 9);
			}
			memset(voice_rx, 0x10 + n, 27);
			report_at(t + 4000, (uint8_t)(((0x8 | (v1 % 6 + 1)) << 4) | (v1 % 6 == 0 ? 1 : 0)), 0x20, 0x00);
		}
		drain();
		for (int i = 0; i < nev; i++) {
			wrong |= evs[i].kind == DMR_EV_BURST_RX && bursts[i].lc_valid && memcmp(bursts[i].lc, b, 9) == 0;
			named |= n > 7 && evs[i].kind == DMR_EV_BURST_RX && bursts[i].lc_valid && bursts[i].ts == 1 &&
				 memcmp(bursts[i].lc, d, 9) == 0;
		}
		nev = 0;
		ts_at(t += 30000);
		if (v2 >= 0 && n != lost) {
			if (v2 % 6 == 5) {
				memcpy(&rd[2][0], b, 9);
			}
			memset(voice_rx, 0x80 + n, 27);
			report_at(t + 4000, (uint8_t)(((0x8 | (v2 % 6 + 1)) << 4) | (v2 % 6 == 0 ? 1 : 0)), 0x20, 0x00);
		}
		drain();
		nev = 0;
	}
	CHECK(eng.st.rx_terminator == (unsigned)(rs == 0) + before && !wrong);
	// Its own LC names it, when no quiet period restarts the receiver first, but not when each of its Fs comes just
	// after slot 2's, page 2 changing twice between its reads
	CHECK(named || rs > 0 || start >= 10 || next >= 17 || (next - start) % 6 == 1);
}

// A call on each slot of a repeater, slot 2's superframe off frames after slot 1's, and a restart at tick rs: no burst
// has the other slot's LC, also before the TC numbers the slots again. ch: the channel is the repeater's, else a direct
// one on its output. end: slot 1's burst with a terminator in its place (0 none); its next over comes next frames later,
// its header missed. hdr2: slot 2's header is heard. lock: the channel's slot, 0 both
static void test_restart_both_slots(int8_t lock, int off, int rs, bool ch, int end, int next, bool hdr2)
{
	static const uint8_t lc[3][9] = { { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 }, { 0, 0, 0, 0, 0, 8, 0x23, 0x45, 0x68 },
					  { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x6A } };
	dmr_config_t cfg = { .own_id = 9990001, .cc = 1, .access = DMR_ACCESS_POLITE_CC, .repeater = ch };
	uint32_t t = 4000000;
	bool wrong = false;
	fresh_engine();
	hrc6000_dmr_configure(&eng, &cfg);
	hrc6000_dmr_rx_lock_slot(&eng, lock);
	for (int k = 0; k < 160; k++) {
		if (k == rs) {
			eng.restart_pending = true;
			eng.restart_why = lock != 0 && (rs & 1) ? HRC6000_RS_DEAF : HRC6000_RS_OOS;
		}
		rd[4][0x52] = ((eng.tick + 1) & 1) ? 0x04 : 0x00;
		ts_at(t += 30000);
		int sl = (eng.tick & 1) ? 1 : 0, n = k / 2 - 6 - (sl ? off : 0);	// the slot that ended, its call's burst
		bool term = !sl && end > 0 && n == end, over = !sl && end > 0 && n > end;
		n = over ? n - end - next : n;
		if (term || (n == -1 && !over && (!sl || hdr2))) {
			uint8_t full[12];
			dmr_lc_encode_full(lc[sl], term ? DMR_RS_MASK_TERMINATOR : DMR_RS_MASK_VOICE_HEADER, full);
			memcpy(&rd[2][0], full, 12);
			report_at(t + 4000, term ? 0x22 : 0x12, rd[4][0x52], 0x01);
		} else if (n >= 0) {
			if (n % 6 == 5) {
				memcpy(&rd[2][0], lc[over ? 2 : sl], 9);
			}
			memset(voice_rx, 0x80 * sl + n, 27);
			report_at(t + 4000, (uint8_t)(((0x8 | (n % 6 + 1)) << 4) | (n % 6 == 0 ? 1 : 0)), rd[4][0x52], 0x01);
		}
		drain();
		for (int i = 0; i < nev; i++) {
			if (evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE && bursts[i].lc_valid) {
				bool two = (bursts[i].payload[0] & 0x80) != 0;
				wrong |= (memcmp(bursts[i].lc, lc[1], 9) == 0) != two;
			}
		}
		nev = 0;
	}
	CHECK(!wrong);
}

// A repeater channel locked to slot 1, both slots numbered from its idles. Returns the time of the last tick, after which
// slot 2's report comes
static uint32_t locked_to_1(void)
{
	const dmr_config_t cfg = { .own_id = 9990001, .cc = 2, .access = DMR_ACCESS_POLITE_CC, .repeater = true };
	uint32_t t = 4000000;
	fresh_engine();
	hrc6000_dmr_configure(&eng, &cfg);
	hrc6000_dmr_set_cc_filter(&eng, 2);
	hrc6000_dmr_rx_lock_slot(&eng, 1);
	memset(&rd[2][0], 0xFF, 12);
	for (int k = 0; k < 12; k++) {
		ts_at(t += 30000);
		report_at(t + 4000, 0x92, (k & 1) ? 0x24 : 0x20, 1);
	}
	CHECK(slot_clock_ts(&eng.clock, eng.tick - 1u) == 2);
	drain();
	nev = 0;
	return t;
}

// The other slot's header and last voice number, left in the chip, on a channel locked to one slot: no call of ours
static void test_locked_stale_of_other(void)
{
	static const uint8_t a[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 }, b[9] = { 0, 0, 0, 0, 0, 8, 0x23, 0x45, 0x68 };
	uint8_t full[12];
	uint32_t t = locked_to_1();
	dmr_lc_encode_full(b, DMR_RS_MASK_VOICE_HEADER, full);
	memcpy(&rd[2][0], full, 12);
	for (int k = 0; k < 2; k++) {
		ts_at(t += 30000);
		ts_at(t += 30000);
		report_at(t + 4000, 0x12, 0x24, 1);	// slot 2's header, then the type 0 report on slot 1
		ts_at(t += 30000);
		report_at(t + 4000, 0x02, 0x20, 1);
		t += 30000;
		ts_at(t);
	}
	drain();
	for (int i = 0; i < nev; i++) {
		CHECK(!(evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE_LC_HEADER));
	}

	// Slot 2's voice stops at number 4. After slot 1's header the chip lost the sync: that number, over and
	// over, is no sync, and the restart comes after a superframe
	t = locked_to_1();
	uint32_t deaf = eng.st.rs_why[HRC6000_RS_DEAF];
	for (int n = 0; n < 4; n++) {
		ts_at(t += 30000);
		ts_at(t += 30000);
		report_at(t + 4000, (uint8_t)((8 | (n + 1)) << 4 | (n == 0)), 0x24, 1);
	}
	memset(&rd[2][0], 0xFF, 12);
	for (int n = 0; n < 16; n++) {	// beyond a call's gap: idles again
		ts_at(t += 30000);
		report_at(t + 4000, 0x92, (n & 1) ? 0x24 : 0x20, 1);
	}
	ts_at(t += 30000);
	dmr_lc_encode_full(a, DMR_RS_MASK_VOICE_HEADER, full);
	memcpy(&rd[2][0], full, 12);
	report_at(t + 4000, 0x12, 0x20, 1);
	int voice = 0, unnamed = 0;
	drain();
	nev = 0;
	for (int n = 0; n < 7; n++) {
		ts_at(t += 30000);
		ts_at(t += 30000);
		memset(voice_rx, 0x10 + n, 27);
		report_at(t + 4000, 0x40, 0x20, 1);
	}
	drain();
	for (int i = 0; i < nev; i++) {
		voice += evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE;
	}
	CHECK(voice <= 6 && eng.st.rs_why[HRC6000_RS_DEAF] == deaf + 1u);
	// That restart keeps the slot numbers
	nev = 0;
	for (int n = 0; n < 4; n++) {
		ts_at(t += 30000);
		ts_at(t += 30000);
		memset(voice_rx, 0x30 + n, 27);
		report_at(t + 4000, (uint8_t)((8 | (n + 1)) << 4 | (n == 0)), 0x20, 1);
	}
	drain();
	voice = 0;
	for (int i = 0; i < nev; i++) {
		if (evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE) {
			voice++;
			unnamed += bursts[i].ts != 1;
		}
	}
	CHECK(voice > 0 && unnamed == 0);
}

// Three calls on alternating slot phases, whose last numbers are F, then D. In the third, only D and F come with a
// number: F is the call's, however long ago the first call ended
static void test_old_number_expires(void)
{
	static const uint8_t call[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x67 };
	static const uint8_t last[2] = { 0xE0, 0xC0 };
	uint8_t hdr[12];
	dmr_lc_encode_full(call, DMR_RS_MASK_VOICE_HEADER, hdr);
	fresh_engine();
	hrc6000_dmr_set_cc_filter(&eng, 2);
	uint32_t t = 4000000;
	ts_at(t);
	for (int k = 0; k < 2; k++) {
		report_at(t + 4000, last[k], 0x20, 0x00);
		for (int n = 0; n < 31; n++) {
			ts_at(t += 30000);
		}
	}
	ts_at(t += 30000);	// the second one's phase
	uint32_t before = eng.st.rs_why[HRC6000_RS_DEAF];
	data_report(t, 4000, 1, hdr);
	for (int n = 0; n < 9; n++) {
		ts_at(t += 30000);
		ts_at(t += 30000);
		memset(voice_rx, 0x10 + n, 27);
		report_at(t + 4000, n == 3 ? 0xC0 : n == 5 ? 0xE0 : 0x00, 0x20, 0x00);
		drain();
		nev = 0;
	}
	CHECK(eng.st.rs_why[HRC6000_RS_DEAF] == before);
}

static dmr_tx_burst_t mk(uint8_t kind, uint8_t idx, bool host_crc)
{
	dmr_tx_burst_t b;
	memset(&b, 0, sizeof(b));
	b.kind = kind;
	b.voice_index = idx;
	b.host_crc = host_crc;
	if (kind == DMR_BURST_VOICE) {
		b.len = 27;
		memset(b.payload, 0x40 + idx, 27);
	} else {
		b.len = host_crc ? 12 : 9;
		for (int i = 0; i < b.len; i++) {
			b.payload[i] = (uint8_t)(0xA0 + i);
		}
	}
	return b;
}

// One timeslot interrupt with the RF TX interrupt 1.5 ms before it when a burst was set up at the previous one;
// returns the 0x50 value written at this tick (-1 none) and the 0x41 value (-1 none)
static bool pending_burst;

static void tx_tick(uint32_t t, int *r50, int *r41)
{
	if (pending_burst) {
		t_us = t - 1500;
		hrc6000_dmr_isr_rftx(&eng);
	}
	log_reset();
	ts_at(t);
	*r50 = last_write(4, 0x50);
	*r41 = last_write(4, 0x41);
	pending_burst = *r41 == 0x80;
}

static void test_tx_voice_dmo(void)
{
	fresh_engine();
	pending_burst = false;
	CHECK(!hrc6000_dmr_is_transmitting(&eng));
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 0, DMR_ACCESS_POLITE_CC));
	CHECK(last_write(4, 0x20) == 0x00 && last_write(4, 0x21) == 0xA2 && last_write(4, 0x22) == 0x86);
	CHECK(last_write(4, 0x40) == 0xE3);	// own timing
	CHECK(hrc6000_dmr_is_transmitting(&eng));
	CHECK(!hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 0, DMR_ACCESS_POLITE_CC));	// one at a time

	static const uint8_t lc[9] = { 0, 0, 0, 0, 0, 9, 0x31, 0x00, 0x01 };
	hrc6000_dmr_set_embedded_lc(&eng, lc);
	dmr_tx_burst_t pi = mk(DMR_BURST_PI_HEADER, 0, false);
	CHECK(hrc6000_dmr_tx_queue(&eng, &pi));
	hrc6000_dmr_tx_abort(&eng);	// before any timeslot interrupt: nothing went out
	drain();
	CHECK(count_ev(DMR_EV_TX_DONE) == 1);	// aborted before any burst: done at once
	CHECK(!hrc6000_dmr_is_transmitting(&eng));
	nev = 0;

	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 0, DMR_ACCESS_POLITE_CC));
	hrc6000_dmr_set_embedded_lc(&eng, lc);
	for (int i = 0; i < 3; i++) {
		dmr_tx_burst_t h = mk(DMR_BURST_VOICE_LC_HEADER, 0, false);
		CHECK(hrc6000_dmr_tx_queue(&eng, &h));
	}
	for (int i = 0; i < 6; i++) {
		dmr_tx_burst_t v = mk(DMR_BURST_VOICE, (uint8_t)i, false);
		CHECK(hrc6000_dmr_tx_queue(&eng, &v));
	}
	dmr_tx_burst_t term = mk(DMR_BURST_TERMINATOR_LC, 0, false);
	CHECK(hrc6000_dmr_tx_queue(&eng, &term));
	CHECK(hrc6000_dmr_tx_queue_space(&eng) == HRC6000_DMR_TXQ_DEPTH - 1 - 10);
	hrc6000_dmr_tx_end(&eng);

	static const int want50[] = { 0x10, 0x10, 0x10, 0x08, 0x18, 0x28, 0x38, 0x48, 0x58, 0x20 };
	int got50[16], n50 = 0, setup_tick[16];
	bool alternates = true, tx_through = true, emb_written = false, hdr_parity_zero = true;
	int done_tick = -1;
	uint32_t t = 5000000;
	for (int k = 0; k < 40 && done_tick < 0; k++) {
		int r50, r41;
		tx_tick(t, &r50, &r41);
		if (r41 == 0x80) {
			if (n50 < 16) {
				setup_tick[n50] = k;
				got50[n50++] = r50;
			}
			if (n50 >= 2 && setup_tick[n50 - 1] - setup_tick[n50 - 2] != 2) {
				alternates = false;
			}
			for (int i = 0; i < nx; i++) {
				if (xlog[i].page == 2 && xlog[i].reg == 0x00 && !xlog[i].read) {
					if (r50 == 0x08 && memcmp(xlog[i].data, lc, 9) == 0) {
						emb_written = true;	// the embedded LC at voice A
					}
					if (r50 == 0x10 && (xlog[i].n != 12 || xlog[i].data[9] || xlog[i].data[10] || xlog[i].data[11])) {
						hdr_parity_zero = false;
					}
				}
			}
		} else if (r41 >= 0 && r41 != 0x00 && hrc6000_dmr_is_transmitting(&eng)) {
			alternates = false;
		}
		drain();
		if (count_ev(DMR_EV_TX_DONE) > 0) {
			done_tick = k;
		} else if (!hrc6000_dmr_is_transmitting(&eng)) {
			tx_through = false;
		}
		t += 30000;
	}
	CHECK(n50 == 10);
	CHECK(memcmp(got50, want50, sizeof(want50)) == 0);
	CHECK(alternates);
	CHECK(tx_through);	// "transmitting" from the slot state for the whole call
	CHECK(emb_written);
	CHECK(hdr_parity_zero);	// LC header: 9 bytes + 3 zero bytes for the chip's RS parity
	CHECK(rf_on_calls == 10 && rf_off_calls == 10);
	CHECK(done_tick >= setup_tick[9] + 2);	// after the terminator's own slot (gotchas 3.2)
	CHECK(!hrc6000_dmr_is_transmitting(&eng));
	CHECK(last_write(4, 0x40) == 0xC3);	// passive timing again, CRC_MCU_Control clear
	CHECK(eng.st.rx_holds == 1 && (last_write(4, 0x41) & 0x50) == 0x50);	// direct: held on our timing (test_tx_end_hold)
	CHECK(done_tick == setup_tick[9] + 2);	// at the tick our next slot comes empty: an answer in it is received
	CHECK(count_ev(DMR_EV_TX_SLOT_STARTED) == 10 && count_ev(DMR_EV_TX_SLOT_ENDED) == 10);
	CHECK(eng.st.tx_bursts == 10 && eng.st.tx_underrun == 0);
	CHECK(memcmp(voice_tx_last, (const uint8_t[]){ 0xB9, 0xE8, 0x81 }, 3) == 0);	// terminator: silence AMBE
}

// The writes of page 2 0x29-0x2C (voice burst F's embedded field) in the log, and the last one's bytes
static int burst_f_writes(uint8_t last[4])
{
	int n = 0;

	for (int i = 0; i < nx; i++) {
		if (!xlog[i].read && xlog[i].page == 2 && xlog[i].reg <= 0x2C && xlog[i].reg + xlog[i].n > 0x29) {
			CHECK(xlog[i].reg == 0x29 && xlog[i].n == 4);	// alone: 0x24-0x28 are the CACH's
			memcpy(last, xlog[i].data, 4);
			n++;
		}
	}
	return n;
}

// One over of a superframe: true when nothing wrote burst F's field after tx_begin
static bool burst_f_kept(uint32_t t)
{
	uint8_t f[4];
	bool kept = true;

	pending_burst = false;
	nev = 0;
	for (int i = 0; i < 6; i++) {
		dmr_tx_burst_t v = mk(DMR_BURST_VOICE, (uint8_t)i, false);
		CHECK(hrc6000_dmr_tx_queue(&eng, &v));
	}
	hrc6000_dmr_tx_end(&eng);
	for (int k = 0; k < 40 && hrc6000_dmr_is_transmitting(&eng); k++) {
		int r50, r41;
		tx_tick(t, &r50, &r41);
		kept = kept && burst_f_writes(f) == 0;
		drain();
		t += 30000;
	}
	CHECK(!hrc6000_dmr_is_transmitting(&eng));
	return kept;
}

// Voice burst F's embedded field: a null message from key-up, since the chip sends what the TX RAM holds, the call's
// ALG and key ID once its PI header is sent, and a null message again with the next LC header
static void test_tx_burst_f(void)
{
	static const uint8_t field[4] = { 0x44, 0x42, 0x88, 0x81 }, null_f[4];	// ALG 0x25, key ID 1, as on air
	const dmr_tx_burst_t h = mk(DMR_BURST_VOICE_LC_HEADER, 0, true);
	dmr_tx_burst_t p = mk(DMR_BURST_PI_HEADER, 0, true);
	uint8_t f[4];

	p.payload[0] = 0x25;
	p.payload[1] = 0x10;
	p.payload[2] = 1;
	p.len = 12;

	// The PI header names the key, and nothing during the voice changes the field
	fresh_engine();
	log_reset();
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 0, DMR_ACCESS_IMPOLITE));
	CHECK(burst_f_writes(f) == 1 && memcmp(f, null_f, 4) == 0);
	CHECK(hrc6000_dmr_tx_queue(&eng, &h) && hrc6000_dmr_tx_queue(&eng, &p));
	bool named = false;
	for (int i = 0; i < 8 && !named; i++) {
		int r50, r41;

		drain();
		tx_tick(1000000 + 30000u * (uint32_t)i, &r50, &r41);
		named = burst_f_writes(f) == 1 && memcmp(f, field, 4) == 0;
	}
	CHECK(named);
	drain();
	CHECK(burst_f_kept(5000000));

	// The next transmission starts without that key, also with no header sent (a repeat of a call joined late)
	log_reset();
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 0, DMR_ACCESS_IMPOLITE));
	CHECK(burst_f_writes(f) == 1 && memcmp(f, null_f, 4) == 0);
	CHECK(burst_f_kept(9000000));

	// Two calls in one transmission (a repeater's hang time): the second one's LC header ends the first one's key
	bool ended = false;

	named = false;
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 0, DMR_ACCESS_IMPOLITE));
	drain();
	CHECK(hrc6000_dmr_tx_queue(&eng, &p) && hrc6000_dmr_tx_queue(&eng, &h));
	for (int i = 0; i < 8; i++) {
		int r50, r41;

		tx_tick(15000000 + 30000u * (uint32_t)i, &r50, &r41);
		if (burst_f_writes(f) == 1) {
			ended = named && memcmp(f, null_f, 4) == 0;
			named = named || memcmp(f, field, 4) == 0;
		}
		drain();
	}
	CHECK(named && ended);
	hrc6000_dmr_tx_abort(&eng);
	drain();
}

// An SFR's transmission (tx_listen): the slots between our bursts are received, and a burst heard there is reported
// while we are keyed (sfr.md 3 item 1). Without it they stay closed (test_tx_voice_dmo)
static void test_tx_listen(void)
{
	fresh_engine();
	pending_burst = false;
	hrc6000_dmr_tx_listen(&eng);	// idle: ignored
	CHECK(!eng.tx_listen);
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 2, DMR_ACCESS_IMPOLITE));
	hrc6000_dmr_tx_listen(&eng);
	for (int i = 0; i < 6; i++) {
		dmr_tx_burst_t b = mk(DMR_BURST_IDLE, 0, false);
		CHECK(hrc6000_dmr_tx_queue(&eng, &b));
	}
	hrc6000_dmr_tx_end(&eng);
	nev = 0;

	int bursts_set = 0, rx_slots = 0, heard = 0, closed = 0;
	bool prev_rx = false;
	uint32_t t = 7000000;
	for (int k = 0; k < 30 && hrc6000_dmr_is_transmitting(&eng); k++) {
		int r50, r41;
		tx_tick(t, &r50, &r41);
		if (prev_rx) {	// the inbound slot just ended: its burst is reported now
			memcpy(&rd[2][0], (const uint8_t[]){ 0, 0, 0, 0, 0, 77, 0, 0, (uint8_t)k }, 9);
			report_at(t + 4000, 0x12, 0x20, 0x00);
			heard++;
		}
		prev_rx = false;
		if (r41 == 0x80) {
			bursts_set++;
		} else if ((r41 & ~0x08) == 0x50 && bursts_set > 0 && bursts_set < 6) {
			rx_slots++;
			prev_rx = true;
		} else if (r41 == 0x00 && bursts_set > 0 && bursts_set < 6) {
			closed++;
		}
		drain();
		t += 30000;
	}
	drain();
	CHECK(bursts_set == 6);
	CHECK(rx_slots == 5);	// every slot between our six bursts
	CHECK(closed == 0);
	CHECK(heard == 5 && count_ev(DMR_EV_BURST_RX) == 5);
	CHECK(rf_on_calls == 6 && rf_off_calls == 6);	// the RF back to receive after each burst
	CHECK(count_ev(DMR_EV_TX_DONE) == 1 && !eng.tx_listen);	// per transmission
}

// A BS's outbound RC burst heard while we send (ETSI TS 102 361-1 6.4.2): EMB + RC in place of the sync, so the chip
// reports nothing. Its receive tap (CACH, then the burst's 48-bit field) is read before our next burst: one DMR_EV_RC
// per RC burst, none for an unchanged area, another color code or a burst that isn't an RC, nor for one the chip
// reported itself (a class 3 report in the same listen slot)
static void test_tx_listen_rc(void)
{
	fresh_engine();
	pending_burst = false;
	hrc6000_dmr_set_cc_filter(&eng, 2);
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 2, DMR_ACCESS_IMPOLITE));
	hrc6000_dmr_tx_listen(&eng);
	for (int i = 0; i < 8; i++) {
		dmr_tx_burst_t b = mk(DMR_BURST_IDLE, 0, false);
		CHECK(hrc6000_dmr_tx_queue(&eng, &b));
	}
	hrc6000_dmr_tx_end(&eng);
	nev = 0;

	uint8_t burst[12];
	int listened = 0;
	uint32_t t = 7500000;
	for (int k = 0; k < 40 && hrc6000_dmr_is_transmitting(&eng); k++) {
		int r50, r41;
		tx_tick(t, &r50, &r41);
		if (r41 == 0x50) {	// a listen slot: what the BS sends in it lands in a raw area
			listened++;
			memset(burst, 0x5A, sizeof burst);
			burst[11] = (uint8_t)listened;	// the voice bits after the field differ per burst
			if (listened == 1 || listened == 4) {
				dmrFecRcField(2, DMR_RC_CEASE, burst + 3);	// a cease, area 0, then area 1
			} else if (listened == 3) {
				dmrFecRcField(3, DMR_RC_CEASE, burst + 3);	// another color code
			}
			if (listened == 5) {	// a cease the chip reports too: one event
				dmrFecRcField(2, DMR_RC_CEASE, burst + 3);
				rd[4][0x53] = (uint8_t)(dmrFecRcInfo(DMR_RC_CEASE) >> 3);
				rd[4][0x54] = (uint8_t)(dmrFecRcInfo(DMR_RC_CEASE) & 7u);
				report_at(t + 12000, 0x03, 0x20, 0x01);
			}
			if (listened != 2) {	// slot 2: nothing new heard, both areas unchanged
				memcpy(&rd[2][(listened == 4) ? 0x60 : 0x30], burst, sizeof burst);
			}
		}
		drain();
		t += 30000;
	}
	drain();
	CHECK(listened >= 5);
	CHECK(count_ev(DMR_EV_RC) == 3 && eng.st.rc_tap == 2 && eng.st.rc_reports == 1);
	for (int i = 0; i < nev; i++) {
		if (evs[i].kind == DMR_EV_RC) {
			CHECK(evs[i].arg == dmrFecRcInfo(DMR_RC_CEASE) && evs[i].flags == 0);
		}
	}
}

// DMR_BURST_EMPTY: our slot left empty and received (an SFR's gap), counted as taken, no PA
static void test_tx_empty_slot(void)
{
	fresh_engine();
	pending_burst = false;
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 2, DMR_ACCESS_IMPOLITE));
	hrc6000_dmr_tx_listen(&eng);
	static const uint8_t kinds[] = { DMR_BURST_IDLE, DMR_BURST_EMPTY, DMR_BURST_EMPTY, DMR_BURST_IDLE };
	for (unsigned i = 0; i < sizeof(kinds); i++) {
		dmr_tx_burst_t b = mk(kinds[i], 0, false);
		CHECK(hrc6000_dmr_tx_queue(&eng, &b));
	}
	hrc6000_dmr_tx_end(&eng);
	nev = 0;
	char seq[16] = { 0 };
	int n = 0, started = 0;
	uint32_t t = 8000000;
	for (int k = 0; k < 30 && hrc6000_dmr_is_transmitting(&eng); k++) {
		int r50, r41;
		tx_tick(t, &r50, &r41);
		if (n < 15 && (r41 == 0x80 || ((r41 & ~0x08) == 0x50 && n > 0))) {
			seq[n++] = r41 == 0x80 ? 'T' : 'r';
		}
		drain();
		started = count_ev(DMR_EV_TX_SLOT_STARTED);
		t += 30000;
	}
	// our slots T r r T, every slot between them received
	CHECK(strncmp(seq, "TrrrrrT", 7) == 0);
	CHECK(started == 4);	// the empty ones count as taken
	CHECK(rf_on_calls == 2);	// the PA only for the two bursts
	CHECK(eng.st.tx_empty == 2 && eng.st.tx_bursts == 2);
}

// tx_fill: a burst takes the oldest placeholder still queued; none left: -1
static void test_tx_fill(void)
{
	fresh_engine();
	pending_burst = false;
	dmr_tx_burst_t v = mk(DMR_BURST_VOICE, 2, false);
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 2, DMR_ACCESS_IMPOLITE));
	hrc6000_dmr_tx_listen(&eng);
	CHECK(hrc6000_dmr_tx_fill(&eng, &v) == -1);	// nothing queued
	static const uint8_t kinds[] = { DMR_BURST_IDLE, DMR_BURST_EMPTY, DMR_BURST_EMPTY };
	for (unsigned i = 0; i < sizeof(kinds); i++) {
		dmr_tx_burst_t b = mk(kinds[i], 0, false);
		CHECK(hrc6000_dmr_tx_queue(&eng, &b));
	}
	CHECK(hrc6000_dmr_tx_fill(&eng, &v) == 1);	// the first placeholder, one entry after it
	CHECK(hrc6000_dmr_tx_fill(&eng, &v) == 0);	// the second, the last entry
	CHECK(hrc6000_dmr_tx_fill(&eng, &v) == -1);
	hrc6000_dmr_tx_end(&eng);
	nev = 0;
	int voice = 0;
	uint32_t t = 9000000;
	for (int k = 0; k < 30 && hrc6000_dmr_is_transmitting(&eng); k++) {
		int r50, r41;
		tx_tick(t, &r50, &r41);
		voice += r41 == 0x80 && (r50 & 0x0F) == 0x08;
		drain();
		t += 30000;
	}
	CHECK(voice == 2 && eng.st.tx_bursts == 3 && eng.st.tx_empty == 0);
}

static void test_tx_crc_and_underrun(void)
{
	fresh_engine();
	pending_burst = false;
	// ASAP with no timing becomes own timing
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ASAP, 0, DMR_ACCESS_IMPOLITE));
	CHECK(last_write(4, 0x40) == 0xE3 && last_write(4, 0x21) == 0x02);
	dmr_tx_burst_t csbk = mk(DMR_BURST_CSBK, 0, true);
	dmr_tx_burst_t blk = mk(DMR_BURST_RATE_12_DATA, 0, false);
	hrc6000_dmr_tx_queue(&eng, &csbk);
	hrc6000_dmr_tx_queue(&eng, &blk);
	uint32_t t = 6000000;
	int r50, r41;
	tx_tick(t, &r50, &r41);
	CHECK(r41 == 0x80 && r50 == 0x30);
	CHECK(last_write(4, 0x40) == 0xEB);	// CRC_MCU_Control set before the CSBK
	CHECK(first_write_at(4, 0x40) < first_write_at(4, 0x50));
	t += 30000;
	tx_tick(t, &r50, &r41);
	CHECK(r41 == 0x00);
	t += 30000;
	tx_tick(t, &r50, &r41);
	CHECK(r41 == 0x80 && r50 == 0x70 && last_write(4, 0x40) == 0xE3);	// cleared for a block without its CRC
	// Data list ran dry without tx_end: our slot stays empty, still transmitting
	t += 30000;
	tx_tick(t, &r50, &r41);
	t += 30000;
	tx_tick(t, &r50, &r41);
	CHECK(r41 == 0x00 && hrc6000_dmr_is_transmitting(&eng));
	hrc6000_dmr_tx_end(&eng);
	for (int k = 0; k < 6; k++) {
		t += 30000;
		tx_tick(t, &r50, &r41);
	}
	drain();
	CHECK(count_ev(DMR_EV_TX_DONE) == 1 && !hrc6000_dmr_is_transmitting(&eng));

	// Voice underrun: AMBE silence with the next burst number
	nev = 0;
	uint32_t underruns = eng.st.tx_underrun;
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 0, DMR_ACCESS_IMPOLITE));
	dmr_tx_burst_t a = mk(DMR_BURST_VOICE, 0, false);
	hrc6000_dmr_tx_queue(&eng, &a);
	tx_tick(t += 30000, &r50, &r41);
	CHECK(r50 == 0x08);
	tx_tick(t += 30000, &r50, &r41);
	voice_tx_last[0] = 0;
	tx_tick(t += 30000, &r50, &r41);
	CHECK(r41 == 0x80 && r50 == 0x18 && voice_tx_last[0] == 0xB9);
	CHECK(eng.st.tx_underrun == underruns + 1);

	// Queue depth
	int queued = 0;
	dmr_tx_burst_t v = mk(DMR_BURST_VOICE, 2, false);
	while (hrc6000_dmr_tx_queue(&eng, &v) && queued < 100) {
		queued++;
	}
	CHECK(queued == HRC6000_DMR_TXQ_DEPTH - 1 && queued >= 8);
	CHECK(hrc6000_dmr_tx_queue_space(&eng) == 0);
	hrc6000_dmr_tx_abort(&eng);
	CHECK(hrc6000_dmr_tx_queue_space(&eng) == HRC6000_DMR_TXQ_DEPTH - 1);
	for (int k = 0; k < 6; k++) {
		tx_tick(t += 30000, &r50, &r41);
	}
	drain();
	CHECK(count_ev(DMR_EV_TX_DONE) == 1 && !hrc6000_dmr_is_transmitting(&eng));
}

// Two direct mode callers, the second on the other tick (slot 2), then our short transmission. The second one, already
// talking as it ends, is heard as slot 1 in the slot after it, on the held timing: named within two superframes, not
// refused as slot 2's
static void test_tx_end_hold_turns_slots(const uint8_t next[9])
{
	static const uint8_t a[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x68 }, b[9] = { 0, 0, 0x40, 0, 0, 9, 0x23, 0x45, 0x67 };
	const bool same = memcmp(next, b, 9) == 0;	// else someone new, page 2 still holding the second caller's LC
	for (int gap = 1; gap < 3; gap++) {	// 2: the second on the first's tick
		uint8_t full[12];
		uint32_t t = 4000000;
		int r50, r41, at = -1;
		bool wrong = false;
		fresh_engine();
		pending_burst = false;
		for (int k = 0; k < 4; k++) {
			dmr_lc_encode_full(k < 2 ? a : b, k & 1 ? DMR_RS_MASK_TERMINATOR : DMR_RS_MASK_VOICE_HEADER, full);
			for (int n = 0; n < (k == 2 ? 2 + gap : 2); n++) {
				ts_at(t += 30000);
			}
			data_report(t, 4000, k & 1 ? 2 : 1, full);
			drain();
		}
		CHECK(eng.slot_lc[gap == 1 ? 1 : 0].known && memcmp(eng.slot_lc[gap == 1 ? 1 : 0].lc, b, 9) == 0);
		CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
		dmr_tx_burst_t hdr = mk(DMR_BURST_DATA_HEADER, 0, true);
		hrc6000_dmr_tx_queue(&eng, &hdr);
		hrc6000_dmr_tx_end(&eng);
		for (int k = 0; k < 8 && hrc6000_dmr_is_transmitting(&eng); k++) {
			tx_tick(t += 30000, &r50, &r41);
		}
		drain();
		CHECK(eng.st.rx_holds == 1 && !hrc6000_dmr_is_transmitting(&eng));
		uint32_t rs = eng.st.rx_restarts;
		nev = 0;
		for (int n = 1; n < 40 && at < 0; n++) {
			if (n % 6 != 0) {
				tap_put(n % 6, next);
			}
			memset(voice_rx, 0x10 + n, 27);
			if (lc_burst(&t, n, n < 6 ? b : next, NULL, next)) {
				at = n;
			}
			wrong |= lc_other;
		}
		CHECK(eng.st.rx_restarts == rs);
		if (at < 0 || at > 12 || wrong) {
			printf("FAIL held after our over, gap %d, same %d: named at burst %d%s\n", gap, same, at, wrong ? ", the wrong caller first" : "");
			failures++;
		}
	}
}

// The end of a direct transmission holds the receiver on our slot timing for the next slot instead of restarting
// it: an answer that starts as our last burst ends came while the chip searched for the sync again, and was missed.
// The answer is taken; with none, the restart comes from the poll once that slot's report is no longer due
static void test_tx_end_hold(void)
{
	for (int answer = 0; answer < 2; answer++) {
		fresh_engine();
		eng.blank_run[0] = 5;	// a header's voice without a number before our transmission, one report short of a restart
		eng.blank_run[1] = 0xFF;	// a call in sync before it
		eng.vs[0].active = eng.vs[1].active = true;	// voice whose reports were dropped, and voice in sync
		eng.vs[0].next = HRC6000_INDEX_UNKNOWN;
		eng.vs[1].next = 2;
		pending_burst = false;
		CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
		dmr_tx_burst_t hdr = mk(DMR_BURST_DATA_HEADER, 0, true);
		hrc6000_dmr_tx_queue(&eng, &hdr);
		hrc6000_dmr_tx_end(&eng);
		uint32_t t = 7000000;
		int r50, r41;
		for (int k = 0; k < 8 && hrc6000_dmr_is_transmitting(&eng); k++) {
			tx_tick(t += 30000, &r50, &r41);
		}
		drain();
		CHECK(count_ev(DMR_EV_TX_DONE) == 1 && !hrc6000_dmr_is_transmitting(&eng));
		uint32_t rs = eng.st.rx_restarts;
		CHECK(eng.st.rx_holds == 1 && eng.st.rs_why[HRC6000_RS_TX_END] == 0);
		CHECK(eng.blank_run[0] == 0xFF && eng.blank_run[1] == 0xFF);	// no lost sync restart until the next header
		CHECK(!eng.vs[0].active);
		CHECK(last_write(4, 0x40) == 0xC3 && (last_write(4, 0x41) & 0x50) == 0x50);	// passive, receive
		nev = 0;
		ts_at(t += 30000);	// the slot after our last burst ends
		t_us = t + 3000;
		hrc6000_dmr_poll(&eng);
		CHECK(eng.st.rx_restarts == rs);	// its report may still come
		if (answer) {
			report_at(t + 4500, 0x62, 0x20, 0x00);
			drain();
			const dmr_burst_t *b = last_burst();
			CHECK(b != NULL && b->kind == DMR_BURST_DATA_HEADER);
			t_us = t + 20000;
			hrc6000_dmr_poll(&eng);
			CHECK(eng.st.rx_restarts == rs && !eng.tx_hold);	// a reception: held as any is
		} else {
			t_us = t + 10000;
			hrc6000_dmr_poll(&eng);
			CHECK(eng.st.rx_restarts == rs + 1 && eng.st.rs_why[HRC6000_RS_TX_END] == 1 && !eng.tx_hold);
			t_us = t + 20000;
			hrc6000_dmr_poll(&eng);
			CHECK(eng.st.rx_restarts == rs + 1);	// once
		}
	}
	// A color code change during the transmission: the receiver restarts on the new code as it ends, not the hold
	// (the hold would drop the restart, and the receiver would keep the old code's sync)
	{
		fresh_engine();
		pending_burst = false;
		hrc6000_dmr_set_cc_filter(&eng, 1);
		CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
		dmr_tx_burst_t hdr = mk(DMR_BURST_DATA_HEADER, 0, true);
		hrc6000_dmr_tx_queue(&eng, &hdr);
		hrc6000_dmr_tx_end(&eng);
		uint32_t t = 7000000;
		int r50, r41;
		tx_tick(t += 30000, &r50, &r41);
		eng.idle_restarted = true;	// a quiet period's restart spent before the change
		hrc6000_dmr_set_cc_filter(&eng, 3);
		uint32_t rs = eng.st.rx_restarts;
		for (int k = 0; k < 8 && hrc6000_dmr_is_transmitting(&eng); k++) {
			tx_tick(t += 30000, &r50, &r41);
		}
		CHECK(!hrc6000_dmr_is_transmitting(&eng));
		CHECK(eng.st.rx_holds == 0 && eng.st.rx_restarts == rs + 1 && last_write(4, 0x1F) == 0x30);
		CHECK(!eng.idle_restarted);	// the requested restart, made by the end: a new quiet period
	}
	// A color code change just before the transmission, with no tick between to make its restart: the restart stays
	// pending and the end makes it (else the receiver kept the old code's sync until something else restarted it)
	{
		fresh_engine();
		pending_burst = false;
		uint32_t cmd = eng.st.rs_why[HRC6000_RS_CMD];
		hrc6000_dmr_set_cc_filter(&eng, 3);
		CHECK(eng.restart_pending);
		CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
		CHECK(eng.restart_pending);
		dmr_tx_burst_t hdr = mk(DMR_BURST_DATA_HEADER, 0, true);
		hrc6000_dmr_tx_queue(&eng, &hdr);
		hrc6000_dmr_tx_end(&eng);
		uint32_t t = 7000000;
		int r50, r41;
		for (int k = 0; k < 8 && hrc6000_dmr_is_transmitting(&eng); k++) {
			tx_tick(t += 30000, &r50, &r41);
		}
		CHECK(!hrc6000_dmr_is_transmitting(&eng));
		CHECK(eng.st.rx_holds == 0 && eng.st.rs_why[HRC6000_RS_CMD] == cmd + 1 && !eng.restart_pending);
		CHECK(last_write(4, 0x1F) == 0x30);
	}
	// No tick after the end (the chip's timing stopped): the restart after HOLD_NO_TICK_US
	fresh_engine();
	pending_burst = false;
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	dmr_tx_burst_t hdr = mk(DMR_BURST_DATA_HEADER, 0, true);
	hrc6000_dmr_tx_queue(&eng, &hdr);
	CHECK(!hrc6000_dmr_tx_last_out(&eng));	// queued, not set up
	hrc6000_dmr_tx_end(&eng);
	CHECK(!hrc6000_dmr_tx_last_out(&eng));
	uint32_t t = 7000000;
	int r50, r41;
	bool last_seen = false;
	for (int k = 0; k < 8 && hrc6000_dmr_is_transmitting(&eng); k++) {
		tx_tick(t += 30000, &r50, &r41);
		last_seen |= r41 == 0x80 && hrc6000_dmr_tx_last_out(&eng);	// the board may switch to RX at its PA drop
	}
	CHECK(last_seen && !hrc6000_dmr_tx_last_out(&eng));
	uint32_t rs = eng.st.rx_restarts;
	t_us = t + 30000;
	hrc6000_dmr_poll(&eng);
	CHECK(eng.st.rx_restarts == rs);
	t_us = t + 40000;
	hrc6000_dmr_poll(&eng);
	CHECK(eng.st.rx_restarts == rs + 1 && eng.st.rs_why[HRC6000_RS_TX_END] == 1);
}

// A repeater's idle burst in the slot that ended at the tick at t, reported in step: TS1 starts at the odd ticks. 0x52's
// TC is that burst's
static void rep_idle(uint32_t t)
{
	report_at(t + 4000, 0x92, (eng.tick & 1u) ? 0x14 : 0x10, 0xF1);
}

static void test_tx_aligned_rmo(void)
{
	fresh_engine();
	pending_burst = false;
	dmr_config_t cfg = { .own_id = 9990001, .cc = 1, .access = DMR_ACCESS_POLITE_CC, .repeater = true };
	hrc6000_dmr_configure(&eng, &cfg);
	hrc6000_dmr_set_cc_filter(&eng, cfg.cc);
	CHECK(last_write(4, 0x14) == (9990001 >> 16) && last_write(4, 0x16) == (9990001 & 0xFF));
	CHECK(last_write(4, 0x1F) == 0x10);
	uint32_t t = 7000000;
	for (int k = 0; k < 8; k++) {
		ts_at(t);
		rep_idle(t);
		t += 30000;
	}
	CHECK(slot_clock_ts(&eng.clock, eng.tick) == ((eng.tick & 1u) ? 1 : 2));
	log_reset();
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_POLITE_CC));
	CHECK(last_write(4, 0x40) == -1);	// passive timing kept
	dmr_tx_burst_t h = mk(DMR_BURST_VOICE_LC_HEADER, 0, false);
	hrc6000_dmr_tx_queue(&eng, &h);
	hrc6000_dmr_tx_end(&eng);
	int setup_tick = -1;
	for (int k = 0; k < 4 && setup_tick < 0; k++) {
		int r50, r41;
		tx_tick(t, &r50, &r41);
		if (eng.tx_state <= 1) {	// not sending: the repeater is heard
			rep_idle(t);
		}
		if (r41 == 0x80) {
			setup_tick = (int)eng.tick;
		}
		t += 30000;
	}
	CHECK(setup_tick >= 0 && ((setup_tick + 1) & 1) == 0);	// set up for a TS2 slot
	for (int k = 0; k < 6; k++) {
		int r50, r41;
		tx_tick(t, &r50, &r41);
		t += 30000;
	}
	drain();
	CHECK(count_ev(DMR_EV_TX_DONE) == 1);
	uint8_t v[8];
	CHECK(writes_of(0x41, v, 8) >= 1);
	CHECK(last_write(4, 0x41) == 0x50);	// repeater: back to receiving on its timing, no resync
}

// An aligned transmission that listens between its bursts (a repeater's, tx_listen): its bursts go out on the timing
// it started with (0x40 MasterMode), so the outbound heard in the listened slots doesn't move them; passive timing
// again at its end (issue 609)
static void test_tx_aligned_listen_holds_timing(void)
{
	fresh_engine();
	pending_burst = false;
	dmr_config_t cfg = { .own_id = 9990001, .cc = 1, .access = DMR_ACCESS_POLITE_CC, .repeater = true };
	hrc6000_dmr_configure(&eng, &cfg);
	hrc6000_dmr_set_cc_filter(&eng, cfg.cc);
	uint32_t t = 7000000;
	for (int k = 0; k < 8; k++) {
		ts_at(t);
		rep_idle(t);
		t += 30000;
	}
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_POLITE_CC));
	hrc6000_dmr_tx_listen(&eng);
	for (int i = 0; i < 4; i++) {
		dmr_tx_burst_t b = mk(i == 0 ? DMR_BURST_VOICE_LC_HEADER : DMR_BURST_IDLE, 0, false);
		CHECK(hrc6000_dmr_tx_queue(&eng, &b));
	}
	hrc6000_dmr_tx_end(&eng);
	nev = 0;
	uint8_t r40[8];
	int n40 = 0, set_up = 0, before = -1;
	for (int k = 0; k < 12; k++) {	// the transmission and a few slots after it
		int r50, r41;
		tx_tick(t, &r50, &r41);
		if (eng.tx_state <= 1) {	// not sending: the repeater is heard
			rep_idle(t);
		}
		uint8_t v[4];
		int n = writes_of(0x40, v, 4);
		for (int i = 0; i < n && n40 < 8; i++) {
			r40[n40++] = v[i];
		}
		if (r41 == 0x80 && set_up++ == 0) {
			int at40 = first_write_at(4, 0x40);
			before = at40 >= 0 && at40 < first_write_at(4, 0x41);	// held before the first burst is sent
		}
		drain();
		t += 30000;
	}
	drain();
	CHECK(set_up == 4 && before == 1);
	CHECK(count_ev(DMR_EV_TX_DONE) == 1);
	CHECK(n40 == 2 && r40[0] == 0xE3 && r40[1] == 0xC3);	// held once, passive again at the end

	// A halt under a held, listening transmission: the next one neither listens nor holds unless asked
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_POLITE_CC));
	hrc6000_dmr_tx_listen(&eng);
	dmr_tx_burst_t hb = mk(DMR_BURST_VOICE_LC_HEADER, 0, false);
	CHECK(hrc6000_dmr_tx_queue(&eng, &hb));
	for (int k = 0; k < 4 && !eng.tx_master; k++) {
		int r50, r41;
		tx_tick(t, &r50, &r41);
		if (eng.tx_state <= 1) {	// not sending: the repeater is heard
			rep_idle(t);
		}
		drain();
		t += 30000;
	}
	CHECK(eng.tx_master);
	hrc6000_dmr_halt(&eng);
	hrc6000_dmr_run(&eng);
	drain();
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_POLITE_CC));
	CHECK(!eng.tx_listen && !eng.tx_master);
	hrc6000_dmr_tx_abort(&eng);
}

// A repeater transmission waiting for its slot with the receiver locked to noise (a PTT right after FM to DMR): the
// repeater's reports come out of step and the TC read at each tick names the wrong slot. The out-of-step rule
// resynchronizes the receiver during the wait as when idle, so the bursts go out on the repeater's TS2, not on TS1,
// whichever slot the wrong TC names at the tick after the report
static void test_tx_aligned_out_of_step(void)
{
	uint32_t t = 7000000;
	dmr_tx_burst_t h = mk(DMR_BURST_VOICE_LC_HEADER, 0, false);
	for (int par = 0; par < 2; par++) {
		fresh_engine();
		pending_burst = false;
		dmr_config_t cfg = { .own_id = 9990001, .cc = 1, .access = DMR_ACCESS_POLITE_CC, .repeater = true };
		hrc6000_dmr_configure(&eng, &cfg);
		hrc6000_dmr_set_cc_filter(&eng, cfg.cc);
		CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_POLITE_CC));
		hrc6000_dmr_tx_queue(&eng, &h);
		hrc6000_dmr_tx_end(&eng);
		int setup_tick = -1;
		for (int k = 0; k < 40 && setup_tick < 0; k++) {
			int r50, r41;
			tx_tick(t, &r50, &r41);
			if (eng.st.rs_why[HRC6000_RS_OOS] > 0) {
				rep_idle(t);	// the repeater's timing after the restart
			} else if ((k & 1) == par) {
				report_at(t + 15000, 0x92, (k & 2) ? 0x14 : 0x10, 0xF1);	// out of step
			}
			if (r41 == 0x80) {
				setup_tick = (int)eng.tick;
			}
			drain();
			t += 30000;
		}
		CHECK(eng.st.rs_why[HRC6000_RS_OOS] >= 1);
		CHECK(setup_tick >= 0 && ((setup_tick + 1) & 1) == 0);	// set up for a TS2 slot
		hrc6000_dmr_tx_abort(&eng);
	}

	// A sender out of step at every tick (another station off the repeater's timing): refused at the timeout
	for (int k = 0; k < 4; k++) {
		int r50, r41;
		tx_tick(t += 30000, &r50, &r41);
	}
	drain();
	nev = 0;
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_POLITE_CC));
	hrc6000_dmr_tx_queue(&eng, &h);
	int sent = 0;
	for (int k = 0; k < 80 && count_ev(DMR_EV_TX_REJECTED) == 0; k++) {
		report_at(t - 15000, 0x32, 0x20, 0x00);
		rd[4][0x52] = ((eng.tick + 1) & 1) ? 0x00 : 0x04;
		int r50, r41;
		tx_tick(t, &r50, &r41);
		sent += r41 == 0x80;
		drain();
		t += 30000;
	}
	CHECK(count_ev(DMR_EV_TX_REJECTED) == 1 && sent == 0);
}

// An aligned start whose receiver hears nothing (issue 524: after the restart that ends a wake-up, the receiver at
// times raised no interrupts and read a constant 0x52 while the repeater was on the air): it searches again every
// ALIGN_DEAF_TICKS, and keys once the repeater's timing comes back. A wait that hears bursts doesn't restart
static bool no_voice_port(hrc_t *d, uint8_t out[27]) { (void)d; (void)out; return false; }
static void no_decode(hrc_t *d, bool on) { (void)d; (void)on; }

static void test_tx_aligned_deaf(void)
{
	const hrc_chip_t *c6 = dev.chip;
	hrc_chip_t c5 = *c6;
	c5.rx_voice_read = no_voice_port;
	c5.rx_decode = no_decode;
	dev.chip = &c5;
	fresh_engine();
	pending_burst = false;
	dmr_config_t cfg = { .own_id = 9990001, .cc = 2, .access = DMR_ACCESS_POLITE_CC, .repeater = true };
	hrc6000_dmr_configure(&eng, &cfg);
	dmr_tx_burst_t h = mk(DMR_BURST_VOICE_LC_HEADER, 0, false);
	uint32_t t = 7000000;
	int r50, r41;

	// Deaf for the whole wait: restarts, then refused at the timeout as before
	rd[4][0x52] = 0x73;
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_POLITE_CC));
	hrc6000_dmr_tx_queue(&eng, &h);
	int restarts = 0;
	for (int k = 0; k < 60; k++) {
		uint8_t v[8];
		tx_tick(t += 30000, &r50, &r41);
		int n = writes_of(0x41, v, 8);
		for (int i = 0; i + 2 < n && i + 2 < 8; i++) {
			restarts += v[i] == 0x20 && v[i + 1] == 0x00 && v[i + 2] == 0x20;	// the restart's sequence
		}
		drain();
	}
	CHECK(eng.st.rs_why[HRC6000_RS_ALIGN] == 5 && restarts == 6);	// every 9 ticks (two within the call layer's 540 ms), and the end's
	CHECK(count_ev(DMR_EV_TX_REJECTED) == 1 && count_ev(DMR_EV_TX_DONE) == 1);
	CHECK(eng.st.tx_bursts == 0);

	// Deaf, then the repeater's timing after the first restart: the voice goes on its slot
	fresh_engine();
	pending_burst = false;
	hrc6000_dmr_configure(&eng, &cfg);
	hrc6000_dmr_set_cc_filter(&eng, cfg.cc);
	rd[4][0x52] = 0x73;
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_POLITE_CC));
	hrc6000_dmr_tx_queue(&eng, &h);
	hrc6000_dmr_tx_end(&eng);
	int sent = -1;
	for (int k = 0; k < 40 && sent < 0; k++) {
		if (eng.st.rs_why[HRC6000_RS_ALIGN] > 0) {
			rd[4][0x52] = (eng.tick & 1u) ? 0x24 : 0x20;	// this chip's TC, read at the ticks
		}
		tx_tick(t += 30000, &r50, &r41);
		if (r41 == 0x80) {
			sent = k;
		} else if (eng.st.rs_why[HRC6000_RS_ALIGN] > 0) {
			report_at(t + 3850, 0x92, (eng.tick & 1u) ? 0x24 : 0x20, 0x01);
		}
		drain();
	}
	for (int k = 0; k < 6; k++) {
		tx_tick(t += 30000, &r50, &r41);
		drain();
	}
	CHECK(eng.st.rs_why[HRC6000_RS_ALIGN] == 1);
	CHECK(sent > 8 && sent < 20);
	CHECK(count_ev(DMR_EV_TX_REJECTED) == 0 && count_ev(DMR_EV_TX_DONE) == 1 && eng.st.tx_bursts == 1);

	// A call on each slot, which this chip doesn't report: the ticks alone give the slot, whether or not the repeater was
	// idle before. No restart, and the voice goes on its next slot
	for (int idle = 0; idle <= 20; idle += 20) {
		for (int busy = 10; busy <= 40; busy++) {
			fresh_engine();
			pending_burst = false;
			hrc6000_dmr_configure(&eng, &cfg);
			hrc6000_dmr_set_cc_filter(&eng, cfg.cc);
			for (int k = 0; k < idle + busy; k++) {
				rd[4][0x52] = (eng.tick & 1u) ? 0x24 : 0x20;
				ts_at(t += 30000);
				if (k < idle) {
					report_at(t + 3850, 0x92, (eng.tick & 1u) ? 0x24 : 0x20, 0x01);
				}
				drain();
			}
			CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_IMPOLITE));
			hrc6000_dmr_tx_queue(&eng, &h);
			sent = -1;
			for (int k = 0; k < 10 && sent < 0; k++) {
				rd[4][0x52] = (eng.tick & 1u) ? 0x24 : 0x20;
				tx_tick(t += 30000, &r50, &r41);
				sent = r41 == 0x80 ? k : -1;
			}
			CHECK(sent >= 0 && sent < 3 && eng.st.rs_why[HRC6000_RS_ALIGN] == 0);
		}
	}

	// The HR_C6000 heard the repeater, then nothing for 14 slots: it dropped. The start is given up at once, with no search
	// first, so that the call layer wakes it
	dev.chip = c6;
	fresh_engine();
	pending_burst = false;
	hrc6000_dmr_configure(&eng, &cfg);
	for (int k = 0; k < 20; k++) {
		ts_at(t += 30000);
		if (k < 10) {
			report_at(t + 4300, 0x92, (eng.tick & 1u) ? 0x24 : 0x20, 0x01);
		}
		drain();
	}
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_POLITE_CC));
	hrc6000_dmr_tx_queue(&eng, &h);
	sent = -1;
	int given_up = -1;
	for (int k = 0; k < 20 && given_up < 0; k++) {
		tx_tick(t += 30000, &r50, &r41);
		CHECK(r41 != 0x80);
		drain();
		given_up = count_ev(DMR_EV_TX_REJECTED) > 0 ? k : -1;
	}
	CHECK(given_up == 2 && eng.st.rs_why[HRC6000_RS_ALIGN] == 0 && count_ev(DMR_EV_TX_DONE) == 1);
	CHECK(!hrc6000_dmr_is_transmitting(&eng));

	// Bursts heard while waiting (a busy channel, no slot timing yet): no restart
	fresh_engine();
	pending_burst = false;
	hrc6000_dmr_configure(&eng, &cfg);
	rd[4][0x52] = 0x73;
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_POLITE_CC));
	hrc6000_dmr_tx_queue(&eng, &h);
	for (int k = 0; k < 30; k++) {
		tx_tick(t += 30000, &r50, &r41);
		report_at(t + 3000, 0x12, 0x73, 0x00);
		drain();
	}
	CHECK(eng.st.rs_why[HRC6000_RS_ALIGN] == 0);
	hrc6000_dmr_tx_abort(&eng);
	for (int k = 0; k < 4; k++) {
		tx_tick(t += 30000, &r50, &r41);
	}
	CHECK(!hrc6000_dmr_is_transmitting(&eng));

	// Direct mode, no slot heard (an aligned start asked for by a late entry report with no burst behind it): our own
	// timing at once, no restart (it would drop the chip's sync) and no refusal
	fresh_engine();
	pending_burst = false;
	dmr_config_t dmo = cfg;
	dmo.repeater = false;
	hrc6000_dmr_configure(&eng, &dmo);
	rd[4][0x52] = 0x73;
	log_reset();
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_POLITE_CC));
	CHECK(eng.tx_timing == DMR_TIMING_OWN && last_write(4, 0x40) == 0xE3);
	hrc6000_dmr_tx_queue(&eng, &h);
	hrc6000_dmr_tx_end(&eng);
	for (int k = 0; k < 60; k++) {
		tx_tick(t += 30000, &r50, &r41);
		drain();
	}
	CHECK(eng.st.rs_why[HRC6000_RS_ALIGN] == 0);
	CHECK(count_ev(DMR_EV_TX_REJECTED) == 0 && count_ev(DMR_EV_TX_DONE) == 1 && eng.st.tx_bursts == 1);

	// Direct mode with a slot heard: the start stays aligned to it
	fresh_engine();
	pending_burst = false;
	hrc6000_dmr_configure(&eng, &dmo);
	eng.direct_ts = 1;
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_POLITE_CC));
	CHECK(eng.tx_timing == DMR_TIMING_ALIGNED && eng.tx_ts == 2);
	hrc6000_dmr_tx_abort(&eng);
}

// A voice burst's report as the HR_C6000 gives it: 3.4 ms after the tick, burst A with a sync
static void voice_report(uint32_t t, int nr, uint8_t r52)
{
	memset(rd[2], 0x10 + (int)(eng.tick * 7u & 0x7fu), 64);
	report_at(t + 3400, (uint8_t)((nr % 6 + 1) << 4 | (nr % 6 == 0)), r52, 0x01);
}

// A call on each slot of a repeater, in step: a sync only in two slots of twelve. A start that waits for the next one,
// whatever its place in the superframe, doesn't restart the receiver
static void test_tx_both_slots_busy(void)
{
	dmr_config_t cfg = { .own_id = 9990001, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	dmr_tx_burst_t h = mk(DMR_BURST_VOICE_LC_HEADER, 0, false);
	int r50, r41;
	for (int from = 48; from < 60; from++) {
		fresh_engine();
		pending_burst = false;
		uint32_t t = 7000000;
		hrc6000_dmr_configure(&eng, &cfg);
		hrc6000_dmr_set_cc_filter(&eng, cfg.cc);
		int sent = -1;
		for (int k = 0; k < from + 20 && sent < 0; k++) {
			if (k == from) {
				CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_IMPOLITE));
				hrc6000_dmr_tx_queue(&eng, &h);
			}
			t += 30000;
			if (k < from) {
				ts_at(t);
			} else {
				tx_tick(t, &r50, &r41);
				sent = r41 == 0x80 ? k - from : -1;
			}
			if (sent < 0) {
				voice_report(t, k / 2, (k & 1) ? 0x24 : 0x20);
			}
			drain();
		}
		CHECK(sent >= 0 && sent <= 12 && eng.st.rs_why[HRC6000_RS_ALIGN] == 0);
	}
}

// Tuned to a repeater in mid-call: one late report, whichever it is, doesn't restart the receiver
static void test_rx_join_late_report(void)
{
	const dmr_config_t cfg = { .own_id = 9990001, .cc = 2, .repeater = true };
	for (int slots = 1; slots <= 2; slots++) {
		for (int late = 0; late < 14; late++) {
			fresh_engine();
			uint32_t t = 7000000;
			hrc6000_dmr_configure(&eng, &cfg);
			hrc6000_dmr_set_cc_filter(&eng, cfg.cc);
			for (int k = 0; k < 24; k++) {
				ts_at(t += 30000);
				if (slots == 2 || (k & 1) == 0) {
					voice_report(t + (k == late ? 5000 : 0), k / 2 + (k & 1) * 3, (k & 1) ? 0x24 : 0x20);
				}
				drain();
			}
			CHECK(eng.st.rs_why[HRC6000_RS_OOS] == 0);
		}
	}
}

// A simplex hotspot on a repeater channel: BS sync in one slot, no CACH, so its TC is junk. The chip may report voice with no
// sync in the empty slot too: that doesn't number the slots, and every burst is taken
static void test_rx_hotspot_empty_slot(void)
{
	const dmr_config_t cfg = { .own_id = 9990001, .cc = 2, .repeater = true };
	for (unsigned run = 1; run <= 100; run++) {
		srand(run);
		fresh_engine();
		uint32_t t = 7000000;
		hrc6000_dmr_configure(&eng, &cfg);
		hrc6000_dmr_set_cc_filter(&eng, cfg.cc);
		eng.lock_ts = 1;
		bool numbered = false;
		int taken = 0;
		for (int k = 0; k < 200; k++) {
			ts_at(t += 30000);
			uint8_t r52 = (uint8_t)(0x20 | ((rand() & 1) << 2));
			if (k & 1) {
				voice_report(t, k / 2, r52);
			} else {
				report_at(t + 3400, (uint8_t)((rand() % 6 + 1) << 4), r52, 0x01);
			}
			numbered |= slot_clock_ts(&eng.clock, eng.tick) != 0;
			drain();
			taken += count_ev(DMR_EV_BURST_RX);
			nev = 0;
		}
		CHECK(!numbered && taken >= 100);
	}
}

// The HR_C5000 on a direct channel, its reports as late as they may come: they show no timing, so no restart
static void test_rx_direct_report_time(void)
{
	const hrc_chip_t *c6 = dev.chip;
	hrc_chip_t c5 = *c6;
	c5.rx_voice_read = no_voice_port;
	c5.rx_decode = no_decode;
	dev.chip = &c5;
	const dmr_config_t cfg = { .own_id = 9990001, .cc = 2, .repeater = false };
	for (uint32_t us = 3000; us <= 25000; us += 1000) {
		fresh_engine();
		uint32_t t = 7000000;
		hrc6000_dmr_configure(&eng, &cfg);
		hrc6000_dmr_set_cc_filter(&eng, cfg.cc);
		for (int k = 0; k < 4; k++) {	// the channel's own restart
			ts_at(t += 30000);
		}
		uint32_t restarts = eng.st.rx_restarts;
		for (int k = 0; k < 20; k++) {
			ts_at(t += 30000);
			if (k & 1) {
				report_at(t + us, 0x12, 0x20, 0x00);
			}
			drain();
		}
		CHECK(eng.st.rx_restarts == restarts && count_ev(DMR_EV_BURST_RX) == 10);
	}
	dev.chip = c6;
}

// Locked to one slot of a repeater, with a call on it: the other slot is closed, so the TC read after our slot follows a slot not
// received and is junk. Only our slot's own bursts count, one every other slot, and the slot numbers must hold
static void test_tc_locked_one_in_two(void)
{
	fresh_engine();
	pending_burst = false;
	dmr_config_t cfg = { .own_id = 9990001, .cc = 1, .access = DMR_ACCESS_POLITE_CC, .repeater = true };
	hrc6000_dmr_configure(&eng, &cfg);
	hrc6000_dmr_rx_lock_slot(&eng, 2);
	uint32_t t = 7000000, junk = 12345;
	int closed = 0, wrong = 0, locked = 0;
	for (int k = 0; k < 400; k++) {
		junk = junk * 1103515245u + 12345u;
		rd[4][0x52] = (junk >> 16) & 0x04;
		log_reset();
		eng.vs[0].active = true;
		eng.vs[0].tick = eng.tick;
		ts_at(t);
		closed += last_write(4, 0x41) == 0x00;
		if ((eng.ctl_ended & 0x50) == 0x50) {
			rep_idle(t);
		}
		t += 30000;
		int8_t ts = slot_clock_ts(&eng.clock, eng.tick);
		locked += ts != 0;
		wrong += ts != 0 && ts != ((eng.tick & 1u) ? 1 : 2);
	}
	CHECK(closed > 0);	// the lock closed the other slot
	CHECK(locked > 0);
	CHECK(wrong == 0);
}

// ... and with no call on it: both slots are open, the other for its TC only. A call there raises no event
static void test_locked_other_slot_silent(void)
{
	fresh_engine();
	pending_burst = false;
	dmr_config_t cfg = { .own_id = 9990001, .cc = 1, .access = DMR_ACCESS_POLITE_CC, .repeater = true };
	hrc6000_dmr_configure(&eng, &cfg);
	hrc6000_dmr_rx_lock_slot(&eng, 2);
	uint32_t t = 7000000;
	int closed = 0, ours = 0, other = 0;
	for (int k = 0; k < 40; k++) {
		log_reset();
		ts_at(t);
		closed += k < 38 && last_write(4, 0x41) == 0x00;	// until a header on ours
		bool ts2 = (eng.tick & 1u) != 0;
		report_at(t + 4000, k < 20 || (ts2 && k < 38) ? 0x92 : 0x12, ts2 ? 0x14 : 0x10, 0xF1);
		t += 30000;
		dmr_event_t ev;
		dmr_burst_t b;
		while (hrc6000_dmr_pop(&eng, &ev, &b)) {
			if (k >= 20 && (ev.kind == DMR_EV_BURST_RX || ev.kind == DMR_EV_ACTIVITY)) {
				ours += ev.ts == 2;
				other += ev.ts != 2;
			}
		}
	}
	CHECK(closed == 0);
	CHECK(ours > 0);
	CHECK(other == 0);
}

// A repeater that stops: the chip then reports voice with no sync in every slot, 3.5 ms after the tick, its color code and
// TC junk (0x51 and 0x52 as the bench recorded them). They say nothing of the slots, and no start goes out on them
static void test_rx_repeater_stops(void)
{
	static const uint8_t rec[][2] = {
		{ 0x60, 0x11 }, { 0x90, 0x90 }, { 0x68, 0xB1 }, { 0xA8, 0xF0 }, { 0x10, 0xA1 }, { 0xE0, 0xB0 }, { 0x60, 0x91 },
	};
	const dmr_config_t cfg = { .own_id = 9990001, .cc = 2, .access = DMR_ACCESS_POLITE_CC, .repeater = true };
	fresh_engine();
	pending_burst = false;
	hrc6000_dmr_configure(&eng, &cfg);
	uint32_t t = 7000000;
	for (int k = 0; k < 20; k++, t += 30000) {
		ts_at(t);
		report_at(t + 4300, 0x92, (eng.tick & 1u) ? 0x24 : 0x20, 0x01);
	}
	int8_t ts = slot_clock_ts(&eng.clock, eng.tick);
	CHECK(ts != 0);
	dmr_tx_burst_t h = mk(DMR_BURST_VOICE_LC_HEADER, 0, false);
	for (unsigned k = 0; k < sizeof(rec) / sizeof(rec[0]); k++, t += 30000) {
		if (k == 5) {
			CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_POLITE_CC));
			hrc6000_dmr_tx_queue(&eng, &h);
		}
		ts_at(t);
		report_at(t + 3500, rec[k][0], rec[k][1], 0x01);
		drain();
		CHECK(slot_clock_ts(&eng.clock, eng.tick) == ((k & 1u) != 0 ? ts : 3 - ts));
	}
	CHECK(count_ev(DMR_EV_ACTIVITY) == 0 && eng.st.tx_bursts == 0);
	hrc6000_dmr_tx_abort(&eng);
	ts_at(t);
}

// One slot of a repeater's outbound with a call: its voice at the even k, idles at the odd, off_us after their time
static void rep_call(uint32_t t, int k, uint32_t off_us, uint8_t cc)
{
	int nr = k / 2 % 6;
	for (int i = 0; i < 27; i++) {
		voice_rx[i] = (uint8_t)(k * 7 + i);
	}
	ts_at(t);
	uint8_t r52 = (uint8_t)(cc << 4 | ((eng.tick & 1u) ? 0x04 : 0x00));
	if (k % 2 == 0) {
		report_at(t + 3400 + off_us, (uint8_t)((nr + 1) << 4 | (nr == 0)), r52, 0x01);
	} else {
		report_at(t + 4300 + off_us, 0x92, r52, 0x01);
	}
}

// A call through a repeater, its slot timing 1.5 ms off: not cut, not by one report served late either, and its slots still
// known
static void test_rx_call_off_time(void)
{
	const dmr_config_t cfg = { .own_id = 9990001, .cc = 2, .access = DMR_ACCESS_POLITE_CC, .repeater = true };
	fresh_engine();
	pending_burst = false;
	hrc6000_dmr_configure(&eng, &cfg);
	hrc6000_dmr_set_cc_filter(&eng, 2);
	uint32_t t = 7000000, n = 0;
	int lost = 0, no_ts = 0;
	for (int k = 0; k < 60; k++, t += 30000) {
		if (k == 20) {
			n = eng.st.rx_restarts;
			lost = count_ev(DMR_EV_SYNC_LOST);
		}
		if (k == 32 || k == 34 || k == 46) {
			ts_at(t);	// bursts of the call lost: the other slot's idles follow each other
			continue;
		}
		rep_call(t, k, k < 20 ? 0 : k == 48 ? 7000 : 1500, 2);
		no_ts += k >= 20 && slot_clock_ts(&eng.clock, eng.tick) == 0;
		drain();
	}
	CHECK(eng.st.rx_restarts == n && count_ev(DMR_EV_SYNC_LOST) == lost);
	CHECK(eng.st.rx_voice > 20 && no_ts == 0);
}

// A repeater 1.5 ms off, its data and idles: the slots stay known through the restarts, and a key-up doesn't go out on that
// timing
static void test_rx_data_off_time(void)
{
	const dmr_config_t cfg = { .own_id = 9990001, .cc = 2, .access = DMR_ACCESS_POLITE_CC, .repeater = true };
	fresh_engine();
	pending_burst = false;
	hrc6000_dmr_configure(&eng, &cfg);
	uint32_t t = 7000000;
	int k = 0;
	for (; k < 20; k++, t += 30000) {
		ts_at(t);
		report_at(t + 5800, k % 2 == 0 ? 0x72 : 0x92, (eng.tick & 1u) ? 0x24 : 0x20, 0x01);
		drain();
	}
	CHECK(slot_clock_ts(&eng.clock, eng.tick) != 0);
	dmr_tx_burst_t h = mk(DMR_BURST_VOICE_LC_HEADER, 0, false);
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_POLITE_CC));
	hrc6000_dmr_tx_queue(&eng, &h);
	for (int e = k + 3; k < e; k++, t += 30000) {
		ts_at(t);
		report_at(t + 5800, k % 2 == 0 ? 0x72 : 0x92, (eng.tick & 1u) ? 0x24 : 0x20, 0x01);
		drain();
	}
	CHECK(eng.st.tx_bursts == 0 && eng.st.rs_why[HRC6000_RS_OOS] >= 1);
	hrc6000_dmr_tx_abort(&eng);
	ts_at(t);
}

// A key-up on a timing 1.5 ms off, after a report that says nothing of the timing: one serviced late, or a voice report
// with no sync, which can be a false one. No start goes out on it
static void test_tx_off_time_kept(void)
{
	const dmr_config_t cfg = { .own_id = 9990001, .cc = 2, .access = DMR_ACCESS_POLITE_CC, .repeater = true };
	for (int late = 0; late < 2; late++) {
		fresh_engine();
		pending_burst = false;
		hrc6000_dmr_configure(&eng, &cfg);
		uint32_t t = 7000000;
		for (int k = 0; k < 6; k++, t += 30000) {
			ts_at(t);
			report_at(t + 5800, 0x92, (eng.tick & 1u) ? 0x24 : 0x20, 0x01);
			drain();
		}
		ts_at(t);
		eng.sys_late = late != 0;
		report_at(t + (late ? 9000 : 3400), late ? 0x92 : 0x20, (eng.tick & 1u) ? 0x24 : 0x20, 0x01);
		eng.sys_late = false;
		drain();
		CHECK(eng.rx_off > 800u && slot_clock_ts(&eng.clock, eng.tick) != 0);
		dmr_tx_burst_t h = mk(DMR_BURST_VOICE_LC_HEADER, 0, false);
		CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 2, DMR_ACCESS_POLITE_CC));
		hrc6000_dmr_tx_queue(&eng, &h);
		int r50, r41;
		for (int k = 0; k < 3; k++) {
			tx_tick(t += 30000, &r50, &r41);
			CHECK(r41 != 0x80);
			drain();
		}
		hrc6000_dmr_tx_abort(&eng);
		ts_at(t += 30000);
	}
}

// A direct channel, a hotspot with BS sync heard 1.5 ms off, one burst every other slot: the aligned answer goes out
static void test_tx_hotspot_off_time(void)
{
	const dmr_config_t cfg = { .own_id = 9990001, .cc = 2, .access = DMR_ACCESS_POLITE_CC };
	fresh_engine();
	pending_burst = false;
	hrc6000_dmr_configure(&eng, &cfg);
	uint32_t t = 7000000;
	int r50, r41;
	for (int k = 0; k < 6; k++, t += 30000) {
		ts_at(t);
		if (k % 2 == 0) {
			report_at(t + 5800, 0x72, 0x20, 0x01);
		}
		drain();
	}
	CHECK(slot_clock_ts(&eng.clock, eng.tick) == 0);
	dmr_tx_burst_t h = mk(DMR_BURST_VOICE_LC_HEADER, 0, false);
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_POLITE_CC));
	hrc6000_dmr_tx_queue(&eng, &h);
	hrc6000_dmr_tx_end(&eng);
	for (int k = 0; k < 8; k++) {
		tx_tick(t += 30000, &r50, &r41);
		drain();
	}
	CHECK(eng.st.tx_bursts == 1 && count_ev(DMR_EV_TX_REJECTED) == 0);
}

// Digital monitor, a call through a repeater with another color code after a quiet time: taken from its first header on,
// with no restart. A color code read wrong in a burst that failed its check costs no slot number
static void test_rx_other_cc(void)
{
	const dmr_config_t cfg = { .own_id = 9990001, .cc = 2, .access = DMR_ACCESS_POLITE_CC, .repeater = true };
	fresh_engine();
	pending_burst = false;
	hrc6000_dmr_configure(&eng, &cfg);
	hrc6000_dmr_set_cc_filter(&eng, -1);
	uint32_t t = 7000000;
	for (int k = 0; k < 60; k++, t += 30000) {
		ts_at(t);
		drain();
	}
	uint32_t n = eng.st.rx_restarts;
	int heard = count_ev(DMR_EV_BURST_RX);
	for (int k = 0; k < 4; k++, t += 30000) {
		ts_at(t);
		report_at(t + 4300, k % 2 == 0 ? 0x12 : 0x92, (eng.tick & 1u) ? 0x74 : 0x70, 0x01);
		drain();
	}
	CHECK(count_ev(DMR_EV_BURST_RX) == heard + 4);
	uint32_t taken = eng.st.rx_voice;
	for (int k = 0; k < 24; k++, t += 30000) {
		rep_call(t, k, 0, 7);
		drain();
	}
	CHECK(eng.st.rx_restarts == n && eng.st.rx_voice == taken + 12);

	// Another repeater, a call joined in its voice and voice in the other slot too: its code is followed by the voice alone
	taken = eng.st.rx_voice;
	for (int k = 0; k < 48; k++, t += 30000) {
		int nr = (k / 2 + 2) % 6;
		for (int i = 0; i < 27; i++) {
			voice_rx[i] = (uint8_t)(k * 5 + i);
		}
		ts_at(t);
		report_at(t + 3400, (uint8_t)((nr + 1) << 4 | (nr == 0)), (eng.tick & 1u) ? 0xB4 : 0xB0, 0x01);
		drain();
	}
	CHECK(eng.cc_cur == 11 && eng.st.rx_voice > taken + 15);

	// One joined exactly at burst A, idles on the other slot lost: played from that A on
	taken = eng.st.rx_voice;
	for (int k = 0; k < 20; k++, t += 30000) {
		ts_at(t);
		drain();
	}
	for (int k = 0; k < 12; k += 2, t += 60000) {
		rep_call(t, k, 0, 5);
		ts_at(t + 30000);
		drain();
	}
	CHECK(eng.st.rx_voice == taken + 6);

	hrc6000_dmr_set_cc_filter(&eng, 2);
	for (int k = 0; k < 24; k++, t += 30000) {
		rep_call(t, k, 0, 2);
		drain();
	}
	// Its reports serviced late, with another color code: still the call's voice
	taken = eng.st.rx_voice;
	for (int k = 0; k < 12; k++, t += 30000) {
		eng.sys_late = true;
		rep_call(t, k, 5600, 9);
		eng.sys_late = false;
		drain();
	}
	CHECK(eng.st.rx_voice == taken + 6);

	for (int k = 0; k < 24; k++, t += 30000) {
		rep_call(t, k, 0, 2);
		drain();
	}
	CHECK(slot_clock_ts(&eng.clock, eng.tick) != 0);
	for (int k = 0; k < 12; k++, t += 30000) {
		ts_at(t);
		report_at(t + 3400, (uint8_t)((k / 2 % 6 + 1) << 4 | 0x04), (eng.tick & 1u) ? 0x94 : 0x90, 0x01);
		drain();
		CHECK(slot_clock_ts(&eng.clock, eng.tick) != 0);
	}
}

// An HR_C5000-type chip (bs_by_mode) hears BS sync only with ISRepeater set in 0x10, MS sync only without. On a
// direct channel a simplex hotspot's call (BS sync, one burst every 60 ms, no CACH) was never heard: 0x10 held the
// direct mode, no timeslot interrupt came and the call stack saw nothing (SDR bench, issue 736). The
// engine hunts both modes while nothing is taken, stays in the one that hears the call, and keys in the channel's
static uint8_t c5_mode;
static uint8_t fake_c5_dmr_mode(bool repeater) { return repeater ? 0x4F : 0x6B; }

static void c5_mode_track(void)
{
	for (int i = 0; i < nx && i < (int)(sizeof(xlog) / sizeof(xlog[0])); i++) {
		if (!xlog[i].read && xlog[i].page == 4 && xlog[i].reg == 0x10 && xlog[i].n == 1) {
			c5_mode = xlog[i].data[0];
		}
	}
	log_reset();
}

// One BS-framed direct call (headers, then voice from A; no headers: a call joined at A) starting lead_us after the
// engine was configured on a direct channel. The fake chip hears nothing while 0x10 is the direct mode, and in the BS
// mode only from a burst with a sync (a header, voice A, a terminator) on: after each switch it has to find the sync
// again, as the radio's does. Returns the voice bursts taken; the engine is left as the call left it.
// hunt_keep: the call on the engine as it is (after other calls), not a fresh one. hunt_ms_sender: an MS-framed
// call, heard while 0x10 is the direct mode. hunt_skip: a late entry joined this many bursts after its voice A
static bool hunt_keep, hunt_ms_sender;
static int hunt_skip;
static int hunt_call(hrc_chip_t *c5, uint32_t lead_us, int headers, int *numbered)
{
	if (!hunt_keep) {
		fresh_engine();
		dev.chip = c5;
		c5_mode = 0;
		dmr_config_t cfg = { .own_id = 1, .cc = 2, .access = DMR_ACCESS_POLITE_CC, .repeater = false };
		hrc6000_dmr_configure(&eng, &cfg);
		c5_mode_track();
		CHECK(c5_mode == 0x6B);
	}
	drain();
	nev = 0;

	uint8_t seq[3 + 96 + 3];
	int n = 0;
	for (int i = 0; i < headers; i++) {
		seq[n++] = 0x12;
	}
	for (int sf = 0; sf < 16; sf++) {
		seq[n++] = 0x91;
		for (int k = 1; k < 6; k++) {
			seq[n++] = (uint8_t)((((sf + k) & 1 ? 0x8 : 0x0) | (k + 1)) << 4);
		}
	}
	for (int i = 0; i < 3; i++) {
		seq[n++] = 0x22;
	}
	if (headers == 0 && hunt_skip > 0) {
		n -= hunt_skip;
		memmove(seq, seq + hunt_skip, (size_t)n);
	}
	memcpy(&rd[2][0], (const uint8_t[]){ 0, 0, 0, 0, 0, 201, 0, 0, 7 }, 9);
	// The sender's slots every 30 ms (its burst in every other one); the poll runs every 5 ms
	uint32_t t = t_us + lead_us, junk = 999;
	for (uint32_t q = t_us; q < t; q += 5000u) {
		t_us = q;
		hrc6000_dmr_poll(&eng);
		c5_mode_track();
	}
	bool locked = false;
	uint8_t mode_was = c5_mode;
	for (int slot = 0; slot < 2 * n; slot++) {
		for (int step = 0; step < 6; step++) {
			t_us = t + (uint32_t)step * 5000u;
			hrc6000_dmr_poll(&eng);
			c5_mode_track();
		}
		if (c5_mode != mode_was) {
			locked = false;		// a new mode: the chip searches for the sync again
			mode_was = c5_mode;
		}
		uint8_t b = seq[slot / 2];
		if ((hunt_ms_sender ? c5_mode == 0x6B : (c5_mode & 0x04) != 0) && (slot & 1) == 0 && (b & 3u) != 0) {
			locked = true;
		}
		if (locked) {
			junk = junk * 1103515245u + 12345u;
			uint8_t tc = (uint8_t)((junk >> 20) & 0x04);
			ts_at(t);
			c5_mode_track();
			if ((slot & 1) == 0) {
				report_at(t + 3500, b, (uint8_t)(0x20 | tc), hunt_ms_sender ? 0xF0 : 0xF1);
			} else {
				report_at(t + 3500, (uint8_t)(b & 0x70), (uint8_t)(0x20 | tc), 0xF0);
			}
			c5_mode_track();
			mode_was = c5_mode;
		}
		t += 30000;
		drain();
	}
	int voices = 0;
	*numbered = 0;
	for (int i = 0; i < nev; i++) {
		if (evs[i].kind == DMR_EV_BURST_RX && bursts[i].sync == (hunt_ms_sender ? DMR_SYNC_MS : DMR_SYNC_BS)) {
			voices += bursts[i].kind == DMR_BURST_VOICE;
			*numbered += bursts[i].ts != 0;
		}
	}
	return voices;
}

// After a transmission (aborted, so no answer slot): the 0x10 of the first dwell, which must last a full HUNT_US
static uint8_t after_tx_dwell(void)
{
	c5_mode_track();
	uint32_t flips = eng.st.hunt_flips;
	uint8_t first = 0;
	for (int k = 0; k < 74; k++) {		// 370 ms: one switch at most, at the start
		t_us += 5000u;
		hrc6000_dmr_poll(&eng);
		c5_mode_track();
		if (k == 1) {
			first = c5_mode;
			flips = eng.st.hunt_flips;
		}
	}
	return eng.st.hunt_flips == flips && c5_mode == first ? first : 0;
}

// n MS-sync voice headers on a direct channel, one every 60 ms, heard while 0x10 is the direct mode (the hunt
// stays there once one is taken). Returns the sender's burst the first one heard was (0 = its first), -1 = none
static int ms_bursts(int n)
{
	uint32_t t = t_us + 5000u;
	int first = -1;
	for (int slot = 0, got = 0; slot < 60 && got < n; slot++) {
		for (int step = 0; step < 6; step++) {
			t_us = t + (uint32_t)step * 5000u;
			hrc6000_dmr_poll(&eng);
			c5_mode_track();
		}
		if (c5_mode == 0x6B) {
			ts_at(t);
			c5_mode_track();
			if ((slot & 1) == 0) {
				report_at(t + 3500, 0x12, 0x20, 0xF0);
				if (got++ == 0) {
					first = slot / 2;
				}
			} else {
				report_at(t + 3500, 0x10, 0x20, 0xF0);
			}
			c5_mode_track();
		}
		t += 30000;
		drain();
	}
	return first;
}

static void test_rx_bs_direct_hunt(void)
{
	hrc_chip_t c5 = *dev.chip;
	c5.mode_per_channel = true;
	c5.bs_by_mode = true;
	c5.dmr_mode = fake_c5_dmr_mode;
	const hrc_chip_t *c6 = dev.chip;
	int numbered;

	// Every phase of the call against the hunt: the chip finds the sync only at a header or voice A (every 360 ms),
	// so a dwell shorter than a superframe could miss A at every switch and lose a whole call (bench: 4 of 24 calls
	// with a 120 ms dwell). The first dwell in the direct mode and the wait for A cost at most about 16 bursts
	for (uint32_t lead = 0; lead < 720000u; lead += 30000u) {
		int v = hunt_call(&c5, lead, 0, &numbered);
		if (getenv("HUNT_SHOW") || v < 80 || numbered != 0) {
			printf("bs direct hunt: lead %u ms voices %d numbered %d\n", (unsigned)(lead / 1000u), v, numbered);
		}
		CHECK(v >= 80);
		CHECK(numbered == 0);
	}
	int voices = hunt_call(&c5, 0, 3, &numbered);
	CHECK(voices >= 80 && numbered == 0);
	CHECK(c5_mode == 0x4F);		// still in the mode that heard the call
	uint32_t t = t_us;
	dmr_config_t cfg = { .own_id = 1, .cc = 2, .access = DMR_ACCESS_POLITE_CC, .repeater = false };

	// Quiet again: the hunt goes on in both modes, and a transmission keys in the channel's (direct) mode
	uint32_t flips = eng.st.hunt_flips;
	for (int k = 0; k < 600; k++) {
		t_us = t + (uint32_t)k * 5000u;
		hrc6000_dmr_poll(&eng);
		c5_mode_track();
	}
	CHECK(eng.st.hunt_flips >= flips + 6);
	t_us += 5000u;
	for (int k = 0; k < 200 && !(c5_mode & 0x04); k++) {	// into the BS dwell
		t_us += 5000u;
		hrc6000_dmr_poll(&eng);
		c5_mode_track();
	}
	CHECK(c5_mode == 0x4F);
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	c5_mode_track();
	CHECK(c5_mode == 0x6B);
	flips = eng.st.hunt_flips;
	for (int k = 0; k < 100; k++) {		// half a second keyed: no switch
		t_us += 5000u;
		hrc6000_dmr_poll(&eng);
	}
	hrc6000_dmr_tx_abort(&eng);
	// The last burst taken was the BS call's: its sender answers in BS sync, so the first dwell is a full one in BS
	CHECK(after_tx_dwell() == 0x4F);

	// A new color code filter on a quiet channel: no timeslot interrupt comes to make the restart it asks for, and
	// the hunt makes it (the code in force again asks for none)
	hrc6000_dmr_set_cc_filter(&eng, (int8_t)((eng.cc_cur + 1) & 15));
	CHECK(eng.restart_pending);
	for (int k = 0; k < 200; k++) {
		t_us += 5000u;
		hrc6000_dmr_poll(&eng);
	}
	CHECK(eng.st.hunt_flips >= flips + 2 && !eng.restart_pending);

	// Nothing received since the channel was set: the first dwell after a transmission is the channel's mode
	hrc6000_dmr_configure(&eng, &cfg);
	c5_mode_track();
	t_us += 5000u;
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	hrc6000_dmr_tx_abort(&eng);
	CHECK(after_tx_dwell() == 0x6B);

	// An MS call heard last (after the BS one): the same, the answer comes in MS sync
	hunt_call(&c5, 0, 3, &numbered);
	CHECK(c5_mode == 0x4F && eng.bs_last);
	ms_bursts(4);
	CHECK(!eng.bs_last);
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	hrc6000_dmr_tx_abort(&eng);
	CHECK(after_tx_dwell() == 0x6B);

	// A repeater channel never hunts: its 0x10 is the repeater mode throughout
	cfg.repeater = true;
	hrc6000_dmr_configure(&eng, &cfg);
	c5_mode_track();
	flips = eng.st.hunt_flips;
	for (int k = 0; k < 100; k++) {
		t_us += 5000u;
		hrc6000_dmr_poll(&eng);
	}
	c5_mode_track();
	CHECK(eng.st.hunt_flips == flips && c5_mode == 0x4F);
	dev.chip = c6;
}

// carrier_tdma: a direct-mode sender's carrier, keyed for each 27.5 ms burst, 60 ms apart (the detector reads quiet
// between them)
static bool carrier_tdma;
static uint32_t carrier_lead_us;	// with carrier_tdma: steady this long first, its first burst joined to it
static bool fake_carrier(void *ctx)
{
	(void)ctx;
	if (t_us < carrier_from_us) {
		return false;
	}
	uint32_t in = t_us - carrier_from_us;
	if (!carrier_tdma || in < carrier_lead_us) {
		return true;
	}
	return (in - carrier_lead_us) % 60000u < 27500u;
}

// Polls for ms; the hunt's switches in that time
static uint32_t quiet_for(uint32_t ms)
{
	uint32_t flips = eng.st.hunt_flips;
	for (uint32_t k = 0; k < ms / 5u; k++) {
		t_us += 5000u;
		hrc6000_dmr_poll(&eng);
		c5_mode_track();
	}
	return eng.st.hunt_flips - flips;
}

// The hunt with the board's carrier detector. The timed hunt switched every 390 ms on a quiet channel too, so an MS
// call that began in a BS dwell lost its headers and its first superframe: on the bench a call after another one
// 250 ms later lost its start in 5 of 10 runs, and a late entry its first superframe in most runs. With a carrier
// detector the engine waits in the family last heard while the channel is quiet and hunts only while a carrier
// brings nothing
static void test_rx_bs_direct_hunt_carrier(void)
{
	hrc_chip_t c5 = *dev.chip;
	c5.mode_per_channel = true;
	c5.bs_by_mode = true;
	c5.dmr_mode = fake_c5_dmr_mode;
	const hrc_chip_t *c6 = dev.chip;
	fresh_ops = &ops_carrier;
	int numbered;
	dmr_config_t cfg = { .own_id = 1, .cc = 2, .access = DMR_ACCESS_POLITE_CC, .repeater = false };

	// A BS-framed call (a simplex hotspot's) at every phase, the carrier from its start: still heard, losing at
	// most the first dwell, one hunt dwell and the superframe to its next voice A (20 of its 96 voice bursts)
	for (uint32_t lead = 0; lead < 720000u; lead += 30000u) {
		carrier_from_us = 1000000u + lead;	// fresh_engine's t_us, plus the lead
		int v = hunt_call(&c5, lead, 0, &numbered);
		if (getenv("HUNT_SHOW") || v < 76 || numbered != 0) {
			printf("bs direct hunt (carrier): lead %u ms voices %d numbered %d\n",
			       (unsigned)(lead / 1000u), v, numbered);
		}
		CHECK(v >= 76);
		CHECK(numbered == 0);
	}

	// Quiet after the BS call: no switch, the family that heard the call waits for its sender's next one
	carrier_from_us = UINT32_MAX;
	CHECK(quiet_for(3000) == 0 && c5_mode == 0x4F && eng.bs_last);

	// An MS call (the carrier back): the hunt finds it, and the quiet channel then waits in the direct mode
	carrier_from_us = 0;
	CHECK(ms_bursts(4) >= 0);
	CHECK(!eng.bs_last);
	carrier_from_us = UINT32_MAX;
	CHECK(quiet_for(3000) <= 1 && c5_mode == 0x6B);
	CHECK(quiet_for(3000) == 0 && c5_mode == 0x6B);

	// A steady carrier restarts the receiver once it is seen to be steady, also with no switch: after a call the
	// chip found a header's sync but no MS voice sync until a restart with a signal on air, so on the radio a late
	// entry was heard only from the hunt's first switch back, about 1.25 s after the key-up (13 of 33 voice bursts,
	// 25 with the restart). A restart on the quiet channel did not help
	for (int fam = 0; fam < 2; fam++) {
		carrier_from_us = 1000000u;
		if (fam) {
			hunt_call(&c5, 0, 3, &numbered);
		} else {
			fresh_engine();
			dev.chip = &c5;
			hrc6000_dmr_configure(&eng, &cfg);
			c5_mode_track();
			carrier_from_us = t_us;
			CHECK(ms_bursts(4) >= 0);
		}
		carrier_from_us = UINT32_MAX;
		quiet_for(3000);
		uint32_t rs = eng.st.rx_restarts, flips = eng.st.hunt_flips;
		carrier_from_us = t_us;
		quiet_for(400);			// a key-up: more than the steady time, less than the dwell
		if (getenv("HUNT_SHOW") || eng.st.rx_restarts - rs != 1 || eng.st.hunt_flips != flips) {
			printf("bs direct hunt (steady restart): family %s, restarts %u, switches %u\n", fam ? "BS" : "MS",
			       (unsigned)(eng.st.rx_restarts - rs), (unsigned)(eng.st.hunt_flips - flips));
		}
		CHECK(eng.st.rx_restarts - rs == 1 && eng.st.hunt_flips == flips);
	}

	// The chip finds a sync on the steady carrier just before the steady time, its first report not yet taken: the
	// restart waits (a restart then lost the header), and comes once the find brought nothing
	{
		carrier_from_us = UINT32_MAX;
		quiet_for(3000);
		uint32_t rs = eng.st.rx_restarts;
		carrier_from_us = t_us;
		quiet_for(60);
		for (int k = 0; k < 14; k++) {		// ticking from 60 to 130 ms after the key-up, nothing taken
			eng.timing = true;
			eng.t_tick = t_us;
			quiet_for(5);
		}
		uint32_t early = eng.st.rx_restarts - rs;
		quiet_for(300);
		if (getenv("HUNT_SHOW") || early != 0 || eng.st.rx_restarts - rs != 1) {
			printf("bs direct hunt (steady, a find pending): restarts %u while ticking, %u after\n",
			       (unsigned)early, (unsigned)(eng.st.rx_restarts - rs));
		}
		CHECK(early == 0 && eng.st.rx_restarts - rs == 1);
	}

	// The same steady carrier, the sender then keying per burst (gaps after its key-up): the steady sender's family
	// for a superframe from the first gap, then the direct mode. A hotspot's late entry on the bench played 70 of 194
	// voice bursts when the gaps moved the dwell, 178 with the dwell kept
	{
		uint8_t mode = c5_mode;
		carrier_tdma = true;
		carrier_lead_us = t_us - carrier_from_us;	// steady so far, the bursts from now
		uint32_t moved = quiet_for(370);		// a superframe from the first gap
		uint8_t kept = c5_mode;
		moved += quiet_for(150);
		carrier_tdma = false;
		carrier_lead_us = 0;
		if (getenv("HUNT_SHOW") || moved != 1 || kept != mode || c5_mode != 0x6B) {
			printf("bs direct hunt (steady then gaps): switches %u mode %02x then %02x was %02x\n",
			       (unsigned)moved, kept, c5_mode, mode);
		}
		CHECK(mode == 0x4F && kept == mode && moved == 1 && c5_mode == 0x6B);
	}

	// A direct-mode sender's call (its carrier keyed per burst, its first header at the carrier edge) after a BS
	// call: the carrier hold bridges the gaps between bursts, and the short first dwell switches in time for a
	// header. On the bench, a portable after a BS call lost the whole over (the gaps read as a quiet channel) and
	// then a superframe with a 390 ms first dwell
	for (uint32_t quiet = 0; quiet <= 3000u; quiet += 250u) {
		carrier_tdma = false;			// a BS sender's carrier is steady
		carrier_from_us = 1000000u;
		hunt_call(&c5, 0, 3, &numbered);
		CHECK(eng.bs_last);
		carrier_tdma = true;
		carrier_from_us = UINT32_MAX;
		quiet_for(250 + quiet);
		carrier_from_us = t_us + 5000u;		// ms_bursts' first burst
		int first = ms_bursts(4);
		if (getenv("HUNT_SHOW") || first < 0 || first > 1) {
			printf("bs direct hunt (tdma carrier): quiet %u ms, first header heard %d\n", (unsigned)quiet,
			       first);
		}
		CHECK(first >= 0 && first <= 1);
		// The same sender again: no switch costs its first header
		carrier_from_us = UINT32_MAX;
		quiet_for(250 + quiet);
		carrier_from_us = t_us + 5000u;
		CHECK(ms_bursts(1) == 0);
	}
	carrier_tdma = false;

	// A carrier with gaps that brings nothing (a portable's late entry, no header), after an MS or a BS call: the
	// first dwell over (after an MS call, the short BS one too), the direct mode (a portable's family), restarted on
	// a burst on air, for 780 ms, so its next voice A is heard. Switching every 390 ms, a third to most of a
	// portable's late entries on the bench lost a superframe; back to the family last heard, a late entry after a BS
	// call was lost whole
	for (int fam = 0; fam < 2; fam++) {
		carrier_tdma = false;
		carrier_from_us = 1000000u;
		hunt_call(&c5, 0, 3, &numbered);		// a BS call
		if (!fam) {
			carrier_from_us = UINT32_MAX;
			quiet_for(400);
			carrier_tdma = true;
			carrier_from_us = t_us;
			CHECK(ms_bursts(4) >= 0);		// then a portable's: MS heard last
		}
		CHECK(eng.bs_last == (fam == 1));
		carrier_from_us = UINT32_MAX;
		quiet_for(3000);
		carrier_tdma = true;
		uint32_t rs = eng.st.rx_restarts, flips = eng.st.hunt_flips;
		carrier_from_us = t_us;				// the portable keys up, joined late
		quiet_for(200);					// past the first dwells (bursts 1-3)
		uint32_t moved = eng.st.hunt_flips - flips, restarted = eng.st.rx_restarts - rs;
		uint8_t mode = c5_mode;
		uint32_t stay = quiet_for(600);			// the direct mode's dwell
		uint32_t want = fam ? 1u : 2u;			// after an MS call: to BS and back
		if (getenv("HUNT_SHOW") || mode != 0x6B || moved != want || restarted != want || stay != 0) {
			printf("bs direct hunt (tdma late): after %s, switches %u restarts %u mode %02x, then %u\n",
			       fam ? "BS" : "MS", (unsigned)moved, (unsigned)restarted, mode, (unsigned)stay);
		}
		CHECK(mode == 0x6B && moved == want && restarted == want);
		CHECK(stay == 0);
		CHECK(quiet_for(200) == 1);			// then the timed hunt
		// Each switch on a burst on air: a restart in a gap between bursts finds no MS voice sync
		int in_gap = 0;
		for (int k = 0; k < 600; k++) {
			uint32_t f0 = eng.st.hunt_flips;
			quiet_for(5);
			in_gap += eng.st.hunt_flips != f0 && !fake_carrier(NULL);
		}
		CHECK(in_gap == 0);
	}
	carrier_tdma = false;

	// A BS sender keyed per burst (a simplex hotspot, issue 910) after an MS call: the first dwell, in MS, misses its
	// first header, and the short BS dwell after it hears the second. Straight to the direct mode for
	// 780 ms, such a call lost its headers and a superframe on the bench (43 of 60 voice bursts)
	for (uint32_t quiet = 250; quiet <= 3000u; quiet += 550u) {
		carrier_tdma = false;
		carrier_from_us = 1000000u;
		hunt_call(&c5, 0, 3, &numbered);		// a BS call
		carrier_from_us = UINT32_MAX;
		quiet_for(400);
		carrier_tdma = true;
		carrier_from_us = t_us;
		CHECK(ms_bursts(4) >= 0);			// then a portable's: MS heard last
		CHECK(!eng.bs_last);
		carrier_from_us = UINT32_MAX;
		quiet_for(quiet);
		carrier_from_us = t_us;				// the hotspot's first header at its carrier edge
		hunt_keep = true;
		int v = hunt_call(&c5, 0, 3, &numbered);
		hunt_keep = false;
		if (getenv("HUNT_SHOW") || v != 96 || numbered != 0) {
			printf("bs direct hunt (tdma BS after MS): quiet %u ms, voices %d numbered %d\n", (unsigned)quiet, v,
			       numbered);
		}
		CHECK(v == 96 && numbered == 0);
	}
	carrier_tdma = false;

	// A sender with a steady carrier ahead of its first header (a hotspot's key-up, 0.55-0.65 s on the bench): no
	// gaps, so the first dwell is the long one in the family last heard on a steady carrier. The same family: its
	// first header is heard for any key-up up to 1 s. The other family: the call is still heard, from its first
	// voice A after the switch
	for (uint32_t keyup = 0; keyup <= 1050u; keyup += 30u) {
		carrier_from_us = 1000000u;			// a BS call heard last, its carrier steady
		hunt_call(&c5, 0, 3, &numbered);
		CHECK(eng.bs_last);
		carrier_from_us = UINT32_MAX;
		quiet_for(400);
		carrier_from_us = t_us;
		quiet_for(keyup);
		int first = ms_bursts(4);
		if (getenv("HUNT_SHOW") || first < 0) {
			printf("bs direct hunt (steady lead): MS call after BS, key-up %u ms, first header heard %d\n",
			       (unsigned)keyup, first);
		}
		CHECK(first >= 0);
		carrier_from_us = UINT32_MAX;
		quiet_for(400);
		carrier_from_us = t_us;
		quiet_for(keyup);
		first = ms_bursts(1);
		if (getenv("HUNT_SHOW") || first != 0) {
			printf("bs direct hunt (steady lead): MS call after MS, key-up %u ms, first header heard %d\n",
			       (unsigned)keyup, first);
		}
		CHECK(first == 0);
	}

	// A carrier that stays steady and brings nothing (an interferer on the channel, a stuck transmitter): after the
	// one long dwell, the timed hunt (a switch every HUNT_US, each a restart) for as long as it lasts, so a call
	// under it is found as on a board with no detector
	{
		carrier_from_us = 1000000u;
		hunt_call(&c5, 0, 3, &numbered);
		carrier_from_us = UINT32_MAX;
		quiet_for(400);
		carrier_from_us = t_us;
		quiet_for(1700);				// the steady dwell over
		uint32_t rs = eng.st.rx_restarts;
		uint32_t flips = quiet_for(3900);		// ten timed dwells
		if (getenv("HUNT_SHOW") || flips < 9 || flips > 11 || eng.st.rx_restarts - rs < flips) {
			printf("bs direct hunt (steady, nothing on it): switches %u restarts %u in 3.9 s\n", (unsigned)flips,
			       (unsigned)(eng.st.rx_restarts - rs));
		}
		CHECK(flips >= 9 && flips <= 11 && eng.st.rx_restarts - rs >= flips);
		CHECK(ms_bursts(4) >= 0);			// an MS call under the carrier, 5.6 s in
		carrier_from_us = UINT32_MAX;
		quiet_for(400);
	}

	// A hotspot's call (a steady carrier, its key-up ahead of a BS-framed header) after a portable's (MS, keyed per
	// burst): the steady carrier moves the dwell to the family last heard on one (BS while none was), so the call
	// is heard from its first header for any key-up up to 1.5 s (one header: all but the first voice burst in this
	// model). With the family last heard, the dwell stayed in the portable's for 780 ms and lost the headers and a
	// superframe (bench: 19-25 of 36 voice bursts)
	for (int heard = 0; heard < 2; heard++) {
		for (uint32_t keyup = 120u; keyup <= 1500u; keyup += 30u) {
			for (int hdrs = 1; hdrs <= 3; hdrs += 2) {
				carrier_from_us = UINT32_MAX;
				if (heard) {
					carrier_from_us = 1000000u;	// a hotspot heard before
					hunt_call(&c5, 0, 3, &numbered);
					CHECK(eng.bs_last && eng.bs_steady);
				} else {
					fresh_engine();
					dev.chip = &c5;
					hrc6000_dmr_configure(&eng, &cfg);
					c5_mode_track();
				}
				carrier_tdma = true;			// the portable's call
				carrier_from_us = UINT32_MAX;
				quiet_for(400);
				carrier_from_us = t_us + 5000u;
				CHECK(ms_bursts(4) >= 0);
				CHECK(!eng.bs_last);
				carrier_tdma = false;
				carrier_from_us = UINT32_MAX;
				quiet_for(400);
				carrier_from_us = t_us;			// the hotspot keys up
				hunt_keep = true;
				int v = hunt_call(&c5, keyup * 1000u, hdrs, &numbered);
				hunt_keep = false;
				int want = hdrs == 1 ? 95 : 96;
				if (getenv("HUNT_SHOW") || v < want) {
					printf("bs direct hunt (steady lead): BS call after MS (portable), hotspot heard "
					       "before %d, key-up %u ms, %d headers, voices %d\n", heard, (unsigned)keyup,
					       hdrs, v);
				}
				CHECK(v >= want);
				CHECK(eng.bs_steady);
			}
		}
	}

	// A color code filter set on a quiet channel: the detector keeps the hunt from switching, so the quiet channel
	// makes the restart the filter asks for (with no switch it stayed pending, and the next call's first timeslot
	// interrupt made it, costing that call's first header)
	carrier_from_us = UINT32_MAX;
	quiet_for(400);
	{
		uint32_t flips = eng.st.hunt_flips;
		hrc6000_dmr_set_cc_filter(&eng, 3);
		CHECK(eng.restart_pending);
		quiet_for(20);
		CHECK(!eng.restart_pending && eng.st.hunt_flips == flips);
		hrc6000_dmr_set_cc_filter(&eng, 2);
		quiet_for(20);
	}

	// Our own transmission, the detector reading our carrier, then a hotspot's answer (a steady key-up) 50 ms after:
	// a new sender's carrier, not the end of ours. Read as gaps, the answer took the portable's path to the direct
	// mode and lost its headers
	fresh_engine();
	dev.chip = &c5;
	hrc6000_dmr_configure(&eng, &cfg);
	c5_mode_track();
	carrier_from_us = t_us;				// our carrier
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	quiet_for(500);
	hrc6000_dmr_tx_abort(&eng);
	carrier_from_us = UINT32_MAX;
	quiet_for(50);
	carrier_from_us = t_us;				// the hotspot keys up
	quiet_for(400);
	if (getenv("HUNT_SHOW") || eng.carrier_gaps || eng.hunt_ms || c5_mode != 0x4F) {
		printf("bs direct hunt (answer after our TX): gaps %d ms %d mode %02x\n", eng.carrier_gaps, eng.hunt_ms,
		       c5_mode);
	}
	CHECK(!eng.carrier_gaps && !eng.hunt_ms && c5_mode == 0x4F);

	// A channel change: the old channel's carrier (a portable's, with gaps) does not carry over
	carrier_from_us = UINT32_MAX;
	quiet_for(400);
	carrier_tdma = true;
	carrier_from_us = t_us;
	quiet_for(400);
	CHECK(eng.carrier_gaps && !eng.hunt_first);
	carrier_tdma = false;
	hrc6000_dmr_configure(&eng, &cfg);
	CHECK(!eng.carrier_gaps && eng.hunt_first && !eng.hunt_ms);

	// Nothing heard since the channel was set, a long quiet, then an MS call: its first header is taken
	for (uint32_t quiet = 0; quiet < 1200u; quiet += 90u) {
		fresh_engine();
		dev.chip = &c5;
		hrc6000_dmr_configure(&eng, &cfg);
		c5_mode_track();
		carrier_from_us = UINT32_MAX;
		CHECK(quiet_for(quiet) == 0 && c5_mode == 0x6B);
		carrier_from_us = t_us;
		CHECK(ms_bursts(1) == 0);
	}

	carrier_from_us = UINT32_MAX;
	fresh_ops = &ops;
	dev.chip = c6;
}

// A sender whose carrier is steady first, then keyed per burst, after a BS call (the steady family BS): a portable
// whose call (MS) begins with a lead, its first header joined to it, or a hotspot's late entry (BS). The family's
// dwell lasts a superframe from the first gap, then the direct mode. On the radio, MS calls with a lead after a BS
// call were lost whole while the steady dwell ran on for 1.56 s in BS
static void test_rx_bs_direct_hunt_ms_lead(void)
{
	hrc_chip_t c5 = *dev.chip;
	c5.mode_per_channel = true;
	c5.bs_by_mode = true;
	c5.dmr_mode = fake_c5_dmr_mode;
	const hrc_chip_t *c6 = dev.chip;
	fresh_ops = &ops_carrier;
	int numbered;
	for (int ms = 1; ms >= 0; ms--) {
		for (uint32_t lead = 100u; lead <= 1200u; lead += 100u) {
			for (int skip = 0; skip < (ms ? 1 : 6); skip++) {
				carrier_tdma = false;
				carrier_lead_us = 0;
				carrier_from_us = 1000000u;
				hunt_call(&c5, 0, 3, &numbered);		// a BS call, steady carrier
				carrier_from_us = UINT32_MAX;
				quiet_for(2000);
				carrier_tdma = true;
				carrier_lead_us = lead * 1000u;
				carrier_from_us = t_us;
				hunt_keep = true;
				hunt_ms_sender = ms;
				hunt_skip = skip;
				// The portable's headers (in its lead) are lost to the BS dwell, then a superframe at most
				int v = hunt_call(&c5, lead * 1000u, ms ? 3 : 0, &numbered);
				hunt_keep = false;
				hunt_ms_sender = false;
				hunt_skip = 0;
				if (getenv("HUNT_SHOW") || v < 90) {
					printf("bs direct hunt (lead then gaps): %s sender, lead %u ms, joined at %d, voices %d\n",
					       ms ? "MS" : "BS", (unsigned)lead, skip, v);
				}
				CHECK(v >= 90);
			}
		}
	}
	carrier_tdma = false;
	carrier_lead_us = 0;
	carrier_from_us = UINT32_MAX;
	fresh_ops = &ops;
	dev.chip = c6;
}

// A transmission joined mid-way (a scan stop, a channel change), its sender's carrier steady and on already when the
// channel was set. Its key-up is past, so no long dwell waits for a header: on the radio, a steady MS sender (the SDR
// bench's) joined while the hunt dwelt 1.56 s in BS, longer than a scan's probe, and the zone scan never stopped on
// its call. The family last heard on a steady carrier, on any channel, goes first: the next stop's dwell is the
// sender's own
static void test_rx_bs_direct_hunt_joined(void)
{
	hrc_chip_t c5 = *dev.chip;
	c5.mode_per_channel = true;
	c5.bs_by_mode = true;
	c5.dmr_mode = fake_c5_dmr_mode;
	const hrc_chip_t *c6 = dev.chip;
	fresh_ops = &ops_carrier;
	dmr_config_t cfg = { .own_id = 1, .cc = 2, .access = DMR_ACCESS_POLITE_CC, .repeater = false };

	// Nothing heard yet: BS first (a simplex hotspot's family), for a superframe and a slot, then the direct mode. The
	// sender's next sync (its voice A) lead ms after the channel was set: heard within 600 ms of the set (with the long
	// dwell, from 1.64 s)
	for (uint32_t lead = 0; lead <= 330u; lead += 30u) {
		fresh_engine();
		dev.chip = &c5;
		carrier_from_us = 0;			// on air since long before
		hrc6000_dmr_configure(&eng, &cfg);
		c5_mode_track();
		CHECK(eng.bs_steady);
		quiet_for(lead);
		int first = ms_bursts(4);
		uint32_t heard = lead + (uint32_t)first * 60u;
		if (getenv("HUNT_SHOW") || first < 0 || heard > 600u || eng.bs_steady) {
			printf("bs direct hunt (joined): MS sender, next sync %u ms, heard %d ms, steady family %s\n",
			       (unsigned)lead, first < 0 ? -1 : (int)heard, eng.bs_steady ? "BS" : "MS");
		}
		CHECK(first >= 0 && heard <= 600u);
		CHECK(!eng.bs_steady);			// a steady sender's family, for the next channel
	}

	// The next channel, the same sender on air: its family from the start, no switch, no restart after the
	// channel's own
	for (int cc = 3; cc <= 4; cc++) {
		cfg.cc = (int8_t)cc;
		uint32_t flips = eng.st.hunt_flips;
		hrc6000_dmr_configure(&eng, &cfg);
		uint32_t rs = eng.st.rx_restarts;
		c5_mode_track();
		int first = ms_bursts(1);
		if (getenv("HUNT_SHOW") || first != 0 || eng.st.hunt_flips != flips || eng.st.rx_restarts != rs) {
			printf("bs direct hunt (joined): MS sender heard before, CC %d, first burst %d, switches %u "
			       "restarts %u\n", cc, first, (unsigned)(eng.st.hunt_flips - flips),
			       (unsigned)(eng.st.rx_restarts - rs));
		}
		CHECK(first == 0 && eng.st.hunt_flips == flips && eng.st.rx_restarts == rs);
		carrier_from_us = UINT32_MAX;
		quiet_for(400);
		carrier_from_us = t_us - 1000000u;
	}

	// A scan step to a channel alike (a new frequency, no configure): the carrier on at the step is a joined one too
	{
		uint32_t flips = eng.st.hunt_flips;
		hrc6000_dmr_rx_restart(&eng);
		uint32_t rs = eng.st.rx_restarts;
		c5_mode_track();
		int first = ms_bursts(1);
		if (getenv("HUNT_SHOW") || first != 0 || eng.st.hunt_flips != flips || eng.st.rx_restarts != rs ||
		    !eng.hunt_joined) {
			printf("bs direct hunt (joined): scan step, first burst %d, switches %u restarts %u joined %d\n",
			       first, (unsigned)(eng.st.hunt_flips - flips), (unsigned)(eng.st.rx_restarts - rs),
			       (int)eng.hunt_joined);
		}
		CHECK(first == 0 && eng.st.hunt_flips == flips && eng.st.rx_restarts == rs && eng.hunt_joined);
		carrier_from_us = UINT32_MAX;
		quiet_for(400);
		carrier_from_us = t_us - 1000000u;
	}

	// The carrier stays on and brings nothing in the family heard last (another sender): the other family next,
	// within a superframe and a slot of the steady time, then the timed hunt
	cfg.cc = 2;
	hrc6000_dmr_configure(&eng, &cfg);
	c5_mode_track();
	CHECK(c5_mode == 0x6B);
	uint32_t flips = quiet_for(500);
	if (getenv("HUNT_SHOW") || flips != 1 || c5_mode != 0x4F) {
		printf("bs direct hunt (joined, nothing in MS): switches %u mode %02x\n", (unsigned)flips, c5_mode);
	}
	CHECK(flips == 1 && c5_mode == 0x4F);

	// A carrier that comes up after the channel was set keys up: the long steady dwell, as before
	carrier_from_us = UINT32_MAX;
	hrc6000_dmr_configure(&eng, &cfg);
	c5_mode_track();
	quiet_for(100);
	carrier_from_us = t_us;
	CHECK(quiet_for(1400) == 0);

	carrier_from_us = UINT32_MAX;
	fresh_ops = &ops;
	dev.chip = c6;
}

static void test_tx_rejected_and_stall(void)
{
	fresh_engine();
	pending_burst = false;
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 0, DMR_ACCESS_POLITE_CC));
	dmr_tx_burst_t h = mk(DMR_BURST_VOICE_LC_HEADER, 0, false);
	hrc6000_dmr_tx_queue(&eng, &h);
	hrc6000_dmr_tx_queue(&eng, &h);
	uint32_t t = 8000000;
	int r50, r41;
	tx_tick(t, &r50, &r41);
	t_us = t + 5000;
	rd[4][0x82] = 0x80;	// send request rejected: channel busy
	hrc6000_dmr_isr_sys(&eng);
	rd[4][0x82] = 0;
	for (int k = 0; k < 6; k++) {
		tx_tick(t += 30000, &r50, &r41);
	}
	drain();
	CHECK(count_ev(DMR_EV_TX_REJECTED) == 1 && count_ev(DMR_EV_TX_DONE) == 1);
	CHECK(eng.st.tx_bursts == 1);

	// Timing stops mid-transmission: the watchdog ends it and restarts the receiver
	nev = 0;
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 0, DMR_ACCESS_IMPOLITE));
	hrc6000_dmr_tx_queue(&eng, &h);
	tx_tick(t += 30000, &r50, &r41);
	t_us = t + 28500;
	hrc6000_dmr_isr_rftx(&eng);	// PA on, then no more timeslot interrupts
	t_us = t + 100000;
	hrc6000_dmr_poll(&eng);
	CHECK(!eng.pa_on);		// PA dropped by the fallback
	t_us = t + 260000;
	hrc6000_dmr_poll(&eng);
	drain();
	CHECK(count_ev(DMR_EV_TX_DONE) == 1 && count_ev(DMR_EV_SYNC_LOST) == 1);
	CHECK(!hrc6000_dmr_is_transmitting(&eng) && eng.st.stalls == 1 && eng.st.tx_stalls == 1);
	CHECK(locks == unlocks);
}

// The slot numbers (slot_clock.h): one burst reported twice counts once, and one misread TC stops a start, not the numbers
static void test_slot_clock(void)
{
	slot_clock_t c = { 0 };
	slot_clock_burst(&c, 10, 0);
	slot_clock_burst(&c, 11, 1);
	CHECK(slot_clock_ts(&c, 12) == 0);
	slot_clock_burst(&c, 12, 0);
	slot_clock_burst(&c, 13, 1);
	slot_clock_heard(&c, 13);
	CHECK(slot_clock_ts(&c, 13) == 2 && slot_clock_next(&c, 13) == 1);
	slot_clock_burst(&c, 14, 1);
	slot_clock_burst(&c, 14, 1);
	slot_clock_heard(&c, 14);
	CHECK(slot_clock_ts(&c, 14) == 1 && slot_clock_next(&c, 14) == 0);
	slot_clock_burst(&c, 15, 1);
	slot_clock_burst(&c, 16, 0);
	slot_clock_heard(&c, 16);
	CHECK(slot_clock_next(&c, 16) == 2);
	slot_clock_burst(&c, 17, 0);
	slot_clock_burst(&c, 18, 1);
	CHECK(slot_clock_ts(&c, 18) == 0);	// two in a row: numbered anew
	slot_clock_burst(&c, 19, 0);
	slot_clock_burst(&c, 20, 1);
	slot_clock_burst(&c, 21, 0);

	// After a restart the first burst reads TC 0 in either slot
	slot_clock_restart(&c, 21);
	slot_clock_burst(&c, 24, 0);
	slot_clock_burst(&c, 25, 0);
	slot_clock_burst(&c, 25, 0);
	slot_clock_heard(&c, 25);
	CHECK(slot_clock_ts(&c, 25) == 1 && slot_clock_next(&c, 25) == 0);
	slot_clock_burst(&c, 26, 1);
	slot_clock_heard(&c, 26);
	CHECK(slot_clock_next(&c, 26) == 1);
}

// A start that waits for the repeater's slot isn't given up while a restarted receiver looks for a sync, a superframe in a
// call, and is once the timing stays away
static void test_wait_without_ticks(void)
{
	dmr_config_t cfg = { .own_id = 9990001, .cc = 2, .access = DMR_ACCESS_POLITE_CC, .repeater = true };
	fresh_engine();
	hrc6000_dmr_configure(&eng, &cfg);
	uint32_t t = 2000000;
	int r50, r41;
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_IMPOLITE));
	tx_tick(t += 30000, &r50, &r41);
	t_us = t + 370000;
	hrc6000_dmr_poll(&eng);
	CHECK(hrc6000_dmr_is_transmitting(&eng));
	t_us = t + 410000;
	hrc6000_dmr_poll(&eng);
	CHECK(!hrc6000_dmr_is_transmitting(&eng));
	drain();

	// The timing comes back with that sync: its burst's report counts, no new search drops it
	fresh_engine();
	hrc6000_dmr_configure(&eng, &cfg);
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_IMPOLITE));
	tx_tick(t += 1000000, &r50, &r41);
	tx_tick(t += 390000, &r50, &r41);
	CHECK(eng.st.rs_why[HRC6000_RS_ALIGN] == 0 && hrc6000_dmr_is_transmitting(&eng));
	drain();
}

// Timing stops mid-reception: a stall, but not a transmission's (health() counts only those as lost interrupts)
static void test_rx_stall(void)
{
	fresh_engine();
	uint32_t t = 2000000;
	ts_at(t);
	report_at(t + 4000, 0x12, 0x20, 0x00);	// a voice LC header heard
	drain();
	CHECK(eng.st.rx_lc_header == 1);
	t_us = t + 260000;
	hrc6000_dmr_poll(&eng);
	drain();
	CHECK(eng.st.stalls == 1 && eng.st.tx_stalls == 0 && count_ev(DMR_EV_SYNC_LOST) == 1);
}

// A chip that deframes any color code (the HR_C6000): a new code is only noted, the call goes on unbroken
static void test_cc_any_rx(void)
{
	fresh_engine();
	uint32_t t = 9400000;
	uint32_t restarts = eng.st.rx_restarts;
	for (int k = 0; k < 12; k++) {	// CC 2, then CC 7: past both the follow and the old hold counts
		ts_at(t += 30000);
		CHECK((last_write(4, 0x41) & 0x08) != 0);
		report_at(t + 4000, 0x32, k < 9 ? 0x20 : 0x70, 0x00);
	}
	ts_at(t += 30000);
	CHECK(last_write(4, 0x1F) == -1 && eng.st.rx_restarts == restarts);
	CHECK(eng.cc_cur == 7 && !eng.cc_held);
	// Our next transmission uses the code last heard
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	ts_at(t += 30000);
	CHECK(last_write(4, 0x1F) == 0x70);
	hrc6000_dmr_tx_abort(&eng);
	// A fixed filter: the chip deframes only that code again
	hrc6000_dmr_set_cc_filter(&eng, 5);
	for (int k = 0; k < 4; k++)
		ts_at(t += 30000);
	CHECK(last_write(4, 0x1F) == 0x50 && last_write(4, 0x41) == 0x50);
}

// A chip that deframes only the code in 0x1F (the HR_C5000): follow it by rewriting 0x1F (modem-hrc6000.md 5.4)
static void test_cc_follow(void)
{
	fresh_engine();
	hrc_chip_t c5 = *dev.chip;
	c5.cc_any_rx = false;
	const hrc_chip_t *c6 = dev.chip;
	dev.chip = &c5;
	uint32_t t = 9500000;
	ts_at(t);
	CHECK(last_write(4, 0x41) == 0x50);
	report_at(t + 4000, 0x32, 0x20, 0x00);	// CC 2 heard twice within 200 ms
	t += 30000;
	ts_at(t);
	report_at(t + 4000, 0x32, 0x20, 0x00);
	CHECK(last_write(4, 0x1F) == 0x20);
	uint32_t restarts = eng.st.rx_restarts;
	ts_at(t += 30000);			// the receiver restarts at the next tick, no busy wait in the ISR
	CHECK(eng.st.rx_restarts == restarts + 1);

	const dmr_config_t cfg = { .cc = 5 };
	hrc6000_dmr_configure(&eng, &cfg);
	CHECK(eng.cc_filter == -1 && eng.cc_cur == 2);
	CHECK(last_write(4, 0x1F) == 0x20);
	hrc6000_dmr_set_cc_filter(&eng, 2);
	hrc6000_dmr_set_cc_filter(&eng, -1);
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	ts_at(t += 30000);
	CHECK(last_write(4, 0x1F) == 0x50);
	hrc6000_dmr_set_cc_filter(&eng, 7);
	CHECK(last_write(4, 0x1F) == 0x50);
	// A reconfigure during TX leaves 0x1F to the transmission too; the receiver restarts on the new code after it
	const dmr_config_t cfg9 = { .cc = 9 };
	hrc6000_dmr_configure(&eng, &cfg9);
	CHECK(last_write(4, 0x1F) == 0x50 && eng.cc_cur == 9);
	restarts = eng.st.rx_restarts;
	hrc6000_dmr_tx_abort(&eng);
	for (int i = 0; i < 4; i++)
		ts_at(t += 30000);
	CHECK(last_write(4, 0x1F) == 0x90 && eng.st.rx_restarts > restarts);
	// Digital monitor off during our transmission, with the channel's code the one heard (cc_cur) but 0x1F's receive
	// code another: 0x1F frames our bursts in the channel's code, and the receiver still listens on the old one, so
	// the filter is a new code. The receiver restarts once the transmission ends (before, nothing restarted)
	hrc6000_dmr_set_cc_filter(&eng, -1);
	const dmr_config_t cfg5 = { .cc = 5 };
	hrc6000_dmr_configure(&eng, &cfg5);
	ts_at(t += 30000);
	CHECK(eng.cc_reg == 9);
	eng.cc_cur = 5;			// a call in code 5 heard (digital monitor)
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	ts_at(t += 30000);
	CHECK(last_write(4, 0x1F) == 0x50 && eng.cc_reg == 9);
	hrc6000_dmr_set_cc_filter(&eng, 5);
	CHECK(eng.restart_pending);
	restarts = eng.st.rx_restarts;
	hrc6000_dmr_tx_abort(&eng);
	for (int i = 0; i < 4; i++)
		ts_at(t += 30000);
	CHECK(eng.cc_reg == 5 && eng.st.rx_restarts > restarts);

	// A fixed filter: written at once, never followed
	hrc6000_dmr_set_cc_filter(&eng, 5);
	CHECK(last_write(4, 0x1F) == 0x50);
	log_reset();
	for (int k = 0; k < 4; k++) {
		ts_at(t += 30000);
		report_at(t + 4000, 0x32, 0x20, 0x00);
	}
	CHECK(last_write(4, 0x1F) == -1);

	// The same filter again: no write, no restart (the call layer sets it on every slot change)
	restarts = eng.st.rx_restarts;
	hrc6000_dmr_set_cc_filter(&eng, 5);
	ts_at(t += 30000);
	ts_at(t += 30000);
	CHECK(last_write(4, 0x1F) == -1 && eng.st.rx_restarts == restarts);
	// Another one still restarts
	hrc6000_dmr_set_cc_filter(&eng, 6);
	ts_at(t += 30000);
	CHECK(last_write(4, 0x1F) == 0x60 && eng.st.rx_restarts == restarts + 1);
	dev.chip = c6;
}

// HIL (scan with digital monitor, an HR_C5000 radio): a call in a code other than 0x1F's raised no interrupt at all, so
// cc_follow never heard it and digital monitor played nothing, parked or scanning. 0x52 read at the ticks held the
// call's code in its slot and junk in the other: follow that (cc_tick_follow)
static void test_cc_tick_follow(void)
{
	fresh_engine();
	hrc_chip_t c5 = *dev.chip;
	c5.cc_any_rx = false;
	const hrc_chip_t *c6 = dev.chip;
	dev.chip = &c5;
	hrc6000_dmr_set_cc_filter(&eng, 14);	// 0x1F = 14, then digital monitor
	hrc6000_dmr_set_cc_filter(&eng, -1);
	uint32_t t = 9600000;
	rd[4][0x52] = 0xE0;		// 0x1F's own code (a steady other one is followed: a deaf receiver, issue 524, restarts)
	for (int k = 0; k < 8; k++) {	// past CC_TICK_QUIET since the restarts above
		ts_at(t += 30000);
	}
	CHECK(eng.cc_cur == 14);
	log_reset();
	uint32_t restarts = eng.st.rs_why[HRC6000_RS_CC], junk = 0x1234567u;
	int followed_at = -1;
	for (int k = 0; k < 12 && followed_at < 0; k++) {
		junk = junk * 1103515245u + 12345u;
		rd[4][0x52] = (k & 1) ? 0x20 : (uint8_t)((junk >> 16) & 0xF0u);	// CC 2 on odd ticks only
		ts_at(t += 30000);
		if (last_write(4, 0x1F) == 0x20) {
			followed_at = k;
		}
	}
	CHECK(followed_at >= 5 && followed_at <= 7 && eng.cc_cur == 2);
	ts_at(t += 30000);
	CHECK(eng.st.rs_why[HRC6000_RS_CC] == restarts + 1);

	// A call in 0x1F's code being taken: a steady other code in its empty slot is not followed
	log_reset();
	for (int k = 0; k < 12; k++) {
		ts_at(t += 30000);
		rd[4][0x52] = (k & 1) ? 0x20 : 0x90;
		if (k & 1) {
			report_at(t + 4000, 0x32, 0x20, 0x00);	// a voice burst of the call, taken
		}
	}
	CHECK(last_write(4, 0x1F) == -1 && eng.cc_cur == 2);

	// A chip that deframes any code never reads it at the ticks
	dev.chip = c6;
	fresh_engine();
	hrc6000_dmr_set_cc_filter(&eng, -1);
	log_reset();
	for (int k = 0; k < 12; k++) {
		rd[4][0x52] = 0x20;
		ts_at(t += 30000);
	}
	CHECK(last_write(4, 0x1F) == -1);
}

// Bench 2026-10-09: each voice burst was reported twice, in step, at two consecutive ticks (V twice the bursts sent)
static void test_rx_repeat_report(void)
{
	fresh_engine();
	uint32_t t = 9700000;
	for (int i = 0; i < 27; i++) {
		voice_rx[i] = (uint8_t)(0x30 + i);
	}
	for (int n = 0; n < 12; n++) {
		uint8_t r51 = (uint8_t)(((0x8 | (n % 6 + 1)) << 4) | 0x08 | (n % 6 == 0 ? 1 : 0));	// A with voice sync
		ts_at(t);
		report_at(t + 3000, r51, 0x20, 0x00);	// the burst
		t += 30000;
		ts_at(t);
		report_at(t + 3000, r51, 0x20, 0x00);	// the same status again one slot later
		t += 30000;
	}
	CHECK(eng.st.rx_voice == 12);
	CHECK(eng.st.rx_dup_repeat == 12);
	// Headers repeated the same way: 8 headers, each reported twice
	uint32_t h = eng.st.rx_lc_header;
	memcpy(&rd[2][0], (const uint8_t[]){ 0, 0, 0, 0, 0, 201, 0, 0, 7 }, 9);
	for (int n = 0; n < 8; n++) {
		ts_at(t);
		report_at(t + 3000, 0x12, 0x20, 0x00);
		t += 30000;
		ts_at(t);
		report_at(t + 3000, 0x12, 0x20, 0x00);
		t += 30000;
	}
	CHECK(eng.st.rx_lc_header == h + 8);
	CHECK(eng.st.by_class[0] == 20 && eng.st.by_class[1] == 4 && eng.st.by_class[2] == 16);
	CHECK(eng.st.by_type[0x9] == 4 && eng.st.by_type[0x1] == 16);
	CHECK(eng.st.dt_hist[2] == 40);	// all 3 ms after the tick
}

// A base station carrier idle on both slots: every slot an idle burst with the same bits. Each is delivered (a hang's
// idles keep a trunked call), while a BS sync CSBK reported again one slot later is still a repeat
static void test_rx_bs_idles(void)
{
	fresh_engine();
	dmr_config_t cfg = { .own_id = 9990001, .cc = 1, .access = DMR_ACCESS_POLITE_CC, .repeater = true };
	hrc6000_dmr_configure(&eng, &cfg);
	uint32_t t = 9800000;
	uint32_t idle0 = eng.st.rx_idle;
	for (int k = 0; k < 20; k++) {
		uint8_t tc = (uint8_t)(((eng.tick + 1u) & 1u) ? 0x04 : 0x00);
		rd[4][0x52] = tc;
		ts_at(t);
		report_at(t + 4000, 0x92, (uint8_t)(0x10 | tc), 0x01);	// idle (type 9, class 2), CC 1, BS sync
		t += 30000;
	}
	CHECK(eng.st.rx_idle == idle0 + 20);
	uint32_t c0 = eng.st.rx_csbk, d0 = eng.st.rx_dup_repeat;
	for (int k = 0; k < 2; k++) {
		uint8_t tc = (uint8_t)(((eng.tick + 1u) & 1u) ? 0x04 : 0x00);
		rd[4][0x52] = tc;
		ts_at(t);
		report_at(t + 3000, 0x32, (uint8_t)(0x10 | tc), 0x01);	// the same CSBK twice
		t += 30000;
	}
	CHECK(eng.st.rx_csbk == c0 + 1 && eng.st.rx_dup_repeat == d0 + 1);
}

// A direct mode call framed with BS sync (a simplex hotspot's, issue 910): one burst every other slot, no CACH, so
// 0x52's TC bit at the interrupts is junk. The bursts carry no slot number: a TC label that flipped mid-call dropped
// the rest of the call as the other slot's. A base station on both slots (consecutive BS bursts) still numbers them
static void test_rx_bs_direct_call(void)
{
	fresh_engine();
	dmr_config_t cfg = { .own_id = 1, .cc = 2, .access = DMR_ACCESS_POLITE_CC, .repeater = false };
	hrc6000_dmr_configure(&eng, &cfg);
	drain();
	nev = 0;
	uint32_t t = 14000000, junk = 4321;
	uint8_t seq[3 + 96 + 3];
	int n = 0;
	for (int i = 0; i < 3; i++) {
		seq[n++] = 0x12;
	}
	for (int sf = 0; sf < 16; sf++) {
		seq[n++] = 0x91;
		for (int k = 1; k < 6; k++) {
			seq[n++] = (uint8_t)((((sf + k) & 1 ? 0x8 : 0x0) | (k + 1)) << 4);
		}
	}
	for (int i = 0; i < 3; i++) {
		seq[n++] = 0x22;
	}
	memcpy(&rd[2][0], (const uint8_t[]){ 0, 0, 0, 0, 0, 201, 0, 0, 7 }, 9);
	for (int i = 0; i < n; i++) {
		for (int half = 0; half < 2; half++) {
			junk = junk * 1103515245u + 12345u;
			rd[4][0x52] = (uint8_t)(0x20 | ((junk >> 16) & 0x04));
			ts_at(t);
			uint8_t tc = (uint8_t)((junk >> 20) & 0x04);
			if (half == 0) {
				report_at(t + 3500, seq[i], (uint8_t)(0x20 | tc), 0xF1);
			} else {
				report_at(t + 3500, (uint8_t)(seq[i] & 0x70), (uint8_t)(0x20 | tc), 0xF0);
			}
			t += 30000;
		}
		drain();
	}
	int voices = 0, numbered = 0;
	for (int i = 0; i < nev; i++) {
		if (evs[i].kind == DMR_EV_BURST_RX && bursts[i].sync == DMR_SYNC_BS) {
			voices += bursts[i].kind == DMR_BURST_VOICE;
			numbered += bursts[i].ts != 0;
		}
	}
	if (!(voices == 96 && numbered == 0)) {
		printf("bs direct: voices %d numbered %d\n", voices, numbered);
	}
	CHECK(voices == 96);
	CHECK(numbered == 0);

	// A reply in step with that sender (the call stack keys DMO aligned within DMR_CALL_ALIGN_MS, on the channel's
	// slot 1): the slot heard is the one to key in, as for MS sync, not a wait for a TC that never comes (refused)
	{
		dmr_tx_burst_t h = mk(DMR_BURST_VOICE_LC_HEADER, 0, false);
		int r50, r41, sent = -1;
		pending_burst = false;
		CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_IMPOLITE));
		hrc6000_dmr_tx_queue(&eng, &h);
		hrc6000_dmr_tx_end(&eng);
		for (int k = 0; k < 60 && sent < 0; k++) {
			tx_tick(t += 30000, &r50, &r41);
			if (r41 == 0x80) {
				sent = k;
			}
			drain();
		}
		CHECK(sent >= 0 && sent < 4);
		CHECK(count_ev(DMR_EV_TX_REJECTED) == 0 && eng.st.rs_why[HRC6000_RS_ALIGN] == 0);
		for (int k = 0; k < 6; k++) {
			tx_tick(t += 30000, &r50, &r41);
			drain();
		}
		CHECK(!hrc6000_dmr_is_transmitting(&eng));
	}

	// A simplex host's stream: idle bursts with BS data sync, then the call with MS sync, one burst every other slot.
	// The idles must not let 0x52's junk number the call's bursts (a label change mid-call drops the rest of it)
	fresh_engine();
	hrc6000_dmr_configure(&eng, &cfg);
	drain();
	nev = 0;
	for (int i = 0; i < 6 + n; i++) {
		for (int half = 0; half < 2; half++) {
			junk = junk * 1103515245u + 12345u;
			rd[4][0x52] = (uint8_t)(0x20 | ((junk >> 16) & 0x04));
			ts_at(t);
			uint8_t tc = (uint8_t)((junk >> 20) & 0x04);
			if (half == 1) {
				report_at(t + 3500, 0x00, (uint8_t)(0x20 | tc), 0xF0);
			} else if (i < 6) {
				report_at(t + 3500, 0x92, (uint8_t)(0x20 | tc), 0xF1);	// idle, BS data sync
			} else {
				report_at(t + 3500, seq[i - 6], (uint8_t)(0x20 | tc), 0xF0);
			}
			t += 30000;
		}
		drain();
	}
	int ms_voices = 0, changes = 0;
	int8_t first_ts = -1;
	for (int i = 0; i < nev; i++) {
		if (evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE) {
			if (first_ts < 0) {
				first_ts = bursts[i].ts;
			}
			changes += bursts[i].ts != first_ts;
			ms_voices++;
		}
	}
	if (!(ms_voices == 96 && changes == 0)) {
		printf("bs idles then ms call: voices %d label changes %d\n", ms_voices, changes);
	}
	CHECK(ms_voices == 96 && changes == 0);

	// The same stream with each idle reported again in the next (empty) slot, as the chip repeats a status report: a
	// repeated BS idle is delivered (dedup exempts them), so it comes in the slot after its own. Two BS bursts in a row
	// with the same TC are one burst seen twice, not a CACH: the call's bursts must keep one label
	fresh_engine();
	hrc6000_dmr_configure(&eng, &cfg);
	drain();
	nev = 0;
	for (int i = 0; i < 6 + n; i++) {
		uint8_t tc = 0;
		for (int half = 0; half < 2; half++) {
			junk = junk * 1103515245u + 12345u;
			rd[4][0x52] = (uint8_t)(0x20 | ((junk >> 16) & 0x04));
			ts_at(t);
			if (half == 0) {
				tc = (uint8_t)((junk >> 20) & 0x04);
			}
			if (i < 6) {
				report_at(t + 3500, 0x92, (uint8_t)(0x20 | tc), 0xF1);	// idle, BS data sync; again in the next slot
			} else if (half == 1) {
				report_at(t + 3500, 0x00, (uint8_t)(0x20 | tc), 0xF0);
			} else {
				report_at(t + 3500, seq[i - 6], (uint8_t)(0x20 | tc), 0xF0);
			}
			t += 30000;
		}
		drain();
	}
	ms_voices = 0;
	changes = 0;
	first_ts = -1;
	for (int i = 0; i < nev; i++) {
		if (evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE) {
			if (first_ts < 0) {
				first_ts = bursts[i].ts;
			}
			changes += bursts[i].ts != first_ts;
			ms_voices++;
		}
	}
	if (!(ms_voices == 96 && changes == 0 && eng.clock.run < SLOT_CLOCK_LOCK)) {
		printf("repeated bs idles then ms call: voices %d label changes %d run %d\n", ms_voices, changes,
		       eng.clock.run);
	}
	CHECK(ms_voices == 96 && changes == 0 && eng.clock.run < SLOT_CLOCK_LOCK);

	// The same simplex channel hearing a base station on both slots: its idles carry the CACH, so they are numbered
	fresh_engine();
	hrc6000_dmr_configure(&eng, &cfg);
	drain();
	nev = 0;
	for (int k = 0; k < 20; k++) {
		uint8_t tc2 = (uint8_t)(((eng.tick + 1u) & 1u) ? 0x04 : 0x00);
		rd[4][0x52] = (uint8_t)(0x20 | tc2);
		ts_at(t);
		report_at(t + 4000, 0x92, (uint8_t)(0x20 | tc2), 0x01);	// idle, CC 2, BS sync
		t += 30000;
		drain();
	}
	const dmr_burst_t *b = last_burst();
	CHECK(b != NULL && b->sync == DMR_SYNC_BS && b->ts != 0);
	CHECK(eng.direct_ts == 0);	// ... and the number a direct call gave the slot is gone
}

// The quiet-period restart happens once, not every 20 ticks (each one drops the sync)
static void test_idle_restart_once(void)
{
	fresh_engine();
	uint32_t t = 9900000;
	for (int k = 0; k < 100; k++) {
		ts_at(t += 30000);
	}
	CHECK(eng.st.rs_why[HRC6000_RS_IDLE] == 1);
	report_at(t + 3000, 0x12, 0x20, 0x00);	// something heard, then quiet again: one "lost" restart, no idle one
	for (int k = 0; k < 100; k++) {
		ts_at(t += 30000);
	}
	CHECK(eng.st.rs_why[HRC6000_RS_LOST] == 1 && eng.st.rs_why[HRC6000_RS_IDLE] == 1);
	// A requested restart (a new channel) starts a new quiet period: a chip that then hears nothing gets its one
	// restart again, never more
	hrc6000_dmr_rx_restart(&eng);
	for (int k = 0; k < 100; k++) {
		ts_at(t += 30000);
	}
	CHECK(eng.st.rs_why[HRC6000_RS_IDLE] == 2);
	// Any restart starts one, here the color code follow's (no burst taken before it, as with an aligned start's or
	// a transmission end's): a chip without any-CC deframing, digital monitor on, a steady code read at the ticks
	hrc_chip_t c5 = *dev.chip;
	c5.cc_any_rx = false;
	const hrc_chip_t *c6 = dev.chip;
	dev.chip = &c5;
	hrc6000_dmr_set_cc_filter(&eng, -1);
	rd[4][0x52] = 0x50;
	for (int k = 0; k < 12; k++) {
		ts_at(t += 30000);
	}
	rd[4][0x52] = 0;
	dev.chip = c6;
	CHECK(eng.st.rs_why[HRC6000_RS_CC] == 1 && eng.cc_cur == 5);
	for (int k = 0; k < 100; k++) {
		ts_at(t += 30000);
	}
	CHECK(eng.st.rs_why[HRC6000_RS_IDLE] == 3);
}

// A requested restart pending keeps its reason when the engine's own rules ask in the same slot: a color code filter
// set, then the out-of-step rule's second report before the timeslot interrupt that makes the restart
static void test_restart_reason_kept(void)
{
	fresh_engine();
	uint32_t t = 9900000;
	ts_at(t);
	report_at(t + 27000, 0x32, 0x20, 0x00);
	ts_at(t += 30000);
	uint32_t cmd = eng.st.rs_why[HRC6000_RS_CMD];
	hrc6000_dmr_set_cc_filter(&eng, 5);
	report_at(t + 27000, 0x32, 0x20, 0x00);
	CHECK(eng.restart_pending && eng.restart_why == HRC6000_RS_CMD);
	ts_at(t += 30000);
	CHECK(eng.st.rs_why[HRC6000_RS_CMD] == cmd + 1 && eng.st.rs_why[HRC6000_RS_OOS] == 0 && !eng.idle_restarted);
}

// The idle restart against what the radio core restarts for: scan steps shorter than the quiet period never get one,
// a stop on a sender the chip reports but nothing is taken from yet (a probe) gets none while it reports, and a Tier
// III wake that hears its control channel gets none (only the lost one when the channel goes quiet)
static void test_idle_restart_scan_wake(void)
{
	fresh_engine();
	uint32_t t = 9900000;
	for (int step = 0; step < 10; step++) {		// 120 ms dwells
		hrc6000_dmr_rx_restart(&eng);
		for (int k = 0; k < 4; k++) {
			ts_at(t += 30000);
		}
	}
	CHECK(eng.st.rs_why[HRC6000_RS_IDLE] == 0);
	hrc6000_dmr_rx_restart(&eng);			// a 700 ms probe: reverse channel reports only, nothing taken
	for (int k = 0; k < 24; k++) {
		ts_at(t += 30000);
		report_at(t + 3000, 0x03, 0x20, 0x00);
	}
	CHECK(!eng.rx_any && eng.st.rs_why[HRC6000_RS_IDLE] == 0);
	for (int k = 0; k < 40; k++) {			// ... junk reports go on (a chip on junk timing): one restart, by 1.2 s
		ts_at(t += 30000);
		report_at(t + 3000, 0x03, 0x20, 0x00);
	}
	CHECK(eng.st.rs_why[HRC6000_RS_IDLE] == 1);
	for (int k = 0; k < 60; k++) {			// ... the sender gone: none more
		ts_at(t += 30000);
	}
	CHECK(eng.st.rs_why[HRC6000_RS_IDLE] == 1);
	hrc6000_dmr_rx_restart(&eng);			// a wake: the control channel's bursts from the eighth slot on
	for (int k = 0; k < 8; k++) {
		ts_at(t += 30000);
	}
	for (int k = 0; k < 60; k++) {
		ts_at(t += 30000);
		report_at(t + 3000, 0x32, 0x20, 0x00);
	}
	CHECK(eng.rx_any && eng.st.rs_why[HRC6000_RS_IDLE] == 1);
	uint32_t lost = eng.st.rs_why[HRC6000_RS_LOST];
	for (int k = 0; k < 100; k++) {
		ts_at(t += 30000);
	}
	CHECK(eng.st.rs_why[HRC6000_RS_LOST] == lost + 1 && eng.st.rs_why[HRC6000_RS_IDLE] == 1);
}

// Bench 2026-10-10, as the radio saw it: one MS sync call (8 headers, 16 superframes, 3 terminators), a report at
// every tick, class 2 only for headers / terminators, class 1 for voice A, class 0 for B-F with the number's bit 7
// set or clear, the empty slot repeating the last number (bit 7 clear), and the last status (0x60) repeated after the
// call. Before the fix this gave C39 D59 and voice lost. Every voice burst carries the voice read at its own report
static void test_rx_bench_call(void)
{
	fresh_engine();
	dmr_config_t cfg = { .own_id = 1, .cc = 2, .access = DMR_ACCESS_POLITE_CC, .repeater = false };
	hrc6000_dmr_configure(&eng, &cfg);
	drain();
	nev = 0;
	uint32_t t = 12000000;
	uint8_t last51 = 0x00;
	int burst_no = 0;
	// the call's bursts, in order: r51 per burst
	uint8_t seq[8 + 96 + 3];
	int n = 0;
	for (int i = 0; i < 8; i++) {
		seq[n++] = 0x12;
	}
	for (int sf = 0; sf < 16; sf++) {
		seq[n++] = 0x91;	// A: voice sync
		for (int k = 1; k < 6; k++) {
			bool bit7 = ((sf + k) & 1) != 0;
			seq[n++] = (uint8_t)(((bit7 ? 0x8 : 0x0) | (k + 1)) << 4);
		}
	}
	for (int i = 0; i < 3; i++) {
		seq[n++] = 0x22;
	}
	memcpy(&rd[2][0], (const uint8_t[]){ 0, 0, 0, 0, 0, 201, 0, 0, 7 }, 9);
	for (int i = 0; i < n; i++) {
		ts_at(t);	// the burst's slot ended: its report (burst A: no CC on air, 0x52 holds junk)
		memset(voice_rx, i, sizeof(voice_rx));	// this burst's own voice; the empty slot reads it again (stale)
		report_at(t + 3500, seq[i], (seq[i] & 3u) == 1u ? 0x50 : 0x20, 0xF0);
		last51 = seq[i];
		burst_no++;
		t += 30000;
		ts_at(t);	// the empty slot: the last number again, bit 7 clear, no sync
		report_at(t + 3500, (uint8_t)(last51 & 0x70), 0x20, 0xF0);
		t += 30000;
		drain();	// the board's task keeps up
	}
	for (int i = 0; i < 20; i++) {	// after the call: the last status repeated
		ts_at(t);
		report_at(t + 3500, 0x60, 0x50, 0xF1);
		t += 30000;
		drain();
	}
	for (int i = 0; i < 40; i++) {	// then a few lone voice sync reports (noise), never delivered
		ts_at(t);
		if (i % 8 == 0) {
			report_at(t + 3500, 0x91, 0x20, 0xF0);
		}
		t += 30000;
		drain();
	}
	int voices = 0, expect = 0, own_voice = 0;
	bool in_order = true;
	uint32_t last_arg = 0;
	for (int i = 0; i < nev; i++) {
		if (evs[i].kind == DMR_EV_BURST_RX && bursts[i].kind == DMR_BURST_VOICE) {
			// The voice read for this burst's report, not a later or stale one: burst A, held back until its B, too.
			// The voice bursts are seq[8..103]
			own_voice += bursts[i].len == 27 && bursts[i].payload[0] == 8 + voices && bursts[i].payload[26] == 8 + voices;
			if (bursts[i].voice_index != expect || bursts[i].cc != 2) {
				in_order = false;
			}
			if (voices > 0 && evs[i].arg != last_arg + 2) {
				in_order = false;	// one frame (two slots) apart by the engine's slot counter
			}
			last_arg = evs[i].arg;
			expect = (expect + 1) % 6;
			voices++;
		}
	}
	if (!(voices == 96 && in_order)) {
		printf("voices %d in_order %d nc %u st %u dup %u sf %u sj %u\n", voices, in_order, eng.st.rx_no_call,
		       eng.st.rx_stale, eng.st.rx_dup, eng.st.rx_seq_fill, eng.st.rx_seq_jump);
	}
	CHECK(voices == 96 && in_order);
	CHECK(own_voice == 96);		// a modem that hands over stale voice plays silence with every counter clean
	CHECK(eng.st.rx_voice == 96);
	CHECK(eng.st.rx_lc_header == 8 && eng.st.rx_terminator == 3);
	CHECK(eng.st.rx_csbk == 0 && eng.st.rx_data == 0 && eng.st.rx_idle == 0);
	CHECK(eng.st.last_cc == 2 && eng.st.last_sync == DMR_SYNC_MS);	// from the last burst taken, not the junk after
	CHECK(eng.st.rx_no_call + eng.st.rx_stale + eng.st.rx_dup >= 107);
	if (!(eng.st.rx_a_cc == 16 && eng.st.rx_lone == 5)) printf("acc %u lone %u\n", eng.st.rx_a_cc, eng.st.rx_lone);
	CHECK(eng.st.rx_a_cc == 16 && eng.st.rx_lone == 5);
	(void)burst_no;
}

// A burst whose report never came: the next one keeps its own number, no shift
static void test_rx_missed_burst(void)
{
	fresh_engine();
	uint32_t t = 14000000;
	static const uint8_t r51s[] = { 0x91, 0xA0, 0xB0, /* D missed */ 0xD0, 0x60 };
	static const uint8_t want[] = { 0, 1, 2, 4, 5 };
	for (unsigned i = 0; i < sizeof(r51s); i++) {
		ts_at(t);
		report_at(t + 3500, r51s[i], 0x20, 0x00);
		t += 60000;
		ts_at(t - 30000);
		if (i == 2) {	// D's slot: nothing reported at its tick
			ts_at(t);
			t += 60000;
			ts_at(t - 30000);
		}
	}
	drain();
	int k = 0;
	bool ok = true;
	for (int i = 0; i < nev; i++) {
		if (evs[i].kind == DMR_EV_BURST_RX) {
			ok &= k < 5 && bursts[i].voice_index == want[k];
			k++;
		}
	}
	CHECK(k == 5 && ok);
	CHECK(eng.st.rx_seq_jump == 1);
}

// Feeds the reports a frame apart (each burst with its own voice unless same_voice[i]); fills got with the voice
// numbers delivered and returns how many
// cc: the receive filter (-1: any color code, as fresh_engine leaves it)
static int feed_numbers_cc(const uint8_t *r51s, const bool *same_voice, int n, uint8_t *got, int8_t cc)
{
	fresh_engine();
	if (cc >= 0) {
		hrc6000_dmr_set_cc_filter(&eng, cc);
	}
	uint32_t t = 14000000;
	for (int i = 0; i < n; i++) {
		ts_at(t);
		if (!same_voice[i]) {
			memset(voice_rx, 0x40 + i, sizeof(voice_rx));
		}
		report_at(t + 3500, r51s[i], 0x20, 0x00);
		t += 60000;
		ts_at(t - 30000);
	}
	drain();
	int k = 0;
	for (int i = 0; i < nev; i++) {
		if (evs[i].kind == DMR_EV_BURST_RX && k < 8) {
			got[k++] = bursts[i].voice_index;
		}
	}
	return k;
}

static int feed_numbers(const uint8_t *r51s, const bool *same_voice, int n, uint8_t *got)
{
	return feed_numbers_cc(r51s, same_voice, n, got, -1);
}

// The next A after a complete superframe can carry fresh voice with the preceding F's class-0 status.
static void test_rx_a_after_f(void)
{
	static const uint8_t reports[] = { 0x91, 0xA0, 0xB0, 0xC0, 0xD0, 0xE0, 0xE0, 0xA0 };
	static const bool fresh[8] = { false };
	static const bool stale[8] = { [6] = true };
	uint8_t got[8];
	int n = feed_numbers(reports, fresh, 8, got);
	CHECK(n == 8 && memcmp(got, (const uint8_t[]){ 0, 1, 2, 3, 4, 5, 0, 1 }, 8) == 0);
	n = feed_numbers(reports, stale, 8, got);
	CHECK(n == 7 && memcmp(got, (const uint8_t[]){ 0, 1, 2, 3, 4, 5, 1 }, 7) == 0);
}

// A report with another burst's number, no frame missed (bench: A B F C E F and C D F A): numbered by the frames
// counted, nothing lost, and a burst whose number repeats the last one's is taken when its voice is new
static void test_rx_wrong_number(void)
{
	static const bool fresh[6] = { false };
	uint8_t got[8];
	static const uint8_t lag[] = { 0x91, 0xA0, 0xE0, 0xB0, 0xD0, 0xE0 };	// A B "F" "C" E F
	int k = feed_numbers(lag, fresh, 6, got);
	CHECK(k == 6 && memcmp(got, (const uint8_t[]){ 0, 1, 2, 3, 4, 5 }, 6) == 0);
	CHECK(eng.st.rx_seq_fix == 2 && eng.st.rx_seq_jump == 0 && eng.st.rx_stale == 0);

	static const uint8_t early[] = { 0x91, 0xA0, 0xB0, 0xC0, 0xE0, 0xE0 };	// A B C D "F" F
	k = feed_numbers(early, fresh, 6, got);
	CHECK(k == 6 && memcmp(got, (const uint8_t[]){ 0, 1, 2, 3, 4, 5 }, 6) == 0);
	CHECK(eng.st.rx_seq_fix == 1 && eng.st.rx_stale == 0);

	// The same number and the same voice: a stale report, dropped
	static const bool again[5] = { false, false, false, true, false };
	static const uint8_t stale[] = { 0x91, 0xA0, 0xB0, 0xB0, 0xD0 };	// A B C C(stale) E
	k = feed_numbers(stale, again, 5, got);
	CHECK(k == 4 && memcmp(got, (const uint8_t[]){ 0, 1, 2, 4 }, 4) == 0);
	CHECK(eng.st.rx_stale == 1 && eng.st.rx_seq_jump == 1 && eng.st.rx_seq_fix == 0);
}

// Late entry on a call in a color code other than 0x1F's, with any color code deframed (0x41 bit 3): the chip keeps
// the voice number of the last call it decoded in full (here F) in every class 0 report. The report one frame after a
// lone A is its B whatever its number, and the superframe is numbered by the frames counted. With a filter on, the
// number must say B: a lone voice sync followed by a stale report is noise
static void test_rx_late_entry_stale_number(void)
{
	static const bool fresh[6] = { false };
	static const uint8_t stale_f[] = { 0x91, 0xE0, 0xE0, 0xE0, 0xE0, 0xE0 };	// A, then "F" five times
	uint8_t got[8];
	int k = feed_numbers(stale_f, fresh, 6, got);
	CHECK(k == 6 && memcmp(got, (const uint8_t[]){ 0, 1, 2, 3, 4, 5 }, 6) == 0);
	CHECK(eng.st.rx_lone == 0 && eng.st.rx_no_call == 0);

	k = feed_numbers_cc(stale_f, fresh, 6, got, 2);
	CHECK(k == 0 && eng.st.rx_lone == 1 && eng.st.rx_no_call == 5);
	// A stale repeat with A's own voice is no B, any color code or not
	static const bool repeat[2] = { false, true };
	k = feed_numbers(stale_f, repeat, 2, got);
	CHECK(k == 0 && eng.st.rx_no_call == 1);
}

// Voice of our color code in no call the engine joined is reported as activity once its numbers follow each other on
// a slot phase: never for one lone report, unnumbered status, a stale repeat of a number, or with no color code
// filter (any code deframed). The voice port plays no part: a chip may not refresh it for a call it hasn't joined
static int voice_seen_events(const uint8_t *r51s, const bool *same_voice, int n, int8_t cc)
{
	uint8_t got[8];
	(void)feed_numbers_cc(r51s, same_voice, n, got, cc);
	return count_ev(DMR_EV_ACTIVITY);
}

static void test_rx_voice_seen(void)
{
	static const bool fresh[3] = { false };
	static const bool stale[3] = { false, true, true };
	static const uint8_t lone_d[] = { 0xC0 };			// D, nothing before it
	static const uint8_t lone_a[] = { 0x91 };			// A, held for B
	static const uint8_t status[] = { 0x00, 0x80, 0x70 };		// no burst number
	static const uint8_t d_again[] = { 0xC0, 0xC0, 0xC0 };
	static const uint8_t d_e_f[] = { 0xC0, 0xD0, 0xE0 };
	static const uint8_t f_a[] = { 0xE0, 0x91 };
	static const uint8_t d_f[] = { 0xC0, 0xE0 };			// a number skipped
	CHECK(voice_seen_events(lone_d, fresh, 1, 2) == 0 && count_ev(DMR_EV_BURST_RX) == 0);
	CHECK(voice_seen_events(lone_a, fresh, 1, 2) == 0 && count_ev(DMR_EV_BURST_RX) == 0);
	CHECK(voice_seen_events(status, fresh, 3, 2) == 0);
	CHECK(voice_seen_events(d_again, fresh, 3, 2) == 0);
	CHECK(voice_seen_events(d_e_f, fresh, 3, 2) == 2 && count_ev(DMR_EV_BURST_RX) == 0);
	CHECK(voice_seen_events(d_e_f, stale, 3, 2) == 2);	// the port unchanged: the numbers still count
	CHECK(voice_seen_events(f_a, fresh, 2, 2) == 1);
	CHECK(voice_seen_events(d_f, fresh, 2, 2) == 0);
	CHECK(voice_seen_events(d_e_f, fresh, 3, -1) == 0);
	// A call it joins is delivered as bursts, not as activity
	static const uint8_t call[] = { 0x91, 0xA0, 0xB0 };
	CHECK(voice_seen_events(call, fresh, 3, 2) == 0 && count_ev(DMR_EV_BURST_RX) == 3);

	// A numbered report late in its slot (one at a retune) starts no sequence
	fresh_engine();
	hrc6000_dmr_set_cc_filter(&eng, 2);
	for (uint32_t t = 14000000; t <= 14300000; t += 30000) {
		ts_at(t);
	}
	report_at(14322000, 0xC0, 0x20, 0x00);	// D at 22 ms
	ts_at(14330000);
	ts_at(14360000);
	report_at(14363500, 0xD0, 0x20, 0x00);	// E in step
	drain();
	CHECK(count_ev(DMR_EV_ACTIVITY) == 0);
	ts_at(14390000);
	ts_at(14420000);
	report_at(14423500, 0xE0, 0x20, 0x00);	// F in step: activity
	drain();
	CHECK(count_ev(DMR_EV_ACTIVITY) == 1);

	// A restart (a retune) between two numbers that follow: the one before is another channel's
	fresh_engine();
	hrc6000_dmr_set_cc_filter(&eng, 2);
	for (uint32_t t = 14000000; t <= 14300000; t += 30000) {
		ts_at(t);
	}
	report_at(14303500, 0xC0, 0x20, 0x00);	// D in step
	hrc6000_dmr_rx_restart(&eng);
	ts_at(14330000);
	ts_at(14360000);
	report_at(14363500, 0xD0, 0x20, 0x00);	// E in step, after the restart
	drain();
	CHECK(count_ev(DMR_EV_ACTIVITY) == 0);

	// Restarts close together don't keep a voice that ended counting as a recent one
	fresh_engine();
	hrc6000_dmr_set_cc_filter(&eng, 2);
	uint32_t at = 14000000;
	ts_at(at);
	for (int n = 0; n < 2; n++) {
		report_at(at + 3500, (uint8_t)(0xC0 + (n << 4)), 0x20, 0x00);	// D, E
		ts_at(at += 30000);
		ts_at(at += 30000);
	}
	CHECK(eng.seq_moves[0] || eng.seq_moves[1]);
	for (int n = 0; n < 40; n++) {
		if (n % 5 == 0) {
			hrc6000_dmr_rx_restart(&eng);
		}
		ts_at(at += 30000);
	}
	for (int i = 0; i < 2; i++) {
		CHECK(!eng.seq_moves[i] || eng.tick - eng.seq_tick[i] > 13);
	}

	// A late entry report: activity only from a chip without voice reports (hrc5000Test), these have them
	fresh_engine();
	hrc6000_dmr_set_cc_filter(&eng, 2);
	ts_at(14000000);
	t_us = 14004000;
	rd[4][0x82] = 0x10;
	rd[4][0x51] = 0x00;
	rd[4][0x52] = 0x20;
	hrc6000_dmr_isr_sys(&eng);
	rd[4][0x82] = 0;
	drain();
	CHECK(count_ev(DMR_EV_ACTIVITY) == 0);
}

// The system line falling again with the next tick: the last slot's report read again, its type nibble cleared and
// the same 0x52. It is no report of the new slot, whose own report comes later in the slot and is taken
static void test_rx_echo(void)
{
	fresh_engine();
	for (uint32_t t = 14000000; t <= 14300000; t += 30000) {
		ts_at(t);
	}
	report_at(14310000, 0x92, 0x1F, 0x01);	// idle, in step
	ts_at(14330000);
	report_at(14331200, 0x02, 0x1F, 0x01);	// the echo
	report_at(14340000, 0x92, 0x1B, 0x01);	// this slot's idle
	drain();
	CHECK(eng.st.rx_echo == 1 && eng.st.rx_dup_slot == 0);
	CHECK(count_ev(DMR_EV_BURST_RX) == 2);
	for (int i = 0; i < nev; i++) {
		CHECK(evs[i].kind != DMR_EV_BURST_RX || bursts[i].kind == DMR_BURST_IDLE);
	}
	// Another 0x52 (the other slot's TC) is a report of its own
	ts_at(14360000);
	report_at(14361200, 0x02, 0x1F, 0x01);
	drain();
	CHECK(eng.st.rx_echo == 1);
}

static void test_halt(void)
{
	fresh_engine();
	CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_OWN, 0, DMR_ACCESS_IMPOLITE));
	hrc6000_dmr_halt(&eng);
	drain();
	CHECK(!eng.running && count_ev(DMR_EV_TX_DONE) == 1);
	uint32_t ticks = eng.st.ticks;
	ts_at(9000000);
	CHECK(eng.st.ticks == ticks);	// ISRs ignored when off
}

// A reply on a direct channel to a sender with BS sync (a simplex hotspot, a data message: the ACK comes up to
// DMR_CALL_DATA_ALIGN_MS after it): no CACH, so the clock has no number, and the start must go by the slot heard, with
// the sender long quiet too. A search for the repeater's slot lost it, and the start was refused 1.5 s later
static void test_bs_direct_reply_late(void)
{
	for (int quiet = 0; quiet <= 12; quiet++) {
		fresh_engine();
		dmr_config_t cfg = { .own_id = 1, .cc = 2, .access = DMR_ACCESS_POLITE_CC, .repeater = false };
		hrc6000_dmr_configure(&eng, &cfg);
		drain();
		nev = 0;
		uint32_t t = 14000000, junk = 4321;
		int own = 0;	// the parity of the sender's slots
		for (int i = 0; i < 2 * 8 + quiet; i++) {
			junk = junk * 1103515245u + 12345u;
			uint8_t r52 = (uint8_t)(0x20 | ((junk >> 16) & 0x04));
			rd[4][0x52] = r52;
			ts_at(t);
			if (i < 2 * 8 && (i & 1) == 0) {
				own = (int)(eng.tick & 1u);
				report_at(t + 4300, 0x72, r52, 0xF1);	// a rate 1/2 data block
			} else if (i >= 2 * 8) {
				report_at(t + 3500, 0x00, (uint8_t)(junk >> 24 & 0xF4), 0xF1);	// the chip's own, no burst
			}
			t += 30000;
			drain();
		}
		CHECK(count_ev(DMR_EV_BURST_RX) == 8 && eng.direct_ts != 0);
		dmr_tx_burst_t h = mk(DMR_BURST_VOICE_LC_HEADER, 0, false);
		int r50, r41, sent = -1, slot = -1;
		pending_burst = false;
		CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_IMPOLITE));
		hrc6000_dmr_tx_queue(&eng, &h);
		hrc6000_dmr_tx_end(&eng);
		for (int k = 0; k < 60 && sent < 0; k++) {
			tx_tick(t, &r50, &r41);
			t += 30000;
			if (r41 == 0x80) {
				sent = k;
				slot = (int)(eng.tick & 1u);	// the slot after this tick, as the reports are for the one before
			}
			drain();
		}
		if (sent < 0 || sent > 3 || count_ev(DMR_EV_TX_REJECTED) != 0 || slot != own) {
			printf("FAIL reply %d ms after a direct BS sender: sent %d, %d refusals, slot %d (the sender's %d)\n",
			       quiet * 30, sent, count_ev(DMR_EV_TX_REJECTED), slot, own);
			failures++;
		}
	}
}

// A direct channel on which a repeater was heard once, then a direct sender (MS sync): the sender's slot is TS1, whatever
// numbers the repeater had, and the reply goes out in it
static void test_direct_after_repeater(void)
{
	for (uint32_t odd = 0; odd < 2; odd++) {
		const dmr_config_t cfg = { .own_id = 1, .cc = 2, .access = DMR_ACCESS_POLITE_CC };
		fresh_engine();
		pending_burst = false;
		hrc6000_dmr_configure(&eng, &cfg);
		uint32_t t = 7000000, own = 9, sent = 9;
		for (int k = 0; k < 8; k++, t += 30000) {
			ts_at(t);
			report_at(t + 4300, 0x92, (eng.tick & 1u) ? 0x24 : 0x20, 0x01);
			drain();
		}
		for (uint32_t k = 0; k < 200 + odd; k++, t += 30000) {
			ts_at(t);
			hrc6000_dmr_poll(&eng);
			drain();
		}
		int ts = -9;
		for (int k = 0; k < 8; k++, t += 30000) {
			ts_at(t);
			if (k % 2 == 0) {
				own = eng.tick & 1u;
				report_at(t + 4300, 0x12, 0x20, 0x00);
			}
			dmr_event_t ev;
			dmr_burst_t b;
			while (hrc6000_dmr_pop(&eng, &ev, &b)) {
				ts = ev.kind == DMR_EV_BURST_RX ? ev.ts : ts;
			}
		}
		dmr_tx_burst_t h = mk(DMR_BURST_VOICE_LC_HEADER, 0, false);
		CHECK(hrc6000_dmr_tx_begin(&eng, DMR_TIMING_ALIGNED, 1, DMR_ACCESS_POLITE_CC));
		hrc6000_dmr_tx_queue(&eng, &h);
		for (int k = 0; k < 40 && sent > 1; k++, t += 30000) {
			int r50, r41;
			tx_tick(t, &r50, &r41);
			if (r41 == 0x80) {
				sent = eng.tick & 1u;	// the slot after this tick, as the reports are for the one before
			}
		}
		if (ts != 1 || sent != own) {
			printf("FAIL direct sender after a repeater, parity %u: TS%d, reply in slot %u (the sender's %u)\n",
			       (unsigned)odd, ts, (unsigned)sent, (unsigned)own);
			failures++;
		}
		hrc6000_dmr_tx_abort(&eng);
	}
}

int main(void)
{
	hrc6000_attach(&dev, &bus);
	test_chip_sequences();
	test_mic_gain();
	test_decode();
	test_rx();
	test_rx_stale_lc();
	test_rx_stale_lc_tap();
	test_rx_stale_lc_call_ended();
	test_rx_unsettled_reads();
	test_rx_scan_step();
	test_rx_tap_other_cc();
	test_resume_after_restart();
	test_idle_restart_keeps_new_lc();
	test_call_ended_alias_in_page2();
	test_out_of_step_resync();
	test_resync_between_headers();
	test_resync_in_voice(false);
	test_resync_in_voice(true);
	test_lc_after_resync();
	test_lc_after_resync_bad_cs();
	test_lc_after_resync_late_entry();
	test_lc_after_resync_late_entry_next();
	for (int miss = 0; miss < 5; miss++) {
		test_lc_after_resync_new_talker(0, miss);
		test_lc_after_resync_new_talker(5, miss);	// cut before the call has its LC again
		test_lc_after_resync_new_talker(6, miss);
	}
	test_header_as_type_0();
	test_type_0_in_voice();
	for (int kind = 0; kind < 6; kind++) {
		test_type_0_stale(kind);
	}
	test_type_0_old_header();
	test_lost_sync_restart();
	test_stale_after_header();
	test_blank_start_after_call();
	test_blank_start_after_terminator();
	test_repeat_after_terminator();
	for (int from = 0; from < 2; from++) {
		for (int term = 0; term < 2; term++) {
			for (int sync = 0; sync < 3; sync++) {
				test_late_entry_restart_other_tick(false, from, term, (uint8_t)sync);
				test_late_entry_restart_other_tick(true, from, term, (uint8_t)sync);
			}
		}
	}
	test_restart_turns_slots();
	for (int off = 2; off < 6; off++) {	// in step, the repeat check drops the second call's voice
		for (int rs = 40; rs < 64; rs++) {
			test_restart_both_slots(0, off, rs, true, 0, 0, true);
			test_restart_both_slots(1, off, rs, true, 0, 0, true);
			test_restart_both_slots(0, off, rs, false, 0, 0, true);
		}
	}
	for (int off = -7; off < 0; off++) {	// slot 2's call joined in its voice, slot 1's header at tick 11
		for (int rs = 11; -off % 6 % 5 != 0 && rs < 26; rs++) {
			test_restart_both_slots(0, off, rs, false, 0, 0, false);
			for (int next = 1; next < 7; next++) {
				if ((1 + next - off) % 6 % 5 != 0) {
					test_restart_both_slots(0, off, rs, false, 1, next, false);
				}
			}
		}
	}
	for (int off = 0; off < 6; off++) {
		for (int rs = 52; rs < 66; rs++) {	// the terminator is at tick 54
			for (int next = 1; next < 7; next++) {
				if ((21 + next - off) % 6 % 5 != 0) {	// not in step
					test_restart_both_slots(0, off, rs, true, 21, next, true);
					test_restart_both_slots(1, off, rs, true, 21, next, true);
					test_restart_both_slots(0, off, rs, true, 21, next, false);
					test_restart_both_slots(1, off, rs, true, 21, next, false);
				}
			}
		}
	}
	for (int start = 3; start < 20; start++) {
		for (int next = 9; next < 25; next++) {
			if ((next - start) % 6 != 0) {	// superframes in step: the repeat check drops the second call's voice
				test_other_slot_lc_in_look(start, next, 0, 0, false);
				test_other_slot_lc_in_look(start, next, 0, 0, true);
			}
		}
		for (int rs = start; start % 6 != 1 && rs < start + 12; rs++) {
			for (int lost = rs; lost < rs + 6; lost++) {
				test_other_slot_lc_in_look(start, 0, rs, lost, false);
				test_other_slot_lc_in_look(start, 0, rs, lost, true);
			}
			test_other_slot_lc_in_look(start, 0, rs, 0, false);
		}
	}

	test_old_number_expires();
	test_locked_stale_of_other();
	test_tx_voice_dmo();
	test_tx_burst_f();
	test_tx_listen();
	test_tx_listen_rc();
	test_tx_empty_slot();
	test_tx_fill();
	test_tx_crc_and_underrun();
	test_tx_end_hold();
	test_tx_end_hold_turns_slots((const uint8_t[9]){ 0, 0, 0x40, 0, 0, 9, 0x23, 0x45, 0x67 });
	test_tx_end_hold_turns_slots((const uint8_t[9]){ 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x6A });
	test_tx_aligned_rmo();
	test_tx_aligned_listen_holds_timing();
	test_tx_aligned_deaf();
	test_tx_both_slots_busy();
	test_rx_join_late_report();
	test_rx_hotspot_empty_slot();
	test_rx_direct_report_time();
	test_tx_aligned_out_of_step();
	test_tc_locked_one_in_two();
	test_locked_other_slot_silent();
	test_rx_repeater_stops();
	test_rx_call_off_time();
	test_rx_data_off_time();
	test_tx_off_time_kept();
	test_tx_hotspot_off_time();
	test_rx_other_cc();
	test_rx_bs_direct_call();
	test_direct_after_repeater();
	test_bs_direct_reply_late();
	test_rx_bs_direct_hunt();
	test_rx_bs_direct_hunt_carrier();
	test_rx_bs_direct_hunt_ms_lead();
	test_rx_bs_direct_hunt_joined();
	test_tx_rejected_and_stall();
	test_rx_stall();
	test_slot_clock();
	test_wait_without_ticks();
	test_cc_any_rx();
	test_cc_follow();
	test_cc_tick_follow();
	test_rx_repeat_report();
	test_rx_bs_idles();
	test_idle_restart_once();
	test_restart_reason_kept();
	test_idle_restart_scan_wake();
	test_rx_bench_call();
	test_rx_missed_burst();
	test_rx_wrong_number();
	test_rx_a_after_f();
	test_rx_late_entry_stale_number();
	test_rx_voice_seen();
	test_rx_echo();
	test_halt();
	if (failures) {
		printf("# hrc6000DmrTest: %d FAILED\n", failures);
		return 1;
	}
	printf("# hrc6000DmrTest: PASSED\n");
	return 0;
}
