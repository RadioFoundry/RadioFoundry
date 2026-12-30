// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BT01 speaker microphone's link (drivers/accessory/bt01.h): the link opens on id 1 and is answered, every request
// is answered (settings blocks at their lengths, with the radio's channel in them), V frames carry PTT and keys,
// the radio's pushes wait for the start-up reads and go once each, a gap apart, the timeout lets PTT go,
// every payload carries its sum; the cable's frames assembled from bytes (CR LF inside a payload, noise, a length of
// 1 to 3 digits)
#include <stdio.h>
#include "accessory/bt01.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static const uint8_t open_pl[] = { 0x01, 'A', 'N', 'Y', '-', 'U', 'V', ' ', 'C', 'O', 'M', ' ', 'M', 'O', 'D', 'E' };
static const uint8_t check_end[] = { 0x64, 'C', 'O', 'M', ' ', 'C', 'H', 'E', 'C', 'K', ' ', 'E', 'N', 'D' };

static hal_bt_mic_view_t view;
static hal_bt_mic_fix_t fix = { .alt_m = INT32_MIN, .utc_hms = 0xFFFFFFFFu, .speed_kmh = 0xFFFFu };
static uint8_t out[BT01_OUT];

static void pl(bt01_t *m, const uint8_t *p, uint16_t n)
{
	bt01_payload(m, p, n < BT01_KEEP ? n : BT01_KEEP, n);
}

static void v_frame(bt01_t *m, uint8_t ptt, uint8_t key, uint8_t state)
{
	uint8_t p[23] = { 0x56, ptt, key, state, 0 };
	pl(m, p, sizeof(p));
}

// The core's other zones: zone 2 "Two" with 4 channels, none past it
static bt01_zone_t zc = { .index = BT01_NO_ZONE };	// the core's last answer about another zone

// The microphone asked about zone index: nothing goes out until the core answers (zone 2 "Two" with 4 channels, no
// others), then the answer does
static int ask_answered(bt01_t *m, uint8_t index)
{
	if (bt01_ask_zone(m, &view, &zc) != index || bt01_next(m, &view, "", &zc, &fix, 0, out) != 0) {
		return 0;
	}
	memset(&zc, 0, sizeof(zc));
	zc.index = index;
	if (index == 2u) {
		memcpy(zc.name, "Two", 3);
		zc.size = 4;
	}
	return bt01_ask_zone(m, &view, &zc) == BT01_NO_ZONE;
}

static uint16_t next(bt01_t *m, uint32_t now)
{
	memset(out, 0xEE, sizeof(out));
	uint16_t n = bt01_next(m, &view, "BT Soft Ver:1.0", &zc, &fix, now, out);
	if (n != 0u) {
		CHECK(n <= BT01_OUT);
		CHECK(out[n - 1u] == bt01_sum(out, (uint16_t)(n - 1u)));
	}
	return n;
}

// The next payload is the answer 03 id arg 00 and its sum
static int is_ack(bt01_t *m, uint8_t id, uint8_t arg)
{
	uint16_t n = next(m, 0);
	return n == 5 && out[0] == 0x03 && out[1] == id && out[2] == arg && out[3] == 0;
}

static void set_view(void)
{
	memset(&view, 0, sizeof(view));
	strcpy(view.name, "SAE Operations");
	view.mode = RADIO_MODE_DMR;
	view.cc = 2;
	view.ts = 1;
	view.rx_10hz = 46737500;
	view.tx_10hz = 46737500;
	view.pos = 1;
	view.dst = 201;
	view.backlight = 2;
	view.zone = 1;
	view.zones = 3;
	view.zone_size = 5;
	strcpy(view.zone_name, "SAE");
	view.group = true;
}

static void test_session(void)
{
	bt01_t m;
	bt01_init(&m);
	set_view();
	CHECK(next(&m, 0) == 0);
	v_frame(&m, 1, 0, 1);
	CHECK(m.linked && m.checked && m.ptt && is_ack(&m, 0x56, 0));	// linked before the radio started; no TX yet
	CHECK(next(&m, 1000) == 3 && out[0] == 0x5B && out[1] == 0);	// linked again: the speaker as it is now first
	CHECK(next(&m, 1000 + BT01_PUSH_GAP_MS) == 16 && out[0] == 0x5A);	// then the PTT change: status
	uint8_t a5a[3] = { 0x03, 0x5A, 0x00 };
	pl(&m, a5a, 3);
	v_frame(&m, 0, 0, 0);
	CHECK(is_ack(&m, 0x56, 0));
	CHECK(next(&m, 2000) == 16 && out[0] == 0x5A && out[3] == 0);
	pl(&m, a5a, 3);
	{	// a channel step after an idle timeout (Bluetooth is silent when idle): its channel push still goes
		bt01_t c;
		bt01_init(&c);
		const uint8_t up[6] = { 0x04, 0x2C, 0x01, 0x55, 0x01, 0x01 };
		pl(&c, up, 6);
		CHECK(c.linked && c.checked && c.acts == 1);
	}
	pl(&m, open_pl, sizeof(open_pl));
	CHECK(m.linked);
	CHECK(next(&m, 0) == 5 && memcmp(out, "\x03\x01\x00\x00\x04", 5) == 0);
	CHECK(!bt01_tick(&m, 1000));
	v_frame(&m, 1, 0, 1);
	view.call = HAL_BT_MIC_TX;		// PTT down: the answer says whether the radio transmits
	CHECK(m.ptt);
	CHECK(next(&m, 0) == 5 && out[1] == 0x56 && out[2] == 1 && out[4] == 0x5A);
	v_frame(&m, 0, 0, 0);			// a release while still transmitting: 0
	CHECK(is_ack(&m, 0x56, 0));
	view.call = HAL_BT_MIC_IDLE;
	v_frame(&m, 1, 0, 1);			// refused (TX inhibited, out of band): 0
	CHECK(is_ack(&m, 0x56, 0));
	v_frame(&m, 0, 0, 0);
	CHECK(!m.ptt && is_ack(&m, 0x56, 0));
	v_frame(&m, 0, 0x0E, 1);
	CHECK(m.key == 0x0E);
	v_frame(&m, 0, 0x0E, 2);
	CHECK(m.key == 0x0E);
	v_frame(&m, 0, 0x0E, 0);
	CHECK(m.key == 0);
	m.ack_due = false;
	uint8_t s8[23] = { 0x08, 0x3F, 0x01 };
	pl(&m, s8, sizeof(s8));
	CHECK(is_ack(&m, 0x08, 0));
	CHECK(m.acts == 1 && m.act.id == 0x08 && m.act.what == 0x3F && m.act.p1 == 1);
	uint8_t val = 0xFF;
	CHECK(bt01_setting(&m.act, &val, 5, 0) == HAL_BT_MIC_SET_NONE);
	// a zone pick as the microphone sends it: selector, value, then bytes the radio ignores
	const bt01_act_t zone = { 0x08, 0x39, 0x07, 0x88 }, light = { 0x08, 0x0C, 0x03, 0 }, dark = { 0x08, 0x0C, 5, 0 };
	CHECK(bt01_setting(&zone, &val, 5, 0) == HAL_BT_MIC_SET_ZONE && val == 7);
	CHECK(bt01_setting(&light, &val, 5, 0) == HAL_BT_MIC_SET_BACKLIGHT && val == 3);
	CHECK(bt01_setting(&dark, &val, 5, 0) == HAL_BT_MIC_SET_NONE);
	uint8_t w[145] = { 0x57, 0x3C, 0x01 };
	pl(&m, w, sizeof(w));
	CHECK(is_ack(&m, 0x57, 0x3C));		// W comes back with its type
	CHECK(m.acts == 2 && m.act.id == 0x57 && m.act.what == 0x3C && m.act.p1 == 1);
	uint8_t ka = 0x61;
	pl(&m, &ka, 1);
	CHECK(is_ack(&m, 0x61, 0));
	bt01_payload(&m, &ka, 0, 0);		// an empty payload is nothing
	CHECK(next(&m, 0) == 0);
	CHECK(bt01_keypad(0x01) == 0 && bt01_keypad(0x0A) == 9 && bt01_keypad(0x0C) == 11 && bt01_keypad(0x11) == 15);
	CHECK(bt01_keypad(0x0D) == -1 && bt01_keypad(0x1B) == 14 && bt01_keypad(0x00) == -1 && bt01_keypad(0x40) == -1);
}

