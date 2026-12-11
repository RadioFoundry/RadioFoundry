// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry's own frames between a radio and a BT01 mic running RadioFoundry's mic firmware (mic/bt01, CONFIG_BT01_RF).
// A stock mic never sends the hello, so it never gets them; a stock radio doesn't answer the hello with 'R', so our
// mic never waits for them there.
//
//   mic   7F 'R' 'F' ver 00 ...            hello, 23 bytes. Our radio: 03 7F 'R' ver sum (a stock one: 03 7F 00 00)
//   radio 70 ver flags ...                 the radio's state for the mic's screen, BT01_RF_INFO_LEN bytes, sum last;
//                                          once a second, four times a second while receiving. Not acknowledged
//   mic   71 fn gesture 00 ...             a radio key function (core/input/keyassign.h KEYFN_*), 23 bytes;
//                                          gesture 0 a press, 1 a long press. 03 71 busy 00 sum. A function the radio
//                                          doesn't have is ignored. BT01_RF_FN_ZEROIZE is kept for a radio's own
//                                          key-wipe confirmation; this radio has none and ignores it
//   mic   72 kind value(4) 00 ...          typed on the keypad, 23 bytes: kind 0 the zone's channel at position value
//                                          (0-based), kind 1 the VFO's frequency in Hz (in the VFO only). 03 72 busy
//   mic   73 first(2) 00 ...               zone names from zone first (0-based), 23 bytes. 03 73 busy 00 sum, then
//   radio 73 ver first(2) count names ...  BT01_RF_ZONES_N names of BT01_RF_ZONE_NAME bytes at most, padded with
//                                          zeros, BT01_RF_INFO_LEN bytes, sum last; count 0: past the last zone
//   radio 74 ver text ...                  the radio's own one-line message (its toast: "Radio silence off"), zero
//                                          padded, BT01_RF_INFO_LEN bytes, sum last; once, as it shows. Not acknowledged
//   mic   75 op 00 ...                     the radio's menu, driven from the mic (bt01_rf_menu_op_t), 23 bytes.
//                                          03 75 busy 00 sum. While it is open (a REFRESH at least every 5 s) the radio
//   radio 76 ver gen kind count(2) ...     sends its screen: a head row (row 0xFFFF: the title) and BT01_RF_ROWS rows
//                                          around the focus, each a frame of BT01_RF_INFO_LEN bytes, sum last; a row
//                                          again when it changes. kind: BT01_RF_SCR_*
//   mic   77 op g i id value(4) 00 ...     the radio's settings, a copy kept on the mic (23 bytes). op BT01_RF_S_SYNC:
//                                          send every one; BT01_RF_S_PUT: row i of Settings group g (id its setting, a
//                                          check) to value (a toggle 0 / 1, a number); BT01_RF_S_STEP: a list or a
//                                          number one step up (value 1) or down (-1). 03 77 busy 00 sum
//   radio 78 ver gen g i id type flags count value(4) min(4) max(4) step(2) label(22) text(18) sum
//                                          after a SYNC every row once, then a row again whenever it changes (on the
//                                          radio, from the mic, by the net), BT01_RF_INFO_LEN bytes. i BT01_RF_SET_HEAD:
//                                          the group's head (label its name, count its rows, value the groups). A list's
//                                          value is its index (min 0, max the last). gen: a new number when rows came or
//                                          went (the mic drops its copy)
//   mic   79 page op index(2) arg 00 ...   one of the radio's pages (23 bytes): page BT01_RF_P_*; op BT01_RF_PO_LIST:
//                                          its rows from index; _OPEN: message index's text (it is read then); _TALK:
//                                          PTT talks to row index's station (as OK on Recent). 03 79 busy 00 sum
//   radio 7A ver page kind flags part count(2) index(2) label(26) value(27) sum
//                                          what the mic asked, a frame a row, BT01_RF_INFO_LEN bytes: kind _ROW a row
//                                          (Net: a line of its text, in label), _TEXT part `part` of message index's
//                                          text (label then value, BT01_RF_PAGE_TEXT bytes a part, count the parts),
//                                          _EMPTY nothing there (count 0). flags BT01_RF_PF_*
#ifndef BT01_RF_H
#define BT01_RF_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define BT01_RF_HELLO		0x7Fu
#define BT01_RF_INFO		0x70u
#define BT01_RF_FN		0x71u
#define BT01_RF_GO		0x72u
enum { BT01_RF_GO_POS, BT01_RF_GO_HZ };
#define BT01_RF_ZONES		0x73u
#define BT01_RF_ZONES_N		3u	// names in one frame
#define BT01_RF_ZONE_NAME	16u	// a name's bytes (the codeplug's name length)
#define BT01_RF_NOTE		0x74u
#define BT01_RF_NOTE_LEN	(BT01_RF_INFO_LEN - 3u)	// the text's bytes at most
#define BT01_RF_MENU		0x75u
typedef enum {
	BT01_RF_M_OPEN = 1,	// the radio's menu (its main menu from the home screen; else the screen it is on)
	BT01_RF_M_UP,
	BT01_RF_M_DOWN,
	BT01_RF_M_SELECT,
	BT01_RF_M_BACK,
	BT01_RF_M_HOLD,		// a long SELECT (save, make permanent)
	BT01_RF_M_CLOSE,	// the mic left the menu: the radio goes home
	BT01_RF_M_REFRESH,	// still open: every row again
	BT01_RF_M_DIGIT = 0x10,	// + 0..9: a row's number key
} bt01_rf_menu_op_t;
#define BT01_RF_ROW		0x76u
#define BT01_RF_ROWS		8u	// rows sent around the focus
#define BT01_RF_ROW_HEAD	0xFFFFu	// the head row: the screen's title in label
#define BT01_RF_ROW_LABEL	26u
#define BT01_RF_ROW_VALUE	25u
enum { BT01_RF_SCR_LIST, BT01_RF_SCR_OTHER, BT01_RF_SCR_HOME };	// a list, a screen of its own (not mirrored), home
#define BT01_RF_SET		0x77u
enum { BT01_RF_S_SYNC, BT01_RF_S_PUT, BT01_RF_S_STEP };
#define BT01_RF_SETTING		0x78u
#define BT01_RF_SET_HEAD	0xFFu	// a group's head row
#define BT01_RF_SET_LABEL	22u
#define BT01_RF_SET_TEXT	18u
enum { BT01_RF_ST_TOGGLE, BT01_RF_ST_LIST, BT01_RF_ST_NUMBER, BT01_RF_ST_ACTION };	// ACTION: set on the radio only
#define BT01_RF_SF_DIM		0x01u	// can't be used now (the radio says why when it is tried)
#define BT01_RF_SF_LOCKED	0x02u	// behind the key PIN: set on the radio
#define BT01_RF_PAGE		0x79u
enum { BT01_RF_P_RECENT = 1, BT01_RF_P_MSGS, BT01_RF_P_NET };
enum { BT01_RF_PO_LIST, BT01_RF_PO_OPEN, BT01_RF_PO_TALK };
#define BT01_RF_PROW		0x7Au
enum { BT01_RF_PK_ROW, BT01_RF_PK_TEXT, BT01_RF_PK_EMPTY };
#define BT01_RF_PAGE_ROWS	8u	// rows sent for a LIST
#define BT01_RF_PROW_LABEL	26u
#define BT01_RF_PROW_VALUE	27u
#define BT01_RF_PAGE_TEXT	(BT01_RF_PROW_LABEL + BT01_RF_PROW_VALUE)
#define BT01_RF_PF_NEW		0x01u	// unread, or a call to this radio
#define BT01_RF_PF_OUT		0x02u	// one this radio sent or made
#define BT01_RF_VERSION		1u
#define BT01_RF_FN_ZEROIZE	0xF0u
#define BT01_RF_INFO_LEN	64u

