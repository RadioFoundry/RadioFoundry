// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host test of the MMDVM hotspot's SFR mode (core/hotspot/hotspotSfr.c on core/dmr/sfrRunner.c and core/dmr/sfr.c),
// through the MMDVM protocol (mmdvm.c) and the hotspot engine (hotspot.c), against the simulated DMR modem: the
// trigger (duplex, RX = TX), the version suffix, the status bytes, an RF call repeated on the outbound slot and sent
// up as DMR_DATA1, a network stream on the outbound slot, RF priority (NAK 6, status 0x80), own echo, late entry,
// command 0xD5, DMR_ABORT, and back to simplex. docs/spec/mmdvm-protocol.md 6, docs/spec/sfr.md.
#include <stdio.h>
#include <string.h>
#include "hotspot/mmdvm.h"
#include "hotspot/hotspot.h"
#include "hotspot/hotspotSfr.h"
#include "hotspot/hotspotUplink.h"
#include "hotspot/dmrDataFrame.h"
#include "dmr/dmrData.h"
#include "dmr/fec/dmrFec.h"
#include "dmr/call/dmr_lc.h"
#include "dmr/ambe/ambeFec.h"
#include "sim/dmr_sim_modem.h"
#if CONFIG_HOTSPOT_SPLIT
#include "hotspot/hotspotSplit.h"
#define SUITE "hotspotSfrTestSplit"
#else
#define SUITE "hotspotSfrTest"
#endif

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// ---- Frames to the host ----

#define MAX_OUT 1024
static struct { uint8_t b[MMDVM_FRAME_MAX]; size_t len; } out[MAX_OUT];
static int out_count;

static void io_write(const uint8_t *buf, size_t len)
{
	if (out_count < MAX_OUT) {
		memcpy(out[out_count].b, buf, len);
		out[out_count].len = len;
		out_count++;
	}
}

static const mmdvm_io_t io = { .write = io_write, .description = "RadioFoundry Test 0123abcd" };

static bool r_enter(uint32_t rx) { (void)rx; return true; }
static bool r_set_freq(uint32_t rx, uint32_t tx) { (void)rx; (void)tx; return true; }
static void r_leave(void) {}
static const hotspot_radio_ops_t radio_ops = { .enter = r_enter, .set_freq = r_set_freq, .leave = r_leave };

static uint32_t now = 1000;

static void host(uint8_t cmd, const uint8_t *payload, uint8_t len)
{
	uint8_t f[MMDVM_FRAME_MAX];

	f[0] = 0xE0;
	f[1] = (uint8_t)(len + 3);
	f[2] = cmd;
	if (len) {
		memcpy(f + 3, payload, len);
	}
	mmdvm_frame(f, (uint16_t)(len + 3), now);
}

// One 30 ms slot of the simulated modem, then the host link's poll
static void slot(void)
{
	sim_slot();
	now += 30;
	mmdvm_poll(now);
}

static void slots(int n)
{
	while (n-- > 0) {
		slot();
	}
}

static const uint8_t *last_out(uint8_t cmd)
{
	for (int i = out_count - 1; i >= 0; i--) {
		if (out[i].b[2] == cmd) {
			return out[i].b;
		}
	}
	return NULL;
}

static int count_out(uint8_t cmd, int from)
{
	int n = 0;

	for (int i = from; i < out_count; i++) {
		n += out[i].b[2] == cmd;
	}
	return n;
}

static int next_out(uint8_t cmd, int from)
{
	for (int i = from; i < out_count; i++) {
		if (out[i].b[2] == cmd) {
			return i;
		}
	}
	return -1;
}

static bool out_lc_is(int i, uint8_t type, const uint8_t *want)
{
	uint8_t info[12], lc[9];

	if ((i < 0) || (out[i].b[3] != (uint8_t)(MMDVM_DMR_SYNC_DATA | type))) {
		return false;
	}
	dmrFecBptcDecode(out[i].b + 4, info);
	return dmr_lc_decode_full(info, (type == DMR_TYPE_VOICE_LC_HEADER) ? DMR_RS_MASK_VOICE_HEADER :
				  DMR_RS_MASK_TERMINATOR, lc) >= 0 && memcmp(lc, want, 9) == 0;
}

static bool reply(uint8_t kind, uint8_t cmd, int from)
{
	for (int i = from; i < out_count; i++) {
		if ((out[i].b[2] == kind) && (out[i].b[3] == cmd)) {
			return true;
		}
	}
	return false;
}

static int nak_reason(uint8_t cmd, int from)
{
	for (int i = from; i < out_count; i++) {
		if ((out[i].b[2] == MMDVM_NAK) && (out[i].b[3] == cmd)) {
			return out[i].b[4];
		}
	}
	return -1;
}

static void configure(bool simplex, uint8_t cc)
{
	uint8_t p[23] = { simplex ? 0x80 : 0x00, 0x02, 10, MMDVM_MODE_DMR, 128, 128, cc, 0, 128, 0, 128 };

	host(MMDVM_SET_CONFIG, p, sizeof(p));
}

static void set_freq(uint32_t rx, uint32_t tx)
{
	uint8_t p[17] = { 0 };

	for (int i = 0; i < 4; i++) {
		p[1 + i] = (uint8_t)(rx >> (8 * i));
		p[5 + i] = (uint8_t)(tx >> (8 * i));
	}
	p[9] = 255;
	host(MMDVM_SET_FREQ, p, sizeof(p));
}

static const uint8_t *status(void)
{
	host(MMDVM_GET_STATUS, NULL, 0);
	return last_out(MMDVM_GET_STATUS);
}

static const uint8_t LC1[9] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x09, 0x98, 0x7C, 0x11 };	// TG 9 from 9993233
static const uint8_t LC2[9] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x5B, 0x98, 0x7C, 0x12 };	// TG 91 from 9993234

static void reset_world(void)
{
	sim_reset();
	out_count = 0;
	now = 1000;
	hotspot_init(&sim_modem, mmdvm_send);
	hotspot_set_radio(&radio_ops);
	mmdvm_init(&io);
	hotspot_sfr_init();
#if CONFIG_HOTSPOT_SPLIT
	hotspot_split_init();	// hotspotSfrTestSplit: the same suite with the split duplex extension registered
#endif
}

// SFR on: duplex, RX = TX, color code 1
static void sfr_on_hang(uint8_t hang_index)
{
	sfrChannelSettings_t settings = { .hangIndex = hang_index };

	reset_world();
	hotspot_sfr_set_settings(&settings, 0);
	host(MMDVM_GET_VERSION, NULL, 0);	// takes the modem
	configure(false, 1);
	set_freq(438500000, 438500000);
	slots(2);
}

static void sfr_on(void)
{
	sfr_on_hang(0);
}

// ---- Bursts heard ----

static void rx_lc(uint8_t kind, const uint8_t *lc, int8_t ts, uint8_t sync)
{
	dmr_burst_t b;

	memset(&b, 0, sizeof(b));
	b.kind = kind;
	b.sync = sync;
	b.cc = 1;
	b.ts = ts;
	b.crc_ok = true;
	b.in_step = true;
	b.lc_valid = true;
	b.len = 12;
	b.rssi_dbm = -80;
	dmr_lc_encode_full(lc, (kind == DMR_BURST_VOICE_LC_HEADER) ? DMR_RS_MASK_VOICE_HEADER : DMR_RS_MASK_TERMINATOR,
			   b.payload);
	memcpy(b.lc, lc, 9);
	sim_rx(&b);
}

static const uint8_t *voice_payload;	// the voice bursts' payload, NULL = a pattern from the seed

static void rx_voice_cc(uint8_t index, uint8_t seed, const uint8_t *lc_at_f, int8_t ts, uint8_t cc)
{
	dmr_burst_t b;

	memset(&b, 0, sizeof(b));
	b.kind = DMR_BURST_VOICE;
	b.voice_index = index;
	b.sync = (index == 0) ? DMR_SYNC_TS1 : DMR_SYNC_NONE;
	b.cc = cc;
	b.ts = ts;
	b.crc_ok = true;
	b.in_step = true;
	b.len = DMR_VOICE_BYTES;
	b.rssi_dbm = -80;
	for (int i = 0; i < DMR_VOICE_BYTES; i++) {
		b.payload[i] = voice_payload != NULL ? voice_payload[i] : (uint8_t)(seed + i);
	}
	if ((index == 5) && (lc_at_f != NULL)) {
		b.lc_valid = true;
		memcpy(b.lc, lc_at_f, 9);
	}
	sim_rx(&b);
}

static void rx_voice(uint8_t index, uint8_t seed, const uint8_t *lc_at_f, int8_t ts)
{
	rx_voice_cc(index, seed, lc_at_f, ts, 1);
}

// The burst heard, then the 60 ms until the next one on the inbound slot
static void rx_then_wait(void)
{
	slots(2);
}

static int air_find(uint8_t kind, uint8_t sync, unsigned from)
{
	for (unsigned i = from; i < sim.air_count; i++) {
		if ((sim.air[i].kind == kind) && (sim.air[i].sync == sync)) {
			return (int)i;
		}
	}
	return -1;
}

