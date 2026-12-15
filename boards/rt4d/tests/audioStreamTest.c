// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host test for RT-4D HF6853 audio-stream framing (D1 08 frames -> 20 ms block -> B5 opt 7 pacing).
#include <stdio.h>
#include <string.h>

#include "audio_bridge.h"
#include "audio_stream.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

typedef struct {
	uint8_t sent[1024];
	int sent_len;
	int calls;
	uint8_t accept_limit;	// 0 = all, else max bytes per call
	int fail_calls;		// return 0 for this many calls first
	int partial_calls;	// accept only limit bytes for this many calls
} out_sink_t;

static uint8_t sink_out(const uint8_t *ulaw, uint8_t len, void *ctx)
{
	out_sink_t *o = ctx;
	o->calls++;
	if (o->fail_calls > 0) {
		o->fail_calls--;
		return 0u;
	}
	uint8_t take = len;
	if (o->partial_calls > 0 && o->accept_limit != 0u && take > o->accept_limit) {
		take = o->accept_limit;
	}
	if (o->partial_calls > 0) {
		o->partial_calls--;
	}
	if (o->sent_len + take > (int)sizeof(o->sent)) {
		return 0u;
	}
	memcpy(o->sent + o->sent_len, ulaw, take);
	o->sent_len += take;
	return take;
}

typedef struct {
	int blocks;
	int16_t last_mic[RT4D_AUDIO_BLOCK_LEN];
	int16_t last_spk[RT4D_AUDIO_BLOCK_LEN];
	int16_t mic_peak;
	bool route_on_in_cb;
	rt4d_audio_stream_t *stream;
} block_sink_t;

static void fill_ulaw(uint8_t ulaw[80], int seed)
{
	for (unsigned i = 0; i < 80; i++) {
		ulaw[i] = (uint8_t)(seed + i * 7u);
	}
}

static void block_cb(const int16_t *mic, int16_t *spk, void *ctx)
{
	block_sink_t *b = ctx;
	b->blocks++;
	int16_t peak = 0;
	for (unsigned i = 0; i < RT4D_AUDIO_CAPTURE_LEN; i++) {
		b->last_mic[i] = mic[i];
		int32_t v = mic[i];
		if (v < 0) {
			v = -v;
		}
		if (v > peak) {
			peak = (int16_t)v;
		}
		// Deterministic speaker: half the mic, inverted for odd samples, zeroed at 0.
		spk[i] = (int16_t)((i & 1u) ? (mic[i] / 2) : -(mic[i] / 2));
	}
	b->mic_peak = peak;
	for (unsigned i = RT4D_AUDIO_CAPTURE_LEN; i < RT4D_AUDIO_BLOCK_LEN; i++) {
		int16_t v = (int16_t)((i - 80u) * 20);
		spk[i] = v;
		b->last_mic[i] = mic[i];
	}
	memcpy(b->last_spk, spk, sizeof(b->last_spk));
	if (b->route_on_in_cb && b->stream != NULL) {
		rt4d_audio_stream_speaker(b->stream, true);
	}
}