// bt01_rf_info_t.flags
#define BT01_RF_RX		0x01u	// receiving (squelch open)
#define BT01_RF_TX		0x02u	// transmitting
#define BT01_RF_ENC		0x04u	// the channel is encrypted: badge names the type
#define BT01_RF_NO_KEY		0x08u	// encrypted, but the key isn't there (badge "NO KEY"; for a radio that knows)
#define BT01_RF_EMERGENCY	0x20u	// the call heard is an emergency
#define BT01_RF_DIGITAL		0x40u	// the call heard is digital: caller_id is its source

typedef struct {
	uint8_t flags;
	int8_t rssi_dbm;	// while receiving, 0 unknown
	uint16_t supply_mv;	// 0 unknown
	uint32_t caller_id;
	char badge[8];		// "AES256", "BP8", "NO KEY", "" for a clear channel
	char caller[24];	// the call heard: talker alias, contact, or "" (caller_id then)
	uint8_t rx_band;	// dual watch: the band receiving, 0 A, 1 B; 0xFF none or no dual watch
	uint8_t dual;		// dual watch on (1), the selected band in bit 1
	uint8_t unread;		// messages not read yet (255 at most)
} bt01_rf_info_t;

// Its frame: 70 ver flags rssi mv(2) caller_id(4) badge(8) caller(24) rx_band dual unread 00... sum
static inline uint16_t bt01_rf_info_frame(const bt01_rf_info_t *i, uint8_t out[BT01_RF_INFO_LEN])
{
	memset(out, 0, BT01_RF_INFO_LEN);
	out[0] = BT01_RF_INFO;
	out[1] = BT01_RF_VERSION;
	out[2] = i->flags;
	out[3] = (uint8_t)i->rssi_dbm;
	out[4] = (uint8_t)i->supply_mv;
	out[5] = (uint8_t)(i->supply_mv >> 8);
	for (unsigned k = 0; k < 4u; k++) {
		out[6 + k] = (uint8_t)(i->caller_id >> (8u * k));
	}
	memcpy(out + 10, i->badge, sizeof i->badge);
	memcpy(out + 18, i->caller, sizeof i->caller);
	out[42] = i->rx_band;
	out[43] = i->dual;
	out[44] = i->unread;
	uint8_t s = 0;
	for (unsigned k = 0; k + 1u < BT01_RF_INFO_LEN; k++) {
		s = (uint8_t)(s + out[k]);
	}
	out[BT01_RF_INFO_LEN - 1u] = s;
	return BT01_RF_INFO_LEN;
}

