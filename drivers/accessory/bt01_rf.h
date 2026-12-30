// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry's own frames between a radio and a BT01 mic running RadioFoundry's mic firmware (boards/bt01): the one
// definition both sides build. The radio's part is at the end.
// A stock mic never sends the hello, so it never gets them; a stock radio doesn't answer the hello with 'R', so our
// mic never waits for them there.
//
//   mic   7F 'R' 'F' ver 00 ...            hello, 23 bytes. Our radio: 03 7F 'R' ver sum (a stock one: 03 7F 00 00)
//   radio 70 ver flags ...                 the radio's state for the mic's screen, BT01_RF_INFO_LEN bytes, sum last;
//                                          once a second, four times a second while receiving, and as the
//                                          channel changes. Not acknowledged
//   mic   71 fn gesture 00 ...             a radio key function (core/input/keyassign.h KEYFN_*), 23 bytes;
//                                          gesture 0 a press, 1 a long press. 03 71 busy 00 sum. fn BT01_RF_FN_ZEROIZE:
//                                          the radio's own zeroize confirmation opens (the mic asked first).
//                                          A function the radio doesn't have is ignored
//   mic   72 kind value(4) 00 ...          typed on the keypad, 23 bytes: kind 0 the zone's channel at position value
//                                          (0-based), kind 1 the VFO's frequency in Hz (in the VFO only). 03 72 busy
//   mic   73 first(2) 00 ...               zone names from zone first (0-based), 23 bytes. 03 73 busy 00 sum, then
//   radio 73 ver first(2) count names ...  BT01_RF_ZONES_N names of BT01_RF_ZONE_NAME bytes at most, padded with
//                                          zeros, BT01_RF_INFO_LEN bytes, sum last; count 0: past the last zone
//   radio 74 ver text ...                  the radio's own one-line message (its toast: "Radio silence off"), zero
//                                          padded, BT01_RF_INFO_LEN bytes, sum last; once, as it shows. Not acknowledged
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
//   mic   7B level b ...                   the mic's own volume, 0 (off) or 1-10, 23 bytes: its module's speaker gain
//                                          (AT+SPKGAIN) did nothing, so while it is linked the radio plays to it at
//                                          this level, not its knob's. In a dual watch level is band A's and b band B's
//                                          + 1 (each band its own, as the stock mic); b 0 (an older mic): band A's for
//                                          both. Sent at the hello and on each change. 03 7B 00 00
//   mic   79 04 op ...                     page _MENU, the radio's own menus as its screen has them: op _NODE (03) scr
//                                          arg(2): that screen (the main menu: BT01_RF_SCR_MENU, arg 0) from its
//                                          first row; _LIST index(2): its rows from index; _PICK (04) index(2): OK on
//                                          that row, as on the radio (its screen stays as it was)
//   radio 7A ... page _MENU                kind _HEAD (index the screen, count its arg, part the parts of the text
//                                          above its rows, label its title), _TEXT those parts, _ROW its rows (count
//                                          the rows, flags _DIM / _INFO / _WARN); after a _PICK first kind _GO, part
//                                          BT01_RF_GO_* (_OPEN: index / count the screen opened, its _HEAD and rows
//                                          follow; _STAY: the rows again; _BACK, _HOME; _RADIO: it is open on the radio, label
//                                          its name)
//   radio 7C ver kind 00 sum               while the mic holds PTT, at once and once: BT01_RF_T_PERMIT the radio is on
//                                          air and the mic's voice path is open, talk now (the radio's talk permit
//                                          setting and the channel's beeps allow it); BT01_RF_T_DENY PTT was refused.
//                                          The mic beeps on its own. Not acknowledged; an older mic ignores it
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
#define BT01_RF_SET		0x77u
enum { BT01_RF_S_SYNC, BT01_RF_S_PUT, BT01_RF_S_STEP };
#define BT01_RF_SETTING		0x78u
#define BT01_RF_SET_HEAD	0xFFu	// a group's head row
#define BT01_RF_SET_THEME	7u	// the Theme row's id (the radio's UI_SET_THEME): its label is in the radio's language
#define BT01_RF_SET_LABEL	22u
#define BT01_RF_SET_TEXT	18u
enum { BT01_RF_ST_TOGGLE, BT01_RF_ST_LIST, BT01_RF_ST_NUMBER, BT01_RF_ST_ACTION };	// ACTION: set on the radio only
#define BT01_RF_SF_DIM		0x01u	// can't be used now (the radio says why when it is tried)
#define BT01_RF_SF_LOCKED	0x02u	// behind the key PIN: set on the radio
#define BT01_RF_PAGE		0x79u
#define BT01_RF_VOL		0x7Bu
#define BT01_RF_VOL_MAX		10u
enum { BT01_RF_P_RECENT = 1, BT01_RF_P_MSGS, BT01_RF_P_NET, BT01_RF_P_MENU };
enum { BT01_RF_PO_LIST, BT01_RF_PO_OPEN, BT01_RF_PO_TALK, BT01_RF_PO_NODE, BT01_RF_PO_PICK };
#define BT01_RF_PROW		0x7Au
enum { BT01_RF_PK_ROW, BT01_RF_PK_TEXT, BT01_RF_PK_EMPTY, BT01_RF_PK_HEAD, BT01_RF_PK_GO };
enum { BT01_RF_GO_STAY, BT01_RF_GO_OPEN, BT01_RF_GO_BACK, BT01_RF_GO_HOME, BT01_RF_GO_RADIO };
#define BT01_RF_SCR_MENU	0xFFu	// _NODE: the radio's main menu, whatever its number
#define BT01_RF_PAGE_ROWS	8u	// rows sent for a LIST
#define BT01_RF_PROW_LABEL	26u
#define BT01_RF_PROW_VALUE	27u
#define BT01_RF_PAGE_TEXT	(BT01_RF_PROW_LABEL + BT01_RF_PROW_VALUE)
#define BT01_RF_PF_NEW		0x01u	// unread, or a call to this radio
#define BT01_RF_PF_OUT		0x02u	// one this radio sent or made
#define BT01_RF_PF_DIM		0x04u	// a menu row not available now (OK says why)
#define BT01_RF_PF_INFO		0x08u	// a menu row that is a line of text, not picked
#define BT01_RF_PF_WARN		0x10u	// a menu row that warns
#define BT01_RF_PF_SETS		0x20u	// a menu head: Settings (the mic shows its copy, frames 77 / 78)
#define BT01_RF_TALK		0x7Cu
#define BT01_RF_TALK_LEN	5u
enum { BT01_RF_T_NONE, BT01_RF_T_PERMIT, BT01_RF_T_DENY };
#define BT01_RF_VERSION		1u
#define BT01_RF_FN_ZEROIZE	0xF0u
#define BT01_RF_INFO_LEN	64u

