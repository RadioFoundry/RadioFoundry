// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host test for HF6853 audio service glue (D1 08 queue -> 20 ms stream -> paced B5 opt 7 with FIFO free).
#include <stdio.h>
#include <string.h>

#include "audio_bridge.h"
#include "audio_service.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

typedef struct {
	uint8_t frames[8][RT4D_AUDIO_CAPTURE_LEN];
	int nframes, pos;
	int pops;
} cap_fake_t;

typedef struct {
	uint8_t played[1024];
	int played_len;
	int normal_calls, query_calls;
	uint8_t free_bytes;
	bool fail_normal, query_fail;
} play_fake_t;

typedef struct {
	cap_fake_t cap;
	play_fake_t play;
	int blocks;
	uint8_t expected[8][RT4D_AUDIO_BLOCK_LEN];
} fixture_t;

static bool fake_pop(uint8_t ulaw[RT4D_AUDIO_CAPTURE_LEN], void *ctx)
{
	fixture_t *f = ctx;
	if (f->cap.pos >= f->cap.nframes) {
		return false;
	}
	f->cap.pops++;
	memcpy(ulaw, f->cap.frames[f->cap.pos++], RT4D_AUDIO_CAPTURE_LEN);
	return true;
}

static bool fake_play(const uint8_t *ulaw, uint8_t len, uint8_t *free_out, void *ctx)
{
	fixture_t *f = ctx;
	if (len == 0u) {
		f->play.query_calls++;
		if (f->play.query_fail) {
			return false;
		}
		*free_out = f->play.free_bytes;
		return true;
	}
	f->play.normal_calls++;
	if (f->play.fail_normal || ulaw == NULL || len > f->play.free_bytes) {
		return false;
	}
	if (f->play.played_len + len > (int)sizeof(f->play.played)) {
		return false;
	}
	memcpy(f->play.played + f->play.played_len, ulaw, len);
	f->play.played_len += len;
	f->play.free_bytes = (uint8_t)(f->play.free_bytes - len);
	*free_out = f->play.free_bytes;
	return true;
}

static void fake_block(const int16_t *mic, int16_t *spk, void *ctx)
{
	fixture_t *f = ctx;
	if (f->blocks >= 8) {
		return;
	}
	for (unsigned i = 0; i < RT4D_AUDIO_BLOCK_LEN; i++) {
		int16_t v = (int16_t)((i < RT4D_AUDIO_CAPTURE_LEN ? mic[i] / 2 :
				       (int16_t)((i - RT4D_AUDIO_CAPTURE_LEN) * 17)) +
				      (int16_t)(f->blocks * 3));
		spk[i] = v;
		f->expected[f->blocks][i] = rt4d_ulaw_encode(v);
	}
	f->blocks++;
}

static void enqueue(fixture_t *f, int seed)
{
	if (f->cap.nframes >= 8) {
		return;
	}
	for (unsigned i = 0; i < RT4D_AUDIO_CAPTURE_LEN; i++) {
		f->cap.frames[f->cap.nframes][i] = (uint8_t)(seed + i * 5u);
	}
	f->cap.nframes++;
}

static bool played_matches(const fixture_t *f)
{
	for (int i = 0; i < f->play.played_len; i++) {
		int block = i / (int)RT4D_AUDIO_BLOCK_LEN;
		int off = i % (int)RT4D_AUDIO_BLOCK_LEN;
		if (block >= f->blocks || f->play.played[i] != f->expected[block][off]) {
			printf("played mismatch at %d (block %d off %d)\n", i, block, off);
			return false;
		}
	}
	return true;
}