static int air_count_kind(uint8_t kind, unsigned from)
{
	int n = 0;

	for (unsigned i = from; i < sim.air_count; i++) {
		n += sim.air[i].kind == kind;
	}
	return n;
}

// ---- Frames from the host ----

static void lc_frame(uint8_t dt, const uint8_t *lc, uint8_t *frame)
{
	dmrBurst_t b;

	memset(frame, 0, 33);
	b.dataType = dt;
	b.length = 12;
	b.flags = 0;
	dmr_lc_encode_full(lc, (dt == DMR_TYPE_VOICE_LC_HEADER) ? DMR_RS_MASK_VOICE_HEADER : DMR_RS_MASK_TERMINATOR, b.payload);
	dmrDataBurstToFrame(&b, 1, frame);
}

static void net_lc(uint8_t cmd, uint8_t dt, const uint8_t *lc)
{
	uint8_t p[34];

	p[0] = (uint8_t)(MMDVM_DMR_SYNC_DATA | dt);
	lc_frame(dt, lc, p + 1);
	host(cmd, p, sizeof(p));
}

static void net_voice_control(uint8_t cmd, uint8_t control, uint8_t seed)
{
	uint8_t p[34];

	p[0] = control;
	for (int i = 1; i < 34; i++) {
		p[i] = (uint8_t)(seed + i);
	}
	if (control == 0) {
		// Burst B with the first-fragment EMB and no index in the host control byte.
		uint16_t emb = dmrFecEmbEncode(1, false, DMR_LCSS_FIRST);

		p[14] = (uint8_t)((p[14] & 0xF0) | (emb >> 12));
		p[15] = (uint8_t)((p[15] & 0x0F) | ((emb >> 4) & 0xF0));
		p[19] = (uint8_t)((p[19] & 0xF0) | ((emb >> 4) & 0x0F));
		p[20] = (uint8_t)((p[20] & 0x0F) | (emb << 4));
	}
	host(cmd, p, sizeof(p));
}

static void net_voice(uint8_t cmd, uint8_t index, uint8_t seed)
{
	net_voice_control(cmd, index ? index : MMDVM_DMR_SYNC_AUDIO, seed);
}

// ---- Tests ----

static void test_trigger(void)
{
	char d[128];
	const uint8_t *v, *st;

	reset_world();
	host(MMDVM_GET_VERSION, NULL, 0);
	v = last_out(MMDVM_GET_VERSION);
	CHECK(v != NULL);
	memset(d, 0, sizeof(d));
	memcpy(d, v + 4, (size_t)(v[1] - 4));
	CHECK(strstr(d, "RadioFoundry Test 0123abcd SFR TS1>TS2 TS") != NULL);	// announced, on or not (6.1)

	// Simplex: no SFR, no extra status bytes, DATA1 refused
	configure(true, 1);
	set_freq(438500000, 438500000);
	slots(2);
	CHECK(!hotspot_alt_active());
	st = status();
	CHECK(st && st[1] == 13 && (st[5] & MMDVM_STATUS_INBOUND_BUSY) == 0);
	int o = out_count;
	net_lc(MMDVM_DMR_DATA1, DMR_TYPE_VOICE_LC_HEADER, LC1);
	CHECK(nak_reason(MMDVM_DMR_DATA1, o) == MMDVM_NAK_WRONG_MODE);

	// Duplex with RX != TX: not SFR either
	configure(false, 1);
	set_freq(438500000, 430500000);
	CHECK(!hotspot_alt_active());

	// Duplex and RX = TX, either order (gotchas 8.12)
	set_freq(438500000, 438500000);
	CHECK(hotspot_alt_active());
	st = status();
	CHECK(st && st[1] == 13 + HOTSPOT_SFR_STATUS_EXTRA);
	CHECK(st && st[7] == SFR_QUEUE_SIZE && st[8] == SFR_QUEUE_SIZE);	// both carry the outbound slot's space
	CHECK(st && st[13 + 47] == 0xFF && st[13 + 23] == 0xFF);		// raw area -1, reg12 the driver's

	CHECK(sim.split_ons >= 1 && sim.split_offs == 0);	// asked for a second transmitter (sfr.md 3 item 7): none
	CHECK(!sim.split);

	// Back to simplex: off
	configure(true, 1);
	CHECK(!hotspot_alt_active());
	CHECK(sim.split_offs == 0);	// never on: nothing to turn off
	st = status();
	CHECK(st && st[1] == 13);
	configure(false, 1);
	CHECK(hotspot_alt_active());

	// With a second transmitter: on while the role runs, off at its end
	sim.split_offer = true;
	configure(true, 1);
	configure(false, 1);
	CHECK(hotspot_alt_active() && sim.split);
	configure(true, 1);
	CHECK(!sim.split && sim.split_offs >= 1);
	configure(false, 1);
	CHECK(sim.split);

	// The session's end turns it off; a new session starts in simplex
	mmdvm_end();
	CHECK(!hotspot_alt_active());
	CHECK(!sim.split);
	sim.split_offer = false;
	host(MMDVM_GET_VERSION, NULL, 0);
	slots(2);
	CHECK(hotspot_running() && !hotspot_alt_active());
}

static void test_rf_call(void)
{
	const uint8_t *st;
	int o;

	sfr_on();
	CHECK(hotspot_alt_active());
	o = out_count;
	rx_lc(DMR_BURST_VOICE_LC_HEADER, LC1, 1, DMR_SYNC_TS1);
	slot();
	st = status();
	CHECK(st && (st[5] & MMDVM_STATUS_INBOUND_BUSY));	// an inbound call is being repeated
	CHECK(st && (st[5] & MMDVM_STATUS_TX));
	slot();
	for (int k = 0; k < 3; k++) {	// the rest of the header run: identical copies, not our echo
		rx_lc(DMR_BURST_VOICE_LC_HEADER, LC1, 1, DMR_SYNC_TS1);
		rx_then_wait();
	}
	uint32_t rx_e_slot = 0;
	for (int sf = 0; sf < 2; sf++) {
		for (uint8_t i = 0; i < 6; i++) {
			if (sf == 1 && i == 3) {
				slots(2);	// voice D lost on the inbound slot: a gap in the call
				continue;
			}
			if (sf == 1 && i == 4) {
				rx_e_slot = sim.slot;
			}
			rx_voice_cc(i, (uint8_t)(0x10 * sf + i), LC1, 1, sf == 0 && i == 2 ? 9 : 1);
			rx_then_wait();
		}
	}
	rx_lc(DMR_BURST_TERMINATOR_LC, LC1, 1, DMR_SYNC_TS1);
	rx_then_wait();
	unsigned hang_start = sim.air_count;
	rx_lc(DMR_BURST_TERMINATOR_LC, LC1, 1, DMR_SYNC_TS1);	// the second terminator: not repeated again
	slots(6);

	// Up as DMR_DATA1 (inbound TS1): header, 11 voice, terminators, never on DATA2
	CHECK(count_out(MMDVM_DMR_DATA1, o) >= 13);
	CHECK(count_out(MMDVM_DMR_DATA2, o) == 0);
	for (int i = o; i < out_count; i++) {
		if (out[i].b[2] == MMDVM_DMR_DATA1) {
			uint8_t info[12], lc[9];

			CHECK(out[i].b[3] == (MMDVM_DMR_SYNC_DATA | DMR_TYPE_VOICE_LC_HEADER));
			dmrFecBptcDecode(out[i].b + 4, info);
			CHECK(dmr_lc_decode_full(info, DMR_RS_MASK_VOICE_HEADER, lc) >= 0 && memcmp(lc, LC1, 9) == 0);
			break;
		}
	}
	CHECK(count_out(MMDVM_DMR_LOST1, o) == 0);

	// Repeated on the outbound slot: aligned to the call, TS2 sync, the header from its LC, the voice in order
	CHECK(sim.first_timing == DMR_TIMING_ALIGNED && sim.first_ts == 2);
	CHECK(sim.tx_listens == sim.tx_begins);	// the inbound slot heard between our bursts (sfr.md 3 item 1)
	int h = air_find(DMR_BURST_VOICE_LC_HEADER, DMR_SYNC_TS2, 0);
	CHECK(h >= 0 && sim.air[h].host_crc && memcmp(sim.air[h].payload, LC1, 9) == 0);
	CHECK(air_count_kind(DMR_BURST_VOICE_LC_HEADER, 0) == 4);	// the whole header run
	// After the gap, silence fills D and E follows in its voice-superframe position.
	for (unsigned i = 0; i < sim.air_count; i++) {
		if (sim.air[i].kind == DMR_BURST_VOICE && sim.air[i].payload[0] == 0x14) {
			CHECK(sim.air[i].slot - rx_e_slot <= 4);
		}
	}
	CHECK(sim.fills >= 1);
	CHECK(air_count_kind(DMR_BURST_VOICE, 0) == 12);
	int n = 0;
	for (unsigned i = 0; i < sim.air_count; i++) {
		if (sim.air[i].kind == DMR_BURST_VOICE) {
			CHECK(sim.air[i].voice_index == n % 6);
			CHECK((n == 9) ? (memcmp(sim.air[i].payload, DMR_VOICE_SILENCE, SFR_VOICE_LENGTH) == 0) :
			      (sim.air[i].payload[0] == (uint8_t)(0x10 * (n / 6) + n % 6)));
			CHECK(sim.air[i].sync == DMR_SYNC_TS2);
			n++;
		}
	}
	// The gap and the slots before the repeat started stay empty (received), never an idle burst (gotchas 14.4)
	CHECK(air_count_kind(DMR_BURST_IDLE, 0) == 0 || air_find(DMR_BURST_IDLE, DMR_SYNC_TS2, 0) >= (int)hang_start);
	CHECK(sim.empty_slots >= 1);
	CHECK(sim.emb_lc_set && memcmp(sim.emb_lc, LC1, 9) == 0);
	bool hang_terminators = sim.cfg.cc == 1 && sim.air_count > hang_start;
	for (unsigned i = hang_start; i < sim.air_count; i++) {
		uint8_t lc[DMR_LC_BYTES];

		hang_terminators = hang_terminators && sim.air[i].kind == DMR_BURST_TERMINATOR_LC &&
			sim.air[i].sync == DMR_SYNC_TS2 && sim.air[i].ts == 2 && sim.air[i].host_crc &&
			sim.air[i].len == DMR_LC_FULL_BYTES &&
			dmr_lc_decode_full(sim.air[i].payload, DMR_RS_MASK_TERMINATOR, lc) >= 0 &&
			memcmp(lc, LC1, DMR_LC_BYTES) == 0;
	}
	CHECK(hang_terminators);
	st = status();
	CHECK(st && (st[5] & MMDVM_STATUS_INBOUND_BUSY) == 0);	// busy ends with the terminator repeated, not the hang
	CHECK(st && (st[13 + 11] & 0x01));			// still keyed: the hang

	// The hang (1 s) carries the ended call's LC, then the repeater unkeys
	slots(40);
	CHECK(air_count_kind(DMR_BURST_IDLE, hang_start) == 0);
	CHECK(!sim.tx_active && !hotspot_transmitting());
	hotspot_sfr_view_t v;
	hotspot_sfr_get_view(&v);
	CHECK(v.on && !v.keyed && v.stats.rx_repeated == 16 && v.stats.up_lost == 0 && v.stats.tx_gaps >= 1);
}

