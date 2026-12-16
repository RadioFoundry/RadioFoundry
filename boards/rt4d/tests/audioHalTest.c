// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host test for the RT-4D PCM audio HAL over an injected HF6853 bridge transport: hal_audio_t start/stop, speaker
// route, 10 ms capture frames -> 20 ms block callback (mic in / speaker out), paced B5 opt 7 playback chunks,
// FIFO free refresh after full, partial acceptance and query/send failure accounting.
#include <stdio.h>
#include <string.h>

#include "audio_bridge.h"
#include "audio_hal.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: " #c " ", __FILE__, __LINE__); printf("" __VA_ARGS__); printf("\n"); } } while (0)

typedef struct {
	uint8_t frames[16][RT4D_AUDIO_CAPTURE_LEN];
	int nframes, pos;
	int blocks;
	int16_t last_mic[RT4D_AUDIO_BLOCK_LEN];
	uint8_t played[512];
	int played_len;
	int sends, queries;
	uint8_t free_bytes;	// FIFO free bytes the fake transport has now
	uint8_t query_free;	// what the B5 opt 5 free-count query answers
	bool query_fail;
	bool send_fail;
	bool mode2400_seen;
	uint8_t sent_chunk[RT4D_AUDIO_PLAYBACK_MAX];
	int sent_chunk_len;
} fake_t;

static fake_t f;

static bool fake_pop(uint8_t ulaw[RT4D_AUDIO_CAPTURE_LEN])
{
	if (f.pos >= f.nframes) {
		return false;
	}
	memcpy(ulaw, f.frames[f.pos++], RT4D_AUDIO_CAPTURE_LEN);
	return true;
}

static bool fake_send(const uint8_t *ulaw, uint8_t len, uint8_t *free_out)
{
	f.sends++;
	if (f.send_fail || ulaw == NULL || len == 0 || len > f.free_bytes || len > RT4D_AUDIO_PLAYBACK_MAX) {
		return false;
	}
	if (f.played_len + len > (int)sizeof(f.played)) {
		return false;
	}
	memcpy(f.played + f.played_len, ulaw, len);
	f.played_len += len;
	memcpy(f.sent_chunk, ulaw, len);
	f.sent_chunk_len = len;
	f.free_bytes = (uint8_t)(f.free_bytes - len);
	*free_out = f.free_bytes;
	return true;
}

static bool fake_query(bool mode2400, uint8_t *free_out)
{
	f.queries++;
	f.mode2400_seen = mode2400;
	if (f.query_fail) {
		return false;
	}
	f.free_bytes = f.query_free;
	*free_out = f.query_free;
	return true;
}

static const rt4d_audio_hal_ops_t ops = { fake_pop, fake_send, fake_query };

static void block_cb(const int16_t *mic, int16_t *spk, void *ctx)
{
	(void)ctx;
	spk[0] = 1000;
	spk[1] = -1000;
	for (unsigned i = 2; i < RT4D_AUDIO_BLOCK_LEN; i++) {
		spk[i] = 0;
	}
	for (unsigned i = 0; i < RT4D_AUDIO_BLOCK_LEN; i++) {
		f.last_mic[i] = mic[i];
	}
	f.blocks++;
}

static void reset(void)
{
	memset(&f, 0, sizeof(f));
	f.free_bytes = 127u;
	f.query_free = 127u;
	rt4d_audio_hal_bind(&ops);
	rt4d_audio_hal_set_mode(false);
}

static void queue_frame(uint8_t value)
{
	int n = f.nframes++;
	for (unsigned i = 0; i < RT4D_AUDIO_CAPTURE_LEN; i++) {
		f.frames[n][i] = value;
	}
}

static void queue_block_frames(uint8_t a, uint8_t b)
{
	queue_frame(a);
	queue_frame(b);
}

