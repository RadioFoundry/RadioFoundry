// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D DMR frame construction (docs/spec/rt4d-dmr.md). Pure builders so they can be checked on the host.
#include "dmr_rt4d.h"
#include "audio_bridge.h"
#include "baseband_rt4d.h"

#include <string.h>

#define FRAME_BYTES(payload)	((uint16_t)((payload) + RT4D_BB_OVERHEAD))

static void put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

uint16_t rt4d_dmr_build_channel(uint8_t *out, uint16_t cap, const rt4d_dmr_channel_t *ch)
{
	uint8_t p[RT4D_DMR_CHANNEL_PAYLOAD];

	if (ch == NULL || cap < FRAME_BYTES(RT4D_DMR_CHANNEL_PAYLOAD)) {
		return 0u;
	}
	memset(p, 0, sizeof(p));
	p[0] = (uint8_t)(1u + (ch->power != 0u));
	p[1] = (uint8_t)(ch->cc & 0x0Fu);
	p[2] = (uint8_t)(ch->slot != 0u);
	put_be32(p + 3, ch->tx_hz);
	put_be32(p + 7, ch->rx_hz);
	p[11] = ch->bw != 0u ? ch->bw : 1u;
	put_be32(p + 12, ch->has_offset ? ch->offset_hz : 0xAAAAAAAAu);
	p[17] = ch->flag17;
	p[19] = ch->tg_low;
	return rt4d_baseband_build(out, 0x82u, 1u, 1u, p, sizeof(p));
}

uint16_t rt4d_dmr_build_tune(uint8_t *out, uint16_t cap, uint8_t mode, uint32_t hz, uint8_t arg)
{
	uint8_t p[5];

	if (cap < FRAME_BYTES(sizeof(p))) {
		return 0u;
	}
	p[0] = mode;
	put_be32(p + 1, hz);
	return rt4d_baseband_build(out, 0x06u, 1u, arg, p, sizeof(p));
}

uint16_t rt4d_dmr_build_raw_tune(uint8_t *out, uint16_t cap, uint8_t band, uint32_t value)
{
	uint8_t p[5];

	if (cap < FRAME_BYTES(sizeof(p))) {
		return 0u;
	}
	p[0] = band;
	put_be32(p + 1, value);
	return rt4d_baseband_build(out, 0x0Au, 1u, 1u, p, sizeof(p));
}

uint16_t rt4d_dmr_build_key(uint8_t *out, uint16_t cap, uint8_t a, uint8_t b)
{
	uint8_t p[2] = { a, b };

	if (cap < FRAME_BYTES(sizeof(p))) {
		return 0u;
	}
	return rt4d_baseband_build(out, 0x57u, 1u, 1u, p, sizeof(p));
}

uint16_t rt4d_dmr_build_key_load(uint8_t *out, uint16_t cap, uint8_t index, uint8_t wire_type,
				 const uint8_t *material, uint8_t material_len)
{
	uint8_t p[2u + 32u];

	if (material_len > 32u || (material_len != 0u && material == NULL)) {
		return 0u;
	}
	if (cap < FRAME_BYTES((uint16_t)(2u + material_len))) {
		return 0u;
	}
	p[0] = index;
	p[1] = wire_type;
	if (material_len != 0u) {
		memcpy(p + 2, material, material_len);
	}
	return rt4d_baseband_build(out, 0x81u, 1u, 1u, p, (uint16_t)(2u + material_len));
}

uint16_t rt4d_dmr_build_call(uint8_t *out, uint16_t cap, uint8_t mode, uint32_t value,
			     const uint8_t *rec145)
{
	uint8_t p[RT4D_DMR_CALL_PAYLOAD];

	if (rec145 == NULL || cap < FRAME_BYTES(sizeof(p))) {
		return 0u;
	}
	p[0] = mode;
	put_be32(p + 1, value);
	memcpy(p + 5, rec145, 145u);
	return rt4d_baseband_build(out, 0x07u, 1u, 1u, p, sizeof(p));
}

