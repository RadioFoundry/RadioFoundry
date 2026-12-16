// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "mode_pack.h"

#include <string.h>

#include "cps/cps_lz4.h"

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t len)
{
	crc = ~crc;
	while (len-- != 0) {
		crc ^= *p++;
		for (unsigned k = 0; k < 8u; k++) {
			crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
		}
	}
	return ~crc;
}

uint32_t mode_pack_crc32(const uint8_t *data, size_t len)
{
	return crc32_update(0u, data, len);
}

static void put_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

static void put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static uint16_t get_be16(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t get_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

bool mode_pack_header_encode(uint8_t out[MODE_PACK_HEADER_SIZE], const mode_pack_header_t *h)
{
	if (out == NULL || h == NULL || h->mode_id == MODE_PACK_ID_NONE || h->mode_id > MODE_PACK_MAX_ID ||
	    h->version == 0u || h->api_version == 0u) {
		return false;
	}
	out[0] = MODE_PACK_MAGIC0;
	out[1] = MODE_PACK_MAGIC1;
	out[2] = MODE_PACK_MAGIC2;
	out[3] = MODE_PACK_MAGIC3;
	put_be16(out + 4, h->version);
	put_be16(out + 6, h->api_version);
	out[8] = h->mode_id;
	out[9] = h->flags;
	put_be16(out + 10, 0u);
	put_be32(out + 12, h->uncompressed_len);
	put_be32(out + 16, h->compressed_len);
	put_be32(out + 20, h->crc32);
	put_be32(out + 24, 0u);
	return true;
}

bool mode_pack_header_decode(const uint8_t in[MODE_PACK_HEADER_SIZE], mode_pack_header_t *h)
{
	if (in == NULL || h == NULL || in[0] != MODE_PACK_MAGIC0 || in[1] != MODE_PACK_MAGIC1 ||
	    in[2] != MODE_PACK_MAGIC2 || in[3] != MODE_PACK_MAGIC3) {
		return false;
	}
	h->version = get_be16(in + 4);
	h->api_version = get_be16(in + 6);
	h->mode_id = in[8];
	h->flags = in[9];
	h->uncompressed_len = get_be32(in + 12);
	h->compressed_len = get_be32(in + 16);
	h->crc32 = get_be32(in + 20);
	return true;
}

mode_pack_error_t mode_pack_validate(const uint8_t *buf, size_t len, uint8_t expected_mode,
				     uint16_t supported_api, uint32_t max_uncompressed,
				     mode_pack_header_t *h_out)
{
	if (buf == NULL || len < MODE_PACK_HEADER_SIZE) {
		return MODE_PACK_ERR_SHORT;
	}
	if (buf[0] != MODE_PACK_MAGIC0 || buf[1] != MODE_PACK_MAGIC1 ||
	    buf[2] != MODE_PACK_MAGIC2 || buf[3] != MODE_PACK_MAGIC3) {
		return MODE_PACK_ERR_MAGIC;
	}
	mode_pack_header_t h;
	if (!mode_pack_header_decode(buf, &h)) {
		return MODE_PACK_ERR_MAGIC;
	}
	if (h_out != NULL) {
		*h_out = h;
	}
	if (h.version != MODE_PACK_VERSION) {
		return MODE_PACK_ERR_VERSION;
	}
	if (h.api_version != supported_api) {
		return MODE_PACK_ERR_API;
	}
	if (h.mode_id == MODE_PACK_ID_NONE || h.mode_id > MODE_PACK_MAX_ID ||
	    (expected_mode != MODE_PACK_ID_NONE && h.mode_id != expected_mode)) {
		return MODE_PACK_ERR_MODE;
	}
	if (h.compressed_len != len - MODE_PACK_HEADER_SIZE || h.uncompressed_len == 0u ||
	    (max_uncompressed != 0u && h.uncompressed_len > max_uncompressed)) {
		return MODE_PACK_ERR_LENGTH;
	}
	if (mode_pack_crc32(buf + MODE_PACK_HEADER_SIZE, h.compressed_len) != h.crc32) {
		return MODE_PACK_ERR_CRC;
	}
	return MODE_PACK_OK;
}

mode_pack_error_t mode_pack_expand(const uint8_t *buf, size_t len, uint8_t expected_mode,
				   uint16_t supported_api, uint32_t max_uncompressed,
				   uint8_t *out, size_t out_cap, size_t *out_len,
				   mode_pack_header_t *h_out)
{
	mode_pack_header_t h;
	if (out == NULL) {
		return MODE_PACK_ERR_LENGTH;
	}
	mode_pack_error_t err = mode_pack_validate(buf, len, expected_mode, supported_api,
						   max_uncompressed, &h);
	if (err != MODE_PACK_OK) {
		return err;
	}
	if (h_out != NULL) {
		*h_out = h;
	}
	if (h.uncompressed_len > out_cap) {
		return MODE_PACK_ERR_LENGTH;
	}
	const uint8_t *payload = buf + MODE_PACK_HEADER_SIZE;
	if ((h.flags & MODE_PACK_FLAG_LZ4) != 0u) {
		cps_lz4_dec_t d;
		cps_lz4_dec_init(&d, out, h.uncompressed_len);
		bool ok = cps_lz4_dec_feed(&d, payload, h.compressed_len) &&
			  cps_lz4_dec_done(&d);
		if (!ok) {
			return MODE_PACK_ERR_EXPAND;
		}
	} else {
		if (h.compressed_len != h.uncompressed_len) {
			return MODE_PACK_ERR_LENGTH;
		}
		memcpy(out, payload, h.uncompressed_len);
	}
	if (out_len != NULL) {
		*out_len = h.uncompressed_len;
	}
	return MODE_PACK_OK;
}

static bool mode_valid(uint8_t mode)
{
	return mode >= MODE_PACK_ID_M17 && mode <= MODE_PACK_MAX_ID;
}

static bool mode_ready(uint8_t mode, uint32_t installed, uint32_t enabled, mode_pack_policy_t policy)
{
	uint32_t bit = MODE_PACK_BIT(mode);
	if (!mode_valid(mode) || bit == 0u || (installed & bit) == 0u) {
		return false;
	}
	return policy != MODE_PACK_POLICY_SELECTED || (enabled & bit) != 0u;
}

mode_pack_action_t mode_pack_detect_action(mode_pack_policy_t policy, uint32_t installed, uint32_t enabled,
					   uint8_t mode, bool busy)
{
	if (!mode_valid(mode)) {
		return MODE_PACK_ACT_NONE;
	}
	uint32_t bit = MODE_PACK_BIT(mode);
	if ((installed & bit) == 0u) {
		return MODE_PACK_ACT_NONE;	// no pack: keep the VFO detection notice, no prompt/swap
	}
	if (policy == MODE_PACK_POLICY_SELECTED && (enabled & bit) == 0u) {
		return MODE_PACK_ACT_NONE;	// selected-modes-only ignores disabled modes
	}
	if (busy) {
		return MODE_PACK_ACT_DEFER;
	}
	return policy == MODE_PACK_POLICY_PROMPT ? MODE_PACK_ACT_PROMPT : MODE_PACK_ACT_LOAD;
}

mode_pack_action_t mode_pack_channel_action(mode_pack_policy_t policy, uint32_t installed, uint32_t enabled,
					    uint8_t mode, bool busy)
{
	if (!mode_valid(mode)) {
		return MODE_PACK_ACT_NONE;
	}
	if (!mode_ready(mode, installed, enabled, policy)) {
		return MODE_PACK_ACT_UNAVAILABLE;
	}
	if (busy) {
		return MODE_PACK_ACT_DEFER;
	}
	return policy == MODE_PACK_POLICY_PROMPT ? MODE_PACK_ACT_PROMPT : MODE_PACK_ACT_LOAD;
}

mode_pack_action_t mode_pack_confirm_action(mode_pack_policy_t policy, uint32_t installed, uint32_t enabled,
					    uint8_t mode, bool busy)
{
	if (!mode_valid(mode)) {
		return MODE_PACK_ACT_NONE;
	}
	if (!mode_ready(mode, installed, enabled, policy)) {
		return MODE_PACK_ACT_UNAVAILABLE;
	}
	return busy ? MODE_PACK_ACT_DEFER : MODE_PACK_ACT_LOAD;
}
