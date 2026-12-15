// SPDX-License-Identifier: MIT
// Host test for the RT-4D HF6853 audio bridge helpers (mu-law, D1 08 tap, B5 opt 7 playback).
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "audio_bridge.h"
#include "baseband_rt4d.h"

int main(void)
{
	// G.711 mu-law vectors matching core/usbaudio/usrp.c.
	static const struct { int16_t pcm; uint8_t code; int16_t dec; } v[] = {
		{ 0, 0xFF, 0 }, { 1000, 0xCE, 988 }, { -1000, 0x4E, -988 },
		{ 12000, 0x98, 11900 }, { -12000, 0x18, -11900 },
		{ 32635, 0x80, 32124 }, { -32635, 0x00, -32124 },
	};
	for (unsigned i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		assert(rt4d_ulaw_encode(v[i].pcm) == v[i].code);
		assert(rt4d_ulaw_decode(v[i].code) == v[i].dec);
	}

	// D1 08 capture payload: D1 08 + 80 mu-law bytes.
	uint8_t payload[RT4D_AUDIO_TAP_LEN];
	uint8_t out[RT4D_AUDIO_SAMPLES];
	payload[0] = 0xD1;
	payload[1] = 0x08;
	for (unsigned i = 0; i < RT4D_AUDIO_SAMPLES; i++) {
		payload[2 + i] = (uint8_t)(i * 3u + 0x40u);
	}
	assert(rt4d_audio_tap_payload(payload, sizeof(payload), out));
	assert(memcmp(out, payload + 2, RT4D_AUDIO_SAMPLES) == 0);
	assert(!rt4d_audio_tap_payload(payload, sizeof(payload) - 1u, out));
	payload[0] = 0xD2;
	assert(!rt4d_audio_tap_payload(payload, sizeof(payload), out));

	// B5 opt 7 playback request: 0xB5 [7, sample bytes...].
	uint8_t ulaw[RT4D_AUDIO_PLAYBACK_MAX];
	for (unsigned i = 0; i < sizeof(ulaw); i++) {
		ulaw[i] = (uint8_t)(0x80u + i);
	}
	uint8_t f[RT4D_AUDIO_PLAYBACK_MAX + 16];
	uint16_t n = rt4d_audio_build_playback(f, sizeof(f), ulaw, sizeof(ulaw));
	assert(n == (uint16_t)(1u + sizeof(ulaw) + RT4D_BB_OVERHEAD));
	uint8_t cmd, b2, b3;
	const uint8_t *p;
	uint16_t plen;
	assert(rt4d_baseband_parse(f, n, &cmd, &b2, &b3, &p, &plen));
	assert(cmd == 0xB5u && b2 == 1u && b3 == 1u && plen == 1u + sizeof(ulaw));
	assert(p[0] == 0x07u && memcmp(p + 1, ulaw, sizeof(ulaw)) == 0);
	assert(rt4d_audio_build_playback(f, 19, ulaw, 10) == 0u);
	assert(rt4d_audio_build_playback(f, sizeof(f), ulaw, 0) == 0u);
	assert(rt4d_audio_build_playback(f, sizeof(f), ulaw, RT4D_AUDIO_PLAYBACK_MAX + 1u) == 0u);

	// B5 opt 5 symbol-mode request: 0xB5 payload [5, mode], ACK carries FIFO free.
	uint8_t mf[16];
	uint16_t mn = rt4d_audio_build_mode(mf, sizeof(mf), false);
	assert(mn == 2u + RT4D_BB_OVERHEAD);
	assert(rt4d_baseband_parse(mf, mn, &cmd, &b2, &b3, &p, &plen));
	assert(cmd == 0xB5u && b2 == 1u && b3 == 1u && plen == 2u && p[0] == 5u && p[1] == 0u);
	mn = rt4d_audio_build_mode(mf, sizeof(mf), true);
	assert(mn == 2u + RT4D_BB_OVERHEAD);
	assert(rt4d_baseband_parse(mf, mn, &cmd, &b2, &b3, &p, &plen));
	assert(p[0] == 5u && p[1] == 1u);
	assert(rt4d_audio_build_mode(mf, 10, true) == 0u);
	assert(rt4d_audio_build_mode(NULL, sizeof(mf), true) == 0u);

	puts("audioBridgeTest: ok");
	return 0;
}
