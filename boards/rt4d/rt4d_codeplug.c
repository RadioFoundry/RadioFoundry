// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D stock codeplug reader (docs/spec/rt4d-codeplug.md). The decode is pure so the host test can exercise it.
#include "rt4d_codeplug.h"

#include <string.h>

#include "dmr_rt4d.h"

#if !defined(RT4D_HOST_TEST)
#include "board.h"
#endif

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t le16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

bool rt4d_stock_decode(const uint8_t rec[RT4D_STOCK_RECORD], rt4d_stock_channel_t *out)
{
	if (rec == NULL || out == NULL) {
		return false;
	}
	// Blank: all 0xFF, or the zeroed slot an empty write leaves.
	bool all_ff = true, all_00 = true;
	for (uint8_t i = 0; i < 16u; i++) {
		all_ff = all_ff && rec[i] == 0xFFu;
		all_00 = all_00 && rec[i] == 0x00u;
	}
	if (all_ff || all_00) {
		return false;
	}

	uint32_t tx_raw = le32(rec + 5);
	uint32_t rx_raw = le32(rec + 9);
	if (tx_raw == 0u || tx_raw == 0xFFFFFFFFu || rx_raw == 0u || rx_raw == 0xFFFFFFFFu) {
		return false;
	}

	memset(out, 0, sizeof(*out));
	for (uint8_t i = 0; i < 16u; i++) {
		uint8_t c = rec[32u + i];
		if (c == 0xFFu || c == 0x00u) {
			break;
		}
		out->name[i] = (char)c;
	}
	out->tx_hz = tx_raw * 10u;	// record is in 10 Hz units; the wire frame is Hz
	out->rx_hz = rx_raw * 10u;
	out->cc = (uint8_t)((rec[1] >> 4) & 0x0Fu);
	out->slot = (uint8_t)((rec[0] >> 2) & 1u);
	out->power = (uint8_t)((rec[0] >> 1) & 1u);
	out->mode = rec[3];
	out->flag17 = ((rec[2] >> 6) & 1u) != 0u;
	out->tg = (uint16_t)((uint16_t)rec[20] | ((uint16_t)rec[21] << 8));
	out->encrypt_index = le16(rec + 0x14);
	return true;
}

bool rt4d_stock_decode_key(const uint8_t rec[RT4D_STOCK_KEY_RECORD], rt4d_stock_key_t *out)
{
	if (rec == NULL || out == NULL || rec[0] == 0xFFu || rec[0] == 0x00u) {
		return false;
	}
	uint8_t type = rec[1];
	uint8_t len = type == 0u ? 5u : type == 1u ? 16u : type == 2u ? 32u : 0u;
	if (len == 0u) {
		return false;
	}
	memset(out, 0, sizeof(*out));
	out->index = rec[0];
	out->type = type;
	for (uint8_t i = 0; i < 14u; i++) {
		uint8_t c = rec[2u + i];
		if (c == 0xFFu || c == 0x00u) {
			break;
		}
		out->alias[i] = (char)c;
	}
	bool blank = true;
	for (uint8_t i = 0; i < len; i++) {
		out->value[i] = rec[16u + i];
		blank = blank && out->value[i] == 0xFFu;
	}
	if (blank) {
		return false;	// an alias with no key material is not a usable key
	}
	out->value_len = len;
	return true;
}

bool rt4d_stock_read_key(uint16_t index, rt4d_stock_key_t *out)
{
#if defined(RT4D_HOST_TEST)
	(void)index;
	(void)out;
	return false;
#else
	uint8_t rec[RT4D_STOCK_KEY_RECORD];
	if (board.flash == NULL || board.flash->read == NULL || index >= RT4D_STOCK_KEY_MAX) {
		return false;
	}
	if (!board.flash->read(RT4D_STOCK_KEY_BASE + (uint32_t)index * RT4D_STOCK_KEY_RECORD, rec, sizeof(rec))) {
		return false;
	}
	return rt4d_stock_decode_key(rec, out);
#endif
}

