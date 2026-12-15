// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D HF6853 audio-stream framing (mu-law capture -> 20 ms block -> paced B5 opt 7 playback).
#include "audio_stream.h"

#include <string.h>

#include "audio_bridge.h"

static void ring_clear(rt4d_audio_stream_t *s)
{
	uint32_t discarded = s->out_count;

	s->out_head = s->out_tail = s->out_count = 0u;
	s->stats.out_discarded += discarded;
}

static bool ring_append(rt4d_audio_stream_t *s, const uint8_t *data, uint16_t len)
{
	if ((uint32_t)s->out_count + len > RT4D_AUDIO_OUT_RING) {
		s->stats.out_overflows++;
		return false;
	}
	for (uint16_t i = 0; i < len; i++) {
		s->out_ring[s->out_head] = data[i];
		s->out_head = (uint16_t)((s->out_head + 1u) % RT4D_AUDIO_OUT_RING);
	}
	s->out_count = (uint16_t)(s->out_count + len);
	if (s->out_count > s->stats.out_pending_max) {
		s->stats.out_pending_max = s->out_count;
	}
	return true;
}

bool rt4d_audio_stream_start(rt4d_audio_stream_t *s, rt4d_audio_stream_block_fn cb, void *ctx,
			     rt4d_audio_stream_out_fn out, void *out_ctx)
{
	if (s == NULL || cb == NULL) {
		return false;
	}
	memset(s, 0, sizeof(*s));
	s->block = cb;
	s->block_ctx = ctx;
	s->out = out;
	s->out_ctx = out_ctx;
	s->running = true;
	return true;
}

void rt4d_audio_stream_stop(rt4d_audio_stream_t *s)
{
	if (s == NULL) {
		return;
	}
	if (s->out_count != 0u) {
		s->stats.out_discarded += s->out_count;
	}
	s->out_head = s->out_tail = s->out_count = 0u;
	s->mic_len = 0u;
	s->speaker = false;
	s->running = false;
}

void rt4d_audio_stream_speaker(rt4d_audio_stream_t *s, bool on)
{
	if (s == NULL) {
		return;
	}
	if (!on) {
		ring_clear(s);
	}
	s->speaker = on;
}

uint8_t rt4d_audio_stream_pump(rt4d_audio_stream_t *s)
{
	if (s == NULL || !s->running || !s->speaker || s->out == NULL || s->out_count == 0u) {
		return 0u;
	}
	uint8_t chunk[RT4D_AUDIO_OUT_CHUNK];
	uint8_t len = (uint8_t)(s->out_count < sizeof(chunk) ? s->out_count : sizeof(chunk));
	uint16_t tail0 = s->out_tail;
	for (uint8_t i = 0; i < len; i++) {
		chunk[i] = s->out_ring[(tail0 + i) % RT4D_AUDIO_OUT_RING];
	}
	uint8_t accepted = s->out(chunk, len, s->out_ctx);
	if (accepted > len) {
		accepted = len;
	}
	if (accepted == 0u) {
		s->stats.play_blocked++;
		return 0u;
	}
	s->out_tail = (uint16_t)((tail0 + accepted) % RT4D_AUDIO_OUT_RING);
	s->out_count = (uint16_t)(s->out_count - accepted);
	s->stats.play_chunks++;
	s->stats.play_bytes += accepted;
	return accepted;
}

uint8_t rt4d_audio_stream_capture(rt4d_audio_stream_t *s, const uint8_t ulaw[RT4D_AUDIO_CAPTURE_LEN])
{
	if (s == NULL || ulaw == NULL || !s->running) {
		return 0u;
	}
	s->stats.capture_frames++;
	for (uint16_t i = 0; i < RT4D_AUDIO_CAPTURE_LEN; i++) {
		s->mic[s->mic_len++] = rt4d_ulaw_decode(ulaw[i]);
	}
	uint8_t produced = 0u;
	if (s->mic_len >= RT4D_AUDIO_BLOCK_LEN) {
		int16_t spk[RT4D_AUDIO_BLOCK_LEN];
		memset(spk, 0, sizeof(spk));
		s->block(s->mic, spk, s->block_ctx);
		s->stats.blocks++;
		s->mic_len = 0u;
		produced = 1u;
		if (s->speaker) {
			uint8_t out[RT4D_AUDIO_BLOCK_LEN];
			for (uint16_t i = 0; i < RT4D_AUDIO_BLOCK_LEN; i++) {
				out[i] = rt4d_ulaw_encode(spk[i]);
			}
			(void)ring_append(s, out, sizeof(out));
		}
	}
	if (s->speaker && s->out_count != 0u) {
		(void)rt4d_audio_stream_pump(s);
	}
	return produced;
}

uint16_t rt4d_audio_stream_pending(const rt4d_audio_stream_t *s)
{
	return s == NULL ? 0u : s->out_count;
}

void rt4d_audio_stream_get_stats(const rt4d_audio_stream_t *s, rt4d_audio_stream_stats_t *out)
{
	if (out == NULL) {
		return;
	}
	if (s == NULL) {
		memset(out, 0, sizeof(*out));
		return;
	}
	*out = s->stats;
}
