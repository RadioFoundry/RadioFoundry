// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D HF6853 audio bridge helpers: G.711 mu-law and the D1 08 capture /
// B5 opt 7 playback payloads used by the patched baseband (host-testable).
#ifndef RFOUNDRY_RT4D_AUDIO_BRIDGE_H
#define RFOUNDRY_RT4D_AUDIO_BRIDGE_H

#include <stdbool.h>
#include <stdint.h>

#define RT4D_AUDIO_SAMPLES	80u	// 10 ms at 8 kSa/s per D1 08 capture frame
#define RT4D_AUDIO_TAP_HEADER	2u	// D1 08
#define RT4D_AUDIO_TAP_LEN	(RT4D_AUDIO_TAP_HEADER + RT4D_AUDIO_SAMPLES)
#define RT4D_AUDIO_PLAYBACK_MAX	120u	// 15 ms half-slot at 8 kSa/s

// G.711 mu-law, same mapping as core/usbaudio/usrp.c (mit licence).
uint8_t rt4d_ulaw_encode(int16_t pcm);
int16_t rt4d_ulaw_decode(uint8_t code);

// Decode a D1 08 capture payload (D1 08 + 80 mu-law bytes, len = 82) into out.
bool rt4d_audio_tap_payload(const uint8_t *payload, uint16_t len,
			    uint8_t out[RT4D_AUDIO_SAMPLES]);

// Build the B5 opt 7 playback request (0xB5, payload [7, mu-law bytes]).
// len is 1..120; out needs RT4D_AUDIO_PLAYBACK_MAX + 10 bytes.
uint16_t rt4d_audio_build_playback(uint8_t *out, uint16_t cap, const uint8_t *ulaw, uint8_t len);

// Build the B5 opt 5 TX/RX symbol-mode request (0xB5, payload [5, mode];
// mode 0 = 4800 sym/s, 1 = 2400 sym/s). The ACK carries the FIFO free count.
uint16_t rt4d_audio_build_mode(uint8_t *out, uint16_t cap, bool mode2400);

#endif