static void test_net_stream(void)
{
	int o;

	sfr_on();
	o = out_count;
	net_lc(MMDVM_DMR_DATA2, DMR_TYPE_VOICE_LC_HEADER, LC2);
	for (uint8_t i = 0; i < 6; i++) {
		net_voice(MMDVM_DMR_DATA2, i, (uint8_t)(0x40 + i));
		slot();
	}
	net_lc(MMDVM_DMR_DATA2, DMR_TYPE_TERMINATOR_LC, LC2);
	net_lc(MMDVM_DMR_DATA2, DMR_TYPE_TERMINATOR_LC, LC2);	// a repeat: ACKed and dropped
	CHECK(count_out(MMDVM_ACK, o) == 9 && nak_reason(MMDVM_DMR_DATA2, o) < 0);
	slots(30);
	CHECK(sim.first_timing == DMR_TIMING_OWN && sim.first_ts == 2);	// nothing heard: our own slot clock
	int h = air_find(DMR_BURST_VOICE_LC_HEADER, DMR_SYNC_TS2, 0);
	CHECK(h >= 0 && memcmp(sim.air[h].payload, LC2, 9) == 0);
	CHECK(air_count_kind(DMR_BURST_VOICE, 0) == 6 && air_count_kind(DMR_BURST_TERMINATOR_LC, 0) > 1);
	for (unsigned i = 0; i < sim.air_count; i++) {
		if (sim.air[i].kind == DMR_BURST_VOICE && sim.air[i].voice_index == 2) {
			uint8_t frame[33], voice[27];

			for (int k = 0; k < 33; k++) {
				frame[k] = (uint8_t)(0x42 + k + 1);
			}
			hotspot_frame_voice(frame, voice);
			CHECK(memcmp(sim.air[i].payload, voice, 27) == 0);
		}
	}
	CHECK(count_out(MMDVM_DMR_DATA1, o) == 0);	// our own traffic never goes up

	// DATA1 is taken too (both offsets carry the outbound space)
	o = out_count;
	net_lc(MMDVM_DMR_DATA1, DMR_TYPE_VOICE_LC_HEADER, LC2);
	CHECK(reply(MMDVM_ACK, MMDVM_DMR_DATA1, o));
	o = out_count;
	host(MMDVM_DMR_ABORT, NULL, 0);
	CHECK(reply(MMDVM_ACK, MMDVM_DMR_ABORT, o));
	CHECK(status()[8] == SFR_QUEUE_SIZE);
	slots(60);
}

// Count each call once. During hang the repeater repeats the ending LC on the same slot.
static int call_ends(void)
{
	int ends = 0;
	for (unsigned i = 0; i < sim.air_count; i++) {
		const sim_air_t *a = &sim.air[i];
		if (a->kind != DMR_BURST_TERMINATOR_LC)
			continue;
		if (i == 0 || sim.air[i - 1].kind != DMR_BURST_TERMINATOR_LC) {
			ends++;
		} else {
			const sim_air_t *prev = &sim.air[i - 1];
			CHECK(a->slot == prev->slot + 2 && a->ts == prev->ts && a->host_crc);
			CHECK(memcmp(a->payload, prev->payload, DMR_LC_BYTES) == 0);
		}
	}
	return ends;
}

static void test_net_retry(void)
{
	sfr_on();
	net_lc(MMDVM_DMR_DATA2, DMR_TYPE_VOICE_LC_HEADER, LC2);
	for (uint8_t i = 0; i < 6; i++) {
		net_voice(MMDVM_DMR_DATA2, i, (uint8_t)(0x60 + i));
	}
	net_lc(MMDVM_DMR_DATA2, DMR_TYPE_TERMINATOR_LC, LC2);
	sim.reject_next = true;
	slots(36);
	int h = air_find(DMR_BURST_VOICE_LC_HEADER, DMR_SYNC_TS2, 0);

	CHECK(h >= 0 && air_count_kind(DMR_BURST_VOICE_LC_HEADER, 0) == 1);
	CHECK(air_count_kind(DMR_BURST_VOICE, 0) == 6 && call_ends() == 1);
	int n = 0;
	for (unsigned i = (unsigned)(h + 1); i < sim.air_count && n < 6; i++) {
		if (sim.air[i].kind == DMR_BURST_VOICE) {
			CHECK(sim.air[i].voice_index == n && sim.air[i].payload[0] == (uint8_t)(0x61 + n));
			n++;
		}
	}
	CHECK(n == 6);

	// Re-keying after a rejection during a repeated call keeps the same outbound-slot phase.
	sfr_on();
	rx_lc(DMR_BURST_VOICE_LC_HEADER, LC1, 1, DMR_SYNC_TS1);
	rx_then_wait();
	for (uint8_t i = 0; i < 2; i++) {
		rx_voice(i, (uint8_t)(0x70 + i), LC1, 1);
		rx_then_wait();
	}
	int b = air_find(DMR_BURST_VOICE, DMR_SYNC_TS2, 0);
	while (b >= 0 && sim.air[b].voice_index != 1) {
		b = air_find(DMR_BURST_VOICE, DMR_SYNC_TS2, (unsigned)b + 1);
	}
	sim.reject_next = true;
	for (uint8_t i = 2; i < 6; i++) {
		rx_voice(i, (uint8_t)(0x70 + i), LC1, 1);
		rx_then_wait();
	}
	rx_lc(DMR_BURST_TERMINATOR_LC, LC1, 1, DMR_SYNC_TS1);
	slots(20);
	int d = b >= 0 ? air_find(DMR_BURST_VOICE, DMR_SYNC_TS2, (unsigned)b + 1) : -1;

	CHECK(b >= 0 && d >= 0 && sim.air[d].voice_index == 3 && sim.air[d].slot == sim.air[b].slot + 4);
}

static void test_net_termination(void)
{
	for (int handoff = 0; handoff <= 1; handoff++) {
		sfr_on();
		net_lc(MMDVM_DMR_DATA2, DMR_TYPE_VOICE_LC_HEADER, LC1);
		for (uint8_t i = 0; i < 3; i++) {
			net_voice(MMDVM_DMR_DATA2, i, 0x11);
			slots(2);
		}
		if (handoff) {
			net_lc(MMDVM_DMR_DATA1, DMR_TYPE_VOICE_LC_HEADER, LC2);
			net_lc(MMDVM_DMR_DATA1, DMR_TYPE_TERMINATOR_LC, LC1);	// stale before the new call's EOT
			net_lc(MMDVM_DMR_DATA1, DMR_TYPE_TERMINATOR_LC, LC2);
		} else {
			slots(90);
			CHECK(sim.tx_ends == 1);
			CHECK(call_ends() == 1);
			net_lc(MMDVM_DMR_DATA2, DMR_TYPE_TERMINATOR_LC, LC1);	// late after local expiry
		}
		slots(60);
		int h1 = air_find(DMR_BURST_VOICE_LC_HEADER, DMR_SYNC_TS2, 0);
		int t1 = air_find(DMR_BURST_TERMINATOR_LC, DMR_SYNC_TS2, 0);

		CHECK(h1 >= 0 && t1 > h1 && memcmp(sim.air[t1].payload, LC1, 9) == 0 && !sim.air[t1].host_crc);
		CHECK(t1 > 0 && sim.air[t1 - 1].kind == DMR_BURST_VOICE && sim.air[t1 - 1].voice_index == 5);
		CHECK(call_ends() == 1 + handoff);
		if (handoff && h1 >= 0 && t1 >= 0) {
			int h2 = air_find(DMR_BURST_VOICE_LC_HEADER, DMR_SYNC_TS2, (unsigned)h1 + 1);
			int t2 = air_find(DMR_BURST_TERMINATOR_LC, DMR_SYNC_TS2, (unsigned)t1 + 1);

			CHECK(h2 > t1 && t2 > h2 && memcmp(sim.air[t2].payload, LC2, 9) == 0 && sim.air[t2].host_crc);
		}
	}
}