// The start-up reads: each block at its length, the radio's channel in it; then the pushes, one at a time
static void test_blocks(void)
{
	bt01_t m;
	bt01_init(&m);
	set_view();
	pl(&m, open_pl, sizeof(open_pl));
	CHECK(next(&m, 0) == 5);
	uint8_t rq[2] = { 0x04, 0x02 };
	pl(&m, rq, 2);
	CHECK(next(&m, 0) == 2u + 0x1Eu + 1u && out[0] == 0x04 && out[1] == 0x02 && memcmp(out + 2, "BT Soft", 7) == 0);
	CHECK(next(&m, 0) == 0);		// no pushes before COM CHECK END
	rq[1] = 0x09;
	pl(&m, rq, 2);
	CHECK(next(&m, 0) == 2u + 0xA0u + 1u && out[2 + 63] == BT01_SIDE_P1 && out[2 + 70] == BT01_MIC_LEVEL);	// 163 bytes, as stock
	rq[1] = 0x03;				// only 04 sel
	pl(&m, rq, 2);
	CHECK(next(&m, 0) == 3 && out[0] == 0x04 && out[1] == 0x03 && out[2] == 0x07);
	rq[1] = 0x26;				// the longest
	pl(&m, rq, 2);
	CHECK(next(&m, 0) == 2u + 0xA9u + 1u);
	rq[1] = 0x2C;
	pl(&m, rq, 2);
	CHECK(next(&m, 0) == 2u + 0x75u + 1u && out[2 + 0x43] == 0 && out[2 + 0x44] == 1);
	CHECK(out[2 + 0x45] == 0 && out[2 + 0x46] == 0 && out[2 + 0x47] == 0);	// the tail: its place, its entry
	CHECK(memcmp(out + 2 + 0x4D, "SAE Operations", 14) == 0);
	CHECK(memcmp(out + 2, "\x46\x73\x75\x00", 4) == 0);	// 467.375 MHz in BCD of 10 Hz
	CHECK((out[2 + 8] & 3) == 1 && out[2 + 0x20] == 2 && out[2 + 0x21] == 0);
	CHECK(memcmp(out + 2 + 0x23, "SAE Operations", 14) == 0);
	CHECK((out[2 + 8] & 0x10) == 0);
	{	// a 25 kHz FM channel says so, and the change goes out
		hal_bt_mic_view_t was = view;
		view.wide = 1;
		CHECK(bt01_diff(&was, &view) == BT01_P_CHANNEL);
		uint8_t d[0x75] = { 0 };
		bt01_channel(d, &view);
		CHECK((d[8] & 0x10) != 0);
		hal_bt_mic_side_t o = { .mode = RADIO_MODE_FM, .wide = 1, .number = 4000 };
		memset(d, 0, sizeof(d));
		bt01_channel_other(d, &o);
		CHECK(d[8] == 0x10 && d[0x43] == 4000 >> 8 && d[0x44] == (4000 & 0xFF));
		view = was;
	}
	rq[1] = 0x6F;				// beyond the table
	pl(&m, rq, 2);
	CHECK(next(&m, 0) == 3);
	pl(&m, check_end, sizeof(check_end));
	CHECK(m.checked && is_ack(&m, 0x64, 0));
	CHECK(next(&m, 1000) == 0);		// the start-up reads gave it all: no push until something changes
	{	// the zone: its channels numbered by their place in it, which zones exist, its name and index
		uint8_t r3[3] = { 0x04, 0x26, 0x00 };
		pl(&m, r3, 3);
		CHECK(next(&m, 0) == 2u + 0xA9u + 1u && out[2] == 0);
		CHECK(out[3] == 0 && out[4] == 0 && out[5] == 1 && out[11] == 4 && out[12] == 0 && out[13] == 0xFF);
		r3[2] = 1;
		pl(&m, r3, 3);
		CHECK(next(&m, 0) == 2u + 0xA9u + 1u && out[2] == 1 && out[3] == 0xFF);
		r3[1] = 0x16;
		pl(&m, r3, 3);
		CHECK(next(&m, 0) == 2u + 0x64u + 1u && out[2] == 0x1F && out[3] == 0);
		r3[1] = 0x17;
		pl(&m, r3, 3);
		CHECK(next(&m, 0) == 2u + 0x64u + 1u && out[2] == 0);
		r3[1] = 0x11;
		pl(&m, r3, 3);
		CHECK(next(&m, 0) == 2u + 0x40u + 1u && out[2] == 0x07 && out[3] == 0);
		r3[1] = 0x29;
		pl(&m, r3, 3);
		CHECK(next(&m, 0) == 2u + 0x22u + 1u && memcmp(out + 2, "SAE\0", 4) == 0);
		CHECK(out[2 + 0x20] == 1 && out[2 + 0x21] == 0);
		r3[1] = 0x50;
		pl(&m, r3, 3);
		CHECK(next(&m, 0) == 2u + 2u + 1u && out[2] == 0 && out[3] == 0);
		r3[1] = 0x05;
		pl(&m, r3, 3);
		CHECK(next(&m, 0) == 2u + 0x60u + 1u && out[2 + 0x17] == 1 && out[2 + 0x18] == 1 && out[2 + 0x1D] == 2);
	}
	// the pushes: once each, BT01_PUSH_GAP_MS apart, never sent again (the microphone doesn't acknowledge them)
	// (after RadioFoundry's hello: a stock microphone's are in test_stock)
	bt01_ours(&m);
	hal_bt_mic_view_t was = view;
	view.call = HAL_BT_MIC_RX;
	view.src = 3101276;
	CHECK(bt01_diff(&was, &view) == BT01_P_CALL);
	bt01_changed(&m, bt01_diff(&was, &view));
	CHECK(next(&m, 1000) == 18 && out[0] == 0x5E && out[1 + 5] == 2);
	CHECK(memcmp(out + 1 + 7, "\x03\x10\x12\x76", 4) == 0 && out[1 + 11] == 0);
	CHECK(memcmp(out + 1 + 12, "\x00\x00\x02\x01", 4) == 0);
	CHECK(next(&m, 1000 + BT01_PUSH_GAP_MS - 1) == 0);
	CHECK(next(&m, 1000 + BT01_PUSH_GAP_MS) == 16 && out[0] == 0x5A);
	CHECK(next(&m, 1000 + 2 * BT01_PUSH_GAP_MS - 1) == 0);
	CHECK(next(&m, 1000 + 2 * BT01_PUSH_GAP_MS) == 16 && out[0] == 0x5A);	// once more: a lost one leaves the TX lamp on
	CHECK(next(&m, 5000) == 0);
	// a request comes ahead of the gap, and any payload restarts the gap
	bt01_changed(&m, 0);
	pl(&m, rq, 2);
	CHECK(next(&m, 5000) == 3 && out[0] == 0x04);
	CHECK(next(&m, 5000 + BT01_PUSH_GAP_MS - 1) == 0);
	CHECK(next(&m, 5000 + BT01_PUSH_GAP_MS) == 16 && out[0] == 0x5A);
	// a channel step: the channel record and its place
	was = view;
	view.pos = 3;
	view.rx_10hz = 46146250;
	CHECK(bt01_diff(&was, &view) == BT01_P_CHANNEL);
	bt01_changed(&m, bt01_diff(&was, &view));
	uint8_t seq[8], k = 0;
	for (uint32_t t = 6000; t < 9000; t += BT01_PUSH_GAP_MS) {
		if (next(&m, t) != 0u && k < sizeof(seq)) {
			seq[k++] = out[0] == 0x04 ? out[1] : out[0];
			if (out[0] == 0x04 && out[1] == 0x2C) {
				CHECK(out[2 + 0x43] == 0 && out[2 + 0x44] == 3 && out[2 + 0x45] == 2);
			}
			if (out[0] == 0x04 && out[1] == 0x50) {
				CHECK(out[2] == 2 && out[3] == 2);
			}
		}
	}
	CHECK(k == 3 && seq[0] == 0x5A && seq[1] == 0x2C && seq[2] == 0x50);
	// another zone: its name and channels, then the channel
	was = view;
	view.zone = 2;
	view.zone_size = 2;
	view.pos = 1;
	strcpy(view.zone_name, "Ham");
	CHECK(bt01_diff(&was, &view) == (BT01_P_ZONE | BT01_P_CHANNEL));
	bt01_changed(&m, bt01_diff(&was, &view));
	k = 0;
	unsigned pages = 0;
	for (uint32_t t = 10000; t < 13000; t += BT01_PUSH_GAP_MS) {
		if (next(&m, t) != 0u && k < sizeof(seq)) {
			seq[k++] = out[0] == 0x04 ? out[1] : out[0];
			if (out[0] == 0x04 && out[1] == 0x29) {
				CHECK(memcmp(out + 2, "Ham\0", 4) == 0 && out[2 + 0x20] == 2);
			}
			if (out[0] == 0x04 && out[1] == 0x26) {
				CHECK(out[2] == pages++);
				CHECK(out[2] != 0 || (out[5] == 1 && out[7] == 0xFF));
			}
		}
	}
	CHECK(k == 7 && seq[0] == 0x5A && seq[1] == 0x29 && seq[2] == 0x26 && seq[5] == 0x2C && seq[6] == 0x50);
}

