// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio's state frame for a BT01 mic running RadioFoundry's mic firmware (drivers/accessory/bt01_rf.h): every
// field at its place and back, the sum, negative signal, frames that aren't one, and names that fill their field;
// the zone names frame the same way
#include <stdio.h>
#include "accessory/bt01_rf.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static void round_trip(void)
{
	bt01_rf_info_t in = {0}, out;
	in.flags = BT01_RF_RX | BT01_RF_ENC | BT01_RF_DIGITAL;
	in.rssi_dbm = -93;
	in.supply_mv = 13105;
	in.caller_id = 4674719u;
	strcpy(in.badge, "AES256");
	strcpy(in.caller, "ALPHA 1");
	in.rx_band = 1;
	in.dual = 3;
	in.unread = 7;
	strcpy(in.detail, "TG 42001 CC1 TS1");
	uint8_t f[BT01_RF_INFO_LEN];
	CHECK(bt01_rf_info_frame(&in, f) == BT01_RF_INFO_LEN);
	CHECK(f[0] == BT01_RF_INFO && f[1] == BT01_RF_VERSION && f[2] == 0x45u);
	CHECK(f[3] == 0xA3u);				// -93 dBm
	CHECK(f[4] == 0x31u && f[5] == 0x33u);	// 13105 mV, low byte first
	CHECK(f[6] == 0x9Fu && f[7] == 0x54u && f[8] == 0x47u && f[9] == 0x00u);	// 4674719
	CHECK(memcmp(f + 10, "AES256", 7) == 0 && memcmp(f + 18, "ALPHA 1", 8) == 0);
	CHECK(f[42] == 1u && f[43] == 3u);
	uint8_t s = 0;
	for (unsigned k = 0; k + 1u < BT01_RF_INFO_LEN; k++) {
		s = (uint8_t)(s + f[k]);
	}
	CHECK(f[BT01_RF_INFO_LEN - 1u] == s);
	CHECK(f[44] == 7u);		// unread
	CHECK(memcmp(f + 45, "TG 42001 CC1 TS1", 17) == 0);	// the channel's line, zero-filled to 18
	memset(&out, 0x5A, sizeof out);
	CHECK(bt01_rf_info_parse(f, BT01_RF_INFO_LEN, &out));
	CHECK(out.flags == in.flags && out.rssi_dbm == -93 && out.supply_mv == 13105u && out.caller_id == 4674719u);
	CHECK(strcmp(out.badge, "AES256") == 0 && strcmp(out.caller, "ALPHA 1") == 0);
	CHECK(out.rx_band == 1u && out.dual == 3u && out.unread == 7u);
	CHECK(strcmp(out.detail, "TG 42001 CC1 TS1") == 0);
}

static void not_a_frame(void)
{
	bt01_rf_info_t in = {0}, out;
	uint8_t f[BT01_RF_INFO_LEN];
	bt01_rf_info_frame(&in, f);
	CHECK(!bt01_rf_info_parse(f, BT01_RF_INFO_LEN - 1u, &out));	// short
	f[1] = BT01_RF_VERSION + 1u;
	CHECK(!bt01_rf_info_parse(f, BT01_RF_INFO_LEN, &out));		// a later version
	f[1] = BT01_RF_VERSION;
	f[0] = BT01_RF_FN;
	CHECK(!bt01_rf_info_parse(f, BT01_RF_INFO_LEN, &out));		// another frame
}

// Names that fill their fields come back cut by one, always ended
static void full_names(void)
{
	bt01_rf_info_t in, out;
	memset(&in, 'X', sizeof in);
	uint8_t f[BT01_RF_INFO_LEN];
	bt01_rf_info_frame(&in, f);
	CHECK(bt01_rf_info_parse(f, BT01_RF_INFO_LEN, &out));
	CHECK(strlen(out.badge) == sizeof out.badge - 1u && strlen(out.caller) == sizeof out.caller - 1u);
}

