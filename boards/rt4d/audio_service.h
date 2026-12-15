// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D HF6853 audio service glue (host-testable): drains D1 08 capture frames
// from the baseband queue into the 20 ms audio stream, sends paced B5 opt 7
// playback chunks, and tracks the baseband FIFO's free bytes from ACKs.
#ifndef RFOUNDRY_RT4D_AUDIO_SERVICE_H
#define RFOUNDRY_RT4D_AUDIO_SERVICE_H

#include <stdbool.h>
#include <stdint.h>

#include "audio_stream.h"

#define RT4D_AUDIO_FIFO_FREE_INIT	127u

// Baseband transport seam (host test plugs a fake; the board binds the real
// rt4d_baseband_audio_pop() and rt4d_dmr_audio_* runtime helpers).
typedef struct {
	// Pop one 80-byte/10 ms D1 08 capture record. False when none is queued.
	bool (*pop_capture)(uint8_t ulaw[RT4D_AUDIO_CAPTURE_LEN], void *ctx);
	// Send len (1..127, <= the known FIFO free) mu-law playback bytes and
	// return the FIFO free bytes from the ACK. len == 0 asks the baseband for
	// its current free count without queueing audio (B5 opt 5 ACK refresh).
	bool (*play)(const uint8_t *ulaw, uint8_t len, uint8_t *free_out, void *ctx);
} rt4d_audio_service_ops_t;

typedef struct {
	uint32_t frames_in;		// D1 capture frames popped and fed to the stream
	uint32_t blocks;		// 20 ms blocks produced
	uint32_t fifo_queries;		// free-space refreshes after FIFO filled
	uint32_t fifo_query_fail;	// refresh requests the baseband refused
	uint32_t play_fail;		// playback sends refused (timeout/error)
} rt4d_audio_service_stats_t;

typedef struct {
	rt4d_audio_stream_t stream;
	rt4d_audio_service_ops_t ops;
	void *ctx;
	uint8_t fifo_free;		// free bytes from the last B5 ACK
	bool started;
	rt4d_audio_service_stats_t stats;
} rt4d_audio_service_t;

// Init the service (no hardware calls). fifo_free starts at 127.
bool rt4d_audio_service_init(rt4d_audio_service_t *s, const rt4d_audio_service_ops_t *ops, void *ctx);
// Start/stop the 20 ms voice stream. Start requires a block callback; playback
// uses the service's ops.play adapter.
bool rt4d_audio_service_start(rt4d_audio_service_t *s, rt4d_audio_stream_block_fn cb, void *block_ctx);
void rt4d_audio_service_stop(rt4d_audio_service_t *s);
// Speaker PCM route (hal_audio_t.speaker_pcm).
void rt4d_audio_service_speaker(rt4d_audio_service_t *s, bool on);
// Drain queued D1 08 capture frames, run 20 ms blocks and flush playback. When
// the baseband FIFO reads full it asks ops.play(NULL, 0) for a fresh free count
// and then retries the pending playback. Returns blocks produced this call.
uint8_t rt4d_audio_service_poll(rt4d_audio_service_t *s);
void rt4d_audio_service_get_stats(const rt4d_audio_service_t *s, rt4d_audio_service_stats_t *out);
void rt4d_audio_service_get_stream_stats(const rt4d_audio_service_t *s, rt4d_audio_stream_stats_t *out);

#endif