// The mic's side: a frame back into the record (false: not one, or garbled)
static inline int bt01_rf_info_parse(const uint8_t *f, uint16_t n, bt01_rf_info_t *i)
{
	if (n != BT01_RF_INFO_LEN || f[0] != BT01_RF_INFO || f[1] != BT01_RF_VERSION) {
		return 0;
	}
	i->flags = f[2];
	i->rssi_dbm = (int8_t)f[3];
	i->supply_mv = (uint16_t)(f[4] | f[5] << 8);
	i->caller_id = (uint32_t)f[6] | (uint32_t)f[7] << 8 | (uint32_t)f[8] << 16 | (uint32_t)f[9] << 24;
	memcpy(i->badge, f + 10, sizeof i->badge);
	memcpy(i->caller, f + 18, sizeof i->caller);
	i->rx_band = f[42];
	i->dual = f[43];
	i->unread = f[44];
	i->badge[sizeof i->badge - 1u] = '\0';
	i->caller[sizeof i->caller - 1u] = '\0';
	return 1;
}

// The zone names frame: count names from zone first (names[k] zero-terminated or BT01_RF_ZONE_NAME long)
static inline uint16_t bt01_rf_zones_frame(uint16_t first, uint8_t count,
					   const char names[BT01_RF_ZONES_N][BT01_RF_ZONE_NAME + 1u],
					   uint8_t out[BT01_RF_INFO_LEN])
{
	memset(out, 0, BT01_RF_INFO_LEN);
	out[0] = BT01_RF_ZONES;
	out[1] = BT01_RF_VERSION;
	out[2] = (uint8_t)first;
	out[3] = (uint8_t)(first >> 8);
	out[4] = count <= BT01_RF_ZONES_N ? count : BT01_RF_ZONES_N;
	for (unsigned k = 0; k < out[4]; k++) {
		size_t n = strlen(names[k]);
		memcpy(out + 5 + k * BT01_RF_ZONE_NAME, names[k], n < BT01_RF_ZONE_NAME ? n : BT01_RF_ZONE_NAME);
	}
	uint8_t s = 0;
	for (unsigned k = 0; k + 1u < BT01_RF_INFO_LEN; k++) {
		s = (uint8_t)(s + out[k]);
	}
	out[BT01_RF_INFO_LEN - 1u] = s;
	return BT01_RF_INFO_LEN;
}