static void test_net_voice_order(void)
{
	static const char *const input[] = { "ABBCDEF", "ABDEF", "ABCDE", "AABCDEF", "ABDEF" };

	for (unsigned n = 0; n < sizeof(input) / sizeof(input[0]); n++) {
		sfr_on();
		net_lc(MMDVM_DMR_DATA2, DMR_TYPE_VOICE_LC_HEADER, LC1);
		for (const char *p = input[n]; *p; p++) {
			uint8_t index = (uint8_t)(*p - 'A');
			if (n == 4 && index == 3) {
				slots(4);	// C's slot is committed before D arrives.
			}
			net_voice(MMDVM_DMR_DATA2, index, (uint8_t)(0x10 + index));
		}
		net_lc(MMDVM_DMR_DATA2, DMR_TYPE_TERMINATOR_LC, LC1);
		slots(32);
		char air[16] = { 0 };
		unsigned count = 0;
		uint32_t last = 0;
		for (unsigned i = 0; (i < sim.air_count) && (count + 1 < sizeof(air)); i++) {
			const sim_air_t *a = &sim.air[i];

			if (a->kind == DMR_BURST_VOICE) {
				air[count++] = (char)('A' + a->voice_index);
				CHECK(a->payload[0] == (strchr(input[n], air[count - 1]) ?
				      0x11 + a->voice_index : 0xB9));
			} else if (a->kind == DMR_BURST_TERMINATOR_LC) {
				if (count == 0 || air[count - 1] != 'T')
					air[count++] = 'T';
				CHECK(memcmp(a->payload, LC1, DMR_LC_BYTES) == 0);
			} else {
				continue;
			}
			CHECK(count == 1 || a->slot == last + 2);
			last = a->slot;
		}
		if (strcmp(air, "ABCDEFT") != 0) {
			printf("SFR %s -> %s\n", input[n], air);
		}
		CHECK(strcmp(air, "ABCDEFT") == 0);
	}

	// The next header follows an old call ending at C. Its first received burst is zero-control B.
	sfr_on();
	net_lc(MMDVM_DMR_DATA2, DMR_TYPE_VOICE_LC_HEADER, LC1);
	for (uint8_t i = 0; i < 3; i++) {
		net_voice(MMDVM_DMR_DATA2, i, (uint8_t)(0x10 + i));
	}
	net_lc(MMDVM_DMR_DATA2, DMR_TYPE_VOICE_LC_HEADER, LC2);
	net_voice_control(MMDVM_DMR_DATA2, 0, 0x50);
	net_lc(MMDVM_DMR_DATA2, DMR_TYPE_TERMINATOR_LC, LC2);
	slots(36);
	int index = -1;
	for (unsigned i = 0; i < sim.air_count; i++) {
		if (sim.air[i].kind == DMR_BURST_VOICE && sim.air[i].payload[0] == 0x51) {
			index = sim.air[i].voice_index;
		}
	}
	if (index != 1) {
		printf("SFR new call's B -> index %d\n", index);
	}
	CHECK(index == 1);
}

static void test_net_embedded_lc(void)
{
	const uint8_t *calls[] = { LC1, LC2 };

	sfr_on();
	int o = out_count;
	// Queue both calls before playing the first superframe.
	for (unsigned call = 0; call < 2; call++) {
		net_lc(MMDVM_DMR_DATA2, DMR_TYPE_VOICE_LC_HEADER, calls[call]);
		for (uint8_t i = 0; i < 6; i++) {
			net_voice(MMDVM_DMR_DATA2, i, (uint8_t)(0x40 + 0x10 * call + i));
		}
		net_lc(MMDVM_DMR_DATA2, DMR_TYPE_TERMINATOR_LC, calls[call]);
	}
	CHECK(count_out(MMDVM_ACK, o) == 16 && nak_reason(MMDVM_DMR_DATA2, o) < 0);
	slots(40);

	unsigned from = 0;
	for (unsigned call = 0; call < 2; call++) {
		int h = air_find(DMR_BURST_VOICE_LC_HEADER, DMR_SYNC_TS2, from);
		CHECK(h >= 0 && (unsigned)h + 7 < sim.air_count);
		if (h < 0 || (unsigned)h + 7 >= sim.air_count) {
			return;
		}
		CHECK(memcmp(sim.air[h].payload, calls[call], 9) == 0);
		dmr_emb_rx_t rx = { 0 };
		uint8_t lc[9] = { 0 };
		bool complete = false;

		for (uint8_t i = 0; i < 6; i++) {
			const sim_air_t *b = &sim.air[h + 1 + i];

			CHECK(b->kind == DMR_BURST_VOICE && b->voice_index == i);
			if (i >= 1 && i <= 4) {
				complete = dmr_emb_rx_take(&rx, b->emb, b->lcss, lc) == DMR_EMB_LC;
			}
		}
		if (!complete || memcmp(lc, calls[call], 9) != 0) {
			printf("SFR LC: call %u header src=%02x embedded src=%02x complete=%d\n",
			       call + 1, sim.air[h].payload[8], lc[8], complete);
		}
		CHECK(complete && memcmp(lc, calls[call], 9) == 0);
		CHECK(sim.air[h + 7].kind == DMR_BURST_TERMINATOR_LC);
		from = (unsigned)h + 8;
	}
}

static void test_rf_priority(void)
{
	int o;

	sfr_on();
	rx_lc(DMR_BURST_VOICE_LC_HEADER, LC1, 1, DMR_SYNC_TS1);
	slot();
	o = out_count;
	net_lc(MMDVM_DMR_DATA2, DMR_TYPE_VOICE_LC_HEADER, LC2);
	CHECK(nak_reason(MMDVM_DMR_DATA2, o) == MMDVM_NAK_RF_BUSY);
	slot();
	for (uint8_t i = 0; i < 6; i++) {
		rx_voice(i, i, LC1, 1);
		rx_then_wait();
	}
	rx_lc(DMR_BURST_TERMINATOR_LC, LC1, 1, DMR_SYNC_TS1);
	slots(6);
	// The terminator repeated: a new stream from the host is taken (it goes out in the hang)
	o = out_count;
	net_lc(MMDVM_DMR_DATA2, DMR_TYPE_VOICE_LC_HEADER, LC2);
	CHECK(reply(MMDVM_ACK, MMDVM_DMR_DATA2, o));
	net_lc(MMDVM_DMR_DATA2, DMR_TYPE_TERMINATOR_LC, LC2);
	slots(6);
	int h = -1;
	for (unsigned i = 0; i < sim.air_count; i++) {
		if (sim.air[i].kind == DMR_BURST_VOICE_LC_HEADER && memcmp(sim.air[i].payload, LC2, 9) == 0) {
			h = (int)i;
		}
	}
	CHECK(h >= 0);
	CHECK(sim.tx_begins == 1);	// one transmission: the stream went out in the repeat's hang
	slots(60);
}

// A call of silence (the SDR bench's test call): every superframe's burst B is the same as the last one's. At the
// 90 ms repeat latency our copy is out of the echo window when the next one arrives; a modem without tx_fill repeated
// 210 ms late and dropped 3 of them as our echo (HIL 2026-10-16)
static void silent_call(void)
{
	hotspot_sfr_view_t v;
	int o = out_count;

	rx_lc(DMR_BURST_VOICE_LC_HEADER, LC1, 1, DMR_SYNC_TS1);
	rx_then_wait();
	for (int sf = 0; sf < 3; sf++) {
		for (uint8_t i = 0; i < 6; i++) {
			rx_voice(i, 0x20, LC1, 1);
			rx_then_wait();
		}
	}
	// The terminator heard while keyed with its RS bytes garbled and the chip's flag set (gotchas 14.1): rebuilt
	dmr_burst_t t;
	memset(&t, 0, sizeof(t));
	t.kind = DMR_BURST_TERMINATOR_LC;
	t.sync = DMR_SYNC_TS1;
	t.cc = 1;
	t.ts = 1;
	t.in_step = true;
	t.len = 12;
	dmr_lc_encode_full(LC1, DMR_RS_MASK_TERMINATOR, t.payload);
	t.payload[10] ^= 0x5A;
	memcpy(t.lc, t.payload, 9);
	sim_rx(&t);
	slots(6);
	hotspot_sfr_get_view(&v);
	CHECK(v.stats.rx_bad_crc == 0 && v.stats.rx_lc_rebuilt == 1);
	CHECK(air_count_kind(DMR_BURST_TERMINATOR_LC, 0) >= 1);	// the late second-transmitter copy has no hang terminator yet
	CHECK(v.stats.rx_echo == 0);
	CHECK(v.stats.rx_repeated == 20);
	CHECK(count_out(MMDVM_DMR_DATA1, o) == 20);	// the terminator too
	CHECK(air_count_kind(DMR_BURST_VOICE, 0) == 18);
	slots(60);
	CHECK(air_count_kind(DMR_BURST_TERMINATOR_LC, 0) > 1);	// the hang repeats the terminator
}

