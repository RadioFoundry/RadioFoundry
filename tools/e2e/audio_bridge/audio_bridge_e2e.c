// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host-only end-to-end test of the RT-4D HF6853 8 kHz mu-law audio path:
// synthetic voice -> G.711 -> D1 08 capture payload -> 20 ms stream block
// (pass-through codec) -> B5 opt 7 playback frames -> decoded PCM checks.
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "audio_bridge.h"
#include "audio_stream.h"
#include "baseband_rt4d.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define VOICE_RATE	8000
#define VOICE_FRAMES	40u	// 400 ms of 10 ms / 80-sample capture frames
#define VOICE_SAMPLES	(VOICE_FRAMES * RT4D_AUDIO_CAPTURE_LEN)
#define SINK_MAX_BYTES	8192u
#define SINK_MAX_CHUNKS	256u

static int g_checks, g_failures;

static void check_at(bool ok, const char *file, int line, const char *expr,
		     const char *fmt, ...)
{
	g_checks++;
	if (ok) {
		return;
	}
	g_failures++;
	printf("FAIL %s:%d: %s: ", file, line, expr);
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf("\n");
}

#define CHECK(c, ...) check_at((c) ? true : false, __FILE__, __LINE__, #c, "" __VA_ARGS__)

static int16_t g_voice[VOICE_SAMPLES];
static uint8_t g_tap[VOICE_FRAMES][RT4D_AUDIO_TAP_LEN];
static uint8_t g_cap[VOICE_FRAMES][RT4D_AUDIO_CAPTURE_LEN];

static void build_voice(void)
{
	double phase = 0.0;

	for (unsigned i = 0; i < VOICE_SAMPLES; i++) {
		double t = (double)i / VOICE_RATE;
		double f0 = 145.0 + 30.0 * sin(2.0 * M_PI * 2.5 * t);
		phase += 2.0 * M_PI * f0 / VOICE_RATE;
		double env = 0.60 + 0.35 * sin(2.0 * M_PI * 1.7 * t + 0.4);
		double s = sin(phase) + 0.55 * sin(2.0 * phase + 0.3) +
			   0.30 * sin(3.0 * phase + 0.8) + 0.15 * sin(5.0 * phase + 1.1);
		double v = 4200.0 * env * s;
		if (v > 32767.0) v = 32767.0;
		if (v < -32768.0) v = -32768.0;
		g_voice[i] = (int16_t)(v >= 0.0 ? v + 0.5 : v - 0.5);
	}
}

static void build_capture_frames(void)
{
	for (unsigned f = 0; f < VOICE_FRAMES; f++) {
		g_tap[f][0] = 0xD1u;
		g_tap[f][1] = 0x08u;
		for (unsigned i = 0; i < RT4D_AUDIO_CAPTURE_LEN; i++) {
			uint8_t code = rt4d_ulaw_encode(g_voice[f * RT4D_AUDIO_CAPTURE_LEN + i]);
			g_tap[f][2u + i] = code;
			g_cap[f][i] = code;
		}
	}
}

static double rms_of(const int16_t *x, size_t n)
{
	double sum = 0.0;
	for (size_t i = 0; i < n; i++) sum += (double)x[i] * (double)x[i];
	return sqrt(sum / (double)n);
}

static double rmse_of(const int16_t *a, const int16_t *b, size_t n)
{
	double sum = 0.0;
	for (size_t i = 0; i < n; i++) {
		double d = (double)a[i] - (double)b[i];
		sum += d * d;
	}
	return sqrt(sum / (double)n);
}

static double snr_db(const int16_t *ref, const int16_t *test, size_t n)
{
	double sig = 0.0, err = 0.0;
	for (size_t i = 0; i < n; i++) {
		double r = (double)ref[i];
		double d = r - (double)test[i];
		sig += r * r;
		err += d * d;
	}
	return err == 0.0 ? 120.0 : 10.0 * log10(sig / err);
}

static uint8_t expected_ulaw(size_t sample_index)
{
	unsigned f = (unsigned)(sample_index / RT4D_AUDIO_CAPTURE_LEN);
	unsigned off = (unsigned)(sample_index % RT4D_AUDIO_CAPTURE_LEN);
	return rt4d_ulaw_encode(rt4d_ulaw_decode(g_cap[f][off]));
}

typedef struct {
	uint8_t played[SINK_MAX_BYTES];
	size_t played_len;
	uint16_t chunk_lens[SINK_MAX_CHUNKS];
	unsigned calls;
	int fail_calls;
	int partial_calls;
	uint8_t partial_limit;
	bool overreport_once;
	bool verify_b5;
	unsigned frames_built;
	unsigned bad_frames;
	unsigned max_chunk;
	bool saw_oversize_chunk;
	uint16_t last_frame_len;
} sink_t;