// The microphone's zone list (the count, any zone's name and channels), typed entry and channel up or down
static void test_zone_list(void)
{
	bt01_t m;
	bt01_init(&m);
	set_view();
	pl(&m, open_pl, sizeof(open_pl));
	CHECK(next(&m, 0) == 5);
	uint8_t rq[6] = { 0x04, 0x1B };
	pl(&m, rq, 2);
	CHECK(next(&m, 0) == 2u + 0x41u + 1u && out[2 + 0x22] == 3);	// the zone count: the list's rows
	rq[1] = 0x2B;
	rq[2] = 1;				// the zone in use: its own name
	pl(&m, rq, 3);
	CHECK(next(&m, 0) == 2u + 0x20u + 1u && memcmp(out + 2, "SAE\0", 4) == 0);
	rq[2] = 2;				// another: from the core
	pl(&m, rq, 3);
	CHECK(ask_answered(&m, 2));
	CHECK(next(&m, 0) == 2u + 0x20u + 1u && memcmp(out + 2, "Two\0", 4) == 0);
	rq[2] = 7;				// none there: empty, the microphone shows "Zone 8"
	pl(&m, rq, 3);
	CHECK(ask_answered(&m, 7));
	CHECK(next(&m, 0) == 2u + 0x20u + 1u && out[2] == 0);
	rq[1] = 0x27;				// zone 2's channels, page 0 of 50 entries: 0..3
	rq[2] = 2;
	rq[3] = 0;
	pl(&m, rq, 4);
	CHECK(ask_answered(&m, 2));
	CHECK(next(&m, 0) == 2u + 0x65u + 1u && out[2] == 0 && out[3] == 0 && out[4] == 0 && out[9] == 3);
	CHECK(out[11] == 0xFF && out[12] == 0xFF);
	rq[3] = 1;				// page 1: empty, its number echoed; the answer kept
	pl(&m, rq, 4);
	CHECK(bt01_ask_zone(&m, &view, &zc) == BT01_NO_ZONE);
	CHECK(next(&m, 0) == 2u + 0x65u + 1u && out[2] == 1 && out[3] == 0xFF);
	rq[2] = 1;				// the zone in use: 5 channels
	rq[3] = 0;
	pl(&m, rq, 4);
	CHECK(next(&m, 0) == 2u + 0x65u + 1u && out[3 + 8] == 4 && out[3 + 10] == 0xFF);
	// typed entry: the entry at a position, the position of a channel number
	const uint8_t at[5] = { 0x04, 0x26, 0x55, 3, 0 }, past[5] = { 0x04, 0x26, 0x55, 5, 0 };
	const uint8_t find[5] = { 0x04, 0x26, 0x66, 2, 0 };
	pl(&m, at, 5);
	CHECK(next(&m, 0) > 5u && out[2] == 0x55 && out[3] == 0 && out[4] == 3);
	pl(&m, past, 5);
	CHECK(next(&m, 0) > 5u && out[3] == 0xFF && out[4] == 0xFF);
	pl(&m, find, 5);
	CHECK(next(&m, 0) > 5u && out[2] == 0x66 && out[3] == 0 && out[4] == 1);
	// channel up: no answer until the channel changed; the core gets the position
	const uint8_t up[6] = { 0x04, 0x2C, 0x01, 0x55, 0x01, 0x01 };
	pl(&m, up, 6);
	CHECK(next(&m, 0) == 0 && m.acts == 1);
	// the same step sent again before the channel record went (a busy channel, the record a second late): a resend,
	// not a second step (#1805: 1, 2, 3, 5)
	m.acts = 0;
	pl(&m, up, 6);
	CHECK(next(&m, 0) == 0 && m.acts == 0);
	const uint8_t rec[6] = { 0x04, 0x2C, 0x07, 0x00, 0x00, 0x00 };
	pl(&m, rec, 6);
	CHECK(next(&m, 0) == 2u + 0x75u + 1u && !m.go_wait);	// the record went: the next step is a new one
	pl(&m, up, 6);
	CHECK(next(&m, 0) == 0 && m.acts == 1);
	// with no record at all, the same step counts as new again after BT01_GO_WAIT
	m.acts = 0;
	bt01_tick(&m, 100000);
	pl(&m, up, 6);
	CHECK(m.acts == 0);
	bt01_tick(&m, 100000 + 3900);
	pl(&m, up, 6);
	CHECK(m.acts == 0);
	bt01_tick(&m, 100000 + 4100);
	pl(&m, up, 6);
	CHECK(m.acts == 1);
	uint8_t val = 0xFF;
	CHECK(bt01_setting(&m.act, &val, 5, 0) == HAL_BT_MIC_SET_CHANNEL && val == 1);
	const bt01_act_t wrap_up = { 0x04, 0x2C, 5, 1 }, wrap_down = { 0x04, 0x2D, 0xF9, 0 };
	CHECK(bt01_setting(&wrap_up, &val, 5, 0) == HAL_BT_MIC_SET_CHANNEL && val == 0);
	CHECK(bt01_setting(&wrap_down, &val, 5, 0) == HAL_BT_MIC_SET_CHANNEL && val == 4);
	CHECK(bt01_setting(&wrap_down, &val, 0, 0) == HAL_BT_MIC_SET_NONE);	// the VFO: no zone to step
	// on a channel: one step from the radio's own place, whatever the microphone asked (its copy may be wrong)
	const bt01_act_t asks0_up = { 0x04, 0x2C, 0, 1 }, asks0_down = { 0x04, 0x2C, 0, 0 };
	CHECK(bt01_setting(&asks0_up, &val, 5, 3) == HAL_BT_MIC_SET_CHANNEL && val == 3);
	CHECK(bt01_setting(&asks0_down, &val, 5, 3) == HAL_BT_MIC_SET_CHANNEL && val == 1);
	CHECK(bt01_setting(&asks0_up, &val, 5, 5) == HAL_BT_MIC_SET_CHANNEL && val == 0);
	CHECK(bt01_setting(&asks0_down, &val, 5, 1) == HAL_BT_MIC_SET_CHANNEL && val == 4);
	// a plain 0x2C read still answers at once
	const uint8_t rd[6] = { 0x04, 0x2C, 0x07, 0x00, 0x00, 0x00 };
	pl(&m, rd, 6);
	CHECK(next(&m, 0) == 2u + 0x75u + 1u);
	// a zone pick: its name and channel wait until the radio shows the new zone, not the old one's
	const uint8_t zname[6] = { 0x04, 0x29, 0, 0, 0, 0 };
	bt01_zone_picked(&m, 2, &view, 1000);
	pl(&m, zname, 6);
	CHECK(next(&m, 1000) == 0);
	view.zone = 2;
	memcpy(view.zone_name, "Two", 4);
	bt01_zone_shown(&m, &view);
	CHECK(next(&m, 1000) == 2u + 0x22u + 1u && memcmp(out + 2, "Two\0", 4) == 0 && out[2 + 0x20] == 2);
	// one the radio never shows: answered with what it shows after the wait
	bt01_zone_picked(&m, 3, &view, 5000);
	pl(&m, zname, 6);
	(void)bt01_tick(&m, 5000);
	CHECK(next(&m, 5000) == 0);
	(void)bt01_tick(&m, 5000 + BT01_ZONE_WAIT * 16u + 16u);
	CHECK(next(&m, 5000 + BT01_ZONE_WAIT * 16u + 16u) == 2u + 0x22u + 1u && out[2 + 0x20] == 2);
	bt01_zone_picked(&m, 2, &view, 9000);	// the zone in use: nothing to wait for
	CHECK(m.zone_to == BT01_NO_ZONE);
	set_view();
}