// The zone names frame: three names at their places, one that fills its field, none past the last zone
static void zone_names(void)
{
	char in[BT01_RF_ZONES_N][BT01_RF_ZONE_NAME + 1u] = {"AES TEST", "ENCRYPTED", "ABCDEFGHIJKLMNOP"};
	char out[BT01_RF_ZONES_N][BT01_RF_ZONE_NAME + 1u];
	uint8_t f[BT01_RF_INFO_LEN];
	CHECK(bt01_rf_zones_frame(258u, 3u, (const char (*)[BT01_RF_ZONE_NAME + 1u])in, f) == BT01_RF_INFO_LEN);
	CHECK(f[0] == BT01_RF_ZONES && f[1] == BT01_RF_VERSION && f[2] == 2u && f[3] == 1u && f[4] == 3u);
	CHECK(memcmp(f + 5, "AES TEST", 9) == 0 && memcmp(f + 21, "ENCRYPTED", 10) == 0);
	CHECK(memcmp(f + 37, "ABCDEFGHIJKLMNOP", 16) == 0);
	uint8_t s = 0;
	for (unsigned k = 0; k + 1u < BT01_RF_INFO_LEN; k++) {
		s = (uint8_t)(s + f[k]);
	}
	CHECK(f[BT01_RF_INFO_LEN - 1u] == s);
	uint16_t first = 0;
	CHECK(bt01_rf_zones_parse(f, BT01_RF_INFO_LEN, &first, out) == 3);
	CHECK(first == 258u && strcmp(out[0], "AES TEST") == 0 && strcmp(out[1], "ENCRYPTED") == 0);
	CHECK(strcmp(out[2], "ABCDEFGHIJKLMNOP") == 0);
	CHECK(bt01_rf_zones_frame(13u, 0u, (const char (*)[BT01_RF_ZONE_NAME + 1u])in, f) == BT01_RF_INFO_LEN);
	CHECK(bt01_rf_zones_parse(f, BT01_RF_INFO_LEN, &first, out) == 0 && first == 13u);
	CHECK(bt01_rf_zones_parse(f, BT01_RF_INFO_LEN - 1u, &first, out) < 0);	// short
	f[4] = BT01_RF_ZONES_N + 1u;
	CHECK(bt01_rf_zones_parse(f, BT01_RF_INFO_LEN, &first, out) < 0);		// more names than fit
	bt01_rf_info_t i = {0};
	bt01_rf_info_frame(&i, f);
	CHECK(bt01_rf_zones_parse(f, BT01_RF_INFO_LEN, &first, out) < 0);		// a state frame
}

// The radio's message frame: the text back whole, one too long cut to fit and ended, not taken for another frame
static void note(void)
{
	uint8_t f[BT01_RF_INFO_LEN];
	char t[BT01_RF_NOTE_LEN + 1u];
	CHECK(bt01_rf_note_frame("Radio silence off", f) == BT01_RF_INFO_LEN);
	CHECK(f[0] == BT01_RF_NOTE && f[1] == BT01_RF_VERSION && memcmp(f + 2, "Radio silence off", 18) == 0);
	uint8_t s = 0;
	for (unsigned k = 0; k + 1u < BT01_RF_INFO_LEN; k++) {
		s = (uint8_t)(s + f[k]);
	}
	CHECK(f[BT01_RF_INFO_LEN - 1u] == s);
	CHECK(bt01_rf_note_parse(f, BT01_RF_INFO_LEN, t) && strcmp(t, "Radio silence off") == 0);
	char big[100];
	memset(big, 'Y', sizeof big - 1u);
	big[sizeof big - 1u] = '\0';
	bt01_rf_note_frame(big, f);
	CHECK(bt01_rf_note_parse(f, BT01_RF_INFO_LEN, t) && strlen(t) == BT01_RF_NOTE_LEN);
	CHECK(!bt01_rf_note_parse(f, BT01_RF_INFO_LEN - 1u, t));	// short
	bt01_rf_info_t i = {0};
	bt01_rf_info_frame(&i, f);
	CHECK(!bt01_rf_note_parse(f, BT01_RF_INFO_LEN, t));		// a state frame
}