bool rt4d_stock_read(uint16_t index, rt4d_stock_channel_t *out)
{
#if defined(RT4D_HOST_TEST)
	(void)index;
	(void)out;
	return false;
#else
	uint8_t rec[RT4D_STOCK_RECORD];
	if (board.flash == NULL || board.flash->read == NULL || index >= RT4D_STOCK_MAX) {
		return false;
	}
	if (!board.flash->read(RT4D_STOCK_BASE + (uint32_t)index * RT4D_STOCK_RECORD, rec, sizeof(rec))) {
		return false;
	}
	return rt4d_stock_decode(rec, out);
#endif
}

uint16_t rt4d_stock_count(void)
{
	uint16_t n = 0;
	for (uint16_t i = 0; i < RT4D_STOCK_MAX; i++) {
		rt4d_stock_channel_t ch;
		if (rt4d_stock_read(i, &ch)) {
			n++;
		}
	}
	return n;
}

// Apply a stock channel to the HF6853. The mode byte 1/2/4 in the 0x82 payload is still a bench item, so 1 is used;
// the talkgroup's low byte is what the extracted frame carries.
bool rt4d_dmr_apply_stock(uint16_t index)
{
	rt4d_stock_channel_t ch;
	if (!rt4d_stock_read(index, &ch)) {
		return false;
	}
	rt4d_dmr_channel_t d = {
		.power = ch.power,
		.cc = ch.cc,
		.slot = ch.slot,
		.tx_hz = ch.tx_hz,
		.rx_hz = ch.rx_hz,
		.bw = 1u,
		.has_offset = ch.tx_hz != ch.rx_hz,
		.offset_hz = ch.tx_hz > ch.rx_hz ? ch.tx_hz - ch.rx_hz : ch.rx_hz - ch.tx_hz,
		.flag17 = ch.flag17,
		.tg_low = (uint8_t)ch.tg,
	};
	if (!rt4d_dmr_apply_channel(&d)) {
		return false;
	}
	// The channel record's 1-based key index (bytes 0x14-0x15) selects the encryption key. The stock
	// app uploads that record to the HF6853 with command 0x81 (index, wire type, material) at the end
	// of the channel-load sequence; reproduce that here.
	(void)rt4d_stock_apply_key(&ch);
	return true;
}

bool rt4d_stock_find_air(uint32_t rx_hz, uint32_t tx_hz, uint8_t cc, uint8_t slot,
			 rt4d_stock_channel_t *out)
{
	if (out == NULL) {
		return false;
	}
	for (uint16_t i = 0; i < RT4D_STOCK_MAX; i++) {
		rt4d_stock_channel_t ch;
		if (!rt4d_stock_read(i, &ch)) {
			continue;
		}
		if (ch.rx_hz == rx_hz && ch.tx_hz == tx_hz && ch.cc == cc && ch.slot == slot) {
			*out = ch;
			return true;
		}
	}
	return false;
}

bool rt4d_stock_apply_key(const rt4d_stock_channel_t *ch)
{
	rt4d_stock_key_t key;

	if (ch == NULL || ch->encrypt_index == 0u) {
		return false;
	}
	if (!rt4d_stock_read_key((uint16_t)(ch->encrypt_index - 1u), &key)) {
		return false;
	}
	return rt4d_dmr_key_load((uint8_t)ch->encrypt_index, key.type, key.value, key.value_len);
}

bool rt4d_stock_apply_key_aes256(const rt4d_stock_channel_t *ch)
{
	rt4d_stock_key_t key;

	// The channel's own key wins when it is AES-256.
	if (ch != NULL && ch->encrypt_index != 0u &&
	    rt4d_stock_read_key((uint16_t)(ch->encrypt_index - 1u), &key) && key.type == 2u) {
		return rt4d_dmr_key_load((uint8_t)ch->encrypt_index, key.type, key.value, key.value_len);
	}
	// Otherwise use the first AES-256 record in the table, so DMR is never left in the clear.
	for (uint16_t i = 0; i < RT4D_STOCK_KEY_MAX; i++) {
		if (rt4d_stock_read_key(i, &key) && key.type == 2u) {
			return rt4d_dmr_key_load((uint8_t)key.index, key.type, key.value, key.value_len);
		}
	}
	return false;
}