uint16_t rt4d_dmr_build_sms(uint8_t *out, uint16_t cap, uint32_t dest_id, const uint8_t *text,
			    uint16_t text_len)
{
	uint8_t p[5u + RT4D_DMR_SMS_MAX];

	if (text_len > RT4D_DMR_SMS_MAX || (text_len != 0u && text == NULL)) {
		return 0u;
	}
	if (cap < FRAME_BYTES((uint16_t)(5u + text_len))) {
		return 0u;
	}
	p[0] = RT4D_DMR_SMS_MODE;
	put_be32(p + 1, dest_id);
	if (text_len != 0u) {
		memcpy(p + 5, text, text_len);
	}
	return rt4d_baseband_build(out, 0x07u, 1u, 1u, p, (uint16_t)(5u + text_len));
}

uint16_t rt4d_dmr_build_simple(uint8_t *out, uint16_t cap, uint8_t cmd, uint8_t value)
{
	if (cap < FRAME_BYTES(1u)) {
		return 0u;
	}
	return rt4d_baseband_build(out, cmd, 1u, 1u, &value, 1u);
}

uint16_t rt4d_dmr_build_rssi(uint8_t *out, uint16_t cap, uint8_t kind)
{
	if (cap < FRAME_BYTES(1u)) {
		return 0u;
	}
	return rt4d_baseband_build(out, 0x05u, 1u, 1u, &kind, 1u);
}

uint16_t rt4d_dmr_build_monitor(uint8_t *out, uint16_t cap, bool enabled, bool rx_call)
{
	uint8_t p[2] = { enabled ? 1u : 0u, rx_call ? 1u : 0u };

	if (cap < FRAME_BYTES(2u)) {
		return 0u;
	}
	return rt4d_baseband_build(out, 0x62u, 1u, 1u, p, 2u);
}

// ---------------------------------------------------------------------------------------------------------------
// Runtime sequence (the stock's order and timeouts). On the host build these only frame; they do not touch UART.

static bool send_simple(uint8_t cmd, uint8_t value, uint16_t timeout_ms)
{
	uint8_t f[16];
	uint16_t n = rt4d_dmr_build_simple(f, sizeof(f), cmd, value);
	return n != 0u && rt4d_baseband_send(f, n, timeout_ms);
}

bool rt4d_dmr_enter(uint8_t key_a, uint8_t key_b)
{
	uint8_t f[32];
	uint16_t n;

	if (!send_simple(0x25u, 1u, 100u)) {
		return false;
	}
	n = rt4d_dmr_build_key(f, sizeof(f), key_a, key_b);
	if (n == 0u || !rt4d_baseband_send(f, n, 100u)) {
		return false;
	}
	if (!send_simple(0x45u, 2u, 100u)) {
		return false;
	}
	if (!send_simple(0x48u, 15u, 100u)) {
		return false;
	}
	return send_simple(0x4Cu, 1u, 100u);
}

bool rt4d_dmr_key_select(uint8_t key_index, uint8_t key_type)
{
	uint8_t f[16];
	uint16_t n = rt4d_dmr_build_key(f, sizeof(f), key_index, key_type);
	return n != 0u && rt4d_baseband_send(f, n, 100u);
}

static uint8_t active_key_type;	// wire type the baseband last accepted (0 = none)

bool rt4d_dmr_key_load(uint8_t index, uint8_t record_type, const uint8_t *material, uint8_t material_len)
{
	uint8_t f[2u + 32u + RT4D_BB_OVERHEAD];
	uint8_t wire_type;
	uint16_t n;

	switch (record_type) {
	case 0u:
		wire_type = RT4D_DMR_KEY_ARC;
		break;
	case 1u:
		wire_type = RT4D_DMR_KEY_AES128;
		break;
	case 2u:
		wire_type = RT4D_DMR_KEY_AES256;
		break;
	default:
		return false;
	}
	n = rt4d_dmr_build_key_load(f, sizeof(f), index, wire_type, material, material_len);
	if (n == 0u || !rt4d_baseband_send(f, n, 100u)) {
		active_key_type = 0u;
		return false;
	}
	active_key_type = wire_type;
	return true;
}

bool rt4d_dmr_key_clear(void)
{
	uint8_t f[2u + RT4D_BB_OVERHEAD];
	uint16_t n = rt4d_dmr_build_key_load(f, sizeof(f), 0u, 0u, NULL, 0u);

	if (n == 0u || !rt4d_baseband_send(f, n, 100u)) {
		active_key_type = 0u;
		return false;
	}
	active_key_type = 0u;
	return true;
}

uint8_t rt4d_dmr_active_key_type(void)
{
	return active_key_type;
}