// The menu row frame: every field at its place and back, texts that fill their fields cut and ended, not taken for
// another frame
static void settings(void)
{
	bt01_rf_set_t in, out;
	memset(&in, 0, sizeof in);
	in.gen = 3u;
	in.g = 4u;
	in.i = 11u;
	in.id = 0x5Au;
	in.type = BT01_RF_ST_NUMBER;
	in.flags = BT01_RF_SF_DIM;
	in.count = 9u;
	in.value = -360;
	in.min = -720;
	in.max = 840;
	in.step = 30;
	strcpy(in.label, "Time zone");
	strcpy(in.text, "UTC-6");
	uint8_t f[BT01_RF_INFO_LEN];
	CHECK(bt01_rf_set_frame(&in, f) == BT01_RF_INFO_LEN);
	CHECK(f[0] == BT01_RF_SETTING && f[1] == BT01_RF_VERSION && f[2] == 3u && f[3] == 4u && f[4] == 11u);
	CHECK(f[5] == 0x5Au && f[6] == BT01_RF_ST_NUMBER && f[7] == BT01_RF_SF_DIM && f[8] == 9u);
	CHECK(f[9] == 0x98u && f[10] == 0xFEu && f[11] == 0xFFu && f[12] == 0xFFu);	// -360
	CHECK(f[17] == 0x48u && f[18] == 0x03u && f[21] == 30u && f[22] == 0u);
	CHECK(memcmp(f + 23, "Time zone", 9) == 0 && memcmp(f + 23 + BT01_RF_SET_LABEL, "UTC-6", 5) == 0);
	uint8_t s = 0;
	for (unsigned k = 0; k + 1u < BT01_RF_INFO_LEN; k++) {
		s = (uint8_t)(s + f[k]);
	}
	CHECK(f[BT01_RF_INFO_LEN - 1u] == s);
	CHECK(bt01_rf_set_parse(f, BT01_RF_INFO_LEN, &out));
	CHECK(out.gen == 3u && out.g == 4u && out.i == 11u && out.id == 0x5Au && out.type == BT01_RF_ST_NUMBER);
	CHECK(out.flags == BT01_RF_SF_DIM && out.count == 9u && out.value == -360 && out.min == -720);
	CHECK(out.max == 840 && out.step == 30);
	CHECK(strcmp(out.label, "Time zone") == 0 && strcmp(out.text, "UTC-6") == 0);
	memset(in.label, 'L', sizeof in.label - 1u);
	memset(in.text, 'T', sizeof in.text - 1u);
	in.i = BT01_RF_SET_HEAD;
	bt01_rf_set_frame(&in, f);
	CHECK(bt01_rf_set_parse(f, BT01_RF_INFO_LEN, &out) && out.i == BT01_RF_SET_HEAD);
	CHECK(strlen(out.label) == BT01_RF_SET_LABEL && strlen(out.text) == BT01_RF_SET_TEXT);
	CHECK(!bt01_rf_set_parse(f, BT01_RF_INFO_LEN - 1u, &out));	// short
	bt01_rf_info_t i = {0};
	bt01_rf_info_frame(&i, f);
	CHECK(!bt01_rf_set_parse(f, BT01_RF_INFO_LEN, &out));		// a state frame
}