// The mic's side: the names back (each zero-terminated), their count, or -1 (not one)
static inline int bt01_rf_zones_parse(const uint8_t *f, uint16_t n, uint16_t *first,
				      char names[BT01_RF_ZONES_N][BT01_RF_ZONE_NAME + 1u])
{
	if (n != BT01_RF_INFO_LEN || f[0] != BT01_RF_ZONES || f[1] != BT01_RF_VERSION || f[4] > BT01_RF_ZONES_N) {
		return -1;
	}
	*first = (uint16_t)(f[2] | f[3] << 8);
	for (unsigned k = 0; k < f[4]; k++) {
		memcpy(names[k], f + 5 + k * BT01_RF_ZONE_NAME, BT01_RF_ZONE_NAME);
		names[k][BT01_RF_ZONE_NAME] = '\0';
	}
	return f[4];
}

// The radio's message frame: text cut to BT01_RF_NOTE_LEN
static inline uint16_t bt01_rf_note_frame(const char *text, uint8_t out[BT01_RF_INFO_LEN])
{
	memset(out, 0, BT01_RF_INFO_LEN);
	out[0] = BT01_RF_NOTE;
	out[1] = BT01_RF_VERSION;
	size_t n = strlen(text);
	memcpy(out + 2, text, n < BT01_RF_NOTE_LEN ? n : BT01_RF_NOTE_LEN);
	uint8_t s = 0;
	for (unsigned k = 0; k + 1u < BT01_RF_INFO_LEN; k++) {
		s = (uint8_t)(s + out[k]);
	}
	out[BT01_RF_INFO_LEN - 1u] = s;
	return BT01_RF_INFO_LEN;
}

// The mic's side: the text back, zero-terminated (text holds BT01_RF_NOTE_LEN + 1), or false (not one)
static inline bool bt01_rf_note_parse(const uint8_t *f, uint16_t n, char *text)
{
	if (n != BT01_RF_INFO_LEN || f[0] != BT01_RF_NOTE || f[1] != BT01_RF_VERSION) {
		return false;
	}
	memcpy(text, f + 2, BT01_RF_NOTE_LEN);
	text[BT01_RF_NOTE_LEN] = '\0';
	return true;
}

// One row of the radio's screen (frame 76). flags: the radio's UI_ITEM_* (0x01 dim, 0x10 a text line)
typedef struct {
	uint8_t gen;		// the screen's: a new screen, a new number
	uint8_t kind;		// BT01_RF_SCR_*
	uint16_t count, focus;	// its rows, the one focused
	uint16_t row;		// this one, or BT01_RF_ROW_HEAD
	uint8_t flags;
	char num;		// the row's number key ('1'..'9', '0'), 0 none
	char label[BT01_RF_ROW_LABEL + 1u];
	char value[BT01_RF_ROW_VALUE + 1u];
} bt01_rf_row_t;