static int test_block_and_paced_playback(void)
{
	rt4d_audio_stream_t s;
	block_sink_t b = {0};
	out_sink_t o = {0};
	uint8_t ulaw0[80], ulaw1[80];

	b.stream = &s;
	CHECK(!rt4d_audio_stream_start(&s, NULL, &b, sink_out, &o));
	CHECK(!rt4d_audio_stream_start(NULL, block_cb, &b, sink_out, &o));
	CHECK(rt4d_audio_stream_start(&s, block_cb, &b, sink_out, &o));
	CHECK(rt4d_audio_stream_pending(&s) == 0u);

	fill_ulaw(ulaw0, 0x10);
	fill_ulaw(ulaw1, 0x70);
	CHECK(rt4d_audio_stream_capture(&s, ulaw0) == 0u);
	CHECK(b.blocks == 0 && o.calls == 0 && rt4d_audio_stream_pending(&s) == 0u);
	CHECK(rt4d_audio_stream_capture(&s, ulaw1) == 1u);
	CHECK(b.blocks == 1);
	// Mic block is the decoded D1 frames, in order.
	for (unsigned i = 0; i < 80; i++) {
		CHECK(b.last_mic[i] == rt4d_ulaw_decode(ulaw0[i]));
		CHECK(b.last_mic[80 + i] == rt4d_ulaw_decode(ulaw1[i]));
	}
	CHECK(b.mic_peak > 0);
	// Speaker route off: the callback ran but no playback was queued/sent.
	CHECK(o.calls == 0 && rt4d_audio_stream_pending(&s) == 0u);
	rt4d_audio_stream_stats_t st;
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.capture_frames == 2u && st.blocks == 1u && st.play_bytes == 0u);

	// The block output is encoded and paced as 80-byte B5 opt 7 chunks: one per 10 ms frame.
	rt4d_audio_stream_speaker(&s, true);
	CHECK(rt4d_audio_stream_capture(&s, ulaw0) == 0u);	// partial 10 ms input
	CHECK(b.blocks == 1 && o.calls == 0);
	CHECK(rt4d_audio_stream_capture(&s, ulaw1) == 1u);
	CHECK(b.blocks == 2 && o.calls == 1 && o.sent_len == 80 && rt4d_audio_stream_pending(&s) == 80u);
	// First chunk: encoded callback speaker samples 0..79.
	for (unsigned i = 0; i < 80; i++) {
		CHECK(o.sent[i] == rt4d_ulaw_encode(b.last_spk[i]));
	}
	CHECK(rt4d_audio_stream_capture(&s, ulaw0) == 0u);	// next 10 ms: drains second chunk
	CHECK(o.calls == 2 && o.sent_len == 160 && rt4d_audio_stream_pending(&s) == 0u);
	for (unsigned i = 0; i < 80; i++) {
		CHECK(o.sent[80 + i] == rt4d_ulaw_encode(b.last_spk[80 + i]));
	}
	// The next 10 ms frame completes the next 20 ms block, queues its output and sends its first chunk.
	CHECK(rt4d_audio_stream_capture(&s, ulaw1) == 1u);
	CHECK(b.blocks == 3 && o.calls == 3 && o.sent_len == 240 && rt4d_audio_stream_pending(&s) == 80u);

	// Inside the callback the voice path may turn the route on (speaker_pcm(true)):
	// the callback's output must then queue on that same block.
	rt4d_audio_stream_stop(&s);
	memset(&b, 0, sizeof(b));
	memset(&o, 0, sizeof(o));
	b.route_on_in_cb = true;
	b.stream = &s;
	CHECK(rt4d_audio_stream_start(&s, block_cb, &b, sink_out, &o));
	CHECK(rt4d_audio_stream_capture(&s, ulaw0) == 0u);
	CHECK(rt4d_audio_stream_capture(&s, ulaw1) == 1u);
	CHECK(s.speaker && o.calls == 1 && o.sent_len == 80 && rt4d_audio_stream_pending(&s) == 80u);
	CHECK(rt4d_audio_stream_capture(&s, ulaw0) == 0u && o.sent_len == 160);

	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.capture_frames == 3u && st.blocks == 1u && st.play_chunks == 2u && st.play_bytes == 160u);
	return 0;
}