static uint8_t sink_out(const uint8_t *ulaw, uint8_t len, void *ctx)
{
	sink_t *k = ctx;

	k->calls++;
	if (k->calls <= SINK_MAX_CHUNKS) k->chunk_lens[k->calls - 1u] = len;
	if (len > k->max_chunk) k->max_chunk = len;
	if (len > RT4D_AUDIO_OUT_CHUNK || len > RT4D_AUDIO_PLAYBACK_MAX) k->saw_oversize_chunk = true;
	uint8_t take = len;
	if (k->fail_calls > 0) {
		k->fail_calls--;
		take = 0u;
	} else if (k->partial_calls > 0) {
		k->partial_calls--;
		if (k->partial_limit < take) take = k->partial_limit;
	}
	uint8_t report = take;
	if (k->overreport_once) {
		k->overreport_once = false;
		report = (uint8_t)(len + 7u);
	}
	if (take > 0u) {
		if (k->played_len + take > sizeof(k->played)) return 0u;
		memcpy(k->played + k->played_len, ulaw, take);
		k->played_len += take;
		if (k->verify_b5) {
			uint8_t frame[RT4D_AUDIO_PLAYBACK_MAX + RT4D_BB_OVERHEAD + 4u];
			uint16_t n = rt4d_audio_build_playback(frame, sizeof(frame), ulaw, take);
			uint16_t expect = (uint16_t)(take + 1u + RT4D_BB_OVERHEAD);
			bool ok = (n == expect && n <= RT4D_BB_OVERHEAD + 1u + RT4D_AUDIO_PLAYBACK_MAX);
			if (ok) {
				uint8_t cmd = 0, b2 = 0, b3 = 0;
				const uint8_t *p = NULL;
				uint16_t plen = 0;
				ok = rt4d_baseband_parse(frame, n, &cmd, &b2, &b3, &p, &plen) &&
				     cmd == 0xB5u && b2 == 1u && b3 == 1u &&
				     plen == (uint16_t)(take + 1u) && p[0] == 0x07u &&
				     memcmp(p + 1u, ulaw, take) == 0 &&
				     frame[0] == RT4D_BB_START && frame[1] == 0xB5u &&
				     frame[2] == 1u && frame[3] == 1u &&
				     frame[6] == (uint8_t)((take + 1u) >> 8) &&
				     frame[7] == (uint8_t)(take + 1u) &&
				     frame[8] == 0x07u && frame[n - 1u] == RT4D_BB_END;
			}
			if (ok) k->frames_built++;
			else k->bad_frames++;
			k->last_frame_len = n;
		}
	}
	return report;
}

typedef struct {
	unsigned blocks;
	int16_t last_mic[RT4D_AUDIO_BLOCK_LEN];
} codec_ctx_t;

static void pass_through_cb(const int16_t *mic, int16_t *spk, void *ctx)
{
	codec_ctx_t *c = ctx;

	c->blocks++;
	memcpy(c->last_mic, mic, sizeof(c->last_mic));
	memcpy(spk, mic, RT4D_AUDIO_BLOCK_LEN * sizeof(int16_t));
}

static unsigned expected_mismatches(const uint8_t *buf, size_t len, size_t base)
{
	unsigned bad = 0;
	for (size_t i = 0; i < len; i++)
		if (buf[i] != expected_ulaw(base + i)) bad++;
	return bad;
}

static void test_g711(void)
{
	// Standard vectors matching core/usbaudio/usrp.c.
	static const struct { int16_t pcm; uint8_t code; int16_t dec; } v[] = {
		{ 0, 0xFF, 0 }, { 1000, 0xCE, 988 }, { -1000, 0x4E, -988 },
		{ 12000, 0x98, 11900 }, { -12000, 0x18, -11900 },
		{ 32635, 0x80, 32124 }, { -32635, 0x00, -32124 },
	};
	for (unsigned i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		CHECK(rt4d_ulaw_encode(v[i].pcm) == v[i].code, "vector %u encode", i);
		CHECK(rt4d_ulaw_decode(v[i].code) == v[i].dec, "vector %u decode", i);
	}
	CHECK(rt4d_ulaw_encode(32767) == 0x80u, "positive clip");
	CHECK(rt4d_ulaw_encode(-32768) == 0x00u, "negative clip");
	unsigned idem_bad = 0;
	for (unsigned code = 0; code < 256u; code++) {
		int16_t pcm = rt4d_ulaw_decode((uint8_t)code);
		if (rt4d_ulaw_decode(rt4d_ulaw_encode(pcm)) != pcm) {
			idem_bad++;
		}
	}
	CHECK(idem_bad == 0u, "decode->encode->decode idempotence failures=%u", idem_bad);
	int16_t rt[VOICE_SAMPLES];
	for (unsigned i = 0; i < VOICE_SAMPLES; i++) {
		rt[i] = rt4d_ulaw_decode(rt4d_ulaw_encode(g_voice[i]));
	}
	double rms_in = rms_of(g_voice, VOICE_SAMPLES);
	double rms_out = rms_of(rt, VOICE_SAMPLES);
	double rmse = rmse_of(g_voice, rt, VOICE_SAMPLES);
	double snr = snr_db(g_voice, rt, VOICE_SAMPLES);
	double level = 20.0 * log10(rms_out / rms_in);
	CHECK(snr >= 30.0, "G.711 voice SNR %.2f dB < 30", snr);
	CHECK(rmse <= 0.05 * rms_in, "G.711 voice RMSE %.2f > 5%% of RMS %.2f", rmse, rms_in);
	CHECK(fabs(level) <= 1.0, "G.711 level shift %.3f dB", level);
	printf("  G.711 direct: rms in=%.1f out=%.1f rmse=%.1f snr=%.2f dB level=%.3f dB\n",
	       rms_in, rms_out, rmse, snr, level);
}