static void test_timeout(void)
{
	bt01_t m;
	bt01_init(&m);
	pl(&m, open_pl, sizeof(open_pl));
	(void)bt01_tick(&m, 100);
	v_frame(&m, 1, 0x10, 1);
	(void)bt01_tick(&m, 2000);
	CHECK(!bt01_tick(&m, 2000 + BT01_TIMEOUT_MS - 1));
	CHECK(m.ptt && m.linked);
	CHECK(bt01_tick(&m, 2000 + BT01_TIMEOUT_MS));
	CHECK(!m.ptt && m.key == 0 && m.linked);	// PTT and the key go; the session stays (silent when idle)
	CHECK(!bt01_tick(&m, 99999));
	bt01_changed(&m, BT01_P_CHANNEL);	// a change on the radio still reaches the idle microphone
	CHECK(next(&m, 99999) > 0);
	pl(&m, open_pl, sizeof(open_pl));
	bt01_leave(&m);
	CHECK(!m.linked && next(&m, 0) == 2 && out[0] == 0x62 && out[1] == 0x62);
	CHECK(next(&m, 0) == 0);
	bt01_leave(&m);				// not linked: nothing to tell
	CHECK(next(&m, 0) == 0);
}

// A hold ends 60 s after PTT went down, even with frames still coming: a lost release never keys for long
static void test_ptt_cap(void)
{
	bt01_t m;
	bt01_init(&m);
	pl(&m, open_pl, sizeof(open_pl));
	v_frame(&m, 1, 0, 0);
	(void)bt01_tick(&m, 1000);
	uint32_t t = 1000;
	for (; t < 1000u + 59000u; t += 4000u) {
		static const uint8_t ka = 0x61;
		pl(&m, &ka, 1);
		(void)bt01_tick(&m, t);
		CHECK(m.ptt);
	}
	static const uint8_t ka = 0x61;
	pl(&m, &ka, 1);
	(void)bt01_tick(&m, 1000u + 60000u + 16u);
	CHECK(!m.ptt && m.linked && (m.due & BT01_P_STATUS) != 0u);
	v_frame(&m, 1, 0, 0);			// the next press keys again
	(void)bt01_tick(&m, 1000u + 61000u);
	CHECK(m.ptt);
}