static void test_keyed_voice_rejoin(void)
{
	hotspot_sfr_view_t v;
	uint32_t cc0, repeated0;

	// A wrong color code is not accepted without a keyed call.
	sfr_on();
	hotspot_sfr_get_view(&v);
	CHECK(!v.keyed);
	cc0 = v.stats.rx_ignored_cc;
	repeated0 = v.stats.rx_repeated;
	rx_voice_cc(0, 0x50, NULL, 1, 2);
	rx_then_wait();
	rx_voice_cc(1, 0x51, NULL, 1, 2);
	rx_then_wait();
	hotspot_sfr_get_view(&v);
	CHECK(v.stats.rx_repeated == repeated0);
	CHECK(v.stats.rx_ignored_cc == cc0 + 1);

	// The chip can leave voice RAM stale for 600 ms while keyed. Fresh A then B rejoins the known RF call even
	// when its reported EMB color code is wrong.
	sfr_on();
	rx_lc(DMR_BURST_VOICE_LC_HEADER, LC1, 1, DMR_SYNC_TS1);
	slots(20);
	hotspot_sfr_get_view(&v);
	CHECK(v.keyed);
	cc0 = v.stats.rx_ignored_cc;
	repeated0 = v.stats.rx_repeated;
	rx_voice_cc(0, 0x60, NULL, 1, 2);
	rx_then_wait();
	rx_voice_cc(1, 0x61, NULL, 1, 2);
	rx_then_wait();
	hotspot_sfr_get_view(&v);
	CHECK(v.stats.rx_repeated == repeated0 + 1);
	CHECK(v.stats.rx_ignored_cc == cc0);

	// The keyed exception is bounded: a wrong color code more than two seconds after the RF call stays ignored.
	sfr_on_hang(2);	// four-second hang keeps the runner keyed past the exception window
	rx_lc(DMR_BURST_VOICE_LC_HEADER, LC1, 1, DMR_SYNC_TS1);
	slots(67);
	hotspot_sfr_get_view(&v);
	CHECK(v.keyed);
	cc0 = v.stats.rx_ignored_cc;
	repeated0 = v.stats.rx_repeated;
	rx_voice_cc(0, 0x70, NULL, 1, 2);
	rx_then_wait();
	rx_voice_cc(1, 0x71, NULL, 1, 2);
	rx_then_wait();
	hotspot_sfr_get_view(&v);
	CHECK(v.stats.rx_repeated == repeated0);
	CHECK(v.stats.rx_ignored_cc == cc0 + 1);
}

static void test_silent_call(void)
{
	sfr_on();
	silent_call();
}

// The same call repeated by a second transmitter (tx_split) without tx_fill: the copy goes out 210 ms late, inside the
// echo window. The receiving chip doesn't send, so it reports nothing of ours: no echo check (HIL: a
// repeat through a second SoC dropped superframes 2 and 3 as our echo)
static void test_silent_call_split(void)
{
	reset_world();
	sim.split_offer = true;
	sim.no_fill = true;
	host(MMDVM_GET_VERSION, NULL, 0);
	configure(false, 1);
	set_freq(438500000, 438500000);
	slots(2);
	CHECK(sim.split);
	silent_call();
	sim.split_offer = false;
	sim.no_fill = false;
}

// A split given up while on (the other SoC never ready): the repeat goes out on this modem again, so its own burst
// reported back as heard is an echo once more and is dropped, not repeated (review of the second-transmitter split)
static void test_split_lost_echo(void)
{
	hotspot_sfr_view_t v;

	reset_world();
	sim.split_offer = true;
	host(MMDVM_GET_VERSION, NULL, 0);
	configure(false, 1);
	set_freq(438500000, 438500000);
	slots(2);
	CHECK(sim.split);
	sim.split_lost = true;
	rx_voice(0, 0x80, NULL, 1);
	rx_then_wait();
	for (uint8_t i = 1; i < 6; i++) {
		rx_voice(i, (uint8_t)(0x80 + i), LC1, 1);
		rx_then_wait();
	}
	unsigned last_voice = sim.air_count;
	for (unsigned i = 0; i < sim.air_count; i++) {
		if (sim.air[i].kind == DMR_BURST_VOICE) {
			last_voice = i;
		}
	}
	CHECK(last_voice < sim.air_count);
	dmr_burst_t b;
	memset(&b, 0, sizeof(b));
	b.kind = DMR_BURST_VOICE;
	b.voice_index = sim.air[last_voice].voice_index;
	b.cc = 1;
	b.len = DMR_VOICE_BYTES;
	memcpy(b.payload, sim.air[last_voice].payload, DMR_VOICE_BYTES);
	hotspot_sfr_get_view(&v);
	uint32_t echo0 = v.stats.rx_echo;
	sim_rx(&b);
	slot();
	hotspot_sfr_get_view(&v);
	CHECK(v.stats.rx_echo == echo0 + 1);
	CHECK(!v.stats.tx_split);	// the view no longer shows the split
	sim.split_offer = false;
	sim.split_lost = false;
}

static void test_echo_and_late_entry(void)
{
	hotspot_sfr_view_t v;
	dmr_burst_t b;
	int o;

	sfr_on();
	// A lone voice A outside a call: noise, not repeated, nothing up
	o = out_count;
	rx_voice(0, 0x70, NULL, 1);
	slots(6);
	hotspot_sfr_get_view(&v);
	CHECK(v.stats.rx_late_held == 1 && v.stats.rx_repeated == 0 && sim.tx_begins == 0);
	CHECK(count_out(MMDVM_DMR_DATA1, o) == 0);

	// A, then B 60 ms later: the call starts with B; once F gives the LC, a header made from it goes up first
	rx_voice(0, 0x80, NULL, 1);
	rx_then_wait();
	for (uint8_t i = 1; i < 6; i++) {
		rx_voice(i, (uint8_t)(0x80 + i), LC1, 1);
		rx_then_wait();
	}
	rx_voice(0, 0x90, NULL, 1);
	rx_then_wait();
	hotspot_sfr_get_view(&v);
	CHECK(v.stats.rx_repeated >= 5 && sim.tx_begins == 1);
	int first = -1;
	for (int i = o; i < out_count; i++) {
		if (out[i].b[2] == MMDVM_DMR_DATA1) {
			first = i;
			break;
		}
	}
	CHECK(first >= 0 && out[first].b[3] == (MMDVM_DMR_SYNC_DATA | DMR_TYPE_VOICE_LC_HEADER));

	// Our own burst reported back as heard (the chip does, in an empty inbound slot): dropped
	unsigned last_voice = 0;
	for (unsigned i = 0; i < sim.air_count; i++) {
		if (sim.air[i].kind == DMR_BURST_VOICE) {
			last_voice = i;
		}
	}
	memset(&b, 0, sizeof(b));
	b.kind = DMR_BURST_VOICE;
	b.voice_index = sim.air[last_voice].voice_index;
	b.cc = 1;
	b.len = DMR_VOICE_BYTES;
	memcpy(b.payload, sim.air[last_voice].payload, DMR_VOICE_BYTES);
	uint32_t echo0 = v.stats.rx_echo;
	sim_rx(&b);
	slot();
	hotspot_sfr_get_view(&v);
	CHECK(v.stats.rx_echo == echo0 + 1);

	// A burst on the outbound slot (ts 2) is never repeated
	uint32_t slot0 = v.stats.rx_ignored_slot;
	rx_voice(1, 0x33, NULL, 2);
	slot();
	hotspot_sfr_get_view(&v);
	CHECK(v.stats.rx_ignored_slot == slot0 + 1);

	// Lost without its terminator: DMR_LOST1 after 300 ms
	o = out_count;
	slots(14);
	CHECK(count_out(MMDVM_DMR_LOST1, o) == 1);
	slots(60);
}

