// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The codeplug settings area (docs/spec/codeplug-settings.md): keyed values in one sector of the open-firmware EEPROM
// image, for settings the open-firmware layout has no field for. Every call takes storage_lock, so any task may call
#ifndef RFOUNDRY_CODEPLUG_KV_H
#define RFOUNDRY_CODEPLUG_KV_H

#include <stdint.h>
#include <stdbool.h>
#include "codeplug/codeplug.h"	// CODEPLUG_DMR_ID_MAX

#define CODEPLUG_KV_ADDR	0xE000u		// in the EEPROM image: one STORAGE_SECTOR
#define CODEPLUG_KV_MAGIC	0x564B4652u	// bytes 52 46 4B 56, "RFKV"
#define CODEPLUG_KV_VERSION	1u
#define CODEPLUG_KV_HDR		16u		// the header length this version writes

// Keys (docs/spec/codeplug-settings.md 3): a key's meaning never changes, a new meaning gets a new key
#define CODEPLUG_KEY_ARS_SERVER	0x0001u		// u32: the ARS presence server's DMR ID, 0 = ARS off
#define CODEPLUG_KEY_IP_GATEWAY	0x0002u		// u32: the off-net IP gateway radio's DMR ID, 0 = none
#define CODEPLUG_KEY_CALL_END_TONE	0x0003u	// bool: the tone when a DMR call heard ends
#define CODEPLUG_KEY_TOT_WARN_TONE	0x0004u	// bool: the tone before the TX time-out
#define CODEPLUG_KEY_BATTERY_TONE	0x0005u	// bool: the low and critical battery tones
#define CODEPLUG_KEY_TX_DENY_TONE	0x0006u	// bool: the tone when PTT is refused or a transmission cut
// Tier III systems' own records, key = base + system (docs/spec/dmr-trunking-codeplug.md 5)
#define CODEPLUG_KEY_T3_POLL	0x0800u		// the short data poll setting and reply, 0x0800-0x08FF
#define CODEPLUG_KEY_T3_SUPL	0x0900u		// the supplementary user data the radio offers, 0x0900-0x09FF
#define CODEPLUG_KEY_SIG_BEGIN	0x0007u		// record: the signaling tone of a transmission's start (radio/sigtone.h SIG_REC_LEN)
#define CODEPLUG_KEY_SIG_END	0x0008u		// record: ... of its end
#define CODEPLUG_KEY_SIG_IDLE	0x0009u		// record: ... of a reception's end
#define CODEPLUG_KEY_APRS_DMR_DST	0x0011u	// u32: the DMR ID position reports go to (core/aprs)
#define CODEPLUG_KEY_CALLSIGN_ID	0x0012u	// bool: our callsign after data on a conventional DMR channel

// Key families (record lists): record n is base + n (docs/spec/channel-modes.md 3). Every range is reserved whole,
// so a later mode never renumbers
#define CODEPLUG_KEY_SYSTEM	0x0100u		// system records (0x0100-0x01FF)
#define CODEPLUG_KEY_SYS_CHAN	0x0200u		// system entries: sites, channels, plan rows (0x0200-0x02FF)
#define CODEPLUG_KEY_SYS_KEY	0x0300u		// a system's own secret, key = 0x0300 + system (0x0300-0x03FF)
#define CODEPLUG_KEY_CH_TAG	0x0400u		// channel tags, 0x0400 + channel - 1 (0x0400-0x07FF)
#define CODEPLUG_KEY_MODE_SET	0x0A00u		// a kind's radio-wide record, key = 0x0A00 + kind (0x0A00-0x0AFF)
#define CODEPLUG_KEY_TARGET	0x1000u		// call targets the contact record can't hold (0x1000-0x17FF)
#define CODEPLUG_KEY_TLIST	0x1800u		// receive lists of call targets (0x1800-0x18FF)
#define CODEPLUG_KEY_TRAFFIC	0x1900u		// traffic keys, each a system's (0x1900-0x1CFF)
#define CODEPLUG_KEY_ZONE_TAG	0x1D00u		// reserved: per-zone mode records, 0x1D00 + zone (0x1D00-0x1DFF)
#define CODEPLUG_KEY_BT_PEER	0x1E00u		// the Bluetooth paired list, 0x1E00 + slot (0x1E00-0x1E0F; core/bt)