static void test_tap_and_playback_frame(void)
{
	uint8_t payload[RT4D_AUDIO_TAP_LEN];
	uint8_t out[RT4D_AUDIO_SAMPLES];

	payload[0] = 0xD1u;
	payload[1] = 0x08u;
	for (unsigned i = 0; i < RT4D_AUDIO_SAMPLES; i++) payload[2u + i] = (uint8_t)(i * 3u + 0x40u);
	CHECK(rt4d_audio_tap_payload(payload, sizeof(payload), out), "valid D1 08 parse");
	CHECK(memcmp(out, payload + 2u, RT4D_AUDIO_SAMPLES) == 0, "D1 08 bytes copied");
	CHECK(!rt4d_audio_tap_payload(NULL, sizeof(payload), out), "NULL payload rejected");
	CHECK(!rt4d_audio_tap_payload(payload, sizeof(payload), NULL), "NULL out rejected");
	CHECK(!rt4d_audio_tap_payload(payload, 0u, out), "len 0 rejected");
	CHECK(!rt4d_audio_tap_payload(payload, sizeof(payload) - 1u, out), "short frame rejected");
	CHECK(!rt4d_audio_tap_payload(payload, sizeof(payload) + 1u, out), "long frame rejected");
	payload[0] = 0xD2u;
	CHECK(!rt4d_audio_tap_payload(payload, sizeof(payload), out), "wrong tag rejected");
	payload[0] = 0xD1u;
	payload[1] = 0x07u;
	CHECK(!rt4d_audio_tap_payload(payload, sizeof(payload), out), "wrong opt rejected");
	uint8_t ulaw[RT4D_AUDIO_PLAYBACK_MAX];
	for (unsigned i = 0; i < sizeof(ulaw); i++) ulaw[i] = (uint8_t)(0x80u + i * 3u);
	uint8_t f[RT4D_AUDIO_PLAYBACK_MAX + RT4D_BB_OVERHEAD + 8u];
	uint16_t n = rt4d_audio_build_playback(f, sizeof(f), ulaw, RT4D_AUDIO_PLAYBACK_MAX);
	CHECK(n == 130u, "120-byte chunk frame is 130 bytes: %u", n);
	CHECK(f[0] == RT4D_BB_START && f[1] == 0xB5u && f[2] == 1u && f[3] == 1u, "frame header bytes");
	CHECK(f[6] == 0x00u && f[7] == 121u, "big-endian payload length 121: %02x %02x", f[6], f[7]);
	CHECK(f[8] == 0x07u && memcmp(f + 9u, ulaw, RT4D_AUDIO_PLAYBACK_MAX) == 0, "B5 opt 7 payload");
	CHECK(f[n - 1u] == RT4D_BB_END, "frame end byte");
	CHECK(rt4d_audio_build_playback(f, 129u, ulaw, RT4D_AUDIO_PLAYBACK_MAX) == 0u, "short cap");
	CHECK(rt4d_audio_build_playback(f, 130u, ulaw, RT4D_AUDIO_PLAYBACK_MAX) == 130u, "exact cap");
	uint8_t cmd = 0, b2 = 0, b3 = 0;
	const uint8_t *p = NULL;
	uint16_t plen = 0;
	CHECK(rt4d_baseband_parse(f, n, &cmd, &b2, &b3, &p, &plen), "B5 frame checksum parses");
	CHECK(cmd == 0xB5u && b2 == 1u && b3 == 1u && plen == 121u && p[0] == 0x07u,
	      "parsed B5 opt 7 fields");

	n = rt4d_audio_build_playback(f, sizeof(f), ulaw, 80u);
	CHECK(n == 90u && f[7] == 81u, "80-byte chunk frame len=%u hdrlen=%u", n, f[7]);
	n = rt4d_audio_build_playback(f, sizeof(f), ulaw, 1u);
	CHECK(n == 11u && f[7] == 2u && f[8] == 0x07u && f[9] == ulaw[0] &&
	      f[10] == RT4D_BB_END, "1-byte chunk frame length/bytes");
	CHECK(rt4d_audio_build_playback(NULL, sizeof(f), ulaw, 10u) == 0u, "NULL out rejected");
	CHECK(rt4d_audio_build_playback(f, sizeof(f), NULL, 10u) == 0u, "NULL ulaw rejected");
	CHECK(rt4d_audio_build_playback(f, sizeof(f), ulaw, 0u) == 0u, "zero len rejected");
	CHECK(rt4d_audio_build_playback(f, sizeof(f), ulaw, 121u) == 0u, "len > 120 rejected");
	CHECK(rt4d_audio_build_playback(f, 19u, ulaw, 10u) == 0u, "10-byte chunk needs 20-byte cap");
	uint8_t mf[16];
	uint16_t mn = rt4d_audio_build_mode(mf, sizeof(mf), false);
	CHECK(mn == 2u + RT4D_BB_OVERHEAD && mf[8] == 0x05u && mf[9] == 0x00u, "B5 opt 5 mode 0");
	mn = rt4d_audio_build_mode(mf, sizeof(mf), true);
	CHECK(mn == 2u + RT4D_BB_OVERHEAD && mf[8] == 0x05u && mf[9] == 0x01u, "B5 opt 5 mode 1");
	CHECK(rt4d_audio_build_mode(NULL, sizeof(mf), true) == 0u, "mode NULL rejected");
	CHECK(rt4d_audio_build_mode(mf, 10u, true) == 0u, "mode short cap rejected");
}

