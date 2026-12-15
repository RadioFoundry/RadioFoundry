// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D HF6853 audio bridge helpers; pure so the host tests can freeze them.
#include "audio_bridge.h"

#include <string.h>

#include "baseband_rt4d.h"

#define ULAW_BIAS	132
#define ULAW_CLIP	32635

uint8_t rt4d_ulaw_encode(int16_t pcm)
{
	int32_t mag = pcm;
	uint8_t sign = 0u;

	if (mag < 0) {
		mag = -mag;
		sign = 0x80u;
	}
	if (mag > ULAW_CLIP) {
		mag = ULAW_CLIP;
	}
	mag += ULAW_BIAS;
	uint8_t seg = 7u;
	for (int32_t bit = 0x4000; seg > 0u && (mag & bit) == 0; bit >>= 1) {
		seg--;
	}
	uint8_t mant = (uint8_t)((mag >> (seg + 3u)) & 0x0fu);
	return (uint8_t)~(sign | (uint8_t)(seg << 4) | mant);
}

int16_t rt4d_ulaw_decode(uint8_t code)
{
	code = (uint8_t)~code;
	uint8_t seg = (uint8_t)((code >> 4) & 7u);
	int32_t mag = ((((int32_t)code & 0x0fu) << 3) + ULAW_BIAS) << seg;
	mag -= ULAW_BIAS;
	return (int16_t)((code & 0x80u) ? -mag : mag);
}

bool rt4d_audio_tap_payload(const uint8_t *payload, uint16_t len,
			    uint8_t out[RT4D_AUDIO_SAMPLES])
{
	if (payload == NULL || out == NULL || len != RT4D_AUDIO_TAP_LEN ||
	    payload[0] != 0xD1u || payload[1] != 0x08u) {
		return false;
	}
	memcpy(out, payload + RT4D_AUDIO_TAP_HEADER, RT4D_AUDIO_SAMPLES);
	return true;
}

uint16_t rt4d_audio_build_playback(uint8_t *out, uint16_t cap, const uint8_t *ulaw, uint8_t len)
{
	uint8_t payload[1u + RT4D_AUDIO_PLAYBACK_MAX];

	if (out == NULL || ulaw == NULL || len == 0u || len > RT4D_AUDIO_PLAYBACK_MAX) {
		return 0u;
	}
	uint16_t plen = (uint16_t)(1u + len);
	if (cap < (uint16_t)(plen + RT4D_BB_OVERHEAD)) {
		return 0u;
	}
	payload[0] = 0x07u;
	memcpy(payload + 1u, ulaw, len);
	return rt4d_baseband_build(out, 0xB5u, 1u, 1u, payload, plen);
}

uint16_t rt4d_audio_build_mode(uint8_t *out, uint16_t cap, bool mode2400)
{
	uint8_t payload[2] = { 0x05u, mode2400 ? 1u : 0u };

	if (out == NULL || cap < (uint16_t)(sizeof(payload) + RT4D_BB_OVERHEAD)) {
		return 0u;
	}
	return rt4d_baseband_build(out, 0xB5u, 1u, 1u, payload, sizeof(payload));
}