static void test_start_stop_and_block(void)
{
	rt4d_audio_service_stats_t svc;
	rt4d_audio_stream_stats_t st;

	reset();
	CHECK(!rt4d_audio_hal_streaming(), "idle after bind");
	CHECK(!rt4d_audio.start(NULL, NULL), "start refuses a NULL callback");
	CHECK(rt4d_audio.start(block_cb, NULL), "start accepts the block callback");
	CHECK(rt4d_audio_hal_streaming(), "streaming after start");
	CHECK(!rt4d_audio.start(block_cb, NULL), "second start refused while streaming");
	CHECK(rt4d_audio_hal_poll() == 0, "no frames: no block");

	// One 10 ms capture frame is half a 20 ms block.
	queue_frame(0x80u);
	CHECK(rt4d_audio_hal_poll() == 0, "one frame does not complete a block");
	CHECK(f.blocks == 0 && f.sends == 0, "one frame: no callback, no playback");
	// The second frame completes the block: mic decoded into last_mic; speaker route off queues nothing.
	queue_frame(0x00u);
	CHECK(rt4d_audio_hal_poll() == 1, "second frame produces a block");
	CHECK(f.blocks == 1, "callback ran once");
	CHECK(f.last_mic[0] == rt4d_ulaw_decode(0x80u) && f.last_mic[79] == rt4d_ulaw_decode(0x80u),
	      "first frame mic decoded in the first half");
	CHECK(f.last_mic[80] == rt4d_ulaw_decode(0x00u) && f.last_mic[159] == rt4d_ulaw_decode(0x00u),
	      "second frame mic decoded in the second half");
	CHECK(f.sends == 0 && f.played_len == 0, "speaker route off queued nothing");
	rt4d_audio_hal_get_stats(&svc, &st);
	CHECK(svc.frames_in == 2 && svc.blocks == 1 && svc.play_fail == 0, "service stats");
	CHECK(st.blocks == 1 && st.capture_frames == 2 && st.play_chunks == 0, "stream counters");

	// Speaker route on: the callback's speaker block is mu-law encoded and paced out as one 80-byte chunk.
	rt4d_audio.speaker_pcm(true);
	queue_block_frames(0x40u, 0x40u);
	CHECK(rt4d_audio_hal_poll() == 1, "next block");
	CHECK(f.blocks == 2 && f.sends == 1, "one playback chunk sent");
	CHECK(f.sent_chunk_len == RT4D_AUDIO_OUT_CHUNK, "80-byte chunk (10 ms), got %d", f.sent_chunk_len);
	CHECK(f.played[0] == rt4d_ulaw_encode((int16_t)1000) && f.played[1] == rt4d_ulaw_encode((int16_t)-1000) &&
	      f.played[2] == rt4d_ulaw_encode((int16_t)0), "speaker mu-law encode");
	CHECK(f.free_bytes == 47u, "FIFO free count updated from the ACK: %u", (unsigned)f.free_bytes);
	CHECK(rt4d_audio_hal_poll() == 0 && f.sends == 1, "idle poll does nothing");

	// Stop discards queued audio; restart starts clean.
	rt4d_audio.stop();
	CHECK(!rt4d_audio_hal_streaming(), "stopped");
	CHECK(rt4d_audio_hal_poll() == 0, "poll after stop");
	rt4d_audio.speaker_pcm(false);
	CHECK(rt4d_audio.start(block_cb, NULL), "restart");
	CHECK(f.blocks == 2 && f.played_len == RT4D_AUDIO_OUT_CHUNK, "restart did not replay old audio");
	rt4d_audio.stop();
}

static void test_partial_and_fifo_refresh(void)
{
	rt4d_audio_service_stats_t svc;
	rt4d_audio_stream_stats_t st;

	reset();
	rt4d_audio.start(block_cb, NULL);
	rt4d_audio.speaker_pcm(true);
	// First block: 80 bytes sent, FIFO reports 47 free (127 - 80). The 20 ms block has 80 bytes still queued.
	queue_block_frames(0x40u, 0x40u);
	CHECK(rt4d_audio_hal_poll() == 1, "first block");
	CHECK(f.sends == 1 && f.played_len == 80 && f.free_bytes == 47u, "first 80-byte chunk sent: %d",
	      f.played_len);

	// Second block: speaker ring now holds 80 (first block) + 160 (second) = 240; the FIFO has 47 bytes free so the
	// capture pump sends a 47-byte partial chunk (leaving 193 queued); the full-FIFO refresh after the block asks
	// B5 opt 5 (4800 sym/s) and flushes one 80-byte chunk when the query answers 127.
	queue_block_frames(0x41u, 0x41u);
	CHECK(rt4d_audio_hal_poll() == 1, "second block");
	CHECK(f.sends == 3 && f.played_len == 207, "partial 47 + refreshed 80 bytes: len=%d sends=%d", f.played_len,
	      f.sends);
	CHECK(f.queries == 1 && !f.mode2400_seen, "one free-count query, 4800 sym/s mode");
	CHECK(f.sent_chunk_len == 80 && f.free_bytes == 47u, "last chunk 80 bytes, 47 free");
	// Next 10 ms capture frame pumps one more chunk (the 10 ms pacing), the FIFO empties, the refresh query gives
	// room and the remaining 66 bytes go out: both 20 ms blocks (320 bytes) are drained in order.
	queue_frame(0x42u);
	CHECK(rt4d_audio_hal_poll() == 0, "third frame no new block");
	CHECK(f.sends == 5 && f.played_len == 320 && f.queries == 2 && f.free_bytes == 61u,
	      "drained two blocks: sends=%d len=%d q=%d free=%u", f.sends, f.played_len, f.queries,
	      (unsigned)f.free_bytes);
	rt4d_audio_hal_get_stats(&svc, &st);
	CHECK(svc.frames_in == 5 && svc.blocks == 2 && svc.fifo_queries == 2, "service stats");
	CHECK(svc.fifo_query_fail == 0 && svc.play_fail == 0, "no failures");
	// One pump sees the FIFO full before the end-of-poll refresh and is counted as blocked (no bytes lost).
	CHECK(st.play_chunks == 5 && st.play_bytes == 320 && st.play_blocked == 1 && st.out_overflows == 0,
	      "stream playback counters: chunks=%u bytes=%u blocked=%u overflows=%u", (unsigned)st.play_chunks,
	      (unsigned)st.play_bytes, (unsigned)st.play_blocked, (unsigned)st.out_overflows);
	// Check speaker ordering: block 1's 160 bytes (pattern blocks identical here) and block 2's are all valid mu-law
	// for the pattern; first two bytes match the callback's 1000/-1000 levels.
	CHECK(f.played[0] == rt4d_ulaw_encode((int16_t)1000) &&
	      f.played[1] == rt4d_ulaw_encode((int16_t)-1000), "order kept across chunks");
	rt4d_audio.stop();
}