static int test_basic_pacing_and_fifo_refresh(void)
{
	fixture_t f;
	memset(&f, 0, sizeof(f));
	f.play.free_bytes = 127u;
	rt4d_audio_service_t s;
	rt4d_audio_service_ops_t ops = { .pop_capture = fake_pop, .play = fake_play };
	rt4d_audio_service_stats_t st;
	rt4d_audio_stream_stats_t sst;

	CHECK(!rt4d_audio_service_init(NULL, &ops, &f));
	CHECK(!rt4d_audio_service_init(&s, NULL, &f));
	CHECK(rt4d_audio_service_init(&s, &ops, &f));
	CHECK(!rt4d_audio_service_start(&s, NULL, &f));
	CHECK(rt4d_audio_service_start(&s, fake_block, &f));
	rt4d_audio_service_speaker(&s, true);

	// First 20 ms block: FIFO has 127 bytes free, first 80-byte playback chunk goes out.
	enqueue(&f, 0x10);
	enqueue(&f, 0x60);
	CHECK(rt4d_audio_service_poll(&s) == 1u);
	CHECK(f.cap.pops == 2 && f.cap.pos == 2 && f.blocks == 1);
	CHECK(f.play.normal_calls == 1 && f.play.played_len == 80 && f.play.free_bytes == 47);
	CHECK(rt4d_audio_stream_pending(&s.stream) == 80u);
	CHECK(played_matches(&f));
	rt4d_audio_service_get_stats(&s, &st);
	CHECK(st.frames_in == 2u && st.blocks == 1u && st.fifo_queries == 0u && st.play_fail == 0u);

	// Next 10 ms frame drains the second chunk, but only 47 FIFO bytes fit: partial accept.
	// That fills the FIFO, so the service immediately asks for the free count and sees 0.
	enqueue(&f, 0x20);
	CHECK(rt4d_audio_service_poll(&s) == 0u);
	CHECK(f.blocks == 1 && f.play.normal_calls == 2 && f.play.played_len == 127);
	CHECK(f.play.free_bytes == 0 && f.play.query_calls == 1);
	CHECK(rt4d_audio_stream_pending(&s.stream) == 33u);
	CHECK(played_matches(&f));

	// FIFO drains and 100 bytes are free: the next poll refreshes the count and flushes the 33 pending bytes.
	f.play.free_bytes = 100u;
	CHECK(rt4d_audio_service_poll(&s) == 0u);
	CHECK(f.play.query_calls == 2 && f.play.normal_calls == 3);
	CHECK(f.play.played_len == 160 && f.play.free_bytes == 67);
	CHECK(rt4d_audio_stream_pending(&s.stream) == 0u);
	CHECK(played_matches(&f));
	rt4d_audio_service_get_stats(&s, &st);
	CHECK(st.frames_in == 3u && st.blocks == 1u && st.fifo_queries == 2u && st.fifo_query_fail == 0u);
	rt4d_audio_service_get_stream_stats(&s, &sst);
	CHECK(sst.capture_frames == 3u && sst.blocks == 1u && sst.play_bytes == 160u);

	// A failed free-space query keeps the pending chunk and retries on the next poll.
	// The new block first accepts the 67 remaining FIFO bytes (filling it), then the query fails.
	f.play.query_fail = true;
	enqueue(&f, 0x30);
	enqueue(&f, 0x70);
	CHECK(rt4d_audio_service_poll(&s) == 1u);
	CHECK(f.blocks == 2 && f.play.normal_calls == 4 && f.play.played_len == 227);
	CHECK(f.play.free_bytes == 0 && f.play.query_calls == 3);
	CHECK(rt4d_audio_stream_pending(&s.stream) == 93u);
	rt4d_audio_service_get_stats(&s, &st);
	CHECK(st.fifo_query_fail == 1u && st.fifo_queries == 2u);
	f.play.query_fail = false;
	f.play.free_bytes = 50u;
	CHECK(rt4d_audio_service_poll(&s) == 0u);
	CHECK(f.play.query_calls == 4 && f.play.normal_calls == 5);
	CHECK(f.play.played_len == 277 && f.play.free_bytes == 0);
	CHECK(rt4d_audio_stream_pending(&s.stream) == 43u);
	CHECK(played_matches(&f));
	rt4d_audio_service_get_stats(&s, &st);
	CHECK(st.frames_in == 5u && st.blocks == 2u && st.fifo_queries == 3u && st.fifo_query_fail == 1u);
	CHECK(st.play_fail == 0u);
	return 0;
}

static int test_play_failure_retry_and_stop(void)
{
	fixture_t f;
	memset(&f, 0, sizeof(f));
	f.play.free_bytes = 127u;
	rt4d_audio_service_t s;
	rt4d_audio_service_ops_t ops = { .pop_capture = fake_pop, .play = fake_play };
	rt4d_audio_service_stats_t st;
	rt4d_audio_stream_stats_t sst;

	CHECK(rt4d_audio_service_init(&s, &ops, &f));
	CHECK(rt4d_audio_service_start(&s, fake_block, &f));
	rt4d_audio_service_speaker(&s, true);

	// Baseband send fails: block output stays queued, no bytes marked played.
	f.play.fail_normal = true;
	enqueue(&f, 0x40);
	enqueue(&f, 0x50);
	CHECK(rt4d_audio_service_poll(&s) == 1u);
	CHECK(f.blocks == 1 && f.play.normal_calls == 1 && f.play.played_len == 0);
	CHECK(rt4d_audio_stream_pending(&s.stream) == 160u);
	rt4d_audio_service_get_stats(&s, &st);
	CHECK(st.play_fail == 1u);

	// Next capture frame retries the first chunk without loss/reorder.
	f.play.fail_normal = false;
	enqueue(&f, 0x41);
	CHECK(rt4d_audio_service_poll(&s) == 0u);
	CHECK(f.play.normal_calls == 2 && f.play.played_len == 80);
	CHECK(rt4d_audio_stream_pending(&s.stream) == 80u);
	CHECK(played_matches(&f));

	// Stop drops pending playback and ignores further frames.
	rt4d_audio_service_stop(&s);
	CHECK(!s.started && rt4d_audio_stream_pending(&s.stream) == 0u);
	rt4d_audio_service_get_stream_stats(&s, &sst);
	CHECK(sst.out_discarded == 80u);
	int pops_before = f.cap.pops;
	enqueue(&f, 0x42);
	CHECK(rt4d_audio_service_poll(&s) == 0u);
	CHECK(f.cap.pops == pops_before);
	return 0;
}

int main(void)
{
	if (test_basic_pacing_and_fifo_refresh() || test_play_failure_retry_and_stop()) {
		return 1;
	}
	printf("audioServiceTest: ok\n");
	return 0;
}
