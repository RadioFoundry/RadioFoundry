// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D HF6853 audio-stream framing (host-testable): turns 80-sample/10 ms
// G.711 mu-law D1 08 capture frames into 20 ms voice blocks, and queues the
// 20 ms speaker output as paced B5 opt 7 playback chunks. This is the data
// plane between hal_audio_t's 20 ms block callback and the patched baseband.
#ifndef RFOUNDRY_RT4D_AUDIO_STREAM_H
#define RFOUNDRY_RT4D_AUDIO_STREAM_H

#include <stdbool.h>
#include <stdint.h>

#define RT4D_AUDIO_CAPTURE_LEN	80u	// 10 ms at 8 kSa/s (audio_bridge.h)
#define RT4D_AUDIO_BLOCK_LEN	160u	// 20 ms hal_audio_t block
#define RT4D_AUDIO_OUT_CHUNK	80u	// 10 ms playback chunk (<= B5 opt 7 max 120)
#define RT4D_AUDIO_OUT_RING	(RT4D_AUDIO_BLOCK_LEN * 2u)	// 40 ms queued speaker

typedef void (*rt4d_audio_stream_block_fn)(const int16_t *mic, int16_t *spk, void *ctx);

// Send up to len mu-law playback bytes to the baseband (B5 opt 7). Returns
// the bytes accepted (0..len); partial/zero means the FIFO had less room and
// the remainder stays queued for the next capture frame.
typedef uint8_t (*rt4d_audio_stream_out_fn)(const uint8_t *ulaw, uint8_t len, void *ctx);

typedef struct {
	uint32_t capture_frames;	// 10 ms D1 08 frames consumed
	uint32_t blocks;		// 20 ms callbacks run
	uint32_t play_chunks;		// B5 opt 7 chunks accepted
	uint32_t play_bytes;		// mu-law playback bytes accepted
	uint32_t play_blocked;		// chunks the baseband accepted none of
	uint32_t out_overflows;		// 20 ms blocks dropped: playback ring full
	uint32_t out_discarded;		// queued playback bytes dropped by route off
	uint16_t out_pending_max;	// peak queued playback bytes
} rt4d_audio_stream_stats_t;

typedef struct {
	rt4d_audio_stream_block_fn block;
	void *block_ctx;
	rt4d_audio_stream_out_fn out;
	void *out_ctx;
	int16_t mic[RT4D_AUDIO_BLOCK_LEN];
	uint16_t mic_len;
	uint8_t out_ring[RT4D_AUDIO_OUT_RING];
	uint16_t out_head, out_tail, out_count;
	bool running;
	bool speaker;
	rt4d_audio_stream_stats_t stats;
} rt4d_audio_stream_t;

// Start the 20 ms block stream. cb is required; out may be NULL (frames count
// only). No hardware calls: the caller routes capture frames into
// rt4d_audio_stream_capture() and handles the playback callback.
bool rt4d_audio_stream_start(rt4d_audio_stream_t *s, rt4d_audio_stream_block_fn cb, void *ctx,
			     rt4d_audio_stream_out_fn out, void *out_ctx);
// Stop: clears partial input and queued playback.
void rt4d_audio_stream_stop(rt4d_audio_stream_t *s);
// Speaker PCM route (hal_audio_t.speaker_pcm): off discards pending playback
// and suppresses B5 opt 7 sends; on lets the callback's speaker samples queue.
void rt4d_audio_stream_speaker(rt4d_audio_stream_t *s, bool on);
// Feed one 80-byte/10 ms mu-law capture frame. Every second frame runs the
// 20 ms block callback and queues its speaker output. This also attempts one
// <=80-byte playback chunk, pacing B5 opt 7 to the 10 ms capture cadence.
// Returns the number of 20 ms blocks produced (0 or 1).
uint8_t rt4d_audio_stream_capture(rt4d_audio_stream_t *s, const uint8_t ulaw[RT4D_AUDIO_CAPTURE_LEN]);
// Attempt to send one queued playback chunk (at most 80 bytes). Returns bytes
// accepted. Normally called by rt4d_audio_stream_capture.
uint8_t rt4d_audio_stream_pump(rt4d_audio_stream_t *s);
uint16_t rt4d_audio_stream_pending(const rt4d_audio_stream_t *s);
void rt4d_audio_stream_get_stats(const rt4d_audio_stream_t *s, rt4d_audio_stream_stats_t *out);

#endif