static void test_mode_query_and_failures(void)
{
	rt4d_audio_service_stats_t svc;

	// Bring the service's FIFO free count to zero with one accepted block (fake free 80 -> 0), pending 80 bytes.
	reset();
	f.free_bytes = 80u;
	f.query_free = 0u;
	rt4d_audio.start(block_cb, NULL);
	rt4d_audio.speaker_pcm(true);
	queue_block_frames(0x10u, 0x10u);
	CHECK(rt4d_audio_hal_poll() == 1, "fill-to-zero block");
	// During that poll the capture pump sent 80 (free now 0) and the end-of-poll refresh asked once (answered 0).
	CHECK(f.queries == 1 && f.played_len == 80, "first block sent and refreshed once: q=%d len=%d", f.queries,
	      f.played_len);
	// Mode 2400 reaches the next query: the FIFO is full (0 free) and 80 bytes remain queued.
	rt4d_audio_hal_set_mode(true);
	f.queries = 0;
	f.mode2400_seen = false;
	queue_block_frames(0x11u, 0x11u);
	CHECK(rt4d_audio_hal_poll() == 1, "block with full FIFO");
	CHECK(f.queries == 1 && f.mode2400_seen, "2400 sym/s mode reaches B5 opt 5 query");
	CHECK(f.sends == 1 && f.played_len == 80, "no send while FIFO free is 0 (play_blocked, not play_fail)");
	rt4d_audio_hal_get_stats(&svc, NULL);
	CHECK(svc.fifo_queries == 2 && svc.fifo_query_fail == 0 && svc.play_fail == 0, "successful empty queries");
	// Give the FIFO room; a poll with no frames refreshes and flushes one queued chunk.
	f.query_free = 127u;
	CHECK(rt4d_audio_hal_poll() == 0, "flush poll");
	CHECK(f.queries == 2 && f.sent_chunk_len == 80 && f.played_len == 160, "queued chunk flushed after refresh");
	rt4d_audio.stop();

	// Query failure is counted and stops the flush.
	reset();
	f.query_fail = true;
	f.free_bytes = 80u;
	rt4d_audio.start(block_cb, NULL);
	rt4d_audio.speaker_pcm(true);
	queue_block_frames(0x10u, 0x10u);
	CHECK(rt4d_audio_hal_poll() == 1, "block with failing query");
	rt4d_audio_hal_get_stats(&svc, NULL);
	CHECK(f.queries == 1 && svc.fifo_query_fail == 1 && svc.fifo_queries == 0, "query failure counted");
	CHECK(f.played_len == 80, "nothing flushed after failed query");
	rt4d_audio.stop();

	// Playback send failure is counted as play_fail.
	reset();
	f.send_fail = true;
	rt4d_audio.start(block_cb, NULL);
	rt4d_audio.speaker_pcm(true);
	queue_block_frames(0x10u, 0x10u);
	CHECK(rt4d_audio_hal_poll() == 1, "block with failing send");
	rt4d_audio_hal_get_stats(&svc, NULL);
	CHECK(svc.play_fail == 1 && svc.frames_in == 2 && svc.blocks == 1, "send failure counted");
	CHECK(f.played_len == 0, "nothing played after failed send");
	rt4d_audio.stop();
}

int main(void)
{
	test_start_stop_and_block();
	test_partial_and_fifo_refresh();
	test_mode_query_and_failures();
	printf("rt4dAudioHalTest: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
