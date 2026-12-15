// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D HF6853 audio service glue: baseband D1 08 queue -> audio_stream -> paced B5 opt 7.
#include "audio_service.h"

#include <string.h>

static uint8_t service_out(const uint8_t *ulaw, uint8_t len, void *ctx)
{
	rt4d_audio_service_t *s = ctx;

	if (s == NULL || ulaw == NULL || len == 0u || s->ops.play == NULL) {
		return 0u;
	}
	uint8_t send = len < s->fifo_free ? len : s->fifo_free;
	if (send == 0u) {
		return 0u;
	}
	uint8_t free_after = s->fifo_free;
	if (!s->ops.play(ulaw, send, &free_after, s->ctx)) {
		s->stats.play_fail++;
		return 0u;
	}
	s->fifo_free = (uint8_t)(free_after & 0x7Fu);
	return send;
}

bool rt4d_audio_service_init(rt4d_audio_service_t *s, const rt4d_audio_service_ops_t *ops, void *ctx)
{
	if (s == NULL || ops == NULL) {
		return false;
	}
	memset(s, 0, sizeof(*s));
	s->ops = *ops;
	s->ctx = ctx;
	s->fifo_free = RT4D_AUDIO_FIFO_FREE_INIT;
	return true;
}

bool rt4d_audio_service_start(rt4d_audio_service_t *s, rt4d_audio_stream_block_fn cb, void *block_ctx)
{
	if (s == NULL || cb == NULL) {
		return false;
	}
	s->fifo_free = RT4D_AUDIO_FIFO_FREE_INIT;
	s->started = rt4d_audio_stream_start(&s->stream, cb, block_ctx, service_out, s);
	return s->started;
}

void rt4d_audio_service_stop(rt4d_audio_service_t *s)
{
	if (s == NULL) {
		return;
	}
	rt4d_audio_stream_stop(&s->stream);
	s->started = false;
}

void rt4d_audio_service_speaker(rt4d_audio_service_t *s, bool on)
{
	if (s != NULL) {
		rt4d_audio_stream_speaker(&s->stream, on);
	}
}

static void refresh_free(rt4d_audio_service_t *s)
{
	if (s->ops.play == NULL) {
		return;
	}
	uint8_t free_now = s->fifo_free;
	if (s->ops.play(NULL, 0u, &free_now, s->ctx)) {
		s->fifo_free = (uint8_t)(free_now & 0x7Fu);
		s->stats.fifo_queries++;
	} else {
		s->stats.fifo_query_fail++;
	}
}

uint8_t rt4d_audio_service_poll(rt4d_audio_service_t *s)
{
	if (s == NULL || !s->started) {
		return 0u;
	}
	uint8_t produced = 0u;
	uint8_t ulaw[RT4D_AUDIO_CAPTURE_LEN];

	if (s->ops.pop_capture != NULL) {
		while (s->ops.pop_capture(ulaw, s->ctx)) {
			s->stats.frames_in++;
			if (rt4d_audio_stream_capture(&s->stream, ulaw)) {
				produced++;
				s->stats.blocks++;
			}
		}
	}

	// FIFO full with speaker audio still queued: poll the module for its free
	// byte count (B5 opt 5 ACK) and flush what now fits, once per service call.
	if (s->fifo_free == 0u && rt4d_audio_stream_pending(&s->stream) != 0u && s->stream.speaker) {
		refresh_free(s);
		if (s->fifo_free != 0u) {
			(void)rt4d_audio_stream_pump(&s->stream);
		}
	}
	return produced;
}

void rt4d_audio_service_get_stats(const rt4d_audio_service_t *s, rt4d_audio_service_stats_t *out)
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

void rt4d_audio_service_get_stream_stats(const rt4d_audio_service_t *s,
					 rt4d_audio_stream_stats_t *out)
{
	rt4d_audio_stream_get_stats(s == NULL ? NULL : &s->stream, out);
}