static void test_e2e_audio_path(void)
{
	rt4d_audio_stream_t s;
	sink_t sink;
	codec_ctx_t cb;

	memset(&sink, 0, sizeof(sink));
	memset(&cb, 0, sizeof(cb));
	sink.verify_b5 = true;
	CHECK(rt4d_audio_stream_start(&s, pass_through_cb, &cb, sink_out, &sink), "stream start");
	rt4d_audio_stream_speaker(&s, true);
	unsigned bad_tap = 0, bad_blocks = 0;
	for (unsigned f = 0; f < VOICE_FRAMES; f++) {
		uint8_t cap[RT4D_AUDIO_CAPTURE_LEN];
		if (!rt4d_audio_tap_payload(g_tap[f], RT4D_AUDIO_TAP_LEN, cap) ||
		    memcmp(cap, g_cap[f], RT4D_AUDIO_CAPTURE_LEN) != 0) {
			bad_tap++;
			memset(cap, 0xFF, sizeof(cap));
		}
		uint8_t produced = rt4d_audio_stream_capture(&s, cap);
		if (produced != (uint8_t)(f & 1u)) {
			bad_blocks++;
		}
	}
	CHECK(bad_tap == 0u, "D1 08 frame parse/copy failures=%u", bad_tap);
	CHECK(bad_blocks == 0u, "capture block cadence failures=%u", bad_blocks);
	CHECK(cb.blocks == VOICE_FRAMES / 2u, "callback blocks=%u", cb.blocks);
	CHECK(rt4d_audio_stream_pending(&s) == RT4D_AUDIO_OUT_CHUNK,
	      "pending after last frame=%u", rt4d_audio_stream_pending(&s));
	CHECK(sink.calls == VOICE_FRAMES - 1u, "paced out calls before flush=%u", sink.calls);
	CHECK(sink.played_len == VOICE_SAMPLES - RT4D_AUDIO_OUT_CHUNK,
	      "played before flush=%zu", sink.played_len);
	CHECK(rt4d_audio_stream_pump(&s) == RT4D_AUDIO_OUT_CHUNK, "final flush pump");
	CHECK(rt4d_audio_stream_pending(&s) == 0u, "pending zero after flush");
	CHECK(rt4d_audio_stream_pump(&s) == 0u, "empty pump returns zero");
	CHECK(sink.calls == VOICE_FRAMES, "total out calls=%u", sink.calls);
	CHECK(sink.played_len == VOICE_SAMPLES, "played bytes=%zu", sink.played_len);
	CHECK(!sink.saw_oversize_chunk, "chunk exceeded 80/120 limit");
	CHECK(sink.max_chunk == RT4D_AUDIO_OUT_CHUNK, "max chunk=%u", sink.max_chunk);
	unsigned bad_lens = 0;
	for (unsigned i = 0; i < sink.calls && i < SINK_MAX_CHUNKS; i++) {
		if (sink.chunk_lens[i] != RT4D_AUDIO_OUT_CHUNK) {
			bad_lens++;
		}
	}
	CHECK(bad_lens == 0u, "non-80-byte chunks=%u", bad_lens);
	CHECK(sink.bad_frames == 0u && sink.frames_built == VOICE_FRAMES,
	      "B5 opt 7 frames built=%u bad=%u", sink.frames_built, sink.bad_frames);
	CHECK(sink.last_frame_len == 1u + RT4D_AUDIO_OUT_CHUNK + RT4D_BB_OVERHEAD,
	      "last B5 frame len=%u", sink.last_frame_len);

	rt4d_audio_stream_stats_t st;
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.capture_frames == VOICE_FRAMES, "stats capture_frames=%u", st.capture_frames);
	CHECK(st.blocks == VOICE_FRAMES / 2u, "stats blocks=%u", st.blocks);
	CHECK(st.play_chunks == VOICE_FRAMES, "stats play_chunks=%u", st.play_chunks);
	CHECK(st.play_bytes == VOICE_SAMPLES, "stats play_bytes=%u", st.play_bytes);
	CHECK(st.play_blocked == 0u, "stats play_blocked=%u", st.play_blocked);
	CHECK(st.out_overflows == 0u, "stats out_overflows=%u", st.out_overflows);
	CHECK(st.out_discarded == 0u, "stats out_discarded=%u", st.out_discarded);
	CHECK(st.out_pending_max == RT4D_AUDIO_BLOCK_LEN,
	      "stats out_pending_max=%u", st.out_pending_max);

	int16_t pcm_out[VOICE_SAMPLES];
	int16_t pcm_direct[VOICE_SAMPLES];
	unsigned byte_mismatch = 0, pcm_mismatch = 0;
	for (unsigned i = 0; i < VOICE_SAMPLES; i++) {
		pcm_out[i] = rt4d_ulaw_decode(sink.played[i]);
		int16_t dec = rt4d_ulaw_decode(g_cap[i / RT4D_AUDIO_CAPTURE_LEN][i % RT4D_AUDIO_CAPTURE_LEN]);
		pcm_direct[i] = rt4d_ulaw_decode(rt4d_ulaw_encode(dec));
		if (sink.played[i] != rt4d_ulaw_encode(dec)) {
			byte_mismatch++;
		}
		if (pcm_out[i] != pcm_direct[i]) {
			pcm_mismatch++;
		}
	}
	CHECK(byte_mismatch == 0u, "playback ulaw byte mismatches=%u", byte_mismatch);
	CHECK(pcm_mismatch == 0u, "playback PCM mismatches=%u", pcm_mismatch);
	double rms_in = rms_of(g_voice, VOICE_SAMPLES);
	double rms_out = rms_of(pcm_out, VOICE_SAMPLES);
	double rmse = rmse_of(g_voice, pcm_out, VOICE_SAMPLES);
	double snr = snr_db(g_voice, pcm_out, VOICE_SAMPLES);
	double snr_direct = snr_db(g_voice, pcm_direct, VOICE_SAMPLES);
	double level = 20.0 * log10(rms_out / rms_in);
	CHECK(snr >= 30.0, "e2e playback SNR %.2f dB < 30", snr);
	CHECK(rmse <= 0.05 * rms_in, "e2e RMSE %.2f > 5%% of RMS %.2f", rmse, rms_in);
	CHECK(fabs(level) <= 1.0, "e2e level shift %.3f dB", level);
	CHECK(fabs(snr - snr_direct) < 0.01, "e2e snr %.3f vs direct %.3f", snr, snr_direct);
	printf("  E2E playback: rms=%.1f rmse=%.1f snr=%.2f dB level=%.3f dB (%u frames)\n",
	       rms_out, rmse, snr, level, VOICE_FRAMES);
	rt4d_audio_stream_stop(&s);
}

