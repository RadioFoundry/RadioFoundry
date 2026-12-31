// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The NXDN over-the-air alias (docs/spec/nxdn.md): a Kenwood proprietary message (PROP_FORM, MFID 0x68) whose
// fragments ride the traffic channel's SACCH superframe and FACCH1. Reassembled it is 14 bytes of alias, zero
// padded, and a 16-bit checksum (the alias bytes added up, big-endian). The bytes are raw: ASCII as itself, and
// a double-byte encoding such as Big5 where a system uses one; here Big5 is turned into UTF-8 for display, and a
// character the glyph table does not carry shows as '?'.

#include "nxdn.h"

#include <string.h>

static uint16_t big5_cp(uint16_t code)
{
	uint16_t lo = 0, hi = nxdn_big5_count;

	while (lo < hi) {
		uint16_t mid = (uint16_t)((lo + hi) / 2);

		if (nxdn_big5_table[mid].big5 < code)
			lo = (uint16_t)(mid + 1);
		else if (nxdn_big5_table[mid].big5 > code)
			hi = mid;
		else
			return nxdn_big5_table[mid].cp;
	}
	return 0;
}

// The alias bytes as UTF-8 in out (NXDN_ALIAS_BYTES): ASCII through, a Big5 pair through the table, anything
// else '?'. Trailing zero padding ends it
static void alias_text(const uint8_t *raw, char *out)
{
	uint8_t n = 0;

	for (uint8_t i = 0; i < NXDN_ALIAS_RAW && raw[i] != 0;) {
		uint8_t b = raw[i];

		if (b < 0x80) {
			if (n + 1 < NXDN_ALIAS_BYTES)
				out[n++] = b >= 0x20 ? (char)b : '?';
			i++;
			continue;
		}
		uint16_t cp = 0;

		if (i + 1 < NXDN_ALIAS_RAW && raw[i + 1] != 0)
			cp = big5_cp((uint16_t)(b << 8 | raw[i + 1]));
		if (cp != 0) {
			if (n + 3 < NXDN_ALIAS_BYTES) {
				out[n++] = (char)(0xE0 | cp >> 12);
				out[n++] = (char)(0x80 | (cp >> 6 & 0x3F));
				out[n++] = (char)(0x80 | (cp & 0x3F));
			}
			i = (uint8_t)(i + 2);
		} else {
			if (n + 1 < NXDN_ALIAS_BYTES)
				out[n++] = '?';
			i++;
		}
	}
	out[n] = '\0';
}

bool nxdn_alias_rx(nxdn_alias_rx_t *a, const uint8_t *msg, char *out)
{
	// PROP_FORM: type, MFID, 0x82, the fragment count, index/size, then 4 bytes of the alias
	if (nxdn_msg_type(msg) != NXDN_MSG_PROP_FORM || msg[1] != NXDN_MFID_KENWOOD || msg[2] != 0x82)
		return false;
	uint8_t count = msg[3], index = (uint8_t)(msg[4] >> 4), size = (uint8_t)(msg[4] & 0x0F);

	if (count < 1 || count > NXDN_ALIAS_FRAGS || index < 1 || index > count || size != 4)
		return false;
	if (a->count != count) {
		memset(a, 0, sizeof *a);
		a->count = count;
	}
	memcpy(&a->raw[(index - 1) * 4], &msg[5], 4);
	a->have |= (uint8_t)(1u << (index - 1));
	if (a->have != (uint8_t)((1u << count) - 1))
		return false;
	uint16_t sum = 0;

	for (uint8_t i = 0; i < NXDN_ALIAS_RAW; i++)
		sum = (uint16_t)(sum + a->raw[i]);
	if (sum != (uint16_t)(a->raw[NXDN_ALIAS_RAW] << 8 | a->raw[NXDN_ALIAS_RAW + 1]))
		return false;
	alias_text(a->raw, out);
	return out[0] != '\0';
}
