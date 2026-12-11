// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio's state frame for a BT01 mic running RadioFoundry's mic firmware (drivers/input/bt_at/bt01_rf.h): every
// field at its place and back, the sum, negative signal, frames that aren't one, and names that fill their field;
// the zone names frame the same way
#include <stdio.h>
#include "input/bt_at/bt01_rf.h"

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
	for (unsigned k = 44; k + 1u < BT01_RF_INFO_LEN; k++) {
		CHECK(f[k] == 0u);		// spare, zero
	}
	memset(&out, 0x5A, sizeof out);
	CHECK(bt01_rf_info_parse(f, BT01_RF_INFO_LEN, &out));
	CHECK(out.flags == in.flags && out.rssi_dbm == -93 && out.supply_mv == 13105u && out.caller_id == 4674719u);
	CHECK(strcmp(out.badge, "AES256") == 0 && strcmp(out.caller, "ALPHA 1") == 0);
	CHECK(out.rx_band == 1u && out.dual == 3u);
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
static void menu_rows(void)
{
	bt01_rf_row_t in, out;
	memset(&in, 0, sizeof in);
	in.gen = 7u;
	in.kind = BT01_RF_SCR_LIST;
	in.count = 300u;
	in.focus = 258u;
	in.row = 259u;
	in.flags = 0x11u;
	in.num = '4';
	strcpy(in.label, "Message tone");
	strcpy(in.value, "Off");
	uint8_t f[BT01_RF_INFO_LEN];
	CHECK(bt01_rf_row_frame(&in, f) == BT01_RF_INFO_LEN);
	CHECK(f[0] == BT01_RF_ROW && f[1] == BT01_RF_VERSION && f[2] == 7u && f[3] == BT01_RF_SCR_LIST);
	CHECK(f[4] == 44u && f[5] == 1u && f[6] == 2u && f[7] == 1u && f[8] == 3u && f[9] == 1u);
	CHECK(f[10] == 0x11u && f[11] == '4' && memcmp(f + 12, "Message tone", 12) == 0);
	CHECK(memcmp(f + 12 + BT01_RF_ROW_LABEL, "Off", 3) == 0);
	uint8_t s = 0;
	for (unsigned k = 0; k + 1u < BT01_RF_INFO_LEN; k++) {
		s = (uint8_t)(s + f[k]);
	}
	CHECK(f[BT01_RF_INFO_LEN - 1u] == s);
	CHECK(bt01_rf_row_parse(f, BT01_RF_INFO_LEN, &out));
	CHECK(out.gen == 7u && out.kind == BT01_RF_SCR_LIST && out.count == 300u && out.focus == 258u);
	CHECK(out.row == 259u && out.flags == 0x11u && out.num == '4');
	CHECK(strcmp(out.label, "Message tone") == 0 && strcmp(out.value, "Off") == 0);
	memset(in.label, 'L', sizeof in.label - 1u);
	memset(in.value, 'V', sizeof in.value - 1u);
	in.row = BT01_RF_ROW_HEAD;
	bt01_rf_row_frame(&in, f);
	CHECK(bt01_rf_row_parse(f, BT01_RF_INFO_LEN, &out) && out.row == BT01_RF_ROW_HEAD);
	CHECK(strlen(out.label) == BT01_RF_ROW_LABEL && strlen(out.value) == BT01_RF_ROW_VALUE);
	CHECK(!bt01_rf_row_parse(f, BT01_RF_INFO_LEN - 1u, &out));	// short
	bt01_rf_info_t i = {0};
	bt01_rf_info_frame(&i, f);
	CHECK(!bt01_rf_row_parse(f, BT01_RF_INFO_LEN, &out));		// a state frame
}

int main(void)
{
	round_trip();
	not_a_frame();
	full_names();
	zone_names();
	note();
	menu_rows();
	if (failures) {
		printf("# bt01RfTest FAILED (%d)\n", failures);
		return 1;
	}
	printf("# bt01RfTest PASSED\n");
	return 0;
}