// How a key's value is encoded (docs/spec/codeplug-settings.md 3.1): the encoding, never a width. A type is never
// redefined, only grown by appending bytes
enum {
	CODEPLUG_T_UINT,	// little endian, 1-8 bytes, a shorter value zero-extends
	CODEPLUG_T_INT,		// the same, sign-extending from the stored length
	CODEPLUG_T_BOOL,
	CODEPLUG_T_ENUM,	// a small uint, values only appended
	CODEPLUG_T_ID,		// a uint DMR ID, above CODEPLUG_DMR_ID_MAX reads as absent
	CODEPLUG_T_STRING,	// the bytes of the value, no terminator
	CODEPLUG_T_RECORD,	// fixed fields in order, grown by appending: settings that are only valid together
	CODEPLUG_T_LIST,	// a key family: one key per record (3)
};

typedef enum {
	CODEPLUG_KV_EMPTY,	// no area (erased, or no flash map): no key is present
	CODEPLUG_KV_VALID,
	CODEPLUG_KV_BAD,	// something there that isn't a valid area (version 0 too): read as empty, a write starts a new one
	CODEPLUG_KV_NEWER,	// our magic with a later version: read as empty and never written
} codeplug_kv_state_t;

// The value's length (at most max bytes are copied to buf), or -1 when the key is absent or the area isn't valid. Each
// call checks the whole area: to read several keys, walk them with codeplug_kv_next
int codeplug_kv_get(uint16_t key, void *buf, uint16_t max);
// A value that is a DMR ID: false when absent, empty, not a scalar or above CODEPLUG_DMR_ID_MAX (as if absent)
bool codeplug_kv_get_id(uint16_t key, uint32_t *id);

// A scalar's widest value (docs/spec/codeplug-settings.md 3.1); a reader gives codeplug_kv_next a buffer of this size
#define CODEPLUG_KV_SCALAR	8

// A uint from a value already read: v holds its first min(n, CODEPLUG_KV_SCALAR) bytes, n its length (from
// codeplug_kv_next). A shorter value zero-extends. False, as if the key were absent, for a value this reader can't
// hold: empty, longer than a scalar or past 32 bits
static inline bool codeplug_kv_uint(const uint8_t *v, int n, uint32_t *x)
{
	uint32_t u = 0;
	if (n < 1 || n > CODEPLUG_KV_SCALAR) {
		return false;
	}
	for (int i = 0; i < n; i++) {
		if (i < 4) {
			u |= (uint32_t)v[i] << (8 * i);
		} else if (v[i] != 0) {
			return false;
		}
	}
	*x = u;
	return true;
}

// The same for an int: a shorter value sign-extends from its stored length
static inline bool codeplug_kv_int(const uint8_t *v, int n, int32_t *x)
{
	if (n < 1 || n > CODEPLUG_KV_SCALAR) {
		return false;
	}
	uint8_t fill = (v[n - 1] & 0x80u) != 0 ? 0xFFu : 0u;
	uint32_t u = 0;
	for (int i = 0; i < 4; i++) {
		u |= (uint32_t)(i < n ? v[i] : fill) << (8 * i);
	}
	for (int i = 4; i < n; i++) {
		if (v[i] != fill) {
			return false;
		}
	}
	if (n > 4 && ((u >> 31) != 0) != (fill != 0)) {
		return false;	// past 32 bits
	}
	*x = (int32_t)u;
	return true;
}

// The same for a DMR ID: above CODEPLUG_DMR_ID_MAX reads as absent too
static inline bool codeplug_kv_id(const uint8_t *v, int n, uint32_t *id)
{
	uint32_t x;
	if (!codeplug_kv_uint(v, n, &x) || x > CODEPLUG_DMR_ID_MAX) {
		return false;
	}
	*id = x;
	return true;
}