// On FM no call push goes (the microphone's Bluetooth voice needs that), the status does; on DMR both
static void test_fm_call(void)
{
	bt01_t m;
	bt01_init(&m);
	set_view();
	view.mode = RADIO_MODE_FM;
	pl(&m, open_pl, sizeof(open_pl));
	pl(&m, check_end, sizeof(check_end));
	m.ack_due = false;
	view.call = HAL_BT_MIC_TX;
	bt01_changed(&m, BT01_P_CALL);
	uint32_t t = 1000;
	int calls = 0, status = 0;
	for (int i = 0; i < 8; i++, t += BT01_PUSH_GAP_MS) {
		uint16_t n = next(&m, t);
		calls += n != 0u && out[0] == 0x5E;
		status += n == 16u && out[0] == 0x5A && (out[3] & BT01_ST_TX) != 0u;
	}
	CHECK(calls == 0 && status >= 1);
	view.mode = RADIO_MODE_DMR;
	bt01_changed(&m, BT01_P_CALL);
	calls = 0;
	for (int i = 0; i < 8; i++, t += BT01_PUSH_GAP_MS) {
		calls += next(&m, t) != 0u && out[0] == 0x5E;
	}
	CHECK(calls == 1);
}

// Received audio to the microphone: its speaker amplifier on (5B 01) ahead of other pushes, off after (5B 00)
static void test_speaker(void)
{
	bt01_t m;
	bt01_init(&m);
	set_view();
	bt01_speaker(&m, true);			// not linked: nothing
	CHECK(next(&m, 0) == 0);
	pl(&m, open_pl, sizeof(open_pl));
	pl(&m, check_end, sizeof(check_end));
	m.ack_due = false;
	bt01_changed(&m, BT01_P_ZONE);
	bt01_speaker(&m, true);
	CHECK(next(&m, 5000) == 3 && out[0] == 0x5B && out[1] == 1);
	bt01_speaker(&m, true);			// no change: nothing more
	CHECK(next(&m, 5000 + BT01_PUSH_GAP_MS) != 0 && out[0] != 0x5B);
	bt01_speaker(&m, false);
	CHECK(next(&m, 5000 + BT01_PUSH_GAP_MS) == 3 && out[0] == 0x5B && out[1] == 0);
	// a reception longer than the link's timeout (the mic sent nothing meanwhile) that ends before the mic is heard
	// again: the end goes out on the link back, else the mic's RX lamp and speaker stay on
	bt01_speaker(&m, true);
	CHECK(next(&m, 6000) == 3 && out[0] == 0x5B && out[1] == 1);
	bt01_down(&m);
	bt01_speaker(&m, false);			// not linked: owed
	CHECK(next(&m, 7000) == 0);
	const uint8_t ka = 0x61;
	pl(&m, &ka, 1);
	CHECK(is_ack(&m, 0x61, 0));
	CHECK(next(&m, 8000) == 3 && out[0] == 0x5B && out[1] == 0);
}

// The clock (04 51) in local time, the GPS page (04 52) and the status's GPS bits from the radio's fix
static void test_gps(void)
{
	bt01_t m;
	bt01_init(&m);
	set_view();
	pl(&m, open_pl, sizeof(open_pl));
	pl(&m, check_end, sizeof(check_end));
	m.ack_due = false;
	static const uint8_t ask51[] = { 0x04, 0x51 }, ask52[] = { 0x04, 0x52 }, ask5a[] = { 0x04, 0x5A };
	pl(&m, ask51, 2);
	uint16_t n = next(&m, 0);
	CHECK(n == 12 && out[2] == 0 && out[3] == 0 && out[6] == 0);	// no time yet: blank
	pl(&m, ask52, 2);
	n = next(&m, 0);
	CHECK(n == 94 && out[2] == 0 && out[19] == 0);			// no position: blank
	fix.gps = HAL_BT_MIC_GPS_ON | HAL_BT_MIC_GPS_FIX;
	fix.lat = 307160930;
	fix.lon = -979394550;
	fix.alt_m = 296;
	fix.speed_kmh = 20;
	fix.date = 120326;		// 12 March 2026
	fix.utc_hms = 13005;		// 01:30:05 UTC
	fix.tz_min = -360;		// UTC-6: 11 March, 19:30:05
	pl(&m, ask51, 2);
	n = next(&m, 0);
	CHECK(n == 12 && out[0] == 0x04 && out[1] == 0x51 && out[2] == 19 && out[3] == 30 && out[4] == 5 &&
	      (out[6] | out[7] << 8) == 2026 && out[8] == 3 && out[9] == 11);
	pl(&m, ask52, 2);
	n = next(&m, 0);
	CHECK(n == 94 && memcmp(out + 2, "30.716093N", 10) == 0 && memcmp(out + 17, "097.939455W", 11) == 0);
	CHECK(memcmp(out + 32, "V:12.4mph", 9) == 0 && memcmp(out + 57, "H:971ft", 7) == 0);
	CHECK(memcmp(out + 67, "26-03-11", 8) == 0 && memcmp(out + 77, "19:30:05", 8) == 0);
	pl(&m, ask5a, 2);
	n = next(&m, 0);
	CHECK(n == 2u + 0x0Eu + 1u && out[4] == (BT01_ST_GPS_ON | BT01_ST_GPS_FIX));
	bt01_changed(&m, 0);
	n = next(&m, 1000);
	CHECK(n == 16 && out[0] == 0x5A && out[3] == (BT01_ST_GPS_ON | BT01_ST_GPS_FIX));
	fix.gps = HAL_BT_MIC_GPS_ON;
	bt01_changed(&m, 0);
	n = next(&m, 2000);
	CHECK(n == 16 && out[3] == BT01_ST_GPS_ON);
	memset(&fix, 0, sizeof(fix));
	fix.alt_m = INT32_MIN;
	fix.utc_hms = 0xFFFFFFFFu;
	fix.speed_kmh = 0xFFFFu;
}