static void test_uplink_faults(void)
{
	uint8_t voice[DMR_VOICE_BYTES], lc[9], mid[6], cc, lcss;
	bool pi;
	dmr_emb_rx_t emb;
	int fill_p = -1, o, p;

	// A missing voice burst is silence-filled so the host still sees A-F in order.
	sfr_on();
	o = out_count;
	rx_lc(DMR_BURST_VOICE_LC_HEADER, LC1, 1, DMR_SYNC_TS1);
	rx_then_wait();
	rx_voice(0, 0x10, LC1, 1);
	rx_then_wait();
	rx_voice(1, 0x11, LC1, 1);
	rx_then_wait();
	slots(2);
	rx_voice(3, 0x13, LC1, 1);
	rx_then_wait();
	static const uint8_t ordered[] = { 0x41, 0x20, 0x01, 0x02, 0x03 };

	for (unsigned i = 0; i < sizeof(ordered); i++) {
		p = next_out(MMDVM_DMR_DATA1, o);
		CHECK(p >= 0 && out[p].b[3] == ordered[i]);
		if ((p >= 0) && (out[p].b[3] == 0x02)) {
			fill_p = p;
		}
		o = p + 1;
	}
	if (fill_p >= 0) {
		hotspot_frame_voice(out[fill_p].b + 4, voice);
	}
	CHECK(fill_p >= 0 && memcmp(voice, HOTSPOT_UPLINK_SILENCE, sizeof(voice)) == 0);

	// A repeated A is not the start of another superframe.
	sfr_on();
	rx_lc(DMR_BURST_VOICE_LC_HEADER, LC1, 1, DMR_SYNC_TS1);
	rx_then_wait();
	rx_voice(0, 0x18, LC1, 1);
	rx_then_wait();
	o = out_count;
	rx_voice(0, 0x18, LC1, 1);
	rx_then_wait();
	CHECK(count_out(MMDVM_DMR_DATA1, o) == 0);

	// A header followed by B starts with a silent A, and B-E carry that call's embedded LC.
	sfr_on();
	o = out_count;
	rx_lc(DMR_BURST_VOICE_LC_HEADER, LC1, 1, DMR_SYNC_TS1);
	rx_then_wait();
	for (uint8_t i = 1; i <= 4; i++) {
		rx_voice(i, (uint8_t)(0x20 + i), LC1, 1);
		rx_then_wait();
	}
	static const uint8_t from_a[] = { 0x41, 0x20, 0x01, 0x02, 0x03, 0x04 };
	dmr_emb_rx_reset(&emb);
	bool got_lc = false;

	for (unsigned i = 0; i < sizeof(from_a); i++) {
		p = next_out(MMDVM_DMR_DATA1, o);
		CHECK(p >= 0 && out[p].b[3] == from_a[i]);
		if ((p >= 0) && (out[p].b[3] >= 1) && (out[p].b[3] <= 4)) {
			for (int j = 0; j < 6; j++) {
				mid[j] = (uint8_t)((out[p].b[17 + j] << 4) | (out[p].b[18 + j] >> 4));
			}
			CHECK(dmrFecEmbDecode((uint16_t)((mid[0] << 8) | mid[5]), &cc, &pi, &lcss) >= 0 && cc == 1);
			got_lc |= dmr_emb_rx_take(&emb, mid + 1, lcss, lc) == DMR_EMB_LC;
		}
		o = p + 1;
	}
	CHECK(got_lc && memcmp(lc, LC1, sizeof(lc)) == 0);

	// Late entry is announced with a made header, then silence from A through the burst before F.
	sfr_on();
	o = out_count;
	rx_voice(0, 0x30, NULL, 1);
	rx_then_wait();
	for (uint8_t i = 1; i < 6; i++) {
		rx_voice(i, (uint8_t)(0x30 + i), LC1, 1);
		rx_then_wait();
	}
	static const uint8_t late[] = { 0x41, 0x20, 0x01, 0x02, 0x03, 0x04, 0x05 };

	for (unsigned i = 0; i < sizeof(late); i++) {
		p = next_out(MMDVM_DMR_DATA1, o);
		CHECK(p >= 0 && out[p].b[3] == late[i]);
		o = p + 1;
	}

	// A new call closes the announced call before its header goes up.
	sfr_on();
	rx_lc(DMR_BURST_VOICE_LC_HEADER, LC1, 1, DMR_SYNC_TS1);
	rx_then_wait();
	rx_voice(0, 0x40, LC1, 1);
	rx_then_wait();
	o = out_count;
	rx_lc(DMR_BURST_VOICE_LC_HEADER, LC2, 1, DMR_SYNC_TS1);
	rx_then_wait();
	p = next_out(MMDVM_DMR_LOST1, o);
	CHECK(p >= 0);
	p = next_out(MMDVM_DMR_DATA1, p + 1);
	CHECK(out_lc_is(p, DMR_TYPE_VOICE_LC_HEADER, LC2));

	// The terminator sent up belongs to the open call, even if the received payload does not.
	sfr_on();
	rx_lc(DMR_BURST_VOICE_LC_HEADER, LC1, 1, DMR_SYNC_TS1);
	rx_then_wait();
	rx_voice(0, 0x50, LC1, 1);
	rx_then_wait();
	o = out_count;
	rx_lc(DMR_BURST_TERMINATOR_LC, LC2, 1, DMR_SYNC_TS1);
	rx_then_wait();
	CHECK(out_lc_is(next_out(MMDVM_DMR_DATA1, o), DMR_TYPE_TERMINATOR_LC, LC1));

	// A rejected voice position still refreshes the loss timer.
	sfr_on();
	rx_lc(DMR_BURST_VOICE_LC_HEADER, LC1, 1, DMR_SYNC_TS1);
	rx_then_wait();
	for (uint8_t i = 0; i < 6; i++) {
		rx_voice(i, (uint8_t)(0x60 + i), LC1, 1);
		rx_then_wait();
	}
	o = out_count;
	slots(8);
	rx_voice(3, 0x70, LC1, 1); // four positions after F: rejected by the RF de-duplicator
	slot();
	slots(3);
	CHECK(count_out(MMDVM_DMR_LOST1, o) == 0);
	slots(8);
	CHECK(count_out(MMDVM_DMR_LOST1, o) == 1);

	// Voice whose LC never became known never opened a call at the host, so it gets no DMR_LOST.
	sfr_on();
	o = out_count;
	rx_voice(0, 0x80, NULL, 1);
	rx_then_wait();
	rx_voice(1, 0x81, NULL, 1);
	rx_then_wait();
	slots(14);
	CHECK(count_out(MMDVM_DMR_DATA1, o) == 0);
	CHECK(count_out(MMDVM_DMR_LOST1, o) == 0);
}

static void test_vendor(void)
{
	const uint8_t *v;
	char d[128];
	int o;
	uint8_t p[7] = { 0x00, SFR_FRAMING_MS, 0x00, 0x20, 0x00, 0x00, 0x40 };

	sfr_on();
	o = out_count;
	host(MMDVM_RFOUNDRY_SFR_DEBUG, p, 1);
	CHECK(nak_reason(MMDVM_RFOUNDRY_SFR_DEBUG, o) == MMDVM_NAK_INVALID);
	o = out_count;
	host(MMDVM_RFOUNDRY_SFR_DEBUG, p, 7);
	CHECK(reply(MMDVM_ACK, MMDVM_RFOUNDRY_SFR_DEBUG, o));
	host(MMDVM_GET_VERSION, NULL, 0);
	v = last_out(MMDVM_GET_VERSION);
	memset(d, 0, sizeof(d));
	memcpy(d, v + 4, (size_t)(v[1] - 4));
	CHECK(strstr(d, " SFR TS1>TS2 MS") != NULL);
	const uint8_t *st = status();
	CHECK(st[13 + 23] == 0x20 && st[13 + 94] == 0x40);
	CHECK(hotspot_alt_active());

	// MS framing: the outbound bursts carry MS sync
	net_lc(MMDVM_DMR_DATA2, DMR_TYPE_VOICE_LC_HEADER, LC2);
	net_lc(MMDVM_DMR_DATA2, DMR_TYPE_TERMINATOR_LC, LC2);
	slots(8);
	CHECK(air_find(DMR_BURST_VOICE_LC_HEADER, DMR_SYNC_MS, 0) >= 0);
	slots(60);
}

// The idle beacon (dmr-roaming.md 7): off by default; on, idle bursts on the outbound slot for its duration every
// interval while nothing is repeated, and a call heard during one is repeated as usual
static void test_beacon(void)
{
	hotspot_sfr_view_t v;

	sfr_on();
	slots(400);	// 12 s
	hotspot_sfr_get_view(&v);
	CHECK(v.on && v.stats.tx_beacons == 0 && v.stats.tx_starts == 0);	// off: nothing keyed

	hotspot_sfr_set_beacon(10, 2);
	configure(true, 1);	// simplex and back: SFR mode starts again and takes the beacon
	configure(false, 1);
	CHECK(hotspot_alt_active());
	int keyed_slots = 0, first = -1, last = -1;
	for (int i = 0; i < 1100; i++) {	// 33 s
		slot();
		hotspot_sfr_get_view(&v);
		if (v.keyed) {
			keyed_slots++;
			if (first < 0) {
				first = i;
			}
			last = i;
		}
	}
	CHECK(v.stats.tx_beacons == 3 && v.stats.tx_starts == 3);
	CHECK(first >= 320 && first <= 340);			// the first one 10 s after the start
	CHECK(last >= 960 && last <= 1080);
	CHECK(keyed_slots >= 3 * 60 && keyed_slots <= 3 * 75);	// 2 s each (66 slots), plus the modem's drain
	CHECK(v.stats.tx_idle >= 3 * 30 && v.stats.tx_bursts == 0);	// idle bursts only (every other slot)
	hotspot_sfr_set_beacon(0, 2);
}

