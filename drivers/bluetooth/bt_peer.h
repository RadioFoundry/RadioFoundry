// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The devices in the module's lines (docs/spec/bluetooth.md 3): addresses as 12 hex digits, the class a scan reports
// and the profile or name a link reports, and what kind of device each makes. Pure, for the command sets and the host tests.
//
// A kind is a row of bt_kinds: how it links and what it carries. A new kind is a row there (and its name in the
// UI), the module's lines stay the same
#ifndef BT_PEER_H
#define BT_PEER_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "hal_bt.h"

typedef hal_bt_peer_t bt_peer_t;

typedef struct {
	bool le;		// links over Low Energy: found and linked by the module itself (AT+LESCAN), its own disconnect
	bool audio_in;		// a microphone the radio transmits from (hands-free)
	bool audio_out;		// plays the received audio
	bool data;		// links a serial data link (tunnels)
	uint8_t sends;		// what a classic tunnel payload from it may ask for (HAL_BT_USE_*): bt_classic_uses
} bt_kind_t;

// A headset's class may be a speaker mic found by a search: taken to send PTT and keys, never host link bytes
#define BT_SENDS_KEYS	((uint8_t)(HAL_BT_USE_ALL & ~HAL_BT_USE_HOST))

static const bt_kind_t bt_kinds[HAL_BT_KIND_COUNT] = {
	[HAL_BT_KIND_OTHER] = { false, false, false, false, HAL_BT_USE_ALL },	// unknown: never takes the speaker or the mic (bt_kind_can)
	[HAL_BT_KIND_PTT] = { true, false, false, false, 0 },
	[HAL_BT_KIND_HEADSET] = { false, true, true, false, BT_SENDS_KEYS },
	[HAL_BT_KIND_CAR] = { false, true, true, false, 0 },
	[HAL_BT_KIND_HEADPHONES] = { false, false, true, false, 0 },
	[HAL_BT_KIND_MIC] = { false, true, true, true, HAL_BT_USE_ALL },
	[HAL_BT_KIND_PHONE] = { false, false, false, true, HAL_BT_USE_ALL },
};

// A classic link whose device may send the hands-free button: audio, or a kind not known yet. A data-only link (an
// app's) never does
static inline bool bt_kind_hf(uint8_t k)
{
	const bt_kind_t *t = &bt_kinds[k < HAL_BT_KIND_COUNT ? k : 0u];
	return !t->le && (t->audio_in || t->audio_out || k == HAL_BT_KIND_OTHER);
}

static inline int bt_hex(char c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

// 12 hex digits at s into addr; false when they aren't
static inline bool bt_addr(const char *s, uint8_t addr[6])
{
	for (unsigned i = 0; i < 6u; i++) {
		int h = bt_hex(s[2u * i]), l = bt_hex(s[2u * i + 1u]);
		if (h < 0 || l < 0) {
			return false;
		}
		addr[i] = (uint8_t)(h << 4 | l);
	}
	return true;
}

static inline void bt_addr_text(const uint8_t addr[6], char out[13])
{
	static const char hex[] = "0123456789ABCDEF";
	for (unsigned i = 0; i < 6u; i++) {
		out[2u * i] = hex[addr[i] >> 4];
		out[2u * i + 1u] = hex[addr[i] & 15u];
	}
	out[12] = '\0';
}

static inline bool bt_addr_zero(const uint8_t addr[6])
{
	return (addr[0] | addr[1] | addr[2] | addr[3] | addr[4] | addr[5]) == 0;
}

// The kind from a class of device (the Bluetooth assigned numbers): major class in bits 8-12, minor in bits 2-7
static inline uint8_t bt_kind_of_class(uint32_t cod)
{
	uint8_t major = (uint8_t)((cod >> 8) & 0x1Fu), minor = (uint8_t)((cod >> 2) & 0x3Fu);
	if (major == 0x01u || major == 0x02u) {
		return HAL_BT_KIND_PHONE;	// a computer or a phone
	}
	if (major != 0x04u) {
		return HAL_BT_KIND_OTHER;
	}
	switch (minor) {
	case 0x01: case 0x02: return HAL_BT_KIND_HEADSET;	// wearable headset, hands-free
	case 0x04: return HAL_BT_KIND_MIC;
	case 0x05: case 0x06: return HAL_BT_KIND_HEADPHONES;	// loudspeaker, headphones
	case 0x08: return HAL_BT_KIND_CAR;
	default: return HAL_BT_KIND_HEADSET;
	}
}

// The kind from the profile or name a link names: "PTT..." a PTT button, "HOST..." or "SPP" a serial data link;
// anything else a hands-free device whose kind the scan or the paired list knows better (HAL_BT_KIND_OTHER here)
static inline uint8_t bt_kind_of_link(const char *s)
{
	if (strncmp(s, "PTT", 3) == 0) {
		return HAL_BT_KIND_PTT;
	}
	if (strncmp(s, "HOST", 4) == 0 || strncmp(s, "SPP", 3) == 0) {
		return HAL_BT_KIND_PHONE;
	}
	return HAL_BT_KIND_OTHER;
}

// A profile word a link reports in place of a name: PTT..., HOST..., SPP, and the hands-free roles AG and HF
static inline bool bt_is_profile(const char *s)
{
	return strncmp(s, "PTT", 3) == 0 || strncmp(s, "HOST", 4) == 0 || strcmp(s, "SPP") == 0 ||
	       strcmp(s, "AG") == 0 || strcmp(s, "HF") == 0;
}

// The device of addr in list (n entries), -1 none
static inline int bt_peer_find(const bt_peer_t *list, uint8_t n, const uint8_t addr[6])
{
	for (uint8_t i = 0; i < n; i++) {
		if (memcmp(list[i].addr, addr, 6) == 0) {
			return i;
		}
	}
	return -1;
}

// A name field: quotes and a CR at its end dropped, at most HAL_BT_NAME_MAX bytes
static inline void bt_name(char *dst, const char *s)
{
	if (*s == '"') {
		s++;
	}
	size_t n = 0;
	while (s[n] != '\0' && s[n] != '"' && s[n] != '\r' && n < HAL_BT_NAME_MAX) {
		n++;
	}
	memcpy(dst, s, n);
	dst[n] = '\0';
}

#endif