static unsigned cable_feed(bt01_cable_t *c, bt01_t *m, const uint8_t *b, unsigned n)
{
	unsigned frames = 0;
	for (unsigned i = 0; i < n; i++) {
		if (bt01_cable_byte(c, b[i])) {
			bt01_cable_take(c, m);
			frames++;
		}
	}
	return frames;
}

// A cable frame: head as given (its length digits), the payload, CR LF
static unsigned cable_frame(uint8_t *f, const char *head, const uint8_t *p, unsigned n)
{
	unsigned k = (unsigned)strlen(head);
	memcpy(f, head, k);
	memcpy(f + k, p, n);
	memcpy(f + k + n, "\r\n", 2);
	return k + n + 2u;
}

static void test_cable(void)
{
	bt01_cable_t c;
	bt01_t m;
	memset(&c, 0, sizeof(c));
	bt01_init(&m);
	uint8_t f[96];
	unsigned n = cable_frame(f, "xx\r\n+ADATA:00,016\r\n", open_pl, sizeof(open_pl));
	CHECK(cable_feed(&c, &m, f, n) == 1);
	CHECK(m.linked && is_ack(&m, 0x01, 0));
	// a V frame whose bytes hold CR LF, and a two-digit length
	uint8_t v[23] = { 'V', 0x01, '\r', '\n', 0x01 };
	n = cable_frame(f, "+ADATA:00,23\r\n", v, sizeof(v));
	CHECK(cable_feed(&c, &m, f, n) == 1);
	CHECK(m.ptt && m.key == '\r');
	m.ack_due = false;
	static const uint8_t ka = 'a';
	n = cable_frame(f, "+ADATA:00,1\r\n", &ka, 1);
	CHECK(cable_feed(&c, &m, f, n) == 1 && is_ack(&m, 0x61, 0));
	static const char bad[] = "+ADATB:00,001\r\na+ADATA:00,\r\n";	// a wrong header, and no length
	CHECK(cable_feed(&c, &m, (const uint8_t *)bad, sizeof(bad) - 1u) == 0 && next(&m, 0) == 0);
	n = cable_frame(f, "+ADATA:00,1\r\n", &ka, 1);
	CHECK(cable_feed(&c, &m, f, n) == 1);
	// an id 8 write, whole in the kept bytes
	uint8_t s8[23] = { 0x08, 0x46, 0x01 };
	n = cable_frame(f, "+ADATA:00,023\r\n", s8, sizeof(s8));
	CHECK(cable_feed(&c, &m, f, n) == 1 && m.act.id == 0x08 && m.act.what == 0x46 && m.act.p1 == 1);
	// a W action longer than the kept bytes
	uint8_t w[60] = { 0x57, 0x3C, 0x02 };
	n = cable_frame(f, "+ADATA:00,060\r\n", w, sizeof(w));
	CHECK(cable_feed(&c, &m, f, n) == 1 && m.act.id == 0x57 && m.act.p1 == 2);
	char h[BT01_HEAD];
	CHECK(bt01_cable_head(h, 5) == 15 && memcmp(h, "+ADATA:00,005\r\n", 15) == 0);
	CHECK(bt01_cable_head(h, 172) == 15 && memcmp(h, "+ADATA:00,172\r\n", 15) == 0);
}

// Turning off together (Mic powers radio): the microphone's 63 01 asks the core, the radio's own goes ahead of the rest
static void test_power(void)
{
	bt01_t m;
	bt01_init(&m);
	set_view();
	bt01_power_off(&m);			// not linked: nothing
	CHECK(next(&m, 0) == 0);
	pl(&m, open_pl, sizeof(open_pl));
	pl(&m, check_end, sizeof(check_end));
	m.ack_due = false;
	static const uint8_t off[] = { 0x63, 0x01 };
	pl(&m, off, sizeof(off));
	CHECK(is_ack(&m, 0x63, 0));
	uint8_t value = 0;
	CHECK(bt01_setting(&m.act, &value, view.zone_size, view.pos) == HAL_BT_MIC_POWER_OFF && value == 1u);
	m.acts = 0;
	static const uint8_t not_off[] = { 0x63, 0x00 };
	pl(&m, not_off, sizeof(not_off));
	CHECK(m.acts == 0 && is_ack(&m, 0x63, 0));
	bt01_changed(&m, BT01_P_ZONE);
	bt01_speaker(&m, true);
	bt01_power_off(&m);
	CHECK(next(&m, 5000) == 3 && out[0] == 0x63 && out[1] == 1 && out[2] == 0x64);
	CHECK(next(&m, 5000) == 3 && out[0] == 0x5B);	// then the rest, as before
}