static void page_rows(void)
{
	bt01_rf_prow_t in, out;
	memset(&in, 0, sizeof in);
	in.page = BT01_RF_P_MSGS;
	in.kind = BT01_RF_PK_ROW;
	in.flags = BT01_RF_PF_NEW;
	in.part = 2u;
	in.count = 300u;
	in.index = 258u;
	strcpy(in.label, "BRAVO 2");
	strcpy(in.value, "13s ago");
	uint8_t f[BT01_RF_INFO_LEN];
	CHECK(bt01_rf_prow_frame(&in, f) == BT01_RF_INFO_LEN);
	CHECK(f[0] == BT01_RF_PROW && f[1] == BT01_RF_VERSION && f[2] == BT01_RF_P_MSGS && f[3] == BT01_RF_PK_ROW);
	CHECK(f[4] == BT01_RF_PF_NEW && f[5] == 2u && f[6] == 0x2Cu && f[7] == 0x01u && f[8] == 0x02u && f[9] == 0x01u);
	CHECK(memcmp(f + 10, "BRAVO 2", 7) == 0 && memcmp(f + 10 + BT01_RF_PROW_LABEL, "13s ago", 7) == 0);
	uint8_t s = 0;
	for (unsigned k = 0; k + 1u < BT01_RF_INFO_LEN; k++) {
		s = (uint8_t)(s + f[k]);
	}
	CHECK(f[BT01_RF_INFO_LEN - 1u] == s);
	CHECK(bt01_rf_prow_parse(f, BT01_RF_INFO_LEN, &out));
	CHECK(out.page == BT01_RF_P_MSGS && out.kind == BT01_RF_PK_ROW && out.flags == BT01_RF_PF_NEW && out.part == 2u);
	CHECK(out.count == 300u && out.index == 258u);
	CHECK(strcmp(out.label, "BRAVO 2") == 0 && strcmp(out.value, "13s ago") == 0);
	// A full part of a message's text: label then value, every byte kept
	memset(in.label, 'L', BT01_RF_PROW_LABEL);
	in.label[BT01_RF_PROW_LABEL] = '\0';
	memset(in.value, 'V', BT01_RF_PROW_VALUE);
	in.value[BT01_RF_PROW_VALUE] = '\0';
	in.kind = BT01_RF_PK_TEXT;
	bt01_rf_prow_frame(&in, f);
	CHECK(bt01_rf_prow_parse(f, BT01_RF_INFO_LEN, &out) && out.kind == BT01_RF_PK_TEXT);
	CHECK(strlen(out.label) == BT01_RF_PROW_LABEL && strlen(out.value) == BT01_RF_PROW_VALUE);
	CHECK(BT01_RF_PROW_LABEL + BT01_RF_PROW_VALUE == BT01_RF_PAGE_TEXT && 10u + BT01_RF_PAGE_TEXT + 1u == BT01_RF_INFO_LEN);
	CHECK(!bt01_rf_prow_parse(f, BT01_RF_INFO_LEN - 1u, &out));	// short
	bt01_rf_info_t i = {0};
	bt01_rf_info_frame(&i, f);
	CHECK(!bt01_rf_prow_parse(f, BT01_RF_INFO_LEN, &out));		// a state frame
}

// Page MENU: a screen's head (its number, arg, parts of text, title; Settings flagged) and a PICK's answer
static void menu_frames(void)
{
	CHECK(BT01_RF_P_MENU == 4u && BT01_RF_PO_NODE == 3u && BT01_RF_PO_PICK == 4u);
	CHECK(BT01_RF_PK_HEAD == 3u && BT01_RF_PK_GO == 4u && BT01_RF_GO_OPEN == 1u && BT01_RF_GO_RADIO == 4u);
	bt01_rf_prow_t in, out;
	uint8_t f[BT01_RF_INFO_LEN];
	memset(&in, 0, sizeof in);
	in.page = BT01_RF_P_MENU;
	in.kind = BT01_RF_PK_HEAD;
	in.flags = BT01_RF_PF_SETS;
	in.part = 3u;
	in.index = 13u;		// the screen
	in.count = 513u;	// its arg
	strcpy(in.label, "Settings");
	strcpy(in.value, "1a2b3c4d v0.9-12");
	bt01_rf_prow_frame(&in, f);
	CHECK(bt01_rf_prow_parse(f, BT01_RF_INFO_LEN, &out));
	CHECK(out.page == BT01_RF_P_MENU && out.kind == BT01_RF_PK_HEAD && out.flags == BT01_RF_PF_SETS);
	CHECK(out.part == 3u && out.index == 13u && out.count == 513u);
	CHECK(strcmp(out.label, "Settings") == 0 && strcmp(out.value, "1a2b3c4d v0.9-12") == 0);
	in.kind = BT01_RF_PK_GO;
	in.flags = 0;
	in.part = BT01_RF_GO_RADIO;
	strcpy(in.label, "gps");
	in.value[0] = '\0';
	bt01_rf_prow_frame(&in, f);
	CHECK(bt01_rf_prow_parse(f, BT01_RF_INFO_LEN, &out) && out.kind == BT01_RF_PK_GO && out.part == BT01_RF_GO_RADIO);
	CHECK(strcmp(out.label, "gps") == 0);
	// The row flags are distinct bits
	CHECK((BT01_RF_PF_NEW | BT01_RF_PF_OUT | BT01_RF_PF_DIM | BT01_RF_PF_INFO | BT01_RF_PF_WARN | BT01_RF_PF_SETS) == 0x3Fu);
}