bool rt4d_dmr_leave(void)
{
	return send_simple(0x4Cu, 1u, 100u);
}

bool rt4d_dmr_rssi_query(uint8_t kind)
{
	uint8_t f[16];
	uint16_t n = rt4d_dmr_build_rssi(f, sizeof(f), kind);
	return n != 0u && rt4d_baseband_send(f, n, 100u);
}

bool rt4d_dmr_monitor(bool enabled, bool rx_call)
{
	uint8_t f[16];
	uint16_t n = rt4d_dmr_build_monitor(f, sizeof(f), enabled, rx_call);
	return n != 0u && rt4d_baseband_send(f, n, 100u);
}

bool rt4d_dmr_audio_send_ex(const uint8_t *ulaw, uint8_t len, uint8_t *free_out)
{
	uint8_t f[RT4D_AUDIO_PLAYBACK_MAX + 16u];
	uint16_t n = rt4d_audio_build_playback(f, sizeof(f), ulaw, len);

	if (n == 0u || !rt4d_baseband_send(f, n, 100u)) {
		return false;
	}
	if (free_out != NULL) {
		uint8_t cmd = 0;
		const uint8_t *cp = NULL;
		uint16_t plen = 0;
		if (rt4d_baseband_last_reply(&cmd, &cp, &plen) && cmd == 0xB5u && plen >= 1u && cp != NULL) {
			*free_out = (uint8_t)(cp[0] & 0x7Fu);
		}
	}
	return true;
}

bool rt4d_dmr_audio_send(const uint8_t *ulaw, uint8_t len)
{
	return rt4d_dmr_audio_send_ex(ulaw, len, NULL);
}

bool rt4d_dmr_audio_query_free(bool mode2400, uint8_t *free_out)
{
	uint8_t f[16];
	uint16_t n = rt4d_audio_build_mode(f, sizeof(f), mode2400);

	if (n == 0u || free_out == NULL || !rt4d_baseband_send(f, n, 100u)) {
		return false;
	}
	uint8_t cmd = 0;
	const uint8_t *cp = NULL;
	uint16_t plen = 0;
	if (!rt4d_baseband_last_reply(&cmd, &cp, &plen) || cmd != 0xB5u || plen < 1u || cp == NULL) {
		return false;
	}
	*free_out = (uint8_t)(cp[0] & 0x7Fu);
	return true;
}

bool rt4d_dmr_apply_channel(const rt4d_dmr_channel_t *ch)
{
	uint8_t f[RT4D_DMR_CHANNEL_PAYLOAD + RT4D_BB_OVERHEAD];
	uint16_t n = rt4d_dmr_build_channel(f, sizeof(f), ch);
	return n != 0u && rt4d_baseband_send(f, n, 100u);
}

bool rt4d_dmr_tune(uint8_t mode, uint32_t hz, uint8_t arg)
{
	uint8_t f[16];
	uint16_t n = rt4d_dmr_build_tune(f, sizeof(f), mode, hz, arg);
	return n != 0u && rt4d_baseband_send(f, n, 1000u);
}

bool rt4d_dmr_key_up(uint8_t mode, uint32_t value, const uint8_t *rec145)
{
	uint8_t f[RT4D_DMR_CALL_PAYLOAD + RT4D_BB_OVERHEAD];
	uint16_t n = rt4d_dmr_build_call(f, sizeof(f), mode, value, rec145);
	return n != 0u && rt4d_baseband_send(f, n, 3000u);
}

bool rt4d_dmr_sms(uint32_t dest_id, const uint8_t *text, uint16_t text_len)
{
	uint8_t f[5u + RT4D_DMR_SMS_MAX + RT4D_BB_OVERHEAD];
	uint16_t n;

	// SMS follows the channel's key selection: the baseband applies channel privacy to the 0x07 mode 9
	// data call, so an active AES-256 key makes it encrypted and no key leaves it clear. Refuse only
	// an unexpected legacy key state (ARC/AES-128 are not loaded by this board's policy).
	if (active_key_type != 0u && active_key_type != RT4D_DMR_KEY_AES256) {
		return false;
	}
	n = rt4d_dmr_build_sms(f, sizeof(f), dest_id, text, text_len);
	return n != 0u && rt4d_baseband_send(f, n, 3000u);
}

void rt4d_dmr_service(void)
{
	rt4d_baseband_poll();
}