// A dual watch: both bands' records, the selected one's first; the microphone's band key; the bands swap places
static void test_dual(void)
{
	bt01_t m;
	bt01_init(&m);
	set_view();
	pl(&m, open_pl, sizeof(open_pl));
	CHECK(next(&m, 0) == 5);
	pl(&m, check_end, sizeof(check_end));
	CHECK(is_ack(&m, 0x64, 0));
	hal_bt_mic_view_t was = view;
	view.dual = 1;
	view.side = 0;
	view.other.rx_10hz = 46085000;
	view.other.mode = RADIO_MODE_FM;
	view.other.number = 12;
	strcpy(view.other.name, "Farm Mutual");
	strcpy(view.other.zone_name, "Farms");
	bt01_changed(&m, bt01_diff(&was, &view));
	uint32_t t = 1000;
	uint8_t sels[12];
	int k = 0;
	uint16_t n;
	while (k < 12 && (n = next(&m, t)) != 0u) {
		t += 1000;
		if (out[0] != 0x04) {
			continue;	// the call and status pushes
		}
		sels[k++] = out[1];
		if (out[1] == 0x2Du) {
			CHECK(memcmp(out + 2 + 0x23, "Farm Mutual", 11) == 0);	// B: the other band
			CHECK(memcmp(out + 2, "\x46\x08\x50\x00", 4) == 0 && (out[2 + 8] & 1) == 0 && out[2 + 0x44] == 12);
		} else if (out[1] == 0x2Cu) {
			CHECK(memcmp(out + 2 + 0x23, "SAE Operations", 14) == 0);	// A: the view
		} else if (out[1] == 0x2Au) {
			CHECK(memcmp(out + 2, "Farms", 5) == 0);
		} else if (out[1] == 0x29u) {
			CHECK(memcmp(out + 2, "SAE", 3) == 0);
		}
	}
	// zone 0x29, 0x26 x3, 0x2A; then channel 0x2C, 0x2D, 0x50
	static const uint8_t want_a[] = { 0x29, 0x26, 0x26, 0x26, 0x2A, 0x2C, 0x2D, 0x50 };
	CHECK(k == 8 && memcmp(sels, want_a, 8) == 0);
	uint8_t rq[2] = { 0x04, 0x05 };	// settings A: the main band
	pl(&m, rq, 2);
	CHECK(next(&m, t) > 0x24u && out[1] == 0x05 && out[2 + 0x23] == 0);
	// the band key: 08 19 01 asks for B
	uint8_t band[23] = { 0x08, 0x19, 0x01 };
	pl(&m, band, sizeof(band));
	CHECK(is_ack(&m, 0x08, 0));
	uint8_t val = 0xFF;
	CHECK(bt01_setting(&m.act, &val, view.zone_size, view.pos) == HAL_BT_MIC_SET_BAND && val == 1);
	// the UI selected B: the view is B's channel now, A the other
	was = view;
	view.side = 1;
	bt01_changed(&m, bt01_diff(&was, &view));
	k = 0;
	while (k < 12 && (n = next(&m, t)) != 0u) {
		t += 1000;
		if (out[0] == 0x04) {
			sels[k++] = out[1];
			if (out[1] == 0x2Du)
				CHECK(memcmp(out + 2 + 0x23, "SAE Operations", 14) == 0);
			if (out[1] == 0x2Cu)
				CHECK(memcmp(out + 2 + 0x23, "Farm Mutual", 11) == 0);
		}
	}
	static const uint8_t want_b[] = { 0x2A, 0x26, 0x26, 0x26, 0x29, 0x2D, 0x2C, 0x50 };
	CHECK(k == 8 && memcmp(sels, want_b, 8) == 0);
	pl(&m, rq, 2);
	CHECK(next(&m, t) > 0x24u && out[2 + 0x23] == 1);
	// the other band's channel changes: the channel records again, not the zones
	was = view;
	strcpy(view.other.name, "Farm Two");
	bt01_changed(&m, bt01_diff(&was, &view));
	k = 0;
	t += 1000;	// past the gap after the last answer
	while (k < 12 && (n = next(&m, t)) != 0u) {
		t += 1000;
		if (out[0] == 0x04)
			sels[k++] = out[1];
	}
	CHECK(k == 3 && sels[0] == 0x2D && sels[1] == 0x2C && sels[2] == 0x50);
	// the watch ends: one band again, both records the view's
	was = view;
	view.dual = 0;
	bt01_changed(&m, bt01_diff(&was, &view));
	rq[1] = 0x2D;
	pl(&m, rq, 2);
	CHECK(next(&m, t) == 2u + 0x75u + 1u && memcmp(out + 2 + 0x23, "SAE Operations", 14) == 0);
}

// The ids of what goes to the microphone in ms from *t on, a poll every 20 ms: as hex pairs. The last of each id in got
static uint8_t got[256][BT01_OUT];
static const char *sent(bt01_t *m, uint32_t *t, uint32_t ms)
{
	static char s[256];
	unsigned k = 0;
	s[0] = '\0';
	for (uint32_t end = *t + ms; *t < end; *t += 20u) {
		uint16_t n = next(m, *t);
		if (n != 0u && k + 4u < sizeof(s)) {
			CHECK(bt01_sum(out, (uint16_t)(n - 1u)) == out[n - 1u]);
			memcpy(got[out[0]], out, n);
			k += (unsigned)snprintf(s + k, sizeof(s) - k, "%s%02X", k != 0u ? " " : "", out[0]);
		}
	}
	return s;
}
#define SENT(ms, want) do { \
		const char *is = sent(&m, &t, ms); \
		CHECK(strcmp(is, want) == 0); \
		if (strcmp(is, want) != 0) printf("  line %d: %s, not %s\n", __LINE__, is, want); \
	} while (0)

// The view changes as the driver tells it
static void now_view(bt01_t *m, hal_bt_mic_view_t v)
{
	bt01_view(m, &view, &v);
	view = v;
}

static const uint8_t hello_pl[23] = { BT01_ID_HELLO, 'R', 'F', 1 };