static void test_flow_control(void)
{
	rt4d_audio_stream_t s;
	sink_t sink;
	codec_ctx_t cb;
	rt4d_audio_stream_stats_t st;
	memset(&sink, 0, sizeof(sink));
	memset(&cb, 0, sizeof(cb));
	sink.verify_b5 = true;
	CHECK(rt4d_audio_stream_start(&s, pass_through_cb, &cb, sink_out, &sink), "start");
	rt4d_audio_stream_speaker(&s, true);
	// Zero acceptance: the first chunk is refused, stays queued, and is retried.
	sink.fail_calls = 1;
	CHECK(rt4d_audio_stream_capture(&s, g_cap[0]) == 0u, "frame 0 half block");
	CHECK(sink.calls == 0 && rt4d_audio_stream_pending(&s) == 0u, "no pump before block");
	CHECK(rt4d_audio_stream_capture(&s, g_cap[1]) == 1u, "frame 1 block");
	CHECK(sink.calls == 1 && sink.played_len == 0u, "blocked chunk accepted nothing");
	CHECK(rt4d_audio_stream_pending(&s) == RT4D_AUDIO_BLOCK_LEN, "pending 160 after block");
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.blocks == 1u && st.play_chunks == 0u && st.play_bytes == 0u &&
	      st.play_blocked == 1u && st.out_pending_max == RT4D_AUDIO_BLOCK_LEN,
	      "blocked stats blocks=%u chunks=%u bytes=%u blocked=%u max=%u",
	      st.blocks, st.play_chunks, st.play_bytes, st.play_blocked, st.out_pending_max);

	CHECK(rt4d_audio_stream_capture(&s, g_cap[2]) == 0u, "frame 2 pumps retry");
	CHECK(sink.calls == 2 && sink.played_len == 80u, "retry accepted 80 bytes");
	CHECK(rt4d_audio_stream_pending(&s) == 80u, "pending 80 after retry");
	CHECK(expected_mismatches(sink.played, 80u, 0u) == 0u, "retry bytes in order");
	// Partial acceptance (30 of 80) advances by 30 only, rest stays queued.
	sink.partial_calls = 1;
	sink.partial_limit = 30u;
	CHECK(rt4d_audio_stream_capture(&s, g_cap[3]) == 1u, "frame 3 block");
	CHECK(sink.chunk_lens[sink.calls - 1u] == 80u, "partial call chunk len=%u",
	      sink.chunk_lens[sink.calls - 1u]);
	CHECK(sink.played_len == 110u && rt4d_audio_stream_pending(&s) == 210u,
	      "partial accepted: played=%zu pending=%u", sink.played_len,
	      rt4d_audio_stream_pending(&s));
	CHECK(expected_mismatches(sink.played, 110u, 0u) == 0u, "partial bytes in order");
	CHECK(rt4d_audio_stream_pump(&s) == 80u && rt4d_audio_stream_pending(&s) == 130u,
	      "pump chunk 2");
	CHECK(rt4d_audio_stream_pump(&s) == 80u && rt4d_audio_stream_pending(&s) == 50u,
	      "pump chunk 3");
	CHECK(rt4d_audio_stream_pump(&s) == 50u && rt4d_audio_stream_pending(&s) == 0u,
	      "pump short tail chunk");
	CHECK(sink.played_len == 320u, "drained two blocks=%zu", sink.played_len);
	CHECK(expected_mismatches(sink.played, 320u, 0u) == 0u, "drained bytes in order");
	CHECK(sink.chunk_lens[sink.calls - 1u] == 50u, "short tail chunk len=%u",
	      sink.chunk_lens[sink.calls - 1u]);

	// Speaker off discards queued bytes and suppresses playback until turned back on.
	CHECK(rt4d_audio_stream_capture(&s, g_cap[4]) == 0u, "frame 4 half block");
	CHECK(rt4d_audio_stream_capture(&s, g_cap[5]) == 1u, "frame 5 block");
	CHECK(sink.played_len == 400u && rt4d_audio_stream_pending(&s) == 80u, "pending before off");
	unsigned calls_before = sink.calls;
	size_t played_before = sink.played_len;
	rt4d_audio_stream_speaker(&s, false);
	CHECK(rt4d_audio_stream_pending(&s) == 0u && !s.speaker, "speaker off clears pending");
	CHECK(rt4d_audio_stream_pump(&s) == 0u, "pump while speaker off");
	CHECK(rt4d_audio_stream_capture(&s, g_cap[6]) == 0u, "frame 6 half block");
	CHECK(rt4d_audio_stream_capture(&s, g_cap[7]) == 1u, "frame 7 block");
	CHECK(cb.blocks == 4u, "callback ran while speaker off: %u", cb.blocks);
	CHECK(sink.calls == calls_before && sink.played_len == played_before,
	      "no playback while speaker off");
	CHECK(rt4d_audio_stream_pending(&s) == 0u, "nothing queued while speaker off");
	rt4d_audio_stream_speaker(&s, true);
	CHECK(rt4d_audio_stream_capture(&s, g_cap[8]) == 0u, "frame 8 half block");
	CHECK(rt4d_audio_stream_capture(&s, g_cap[9]) == 1u, "frame 9 block");
	CHECK(rt4d_audio_stream_pending(&s) == 80u && sink.played_len == 480u,
	      "resume played first chunk: pending=%u played=%zu",
	      rt4d_audio_stream_pending(&s), sink.played_len);
	CHECK(rt4d_audio_stream_pump(&s) == 80u && rt4d_audio_stream_pending(&s) == 0u,
	      "resume flush");
	CHECK(sink.played_len == 560u, "resumed total played=%zu", sink.played_len);
	CHECK(expected_mismatches(sink.played, 400u, 0u) == 0u, "bytes before off in order");
	CHECK(expected_mismatches(sink.played + 400u, 160u,
				 8u * RT4D_AUDIO_CAPTURE_LEN) == 0u,
	      "bytes after resume in order");

	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.capture_frames == 10u && st.blocks == 5u, "flow frames=%u blocks=%u",
	      st.capture_frames, st.blocks);
	CHECK(st.play_chunks == 8u && st.play_bytes == 560u, "flow chunks=%u bytes=%u",
	      st.play_chunks, st.play_bytes);
	CHECK(st.play_blocked == 1u && st.out_overflows == 0u,
	      "flow blocked=%u overflows=%u", st.play_blocked, st.out_overflows);
	CHECK(st.out_discarded == 80u && st.out_pending_max == 240u,
	      "flow discarded=%u max=%u", st.out_discarded, st.out_pending_max);
	CHECK(sink.bad_frames == 0u && sink.frames_built == 8u,
	      "flow B5 frames built=%u bad=%u", sink.frames_built, sink.bad_frames);
	rt4d_audio_stream_stop(&s);
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.out_discarded == 80u, "stop with empty ring adds no discard");
}