static inline uint16_t bt01_rf_row_frame(const bt01_rf_row_t *r, uint8_t out[BT01_RF_INFO_LEN])
{
	memset(out, 0, BT01_RF_INFO_LEN);
	out[0] = BT01_RF_ROW;
	out[1] = BT01_RF_VERSION;
	out[2] = r->gen;
	out[3] = r->kind;
	out[4] = (uint8_t)r->count;
	out[5] = (uint8_t)(r->count >> 8);
	out[6] = (uint8_t)r->focus;
	out[7] = (uint8_t)(r->focus >> 8);
	out[8] = (uint8_t)r->row;
	out[9] = (uint8_t)(r->row >> 8);
	out[10] = r->flags;
	out[11] = (uint8_t)r->num;
	size_t n = strlen(r->label);
	memcpy(out + 12, r->label, n < BT01_RF_ROW_LABEL ? n : BT01_RF_ROW_LABEL);
	n = strlen(r->value);
	memcpy(out + 12 + BT01_RF_ROW_LABEL, r->value, n < BT01_RF_ROW_VALUE ? n : BT01_RF_ROW_VALUE);
	uint8_t s = 0;
	for (unsigned k = 0; k + 1u < BT01_RF_INFO_LEN; k++) {
		s = (uint8_t)(s + out[k]);
	}
	out[BT01_RF_INFO_LEN - 1u] = s;
	return BT01_RF_INFO_LEN;
}

static inline bool bt01_rf_row_parse(const uint8_t *f, uint16_t n, bt01_rf_row_t *r)
{
	if (n != BT01_RF_INFO_LEN || f[0] != BT01_RF_ROW || f[1] != BT01_RF_VERSION) {
		return false;
	}
	r->gen = f[2];
	r->kind = f[3];
	r->count = (uint16_t)(f[4] | f[5] << 8);
	r->focus = (uint16_t)(f[6] | f[7] << 8);
	r->row = (uint16_t)(f[8] | f[9] << 8);
	r->flags = f[10];
	r->num = (char)f[11];
	memcpy(r->label, f + 12, BT01_RF_ROW_LABEL);
	r->label[BT01_RF_ROW_LABEL] = '\0';
	memcpy(r->value, f + 12 + BT01_RF_ROW_LABEL, BT01_RF_ROW_VALUE);
	r->value[BT01_RF_ROW_VALUE] = '\0';
	return true;
}

// One of the radio's settings (frame 78)
typedef struct {
	uint8_t gen, g, i, id, type, flags, count;
	int32_t value, min, max;
	int16_t step;
	char label[BT01_RF_SET_LABEL + 1u];
	char text[BT01_RF_SET_TEXT + 1u];	// the value as the radio shows it
} bt01_rf_set_t;

static inline void bt01_rf_le32(uint8_t *o, int32_t v)
{
	o[0] = (uint8_t)v;
	o[1] = (uint8_t)((uint32_t)v >> 8);
	o[2] = (uint8_t)((uint32_t)v >> 16);
	o[3] = (uint8_t)((uint32_t)v >> 24);
}

static inline int32_t bt01_rf_get32(const uint8_t *f)
{
	return (int32_t)((uint32_t)f[0] | (uint32_t)f[1] << 8 | (uint32_t)f[2] << 16 | (uint32_t)f[3] << 24);
}

static inline uint16_t bt01_rf_set_frame(const bt01_rf_set_t *r, uint8_t out[BT01_RF_INFO_LEN])
{
	memset(out, 0, BT01_RF_INFO_LEN);
	out[0] = BT01_RF_SETTING;
	out[1] = BT01_RF_VERSION;
	out[2] = r->gen;
	out[3] = r->g;
	out[4] = r->i;
	out[5] = r->id;
	out[6] = r->type;
	out[7] = r->flags;
	out[8] = r->count;
	bt01_rf_le32(out + 9, r->value);
	bt01_rf_le32(out + 13, r->min);
	bt01_rf_le32(out + 17, r->max);
	out[21] = (uint8_t)r->step;
	out[22] = (uint8_t)((uint16_t)r->step >> 8);
	size_t n = strlen(r->label);
	memcpy(out + 23, r->label, n < BT01_RF_SET_LABEL ? n : BT01_RF_SET_LABEL);
	n = strlen(r->text);
	memcpy(out + 23 + BT01_RF_SET_LABEL, r->text, n < BT01_RF_SET_TEXT ? n : BT01_RF_SET_TEXT);
	uint8_t s = 0;
	for (unsigned k = 0; k + 1u < BT01_RF_INFO_LEN; k++) {
		s = (uint8_t)(s + out[k]);
	}
	out[BT01_RF_INFO_LEN - 1u] = s;
	return BT01_RF_INFO_LEN;
}