// bt01_rf_info_t.flags
#define BT01_RF_RX		0x01u	// receiving (squelch open)
#define BT01_RF_TX		0x02u	// transmitting
#define BT01_RF_ENC		0x04u	// the channel is encrypted: badge names the type
#define BT01_RF_NO_KEY		0x08u	// encrypted, but the key isn't there (badge "NO KEY")
#define BT01_RF_EMERGENCY	0x20u	// the call heard is an emergency
#define BT01_RF_DIGITAL		0x40u	// the call heard is digital: caller_id is its source
#define BT01_RF_LAST		0x10u	// idle: the last call heard, as Home shows it: caller its caller (name or ID),
					// caller_id where it went (a talk group, else BT01_RF_LAST_PRIV | 1 to this radio),
					// rssi_dbm its age (bt01_rf_age_code)
#define BT01_RF_LASTS		0x80u	// idle on a digital channel: the radio says its last call (none without _LAST: "No
					// calls heard yet"). An older radio never sets it
#define BT01_RF_LAST_PRIV	0x80000000u
#define BT01_RF_SCAN		0x80u	// bt01_rf_info_t.dual: a scan runs (the radio's SCAN). An older radio never sets it
// bt01_rf_info_t.dual bits 2-4: the selected channel's mode, BT01_RF_M_*. An older radio sends 0 and the mic goes by its
// stock channel record, which knows digital and analog only (a P25 channel read DMR); an older mic ignores them
#define BT01_RF_MODE_SHIFT	2u
#define BT01_RF_MODE_MASK	0x1Cu
enum { BT01_RF_M_UNKNOWN, BT01_RF_M_FM, BT01_RF_M_DMR, BT01_RF_M_P25, BT01_RF_M_NXDN };

