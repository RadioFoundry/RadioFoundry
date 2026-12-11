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
} bt01_rf_info_t;

// Its frame: 70 ver flags rssi mv(2) caller_id(4) badge(8) caller(24) rx_band dual 00... sum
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

#endif