// A stock microphone (its start-up ends without RadioFoundry's hello): the open bit follows the received audio, and a
// digital call is one sequence, however short it is or whatever ends it
static void test_stock(void)
{
	bt01_t m;
	uint32_t t = 1000;
	bt01_init(&m);
	set_view();
	view.group = 1;
	view.mode = RADIO_MODE_DMR;
	pl(&m, open_pl, sizeof(open_pl));
	CHECK(!m.stock);	// not known until its start-up is done
	pl(&m, check_end, sizeof(check_end));
	CHECK(m.stock && !m.own);
	(void)sent(&m, &t, 2000);
	const hal_bt_mic_view_t idle = view;
	hal_bt_mic_view_t rx = idle, tx = idle;
	rx.call = HAL_BT_MIC_RX;
	rx.src = 3100001;
	rx.dst = 91;
	tx.call = HAL_BT_MIC_TX;
	tx.src = 3100002;
	tx.dst = 91;
	hal_bt_mic_view_t after = rx;	// the radio keeps the last caller's IDs
	after.call = HAL_BT_MIC_IDLE;

	// a whole call: the status first, since until it says open the microphone plays nothing, and once more last
	now_view(&m, rx);
	SENT(20, "5A");
	CHECK(got[0x5A][5] == BT01_ST_OPEN && got[0x5A][6] == 0xFF && got[0x5A][7] == 0x8A);
	SENT(2000, "5E 58 59 5A");
	CHECK(got[0x5E][1] == 1 && got[0x5E][2] == 0x60 && got[0x5E][11] == 0x91 && got[0x5E][16] == 0x91);
	CHECK(got[0x58][1] == 0 && got[0x58][6] == 0x03 && got[0x58][7] == 0x10 && got[0x58][9] == 0x01);
	CHECK(got[0x59][5] == 0x91 && got[0x59][24] == 0x03 && got[0x59][27] == 0x01 && got[0x59][55] == 1);
	now_view(&m, after);
	SENT(2000, "5A 5C 5E 5A");
	CHECK(got[0x5C][1] == 3 && got[0x5C][2] == 1 && got[0x5E][1] == 0 && got[0x5A][5] == 0);

	// a call over before its messages went: still in the log, still ended
	now_view(&m, rx);
	SENT(300, "5A 5E");
	now_view(&m, after);
	SENT(2000, "5A 59 5C 5E 5A");
	CHECK(got[0x59][5] == 0x91 && got[0x59][27] == 0x01 && got[0x59][55] == 2);
	// the next call right behind one: the end, then the new call's own push
	now_view(&m, rx);
	(void)sent(&m, &t, 2000);
	now_view(&m, after);
	SENT(20, "5A");
	now_view(&m, rx);
	SENT(2000, "5A 5C 5E 58 59 5A");
	CHECK(got[0x5E][1] == 1);

	// a view that keeps changing (a scan) holds nothing back
	now_view(&m, after);
	(void)sent(&m, &t, 2000);
	now_view(&m, rx);
	unsigned seen = 0;
	for (int i = 0; i < 10; i++) {
		rx.pos ^= 1u;
		now_view(&m, rx);
		const char *s = sent(&m, &t, 100);
		seen |= (strstr(s, "5E") != NULL ? 1u : 0u) | (strstr(s, "58") != NULL ? 2u : 0u) | (strstr(s, "59") != NULL ? 4u : 0u);
	}
	CHECK(seen == 7u);

	// the user steps to an FM channel under the call: it ends all the same, before the channel's records
	(void)sent(&m, &t, 4000);
	hal_bt_mic_view_t fm = idle;
	fm.mode = RADIO_MODE_FM;
	now_view(&m, fm);
	SENT(1000, "5A 5C 5E 5A 04");
	CHECK(got[0x5E][1] == 0 && got[0x5A][5] == 0);
	(void)sent(&m, &t, 2000);
	// FM has no call messages, as from a stock radio
	fm.call = HAL_BT_MIC_RX;
	now_view(&m, fm);
	SENT(2000, "5A 5A");
	fm.call = HAL_BT_MIC_IDLE;
	now_view(&m, fm);
	SENT(2000, "5A 5A");
	// received audio with no call (Monitor, broadcast FM): the open bit comes and goes with it
	bt01_speaker(&m, true);
	SENT(1000, "5B 5A");
	CHECK(got[0x5B][1] == 1 && got[0x5A][5] == BT01_ST_OPEN);
	bt01_speaker(&m, false);
	SENT(1000, "5B 5A");
	CHECK(got[0x5B][1] == 0 && got[0x5A][5] == 0);

	// transmitting: the open bit blocks PTT, so it stays off, even with the voice link open
	now_view(&m, idle);
	(void)sent(&m, &t, 4000);
	bt01_speaker(&m, true);
	(void)sent(&m, &t, 1000);
	now_view(&m, tx);
	SENT(2000, "5A 5E 58 5A");
	CHECK(got[0x5A][3] == BT01_ST_TX && got[0x5A][5] == 0 && got[0x5A][7] == 0x86);
	CHECK(got[0x5E][1] == 2 && got[0x58][1] == 0x81 && got[0x58][9] == 0x91);
}

// RadioFoundry's microphone never gets the messages for a stock one: it reads 5E 01 as the radio transmitting
static void test_own(void)
{
	uint8_t end[1] = { 0x61 };	// its keep-alive
	for (int known = 0; known < 2; known++) {
		bt01_t m;
		uint32_t t = 1000;
		bt01_init(&m);
		set_view();
		view.mode = RADIO_MODE_DMR;
		if (known != 0) {
			// its hello, on a radio without its frames too
			pl(&m, open_pl, sizeof(open_pl));
			pl(&m, hello_pl, sizeof(hello_pl));
			CHECK(m.own && is_ack(&m, BT01_ID_HELLO, 0));
			pl(&m, check_end, sizeof(check_end));
			CHECK(!m.stock);
			(void)sent(&m, &t, 2000);
			bt01_down(&m);		// the link drops, and comes back before the microphone starts over
		}	// else the radio started with the microphone already linked
		pl(&m, end, sizeof(end));
		CHECK(m.linked && m.checked && !m.stock && m.own == (known != 0));
		(void)sent(&m, &t, 2000);
		hal_bt_mic_view_t v = view;
		v.call = HAL_BT_MIC_RX;
		v.src = 3100001;
		v.dst = 91;
		now_view(&m, v);
		SENT(2000, "5E 5A 5A");
		CHECK(got[0x5E][1] == 0 && got[0x5E][2] == 0);
		// not known: it may be a stock one, which plays nothing without the open bit, and ours doesn't read that
		CHECK(got[0x5A][5] == (known != 0 ? 0 : BT01_ST_OPEN));
		v.call = HAL_BT_MIC_IDLE;
		now_view(&m, v);
		SENT(2000, "5E 5A 5A");
	}
	// a stock one stays one over a dropped link; a new start-up decides again
	bt01_t m;
	bt01_init(&m);
	pl(&m, open_pl, sizeof(open_pl));
	pl(&m, check_end, sizeof(check_end));
	bt01_down(&m);
	pl(&m, end, sizeof(end));
	CHECK(m.stock);
	pl(&m, open_pl, sizeof(open_pl));
	CHECK(!m.stock && !m.own);
}

int main(void)
{
	test_stock();
	test_own();
	test_session();
	test_blocks();
	test_zone_list();
	test_timeout();
	test_ptt_cap();
	test_fm_call();
	test_gps();
	test_speaker();
	test_power();
	test_cable();
	test_dual();
	if (failures) {
		printf("# bt01Test FAILED (%d)\n", failures);
		return 1;
	}
	printf("# bt01Test PASSED\n");
	return 0;
}