static void test_overreport_clamp(void)
{
	rt4d_audio_stream_t s;
	sink_t sink;
	codec_ctx_t cb;
	rt4d_audio_stream_stats_t st;
	memset(&sink, 0, sizeof(sink));
	memset(&cb, 0, sizeof(cb));
	sink.verify_b5 = true;
	CHECK(rt4d_audio_stream_start(&s, pass_through_cb, &cb, sink_out, &sink), "start");
	rt4d_audio_stream_speaker(&s, true);
	sink.overreport_once = true;
	CHECK(rt4d_audio_stream_capture(&s, g_cap[0]) == 0u, "half block");
	CHECK(rt4d_audio_stream_capture(&s, g_cap[1]) == 1u, "block");
	CHECK(sink.calls == 1u && sink.played_len == 80u, "sink accepted one 80-byte chunk");
	CHECK(rt4d_audio_stream_pending(&s) == 80u, "over-report clamped to chunk len: %u",
	      rt4d_audio_stream_pending(&s));
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.play_chunks == 1u && st.play_bytes == 80u && st.out_overflows == 0u,
	      "over-report stats chunks=%u bytes=%u", st.play_chunks, st.play_bytes);
	CHECK(expected_mismatches(sink.played, 80u, 0u) == 0u, "clamped chunk order");
	rt4d_audio_stream_stop(&s);
}