static inline bool bt01_rf_set_parse(const uint8_t *f, uint16_t n, bt01_rf_set_t *r)
{
	if (n != BT01_RF_INFO_LEN || f[0] != BT01_RF_SETTING || f[1] != BT01_RF_VERSION) {
		return false;
	}
	r->gen = f[2];
	r->g = f[3];
	r->i = f[4];
	r->id = f[5];
	r->type = f[6];
	r->flags = f[7];
	r->count = f[8];
	r->value = bt01_rf_get32(f + 9);
	r->min = bt01_rf_get32(f + 13);
	r->max = bt01_rf_get32(f + 17);
	r->step = (int16_t)(f[21] | f[22] << 8);
	memcpy(r->label, f + 23, BT01_RF_SET_LABEL);
	r->label[BT01_RF_SET_LABEL] = '\0';
	memcpy(r->text, f + 23 + BT01_RF_SET_LABEL, BT01_RF_SET_TEXT);
	r->text[BT01_RF_SET_TEXT] = '\0';
	return true;
}

// One row of a page (frame 7A)
typedef struct {
	uint8_t page, kind, flags, part;
	uint16_t count, index;
	char label[BT01_RF_PROW_LABEL + 1u];
	char value[BT01_RF_PROW_VALUE + 1u];
} bt01_rf_prow_t;

static inline uint16_t bt01_rf_prow_frame(const bt01_rf_prow_t *r, uint8_t out[BT01_RF_INFO_LEN])
{
	memset(out, 0, BT01_RF_INFO_LEN);
	out[0] = BT01_RF_PROW;
	out[1] = BT01_RF_VERSION;
	out[2] = r->page;
	out[3] = r->kind;
	out[4] = r->flags;
	out[5] = r->part;
	out[6] = (uint8_t)r->count;
	out[7] = (uint8_t)(r->count >> 8);
	out[8] = (uint8_t)r->index;
	out[9] = (uint8_t)(r->index >> 8);
	size_t n = strlen(r->label);
	memcpy(out + 10, r->label, n < BT01_RF_PROW_LABEL ? n : BT01_RF_PROW_LABEL);
	n = strlen(r->value);
	memcpy(out + 10 + BT01_RF_PROW_LABEL, r->value, n < BT01_RF_PROW_VALUE ? n : BT01_RF_PROW_VALUE);
	uint8_t s = 0;
	for (unsigned k = 0; k + 1u < BT01_RF_INFO_LEN; k++) {
		s = (uint8_t)(s + out[k]);
	}
	out[BT01_RF_INFO_LEN - 1u] = s;
	return BT01_RF_INFO_LEN;
}

static inline bool bt01_rf_prow_parse(const uint8_t *f, uint16_t n, bt01_rf_prow_t *r)
{
	if (n != BT01_RF_INFO_LEN || f[0] != BT01_RF_PROW || f[1] != BT01_RF_VERSION) {
		return false;
	}
	r->page = f[2];
	r->kind = f[3];
	r->flags = f[4];
	r->part = f[5];
	r->count = (uint16_t)(f[6] | f[7] << 8);
	r->index = (uint16_t)(f[8] | f[9] << 8);
	memcpy(r->label, f + 10, BT01_RF_PROW_LABEL);
	r->label[BT01_RF_PROW_LABEL] = '\0';
	memcpy(r->value, f + 10 + BT01_RF_PROW_LABEL, BT01_RF_PROW_VALUE);
	r->value[BT01_RF_PROW_VALUE] = '\0';
	return true;
}

#endif
