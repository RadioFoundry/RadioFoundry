// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// NXDN conventional channels in the codeplug (nxdn_codeplug.h, docs/spec/nxdn-codeplug.md)
#include <string.h>
#include "config.h"
#include "nxdn/nxdn_codeplug.h"
#include "nxdn/nxdn.h"
#include "codeplug/codeplug_kv.h"
#include "codeplug/codeplug_tag.h"
#include "codeplug/codeplug_records.h"

#if CONFIG_NXDN

void nxdn_conv_decode(const uint8_t *b, int len, nxdn_conv_t *out)
{
	uint8_t f = len >= 1 ? b[0] : 0u;
	uint8_t rx = len >= 2 ? b[1] : 0u;
	uint8_t tx = len >= 3 ? b[2] : 0u;

	out->squelch = (f & 0x03u) == NXDN_SQUELCH_SELECTIVE ? NXDN_SQUELCH_SELECTIVE : NXDN_SQUELCH_RAN;
	out->rate9600 = (f & NXDN_CP_4800) == 0;
	if (rx > NXDN_CP_RAN_MAX)
		rx = 0;			// every RAN
	out->rx_ran = rx;
	// A TX RAN field: its value when set, else the RX RAN (RAN 1 when that is every RAN); bit 6 set is no value
	if ((tx & 0xC0u) == NXDN_CP_TX_RAN_SET)
		out->tx_ran = (uint8_t)(tx & NXDN_CP_RAN_MAX);
	else
		out->tx_ran = rx != 0 ? rx : (uint8_t)NXDN_CP_TX_RAN_DEFAULT;
	out->tx_cipher = len >= 4 ? b[3] : NXDN_CIPHER_NONE;
	out->tx_key_id = len >= 5 ? b[4] : NXDN_KEY_IDS;
}

uint8_t nxdn_conv_encode(const nxdn_conv_t *c, uint8_t out[NXDN_CP_CONV_KEY_LEN])
{
	uint8_t rx = c->rx_ran <= NXDN_CP_RAN_MAX ? c->rx_ran : 0u;
	uint8_t tx_dflt = rx != 0 ? rx : (uint8_t)NXDN_CP_TX_RAN_DEFAULT;

	out[0] = (uint8_t)((c->squelch == NXDN_SQUELCH_SELECTIVE ? NXDN_SQUELCH_SELECTIVE : NXDN_SQUELCH_RAN) |
			   (c->rate9600 ? 0u : NXDN_CP_4800));
	out[1] = rx;
	out[2] = c->tx_ran == tx_dflt ? 0u : (uint8_t)(NXDN_CP_TX_RAN_SET | (c->tx_ran & NXDN_CP_RAN_MAX));
	if (c->tx_cipher == NXDN_CIPHER_NONE)
		return NXDN_CP_CONV_LEN;
	out[3] = c->tx_cipher;
	out[4] = c->tx_key_id;
	return NXDN_CP_CONV_KEY_LEN;
}

static bool unit_ok(uint32_t id)
{
	return id >= 1u && id <= NXDN_CP_UNIT_MAX;
}

uint16_t nxdn_unit_id_decode(const uint8_t *b, int len, uint32_t dmr_id)
{
	uint32_t id = len >= 2 ? (uint32_t)(b[0] | (b[1] << 8)) : 0u;

	if (unit_ok(id))
		return (uint16_t)id;
	return unit_ok(dmr_id) ? (uint16_t)dmr_id : 1u;
}

// Our unit ID: the channel's (the record's own ID), else the radio-wide NXDN one, else the DMR ID, else 1
static uint16_t unit_id(const channel_t *ch)
{
	uint8_t b[8];

	if (unit_ok(ch->dmr_id))
		return (uint16_t)ch->dmr_id;
	return nxdn_unit_id_decode(b, codeplug_mode_settings(CODEPLUG_KIND_NXDN, b, sizeof b), codeplug_dmr_id());
}

// The talk target from the record's contact (2): a group, a unit, all call; none or an ID out of range = group 1
static void talk_target(const channel_t *ch, uint16_t *target, bool *unit)
{
	contact_t c;
#if CONFIG_DMR
	uint16_t idx = codeplug_channel_talk_contact(ch);	// the contact, else the RX group list's first group
#else
	uint16_t idx = ch->contact;
#endif

	*target = NXDN_CP_GROUP_DEFAULT;
	*unit = false;
	if (idx == 0u || !codeplug_contact(idx, &c))
		return;
	if (c.type == CONTACT_ALL_CALL) {
		*target = NXDN_CP_ID_ALL;
	} else if (c.type == CONTACT_PRIVATE) {
		if (unit_ok(c.id)) {
			*target = (uint16_t)c.id;
			*unit = true;
		}
	} else if (c.id >= 1u && c.id <= 0xFFFFu) {
		*target = (uint16_t)c.id;
	}
}

bool nxdn_conv_load(uint16_t number, const channel_t *ch, nxdn_conv_cfg_t *out)
{
	uint8_t b[NXDN_CP_CONV_LEN + 8u + CODEPLUG_TAG_HEAD_MAX];
	const int cap = (int)(sizeof b - CODEPLUG_TAG_HEAD_MAX);
	int len;

	if (ch->kind != CODEPLUG_KIND_NXDN)
		return false;
	len = codeplug_tag_params(number, ch, b, (uint16_t)cap);
	if (len < 0)
		return false;
	nxdn_conv_decode(b, len < cap ? len : cap, &out->conv);
	out->unit_id = unit_id(ch);
	talk_target(ch, &out->target, &out->target_unit);
	return true;
}