static void test_ring_overflow(void)
{
	rt4d_audio_stream_t s;
	sink_t sink;
	codec_ctx_t cb;
	rt4d_audio_stream_stats_t st;
	memset(&sink, 0, sizeof(sink));
	memset(&cb, 0, sizeof(cb));
	sink.verify_b5 = true;
	sink.fail_calls = 1000;
	CHECK(rt4d_audio_stream_start(&s, pass_through_cb, &cb, sink_out, &sink), "start");
	rt4d_audio_stream_speaker(&s, true);
	unsigned bad_produced = 0, bad_bounds = 0;
	for (unsigned f = 0; f < 30u; f++) {
		if (rt4d_audio_stream_capture(&s, g_cap[f]) != (uint8_t)(f & 1u)) {
			bad_produced++;
		}
		if (rt4d_audio_stream_pending(&s) > RT4D_AUDIO_OUT_RING) {
			bad_bounds++;
		}
	}
	CHECK(bad_produced == 0u, "overflow cadence failures=%u", bad_produced);
	CHECK(bad_bounds == 0u, "ring pending exceeded bound: %u", bad_bounds);
	CHECK(rt4d_audio_stream_pending(&s) == RT4D_AUDIO_OUT_RING,
	      "ring full at %u", rt4d_audio_stream_pending(&s));
	CHECK(sink.played_len == 0u && sink.calls == 29u, "blocked calls=%u", sink.calls);
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.capture_frames == 30u && st.blocks == 15u, "overflow frames=%u blocks=%u",
	      st.capture_frames, st.blocks);
	CHECK(st.out_overflows == 13u, "overflow drops=%u", st.out_overflows);
	CHECK(st.out_pending_max == RT4D_AUDIO_OUT_RING, "pending max=%u", st.out_pending_max);
	CHECK(st.play_chunks == 0u && st.play_bytes == 0u && st.play_blocked == 29u,
	      "overflow play stats chunks=%u bytes=%u blocked=%u",
	      st.play_chunks, st.play_bytes, st.play_blocked);

	sink.fail_calls = 0;
	for (unsigned i = 0; i < 4u; i++) {
		CHECK(rt4d_audio_stream_pump(&s) == 80u, "drain chunk %u", i);
	}
	CHECK(rt4d_audio_stream_pending(&s) == 0u, "drained ring");
	CHECK(sink.played_len == 320u, "drained bytes=%zu", sink.played_len);
	CHECK(sink.frames_built == 4u && sink.bad_frames == 0u, "drained B5 frames=%u bad=%u",
	      sink.frames_built, sink.bad_frames);
	CHECK(expected_mismatches(sink.played, 320u, 0u) == 0u, "drained overflow bytes in order");
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.play_chunks == 4u && st.play_bytes == 320u && st.out_overflows == 13u,
	      "after drain chunks=%u bytes=%u drops=%u",
	      st.play_chunks, st.play_bytes, st.out_overflows);
	CHECK(rt4d_audio_stream_pump(&s) == 0u, "empty drain pump");
	rt4d_audio_stream_stop(&s);
}