// The mic's requests (bt01_rf_request): nothing before its hello, the hello's answer, one request held until the core
// takes it, busy meanwhile, its volume at once
static void requests(void)
{
	bt01_rf_link_t l;
	bt01_rf_reset(&l);
	uint8_t rq[BT01_RF_REQ_LEN] = { 0 }, a1, a2;
	rq[0] = BT01_RF_FN;
	rq[1] = 5;
	CHECK(!bt01_rf_request(&l, rq, 23, 23, &a1, &a2));	// no hello yet: a stock request's id, not ours
	CHECK(l.want == 0u);
	rq[0] = BT01_RF_HELLO;
	rq[1] = 'R';
	rq[2] = 'F';
	CHECK(!bt01_rf_request(&l, rq, 23, 22, &a1, &a2));	// not a request's length
	CHECK(bt01_rf_request(&l, rq, 23, 23, &a1, &a2));
	CHECK(l.rf && l.vol == -1 && a1 == 'R' && a2 == BT01_RF_VERSION);
	memset(rq, 0, sizeof rq);
	rq[0] = BT01_RF_FN;
	rq[1] = 5;
	rq[2] = 1;	// long
	CHECK(bt01_rf_request(&l, rq, 23, 23, &a1, &a2) && a1 == 0u);
	CHECK(l.want == 0x105u);
	rq[0] = BT01_RF_GO;
	rq[1] = BT01_RF_GO_HZ;
	CHECK(bt01_rf_request(&l, rq, 23, 23, &a1, &a2) && a1 == 1u);	// busy: the last not taken
	CHECK(l.want == 0x105u);
	l.want = 0;	// taken
	rq[2] = 0x50;
	rq[3] = 0x03;
	rq[4] = 0x78;
	rq[5] = 0x1B;	// 460850000
	CHECK(bt01_rf_request(&l, rq, 23, 23, &a1, &a2) && a1 == 0u);
	CHECK(l.want == (BT01_RF_W_GO | BT01_RF_GO_HZ) && l.arg == 460850000u);
	l.want = 0;
	memset(rq, 0, sizeof rq);
	rq[0] = BT01_RF_SET;
	rq[1] = BT01_RF_S_STEP;
	rq[2] = 3;	// group
	rq[3] = 9;	// row
	rq[4] = 42;	// id
	rq[5] = 0xFF;
	rq[6] = 0xFF;
	rq[7] = 0xFF;
	rq[8] = 0xFF;	// -1
	CHECK(bt01_rf_request(&l, rq, 23, 23, &a1, &a2));
	CHECK(l.want == (BT01_RF_W_SET | 42u));
	CHECK((l.arg & 0x3FFFFu) == 0x3FFFFu && (l.arg >> 18 & 0x7Fu) == 9u && (l.arg >> 25 & 0x1Fu) == 3u &&
	      (l.arg >> 30) == BT01_RF_S_STEP);
	rq[0] = BT01_RF_VOL;
	rq[1] = 99;
	rq[2] = 0;		// an older mic: one volume
	CHECK(bt01_rf_request(&l, rq, 23, 23, &a1, &a2));	// busy or not, the volume goes at once
	CHECK(l.vol == BT01_RF_VOL_MAX && l.vol_b == -1);
	rq[1] = 7;
	rq[2] = 3 + 1;		// a dual watch: band A at 7, band B at 3
	CHECK(bt01_rf_request(&l, rq, 23, 23, &a1, &a2));
	CHECK(l.vol == 7 && l.vol_b == 3);
	rq[2] = 0 + 1;		// band B off
	CHECK(bt01_rf_request(&l, rq, 23, 23, &a1, &a2));
	CHECK(l.vol_b == 0);
	rq[2] = 200;		// past the top: the top
	CHECK(bt01_rf_request(&l, rq, 23, 23, &a1, &a2));
	CHECK(l.vol_b == BT01_RF_VOL_MAX);
	rq[1] = BT01_RF_VOL_MAX;
	l.want = 0;
	memset(rq, 0, sizeof rq);
	rq[0] = BT01_RF_ZONES;
	rq[1] = 0x34;
	rq[2] = 0x12;
	CHECK(bt01_rf_request(&l, rq, 23, 23, &a1, &a2) && l.want == BT01_RF_W_ZONES && l.arg == 0x1234u);
	l.want = 0;
	rq[0] = BT01_RF_PAGE;
	rq[1] = 2;
	rq[2] = 7;
	CHECK(bt01_rf_request(&l, rq, 23, 23, &a1, &a2) && l.want == (BT01_RF_W_PAGE | 2u) && l.arg == 7u);
	rq[0] = 0x05;	// a stock request
	CHECK(!bt01_rf_request(&l, rq, 23, 23, &a1, &a2));
}