bool nxdn_system_load(uint8_t system, uint16_t *own_id)
{
	codeplug_system_t s;
	uint8_t header[CODEPLUG_SYS_HDR];

	*own_id = 0;
	if (codeplug_system(system, &s, header, 0) < 0 || s.type != CODEPLUG_SYSTYPE_NXDN)
		return false;
	if (unit_ok(s.own_id))
		*own_id = (uint16_t)s.own_id;
	return (s.flags & CODEPLUG_SYS_TX) != 0;
}

#if CONFIG_NXDN_SCRAMBLER || CONFIG_NXDN_AES
static bool system_key_bytes(uint8_t system, uint8_t cipher, uint8_t id, uint8_t *key, uint16_t size)
{
	codeplug_system_t s;
	uint8_t header[CODEPLUG_SYS_HDR];

	return id < NXDN_KEY_IDS && codeplug_system(system, &s, header, 0) >= 0 &&
		s.type == CODEPLUG_SYSTYPE_NXDN && codeplug_traffic_key(system, cipher, id, key, size) == size;
}
#endif

#if CONFIG_NXDN_SCRAMBLER
uint16_t nxdn_system_key(uint8_t system, uint8_t cipher, uint8_t id)
{
	uint8_t key[2];

	if (cipher != NXDN_CIPHER_SCRAMBLE || !system_key_bytes(system, cipher, id, key, sizeof key))
		return 0;
	uint16_t seed = (uint16_t)(key[0] | (key[1] << 8));
	return seed <= NXDN_SCRAMBLE_KEY_MAX ? seed : 0;
}
#endif

#if CONFIG_NXDN_AES
// Whether traffic record header h of len bytes is an NXDN system's AES key
static bool aes_record(const uint8_t *h, int len)
{
	codeplug_system_t s;
	uint8_t header[CODEPLUG_SYS_HDR];

	return len == (int)(CODEPLUG_TRAFFIC_HDR + AES256_KEY_BYTES) && h[1] == NXDN_CIPHER_AES && h[3] == 0 &&
	       h[2] < NXDN_KEY_IDS && h[0] != CODEPLUG_SYSTEM_NONE && codeplug_system(h[0], &s, header, 0) >= 0 &&
	       s.type == CODEPLUG_SYSTYPE_NXDN;
}

bool nxdn_aes_key_next(uint8_t *system, uint8_t *id)
{
	uint32_t cur = *system == CODEPLUG_SYSTEM_NONE ? 0u : (uint32_t)*system * NXDN_KEY_IDS + *id + 1u, best = UINT32_MAX;
	codeplug_kv_cursor_t c;
	uint8_t h[CODEPLUG_TRAFFIC_HDR];
	uint16_t k;
	int len;

	codeplug_kv_begin(&c, CODEPLUG_KEY_TRAFFIC, (uint16_t)(CODEPLUG_KEY_TRAFFIC + 0x3FFu));
	while ((len = codeplug_kv_next(&c, &k, h, sizeof h)) >= 0) {
		uint32_t rank = (uint32_t)h[0] * NXDN_KEY_IDS + h[2] + 1u;
		if (rank > cur && rank < best && aes_record(h, len))
			best = rank;
	}
	if (best == UINT32_MAX)
		return false;
	*system = (uint8_t)((best - 1u) / NXDN_KEY_IDS);
	*id = (uint8_t)((best - 1u) % NXDN_KEY_IDS);
	return true;
}

uint8_t nxdn_aes_key_count(void)
{
	uint8_t system = CODEPLUG_SYSTEM_NONE, id = 0, n = 0;

	while (n < 255u && nxdn_aes_key_next(&system, &id))
		n++;
	return n;
}

bool nxdn_system_aes_key(uint8_t system, uint8_t id, uint8_t key[AES256_KEY_BYTES])
{
	return system_key_bytes(system, NXDN_CIPHER_AES, id, key, AES256_KEY_BYTES);
}
#endif

bool nxdn_conv_save(uint16_t number, const channel_t *ch, const nxdn_conv_t *conv)
{
	channel_t c = *ch;
	uint8_t blk[NXDN_CP_CONV_KEY_LEN], n;
	// A channel of the kind already keeps the system it names; an encrypted one names its key's (ch->system)
	uint8_t system = ch->kind == CODEPLUG_KIND_NXDN || conv->tx_cipher != NXDN_CIPHER_NONE ? ch->system :
			 CODEPLUG_SYSTEM_NONE;
	codeplug_tag_t t = { .kind = CODEPLUG_KIND_NXDN, .system = system, .flags = ch->rx_only ? 0u : CODEPLUG_TAG_TX };
	codeplug_tag_t old;

	// The safe stand-in: DMR, receive only (the tag carries transmit allowed). Under a tag that says the base record
	// is a channel of its own, codeplug_set_channel keeps that channel's mode instead
	c.kind = CODEPLUG_KIND_NXDN;
	c.system = system;
	c.mode = RADIO_MODE_DMR;
	c.rx_only = true;
	n = nxdn_conv_encode(conv, blk);
	// conv is the whole truth for the cipher: a clear block over a stored tag with a cipher clears it, never leaves
	// the stored one in force
	if (n < NXDN_CP_CONV_KEY_LEN && codeplug_tag_read(number, &old) && old.kind == CODEPLUG_KIND_NXDN &&
	    old.len > codeplug_tag_params_at(&old) + NXDN_CP_CONV_LEN) {
		blk[3] = NXDN_CIPHER_NONE;
		blk[4] = 0;
		n = NXDN_CP_CONV_KEY_LEN;
	}
	// A tag of the kind that followed the record keeps its fallback, its other flags and what it stores after this
	// block (an editor's or a later firmware's); else a new one
	return codeplug_set_channel(number, &c) && (codeplug_tag_rewrite(number, c.name, &t, blk, n) ||
						     codeplug_tag_write(number, c.name, &t, blk, n));
}

#endif	// CONFIG_NXDN