typedef struct {
	uint8_t flags;
	int8_t rssi_dbm;	// while receiving, 0 unknown
	uint16_t supply_mv;	// 0 unknown
	uint32_t caller_id;
	char badge[8];		// "AES256", "BP8", "NO KEY", "" for a clear channel
	char caller[24];	// the call heard: talker alias, contact, or "" (caller_id then)
	uint8_t rx_band;	// dual watch: the band receiving, 0 A, 1 B; 0xFF none or no dual watch
	uint8_t dual;		// dual watch on (1), the selected band in bit 1; the mode in bits 2-4; BT01_RF_SCAN
	uint8_t unread;		// messages not read yet (255 at most)
	char detail[18];	// the channel's line, as the radio writes it: "TG 9 CC1 TS2", the FM tone; "" none
} bt01_rf_info_t;

// The mode's word, NULL for none said (or one this build doesn't know)
static inline const char *bt01_rf_mode_name(uint8_t dual)
{
	switch ((dual & BT01_RF_MODE_MASK) >> BT01_RF_MODE_SHIFT) {
	case BT01_RF_M_FM:	return "FM";
	case BT01_RF_M_DMR:	return "DMR";
	case BT01_RF_M_P25:	return "P25";
	case BT01_RF_M_NXDN:	return "NXDN";
	default:		return (const char *)0;
	}
}

// The last call's age in one byte (bt01_rf_info_t.rssi_dbm with BT01_RF_LAST), as Home writes it: 0-59 seconds, then
// minutes, hours, and days (114 at most)
static inline uint8_t bt01_rf_age_code(uint32_t s)
{
	if (s < 60u) {
		return (uint8_t)s;
	}
	if (s < 3600u) {
		return (uint8_t)(59u + s / 60u);		// 60-118
	}
	if (s < 86400u) {
		return (uint8_t)(118u + s / 3600u);		// 119-141
	}
	uint32_t d = s / 86400u;
	return (uint8_t)(141u + (d < 114u ? d : 114u));	// 142-255
}

// Back to its number and unit letter: 45 's', 14 'm', 3 'h', 2 'd'
static inline uint8_t bt01_rf_age(uint8_t code, char *unit)
{
	if (code < 60u) {
		*unit = 's';
		return code;
	}
	if (code < 119u) {
		*unit = 'm';
		return (uint8_t)(code - 59u);
	}
	if (code < 142u) {
		*unit = 'h';
		return (uint8_t)(code - 118u);
	}
	*unit = 'd';
	return (uint8_t)(code - 141u);
}

// Its frame: 70 ver flags rssi mv(2) caller_id(4) badge(8) caller(24) rx_band dual unread detail(18) sum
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
	memcpy(out + 45, i->detail, sizeof i->detail);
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
	memcpy(i->detail, f + 45, sizeof i->detail);
	i->detail[sizeof i->detail - 1u] = '\0';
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

// Frame 7C, and its kind back (BT01_RF_T_NONE: not one, or garbled)
static inline uint16_t bt01_rf_talk_frame(uint8_t kind, uint8_t *out)
{
	out[0] = BT01_RF_TALK;
	out[1] = BT01_RF_VERSION;
	out[2] = kind;
	out[3] = 0;
	out[4] = (uint8_t)(out[0] + out[1] + out[2]);
	return BT01_RF_TALK_LEN;
}