// The repeated voice's AMBE FEC as heard (sfr.rx_fec): a clean frame, one with 2 bit errors in C0, one whose C0 has 4
// (detected, lost). The bits go out as heard
static void test_rx_fec(void)
{
	uint8_t payload[DMR_VOICE_BYTES], bits[AMBE_PARAM_BITS];
	hotspot_sfr_view_t v0, v;

	for (int i = 0; i < AMBE_PARAM_BITS; i++) {
		bits[i] = (uint8_t)((i * 7 + 3) % 5 == 0);
	}
	for (int f = 0; f < 3; f++) {
		ambeFecEncode(bits, &payload[f * AMBE_FRAME_BYTES]);
	}
	payload[9] ^= 0x88;		// frame 1: air bits 0 and 4 = C0 bits 0 and 1
	payload[18] ^= 0x88;		// frame 2: C0 bits 0-3
	payload[19] ^= 0x88;
	sfr_on();
	hotspot_sfr_get_view(&v0);
	rx_lc(DMR_BURST_VOICE_LC_HEADER, LC1, 1, DMR_SYNC_TS1);
	rx_then_wait();
	voice_payload = payload;
	for (uint8_t i = 0; i < 6; i++) {
		rx_voice(i, 0, LC1, 1);
		rx_then_wait();
	}
	voice_payload = NULL;
	rx_lc(DMR_BURST_TERMINATOR_LC, LC1, 1, DMR_SYNC_TS1);
	slots(6);
	hotspot_sfr_get_view(&v);
	CHECK(v.stats.rx_repeated - v0.stats.rx_repeated == 8);
	CHECK(v.stats.rx_fec_frames - v0.stats.rx_fec_frames == 18);
	CHECK(v.stats.rx_fec_bits - v0.stats.rx_fec_bits == 12);
	CHECK(v.stats.rx_fec_lost - v0.stats.rx_fec_lost == 6);
	CHECK(v.stats.rx_fec_pos[0] == v0.stats.rx_fec_pos[0] && v.stats.rx_fec_pos[1] - v0.stats.rx_fec_pos[1] == 12 &&
	      v.stats.rx_fec_pos[2] == v0.stats.rx_fec_pos[2]);
	int n = 0;
	for (unsigned i = 0; i < sim.air_count; i++) {
		n += sim.air[i].kind == DMR_BURST_VOICE && memcmp(sim.air[i].payload, payload, sizeof(payload)) == 0;
	}
	CHECK(n == 6);			// repeated as heard
	slots(60);
}

// Voice burst F on air from burst from on: at least two, all with field
static void check_burst_f(unsigned from, const uint8_t field[4])
{
	unsigned n = 0;

	for (unsigned i = from; i < sim.air_count; i++) {
		if (sim.air[i].kind == DMR_BURST_VOICE && sim.air[i].voice_index == 5) {
			CHECK(memcmp(sim.air[i].emb, field, 4) == 0);
			n++;
		}
	}
	CHECK(n >= 2);
}

static uint32_t pi_slot, last_sent;	// the PI header heard; our last burst on air before it

static void rx_call_end(const uint8_t *pi, bool terminator)
{
	uint8_t lc[9];

	memcpy(lc, LC1, 9);
	lc[2] = pi != NULL ? DMR_SVC_PRIVACY : 0;
	for (int h = 0; h < 3; h++) {
		rx_lc(DMR_BURST_VOICE_LC_HEADER, lc, 1, DMR_SYNC_TS1);
		rx_then_wait();
	}
	if (pi != NULL) {
		dmr_burst_t b = { .kind = DMR_BURST_PI_HEADER, .sync = DMR_SYNC_TS1, .cc = 1, .ts = 1, .crc_ok = true,
				  .in_step = true, .len = 12, .rssi_dbm = -80 };

		memcpy(b.payload, pi, 12);
		pi_slot = sim.slot;
		last_sent = sim.air_count != 0 ? sim.air[sim.air_count - 1].slot : 0;
		sim_rx(&b);
		rx_then_wait();
	}
	for (int k = 0; k < 12; k++) {
		rx_voice((uint8_t)(k % 6), (uint8_t)(0x10 * (k / 6) + k), lc, 1);
		rx_then_wait();
	}
	if (terminator) {
		rx_lc(DMR_BURST_TERMINATOR_LC, lc, 1, DMR_SYNC_TS1);
		rx_then_wait();
	}
}

static void rx_call(const uint8_t *pi) { rx_call_end(pi, true); }

// An AES-256 call repeated: the PI header goes out as heard, and voice burst F names its key, which lets a radio that
// missed the header join. The clear call after it, in the same transmission's hang, names none
static void test_encrypted_call(void)
{
	static const uint8_t field[4] = { 0x44, 0x42, 0x88, 0x81 }, null_f[4];	// ALG 0x25, key ID 1
	uint8_t pi[12] = { 0x25, 0x10, 1, 0x12, 0x34, 0x56, 0x78, 0x00, 0x00, 0x09 };

	dmr_crc16_append(pi, DMR_CRC_MASK_PI);
	sfr_on();
	rx_call(pi);
	slots(6);
	int p = air_find(DMR_BURST_PI_HEADER, DMR_SYNC_TS2, 0);

	CHECK(p >= 0 && memcmp(sim.air[p].payload, pi, 12) == 0);
	check_burst_f(0, field);
	CHECK(sim.air[0].slot > pi_slot && p == 1);	// nothing sent before the PI header was heard, then one header
	CHECK(air_count_kind(DMR_BURST_VOICE, 0) == 12 && sim.empty_slots <= 1);
	for (int k = 1; k < 12; k++) {	// an empty slot may follow the PI header, none falls in the voice
		CHECK(sim.air[p + 1 + k].slot - sim.air[p + k].slot == 2);
	}

	unsigned from = sim.air_count;

	rx_call(NULL);
	slots(6);
	CHECK(sim.tx_begins == 1);	// one transmission
	check_burst_f(from, null_f);

	// An AES call in its hang: the repeater is off well before the PI header
	from = sim.air_count;
	rx_call(pi);
	slots(6);
	CHECK(sim.tx_begins == 2 && pi_slot - last_sent >= 4);
	check_burst_f(from, field);
	slots(60);

	// The clear call's header missed: repeated from its embedded LC, it doesn't carry the AES call's key either. The
	// AES call ends with its terminator, then without one
	for (int lost = 0; lost < 2; lost++) {
		rx_call_end(pi, lost == 0);
		slots(lost ? 20 : 6);
		from = sim.air_count;
		unsigned begins = sim.tx_begins;

		for (int k = 0; k < 18; k++) {
			rx_voice((uint8_t)(k % 6), (uint8_t)(0x20 + k), LC1, 1);
			rx_then_wait();
		}
		rx_lc(DMR_BURST_TERMINATOR_LC, LC1, 1, DMR_SYNC_TS1);
		slots(6);
		CHECK(sim.tx_begins == begins);	// still the same transmission
		check_burst_f(from, null_f);
		slots(60);
	}
}

// An encrypted call held through a long header run, the beacon due meanwhile: nothing is sent before the PI header. Its
// silence is the same voice in each superframe (basic privacy), and our copy goes out late enough to look like an echo
static void test_held_call(void)
{
	hotspot_sfr_view_t v;
	uint8_t pi[12] = { 0x25, 0x10, 1, 0x12, 0x34, 0x56, 0x78, 0x00, 0x00, 0x09 }, lc[9];

	dmr_crc16_append(pi, DMR_CRC_MASK_PI);
	memcpy(lc, LC1, 9);
	lc[2] = DMR_SVC_PRIVACY;
	reset_world();
	hotspot_sfr_set_beacon(10, 2);
	host(MMDVM_GET_VERSION, NULL, 0);
	configure(false, 1);
	set_freq(438500000, 438500000);
	slots(325);	// the beacon is due in test_beacon's slots 320 to 340
	hotspot_sfr_get_view(&v);
	CHECK(v.stats.tx_beacons == 0);
	for (int h = 0; h < 8; h++) {
		rx_lc(DMR_BURST_VOICE_LC_HEADER, lc, 1, DMR_SYNC_TS1);
		rx_then_wait();
	}
	hotspot_sfr_get_view(&v);
	CHECK(v.stats.tx_beacons == 0 && v.stats.tx_starts == 0);
	dmr_burst_t b = { .kind = DMR_BURST_PI_HEADER, .sync = DMR_SYNC_TS1, .cc = 1, .ts = 1, .crc_ok = true,
			  .in_step = true, .len = 12, .rssi_dbm = -80 };

	memcpy(b.payload, pi, 12);
	sim_rx(&b);
	rx_then_wait();
	for (int k = 0; k < 24; k++) {
		rx_voice((uint8_t)(k % 6), 0x20, lc, 1);
		rx_then_wait();
	}
	rx_lc(DMR_BURST_TERMINATOR_LC, lc, 1, DMR_SYNC_TS1);
	slots(12);
	hotspot_sfr_get_view(&v);
	CHECK(v.stats.rx_echo == 0 && v.stats.tx_starts == 1);
	CHECK(air_count_kind(DMR_BURST_VOICE, 0) == 24);
	hotspot_sfr_set_beacon(0, 2);
}