static int test_partial_blocked_and_route_off(void)
{
	rt4d_audio_stream_t s;
	block_sink_t b = {0};
	out_sink_t o = {0};
	uint8_t f[80];

	b.stream = &s;
	fill_ulaw(f, 0x20);
	CHECK(rt4d_audio_stream_start(&s, block_cb, &b, sink_out, &o));
	rt4d_audio_stream_speaker(&s, true);

	// Baseband FIFO temporarily full: chunk 1 is refused, remains queued.
	o.fail_calls = 1;
	CHECK(rt4d_audio_stream_capture(&s, f) == 0u);
	CHECK(rt4d_audio_stream_capture(&s, f) == 1u);
	CHECK(o.calls == 1 && o.sent_len == 0 && rt4d_audio_stream_pending(&s) == 160u);
	rt4d_audio_stream_stats_t st;
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.play_blocked == 1u && st.play_chunks == 0u);

	// Next arrival retries the same first chunk (no loss/reorder).
	CHECK(rt4d_audio_stream_capture(&s, f) == 0u);
	CHECK(o.sent_len == 80 && rt4d_audio_stream_pending(&s) == 80u);
	for (unsigned i = 0; i < 80; i++) {
		CHECK(o.sent[i] == rt4d_ulaw_encode(b.last_spk[i]));
	}
	// A partial accept (30 bytes) leaves the rest queued and advances the tail by 30 only.
	o.partial_calls = 1;
	o.accept_limit = 30u;
	CHECK(rt4d_audio_stream_capture(&s, f) == 1u);	// next block: 80 old + 160 new queued
	CHECK(o.sent_len == 110 && rt4d_audio_stream_pending(&s) == 210u);
	CHECK(o.sent[80] == rt4d_ulaw_encode(b.last_spk[80]));
	CHECK(o.sent[109] == rt4d_ulaw_encode(b.last_spk[109]));
	// Drain by pumping directly (without producing another block): 80 + 80 + 50 bytes.
	CHECK(rt4d_audio_stream_pump(&s) == 80u && rt4d_audio_stream_pending(&s) == 130u);
	CHECK(rt4d_audio_stream_pump(&s) == 80u && rt4d_audio_stream_pending(&s) == 50u);
	CHECK(rt4d_audio_stream_pump(&s) == 50u && rt4d_audio_stream_pending(&s) == 0u);
	CHECK(o.sent_len == 320);

	// Turn route off with pending output: discarded, not played on the next call.
	CHECK(rt4d_audio_stream_capture(&s, f) == 0u);	// partial input, nothing queued
	CHECK(rt4d_audio_stream_capture(&s, f) == 1u);	// block, first 80-byte chunk sent, 80 remain
	CHECK(rt4d_audio_stream_pending(&s) == 80u);
	rt4d_audio_stream_speaker(&s, false);
	CHECK(rt4d_audio_stream_pending(&s) == 0u);
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.out_discarded == 80u && st.play_bytes == 400u);
	int sent_before = o.sent_len;
	CHECK(rt4d_audio_stream_capture(&s, f) == 0u);
	CHECK(o.sent_len == sent_before);
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.play_bytes == 400u);

	// Stop drops anything queued and ignores further capture.
	rt4d_audio_stream_speaker(&s, true);
	CHECK(rt4d_audio_stream_capture(&s, f) == 1u);	// block, sends 80, 80 pending
	CHECK(rt4d_audio_stream_pending(&s) == 80u);
	rt4d_audio_stream_stop(&s);
	CHECK(!s.running && rt4d_audio_stream_pending(&s) == 0u);
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.out_discarded == 160u);
	CHECK(rt4d_audio_stream_capture(&s, f) == 0u);
	CHECK(!s.speaker);
	return 0;
}

static int test_ring_overflow(void)
{
	rt4d_audio_stream_t s;
	block_sink_t b = {0};
	out_sink_t o = {0};
	uint8_t f[80];

	b.stream = &s;
	fill_ulaw(f, 0x33);
	o.fail_calls = 1000;	// baseband never accepts
	CHECK(rt4d_audio_stream_start(&s, block_cb, &b, sink_out, &o));
	rt4d_audio_stream_speaker(&s, true);
	// 2 blocks fill the 320-byte ring; the third is dropped and counted.
	for (unsigned i = 0; i < 6; i++) {
		CHECK(rt4d_audio_stream_capture(&s, f) == (i & 1u));
	}
	CHECK(rt4d_audio_stream_pending(&s) == 320u);
	rt4d_audio_stream_stats_t st;
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.blocks == 3u && st.out_overflows == 1u && st.out_pending_max == 320u);
	CHECK(st.play_blocked >= 3u);

	// Once the baseband frees room the two queued blocks drain in order.
	o.fail_calls = 0;
	for (unsigned i = 0; i < 4; i++) {
		CHECK(rt4d_audio_stream_pump(&s) == 80u);
	}
	CHECK(rt4d_audio_stream_pending(&s) == 0u);
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.play_bytes == 320u);
	return 0;
}

int main(void)
{
	if (test_block_and_paced_playback() || test_partial_blocked_and_route_off() ||
	    test_ring_overflow()) {
		return 1;
	}
	printf("audioStreamTest: ok\n");
	return 0;
}