// The last call's age in a byte (BT01_RF_LAST): each unit's ends, as Home writes them
static void last_age(void)
{
	static const struct {
		uint32_t s;
		uint8_t v;
		char unit;
	} t[] = {
		{0, 0, 's'}, {59, 59, 's'}, {60, 1, 'm'}, {3599, 59, 'm'}, {3600, 1, 'h'}, {86399, 23, 'h'},
		{86400, 1, 'd'}, {114u * 86400u, 114, 'd'}, {400u * 86400u, 114, 'd'},
	};
	for (unsigned k = 0; k < sizeof t / sizeof t[0]; k++) {
		char unit = 0;
		CHECK(bt01_rf_age(bt01_rf_age_code(t[k].s), &unit) == t[k].v && unit == t[k].unit);
	}
	bt01_rf_info_t in, out;
	uint8_t f[BT01_RF_INFO_LEN];
	memset(&in, 0, sizeof in);
	in.flags = BT01_RF_LAST | BT01_RF_LASTS;
	in.caller_id = BT01_RF_LAST_PRIV | 1u;
	in.rssi_dbm = (int8_t)bt01_rf_age_code(150);	// 2m, past 127: rides the signed byte whole
	bt01_rf_info_frame(&in, f);
	CHECK(bt01_rf_info_parse(f, BT01_RF_INFO_LEN, &out));
	char unit = 0;
	CHECK(out.flags == in.flags && out.caller_id == in.caller_id);
	CHECK(bt01_rf_age((uint8_t)out.rssi_dbm, &unit) == 2u && unit == 'm');
}

int main(void)
{
	requests();
	round_trip();
	last_age();
	not_a_frame();
	full_names();
	zone_names();
	note();
	settings();
	page_rows();
	menu_frames();
	if (failures) {
		printf("# bt01RfTest FAILED (%d)\n", failures);
		return 1;
	}
	printf("# bt01RfTest PASSED\n");
	return 0;
}