// A clear call's delay is that of a call in progress, however long the key-up takes and whatever of the hang is still
// queued: a header copy behind one not sent yet isn't repeated, as it would delay all of the call
static void test_clear_call_delay(void)
{
	for (int wait = 0; wait <= 2; wait += 2) {
		sfr_on();
		sim.start_wait = (uint8_t)wait;
		for (int call = 0; call < 2; call++) {	// from idle, then in the hang
			unsigned from = sim.air_count, v = 0;
			uint32_t heard[12];

			for (int h = 0; h < 3; h++) {
				rx_lc(DMR_BURST_VOICE_LC_HEADER, call ? LC2 : LC1, 1, DMR_SYNC_TS1);
				rx_then_wait();
			}
			for (int k = 0; k < 12; k++) {
				heard[k] = sim.slot;
				rx_voice((uint8_t)(k % 6), (uint8_t)(0x40 * call + 0x10 * (k / 6) + k), call ? LC2 : LC1, 1);
				rx_then_wait();
			}
			rx_lc(DMR_BURST_TERMINATOR_LC, call ? LC2 : LC1, 1, DMR_SYNC_TS1);
			slots(6);
			CHECK(sim.tx_begins == 1);
			CHECK(air_count_kind(DMR_BURST_VOICE_LC_HEADER, from) >= 2);
			for (unsigned i = from; i < sim.air_count; i++) {
				if (sim.air[i].kind == DMR_BURST_VOICE && v < 12) {
					CHECK(sim.air[i].voice_index == v % 6 && sim.air[i].slot - heard[v] == 2);
					v++;
				}
			}
			CHECK(v == 12);
		}
		slots(100);
	}
	sim.start_wait = 0;
}

// A header copy is dropped only for the same call's header, and that one goes out
static void test_header_kept(void)
{
	hotspot_sfr_view_t v;

	// The start fails with the first header in the modem, the copies already dropped
	for (int done = 0; done < 2; done++) {
		sfr_on();
		sim.start_wait = 4;
		for (int h = 0; h < 3; h++) {
			rx_lc(DMR_BURST_VOICE_LC_HEADER, LC1, 1, DMR_SYNC_TS1);
			if (h == 2) {
				CHECK(sim.tx_begins == 1 && sim.air_count == 0);
				sim.start_wait = 0;
				sim.tx_active = false;
				sim.q_count = 0;
				sim_event(done ? DMR_EV_TX_DONE : DMR_EV_TX_REJECTED, 0);
			}
			rx_then_wait();
		}
		for (int k = 0; k < 12; k++) {
			rx_voice((uint8_t)(k % 6), (uint8_t)(0x10 * (k / 6) + k), LC1, 1);
			rx_then_wait();
		}
		rx_lc(DMR_BURST_TERMINATOR_LC, LC1, 1, DMR_SYNC_TS1);
		slots(8);
		CHECK(sim.air[0].kind == DMR_BURST_VOICE_LC_HEADER && memcmp(sim.air[0].payload, LC1, 9) == 0);
		CHECK(air_count_kind(DMR_BURST_VOICE_LC_HEADER, 0) == 1 && air_count_kind(DMR_BURST_VOICE, 0) == 12);
		hotspot_sfr_get_view(&v);
		CHECK(v.stats.rx_repeated == 14 && v.stats.rx_duplicate == 2);
		slots(100);
	}

	// The first caller's terminator missed, a second caller's headers behind the first one's
	sfr_on();
	sim.start_wait = 4;
	rx_lc(DMR_BURST_VOICE_LC_HEADER, LC1, 1, DMR_SYNC_TS1);
	rx_then_wait();
	rx_lc(DMR_BURST_VOICE_LC_HEADER, LC2, 1, DMR_SYNC_TS1);
	rx_then_wait();
	sim.start_wait = 0;
	slots(8);
	CHECK(air_count_kind(DMR_BURST_VOICE_LC_HEADER, 0) == 2);
	CHECK(memcmp(sim.air[0].payload, LC1, 9) == 0 && memcmp(sim.air[1].payload, LC2, 9) == 0);
	slots(100);
}

// The same for an encrypted call, refused with its header and PI header in the modem or the PI header alone, soon or once
// the queue is full: header, PI header and key go out again
static void test_pi_header_kept(void)
{
	static const uint8_t field[4] = { 0x44, 0x42, 0x88, 0x81 };	// ALG 0x25, key ID 1
	uint8_t pi[12] = { 0x25, 0x10, 1, 0x12, 0x34, 0x56, 0x78, 0x00, 0x00, 0x09 };
	uint8_t lc[9];

	dmr_crc16_append(pi, DMR_CRC_MASK_PI);
	memcpy(lc, LC1, 9);
	lc[2] = DMR_SVC_PRIVACY;
	for (int c = 0; c < 3; c++) {
		int refused = c == 2 ? 20 : 1;	// at this voice burst

		sfr_on();
		sim.start_wait = c == 1 ? 0 : 60;
		for (int h = 0; h < 3; h++) {
			rx_lc(DMR_BURST_VOICE_LC_HEADER, lc, 1, DMR_SYNC_TS1);
			rx_then_wait();
		}
		dmr_burst_t b = { .kind = DMR_BURST_PI_HEADER, .sync = DMR_SYNC_TS1, .cc = 1, .ts = 1, .crc_ok = true,
				  .in_step = true, .len = 12, .rssi_dbm = -80 };

		memcpy(b.payload, pi, 12);
		sim_rx(&b);
		if (c == 1) {
			for (int i = 0; i < 6 && sim.air_count == 0; i++) {
				slots(1);
			}
			refused = 0;
		} else {
			rx_then_wait();
		}
		unsigned from = 0;

		for (int k = 0; k < 36; k++) {
			if (k == refused) {
				from = sim.air_count;
				CHECK(sim.tx_begins == 1 && from == (c == 1 ? 1 : 0));
				sim.start_wait = 0;
				sim.tx_active = false;
				sim.q_count = 0;
				sim_event(DMR_EV_TX_REJECTED, 0);
			}
			rx_voice((uint8_t)(k % 6), (uint8_t)(k + 1), lc, 1);
			rx_then_wait();
		}
		rx_lc(DMR_BURST_TERMINATOR_LC, lc, 1, DMR_SYNC_TS1);
		slots(40);
		CHECK(sim.air[from].kind == DMR_BURST_VOICE_LC_HEADER && sim.air[from + 1].kind == DMR_BURST_PI_HEADER);
		CHECK(memcmp(sim.air[from + 1].payload, pi, 12) == 0);
		CHECK(air_count_kind(DMR_BURST_PI_HEADER, from) == 1 && air_count_kind(DMR_BURST_VOICE_LC_HEADER, from) == 1);
		check_burst_f(from, field);
		slots(100);
	}
}

// The task late in the hang time, and the modem out of bursts: it ends the transmission. The repeater keys again for the
// rest of the hang, and the next call is repeated
static void test_late_in_the_hang(void)
{
	hotspot_sfr_view_t v;

	sfr_on();
	sim.end_on_underflow = true;
	rx_call(NULL);
	slots(8);
	CHECK(sim.tx_begins == 1);
	sim_event(DMR_EV_TX_DONE, 0);	// an earlier, aborted transmission's: this one goes on
	slots(2);
	CHECK(sim.tx_begins == 1 && sim.tx_active);
	hotspot_sfr_get_view(&v);
	CHECK(v.keyed && v.stats.tx_rejected == 0);
	for (int i = 0; i < 6; i++) {
		sim_slot();
		now += 30;
	}
	CHECK(!sim.tx_active);
	slots(6);
	CHECK(sim.tx_begins == 2 && sim.tx_active);
	slots(100);
	hotspot_sfr_get_view(&v);
	CHECK(!v.keyed && !sim.tx_active);
	unsigned from = sim.air_count;

	rx_call(NULL);
	slots(8);
	CHECK(air_count_kind(DMR_BURST_VOICE, from) == 12);
	sim.end_on_underflow = false;
}

int main(void)
{
	test_trigger();
	test_rf_call();
	test_net_stream();
	test_net_retry();
	test_net_termination();
	test_net_voice_order();
	test_net_embedded_lc();
	test_rf_priority();
	test_silent_call();
	test_keyed_voice_rejoin();
	test_silent_call_split();
	test_split_lost_echo();
	test_rx_fec();
	test_encrypted_call();
	test_echo_and_late_entry();
	test_uplink_faults();
	test_vendor();
	test_beacon();
	test_held_call();
	test_clear_call_delay();
	test_header_kept();
	test_pi_header_kept();
	test_late_in_the_hang();
	printf("# " SUITE ": %d checks, %s\n", checks, failures ? "FAILED" : "PASSED");
	return failures != 0;
}