static void test_lifecycle_and_invalid(void)
{
	rt4d_audio_stream_t s;
	rt4d_audio_stream_stats_t st, zero;
	codec_ctx_t cb;
	sink_t sink;

	memset(&zero, 0, sizeof(zero));
	memset(&s, 0, sizeof(s));
	CHECK(!rt4d_audio_stream_start(NULL, pass_through_cb, &cb, NULL, NULL), "NULL stream");
	CHECK(!rt4d_audio_stream_start(&s, NULL, &cb, NULL, NULL), "NULL callback");
	rt4d_audio_stream_stop(NULL);
	rt4d_audio_stream_speaker(NULL, true);
	CHECK(rt4d_audio_stream_pending(NULL) == 0u, "NULL pending");
	CHECK(rt4d_audio_stream_pump(NULL) == 0u, "NULL pump");
	CHECK(rt4d_audio_stream_capture(NULL, g_cap[0]) == 0u, "NULL capture stream");
	memset(&st, 0x5A, sizeof(st));
	rt4d_audio_stream_get_stats(NULL, &st);
	CHECK(memcmp(&st, &zero, sizeof(st)) == 0, "NULL stream stats zeroed");
	rt4d_audio_stream_get_stats(&s, NULL);
	// out == NULL: block callback still runs, playback only fills the ring.
	memset(&cb, 0, sizeof(cb));
	CHECK(rt4d_audio_stream_start(&s, pass_through_cb, &cb, NULL, NULL), "start counts-only");
	rt4d_audio_stream_speaker(&s, true);
	CHECK(rt4d_audio_stream_capture(&s, NULL) == 0u, "NULL capture payload");
	CHECK(rt4d_audio_stream_capture(&s, g_cap[0]) == 0u, "counts-only half block");
	CHECK(rt4d_audio_stream_capture(&s, g_cap[1]) == 1u, "counts-only block");
	CHECK(cb.blocks == 1u && rt4d_audio_stream_pending(&s) == 160u, "out NULL pending=%u",
	      rt4d_audio_stream_pending(&s));
	CHECK(rt4d_audio_stream_pump(&s) == 0u, "pump with NULL out");
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.capture_frames == 2u && st.blocks == 1u && st.play_chunks == 0u &&
	      st.play_bytes == 0u && st.play_blocked == 0u && st.out_discarded == 0u,
	      "counts-only stats");
	rt4d_audio_stream_stop(&s);
	CHECK(!s.running && !s.speaker && rt4d_audio_stream_pending(&s) == 0u && s.mic_len == 0u,
	      "stop clears state");
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.out_discarded == 160u, "stop discarded=%u", st.out_discarded);
	CHECK(rt4d_audio_stream_capture(&s, g_cap[0]) == 0u, "capture after stop");
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.capture_frames == 2u, "capture after stop not counted");
	// Start resets stats; stop clears partial input.
	memset(&sink, 0, sizeof(sink));
	memset(&cb, 0, sizeof(cb));
	sink.verify_b5 = true;
	CHECK(rt4d_audio_stream_start(&s, pass_through_cb, &cb, sink_out, &sink), "restart");
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(memcmp(&st, &zero, sizeof(st)) == 0, "restart stats reset");
	rt4d_audio_stream_speaker(&s, true);
	CHECK(rt4d_audio_stream_capture(&s, g_cap[0]) == 0u, "partial frame");
	CHECK(s.mic_len == RT4D_AUDIO_CAPTURE_LEN, "partial mic buffered=%u", s.mic_len);
	rt4d_audio_stream_stop(&s);
	CHECK(s.mic_len == 0u && rt4d_audio_stream_pending(&s) == 0u, "stop clears partial mic");
	memset(&sink, 0, sizeof(sink));
	memset(&cb, 0, sizeof(cb));
	sink.verify_b5 = true;
	CHECK(rt4d_audio_stream_start(&s, pass_through_cb, &cb, sink_out, &sink), "restart 2");
	rt4d_audio_stream_speaker(&s, true);
	CHECK(rt4d_audio_stream_capture(&s, g_cap[0]) == 0u, "first frame no stale block");
	CHECK(cb.blocks == 0u, "stale partial input caused a block");
	CHECK(rt4d_audio_stream_capture(&s, g_cap[1]) == 1u, "second frame block");
	CHECK(cb.blocks == 1u && rt4d_audio_stream_pending(&s) == 80u, "restart block pending");
	rt4d_audio_stream_stop(&s);
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.out_discarded == 80u && st.blocks == 1u && st.play_bytes == 80u,
	      "stop discard after restart=%u", st.out_discarded);
	rt4d_audio_stream_stop(&s);
	rt4d_audio_stream_get_stats(&s, &st);
	CHECK(st.out_discarded == 80u, "second stop idempotent discard=%u", st.out_discarded);
}

int main(void)
{
	build_voice();
	build_capture_frames();
	test_g711();
	test_tap_and_playback_frame();
	test_e2e_audio_path();
	test_flow_control();
	test_overreport_clamp();
	test_ring_overflow();
	test_lifecycle_and_invalid();
	printf("audio_bridge_e2e: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
