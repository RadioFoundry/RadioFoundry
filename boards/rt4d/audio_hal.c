// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D PCM audio HAL over the HF6853 audio bridge (audio_hal.h).
#include "audio_hal.h"

#include <string.h>

static struct {
	rt4d_audio_hal_ops_t ops;
	rt4d_audio_service_t service;
	bool started;
	bool mode2400;
} s;

static bool service_pop(uint8_t ulaw[RT4D_AUDIO_CAPTURE_LEN], void *ctx)
{
	(void)ctx;
	return s.ops.pop_capture != NULL && s.ops.pop_capture(ulaw);
}

static bool service_play(const uint8_t *ulaw, uint8_t len, uint8_t *free_out, void *ctx)
{
	(void)ctx;
	if (len == 0u) {
		return s.ops.query_free != NULL && s.ops.query_free(s.mode2400, free_out);
	}
	return s.ops.send != NULL && s.ops.send(ulaw, len, free_out);
}

void rt4d_audio_hal_bind(const rt4d_audio_hal_ops_t *ops)
{
	memset(&s, 0, sizeof(s));
	if (ops != NULL) {
		s.ops = *ops;
	}
}

void rt4d_audio_hal_set_mode(bool mode2400)
{
	s.mode2400 = mode2400;
}

static bool audio_start(audio_block_cb_t cb, void *ctx)
{
	static const rt4d_audio_service_ops_t svc_ops = { .pop_capture = service_pop, .play = service_play };

	if (cb == NULL) {
		return false;
	}
	if (s.started) {
		return false;	// one owner of the bridge stream at a time
	}
	if (!rt4d_audio_service_init(&s.service, &svc_ops, NULL)) {
		return false;
	}
	if (!rt4d_audio_service_start(&s.service, (rt4d_audio_stream_block_fn)cb, ctx)) {
		return false;
	}
	s.started = true;
	return true;
}

static void audio_stop(void)
{
	if (!s.started) {
		return;
	}
	rt4d_audio_service_stop(&s.service);
	s.started = false;
}

static void audio_speaker_pcm(bool on)
{
	rt4d_audio_service_speaker(&s.service, on);
}

const hal_audio_t rt4d_audio = {
	.start = audio_start,
	.stop = audio_stop,
	.speaker_pcm = audio_speaker_pcm,
	.slow_start = true,
};

uint8_t rt4d_audio_hal_poll(void)
{
	if (!s.started) {
		return 0u;
	}
	return rt4d_audio_service_poll(&s.service);
}

bool rt4d_audio_hal_streaming(void)
{
	return s.started;
}

void rt4d_audio_hal_get_stats(rt4d_audio_service_stats_t *svc, rt4d_audio_stream_stats_t *stream)
{
	rt4d_audio_service_get_stats(&s.service, svc);
	rt4d_audio_service_get_stream_stats(&s.service, stream);
}