// A walk over the entries with keys lo..hi, in the area's order, a later entry of a key skipped (the first counts). The
// area is checked whole once, at the first codeplug_kv_next; each later call reads only its header again, and the walk
// ends if the area changed under it. On the caller's stack, set up by codeplug_kv_begin
typedef struct {
	uint32_t crc;		// the header as checked: data CRC, data length, header length (0 until checked)
	uint16_t len;
	uint8_t hdr;
	uint8_t done;
	uint16_t at;		// the next entry, from the data's start
	uint16_t first;		// the first entry in range (CODEPLUG_KV_NONE: none yet), where a duplicate check starts
	uint16_t lo, hi;
	uint16_t seen_lo, seen_hi;	// the lowest and highest key met in range: one outside them needs no duplicate check
} codeplug_kv_cursor_t;
#define CODEPLUG_KV_NONE	0xFFFFu
void codeplug_kv_begin(codeplug_kv_cursor_t *c, uint16_t lo, uint16_t hi);
// The next entry in range: its key in *key, its value's length (at most max bytes copied to buf); -1 at the end, when
// the area isn't valid or changed since the walk began. max 0 (buf may be NULL) walks the keys only
int codeplug_kv_next(codeplug_kv_cursor_t *c, uint16_t *key, void *buf, uint16_t max);

// One change of a batch (codeplug_kv_write): set key to len bytes at value, or with len CODEPLUG_KV_REMOVE remove it.
// len | CODEPLUG_KV_HEAD sets the first len bytes and keeps what the stored value has after them: a record's fields
// from a writer that knows fewer than the value holds (docs/spec/codeplug-settings.md 4). A scalar is set whole
#define CODEPLUG_KV_REMOVE	0xFFFFu		// longer than any value can be
#define CODEPLUG_KV_HEAD	0x8000u		// a flag in len; a value is at most a sector
typedef struct {
	uint16_t key;
	uint16_t len;
	const void *value;
} codeplug_kv_op_t;
// Apply n sets and removes in order, then write the area in one journaled sector rewrite (through the shared sector
// buffer) and bump codeplug_kv_serial(). All or nothing: false, and nothing written, if any op doesn't fit, names key 0 or
// 0xFFFF, while a CPS session holds the buffer, when the storage region isn't ours or the area is CODEPLUG_KV_NEWER.
// A batch that changes nothing (a key set to the value it has, an absent key removed) is true with no write
bool codeplug_kv_write(const codeplug_kv_op_t *ops, uint8_t n);
bool codeplug_kv_set(uint16_t key, const void *value, uint16_t len);
bool codeplug_kv_set_u32(uint16_t key, uint32_t value);
bool codeplug_kv_remove(uint16_t key);
// The state of an area held whole in RAM (a STORAGE_SECTOR), as a reader would find it in flash. No lock
codeplug_kv_state_t codeplug_kv_check(const uint8_t *sector);
// A raw write of sector (STORAGE_SECTOR bytes) at flash address addr, for every path that commits the EEPROM image's
// sectors (CPS shim, fast CPS, TFTP): the sector is written through the journal unless codeplug_kv_keep says the
// radio's stays, which counts as written. False only when the write failed
bool codeplug_kv_commit(uint32_t addr, const uint8_t *sector);
// Whether a raw write of sector (STORAGE_SECTOR bytes) at flash address addr must leave the radio's sector as it is
// (docs/spec/codeplug-settings.md 6): addr is the area's sector and the radio's area is CODEPLUG_KV_NEWER, or
// CODEPLUG_KV_VALID while sector isn't, so a file without the area never erases the radio's keys
bool codeplug_kv_keep(uint32_t addr, const uint8_t *sector);
// Moves on whenever the keys may read differently: a write through codeplug_kv_write, and every change of
// codeplug_serial() (a raw write of the sector by a CPS or TFTP commit, another firmware's codeplug found, accepted or
// replaced). The one thing an owner of keyed settings watches. A key written moves only this, so the radio core
// takes the new values without the whole codeplug's reload
uint8_t codeplug_kv_serial(void);
#if CONFIG_DMR_TRUNK
// Moves only when a key may read differently: a key written, or the codeplug loaded again. Unlike codeplug_kv_serial(),
// not when a record outside the keys is edited (a contact or channel saved)
uint8_t codeplug_kv_area_serial(void);
#endif

// For the debug link: the area's state, its data length and how many entries it holds (0 unless valid)
codeplug_kv_state_t codeplug_kv_info(uint16_t *length, uint16_t *entries);

// Whether a write loses nothing: the area is valid, or its whole sector is erased. For a write nobody asked for:
// codeplug_kv_write starts a new area over anything else but a later version's
bool codeplug_kv_free(void);

#endif