static inline uint8_t bt01_rf_talk_parse(const uint8_t *f, uint16_t n)
{
	if (n != BT01_RF_TALK_LEN || f[0] != BT01_RF_TALK || f[1] != BT01_RF_VERSION || f[2] > BT01_RF_T_DENY ||
	    f[4] != (uint8_t)(f[0] + f[1] + f[2] + f[3])) {
		return BT01_RF_T_NONE;
	}
	return f[2];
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

// --- The radio's side of the link (bt_spkmic_bt01.c): the mic's requests, one at a time for the core ---

// What the mic asked the core to do (bt01_rf_link_t.want, hal_bt_t.mic_rf_take): a key function KEYFN_* (0x100 a long
// press); BT01_RF_W_GO | kind, arg the value (72); BT01_RF_W_ZONES, arg the first zone (73); BT01_RF_W_SET | the
// setting's id, arg its value (18 bits, signed), row (7), group (5), op (2) (77); BT01_RF_W_PAGE | the page, arg the
// op, index and arg (79). 0 none
#define BT01_RF_W_GO		0x200u
#define BT01_RF_W_ZONES		0x400u
#define BT01_RF_W_SET		0x800u
#define BT01_RF_W_PAGE		0x900u

typedef struct {
	bool rf;		// the mic said RadioFoundry's hello: it takes the frames
	int8_t vol;		// its own volume (7B), -1 not said: the radio's knobs; band A's in a dual watch
	int8_t vol_b;		// band B's in a dual watch (7B), -1: as band A's
	uint16_t want;		// what it asked, BT01_RF_W_*, 0 none: the core takes it
	uint32_t arg;
} bt01_rf_link_t;

static inline void bt01_rf_reset(bt01_rf_link_t *l)
{
	l->rf = false;
	l->vol = -1;
	l->vol_b = -1;
	l->want = 0;
}

static inline uint32_t bt01_rf_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

#define BT01_RF_REQ_LEN		23u	// the mic's requests' length, as its stock ones

// One request from the mic (its first kept bytes of len): true when it is one of RadioFoundry's, with its answer's two
// arguments (03 id a1 a2): the hello's 'R' and version, else 1 busy (the core hasn't taken the last yet) or 0
static inline bool bt01_rf_request(bt01_rf_link_t *l, const uint8_t *rq, uint16_t kept, uint16_t len, uint8_t *a1,
				   uint8_t *a2)
{
	*a1 = 0;
	*a2 = 0;
	if (len != BT01_RF_REQ_LEN || kept < 9u) {
		return false;
	}
	uint8_t id = rq[0];
	if (id == BT01_RF_HELLO) {
		if (rq[1] != 'R' || rq[2] != 'F') {
			return false;
		}
		bt01_rf_reset(l);
		l->rf = true;	// a new link: the knobs until it says its volume (an older mic never does)
		*a1 = 'R';
		*a2 = BT01_RF_VERSION;
		return true;
	}
	if (!l->rf || (id != BT01_RF_FN && id != BT01_RF_GO && id != BT01_RF_ZONES && id != BT01_RF_SET &&
		       id != BT01_RF_PAGE && id != BT01_RF_VOL)) {
		return false;
	}
	if (id == BT01_RF_VOL) {
		l->vol = (int8_t)(rq[1] > BT01_RF_VOL_MAX ? BT01_RF_VOL_MAX : rq[1]);
		l->vol_b = rq[2] == 0u ? -1 : (int8_t)(rq[2] - 1u > BT01_RF_VOL_MAX ? BT01_RF_VOL_MAX : rq[2] - 1u);
		return true;
	}
	if (l->want != 0u) {
		*a1 = 1;	// busy: the mic asks again
		return true;
	}
	switch (id) {
	case BT01_RF_FN:
		if (rq[1] != 0u) {
			l->want = (uint16_t)(rq[1] | (rq[2] != 0u ? 0x100u : 0u));
		}
		break;
	case BT01_RF_GO:
		if (rq[1] <= BT01_RF_GO_HZ) {
			l->arg = bt01_rf_u32(rq + 2);
			l->want = (uint16_t)(BT01_RF_W_GO | rq[1]);
		}
		break;
	case BT01_RF_ZONES:
		l->arg = (uint32_t)rq[1] | (uint32_t)rq[2] << 8;
		l->want = BT01_RF_W_ZONES;
		break;
	case BT01_RF_SET:
		if (rq[1] <= BT01_RF_S_STEP) {
			l->arg = (bt01_rf_u32(rq + 5) & 0x3FFFFu) | (uint32_t)(rq[3] & 0x7Fu) << 18 |
				 (uint32_t)(rq[2] & 0x1Fu) << 25 | (uint32_t)rq[1] << 30;
			l->want = (uint16_t)(BT01_RF_W_SET | rq[4]);
		}
		break;
	default:	// BT01_RF_PAGE
		if (rq[1] != 0u) {
			l->arg = bt01_rf_u32(rq + 2);
			l->want = (uint16_t)(BT01_RF_W_PAGE | rq[1]);
		}
		break;
	}
	return true;
}

#endif
