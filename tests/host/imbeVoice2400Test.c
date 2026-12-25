// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The PCM voice path (core/imbe/imbeVoice.c) on the 2400 bit/s MBE codec (imbeVoiceBegin2400, D-STAR's voice): a tone
// on the microphone is encoded into 72-bit frames, the frames played back give audio, a frame that never comes and a
// frame of noise are concealed, and the path goes back to the full-rate codec after imbeVoiceEnd. Built twice: beside
// the full-rate codec, and without it (CONFIG_IMBE_FULL=0, a build with D-STAR as its only user of the path).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "imbe/imbeVoice.h"

#define PRIME	4
#define TX_DEPTH	IMBE_VOICE_TX_QUEUE

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static bool running;
static bool fake_start(audio_block_cb_t cb, void *ctx) { (void)cb; (void)ctx; running = true; return true; }
static void fake_stop(void) { running = false; }
static void fake_speaker(bool on) { (void)on; }
static const hal_audio_t audio = { .start = fake_start, .stop = fake_stop, .speaker_pcm = fake_speaker };

static imbe_voice_mem_t vmem;
static double phase;

// One block with a 200 Hz tone and two harmonics on the microphone (level 0: silence). The speaker block's energy
static double block(int level)
{
	int16_t mic[AUDIO_BLOCK_SAMPLES], spk[AUDIO_BLOCK_SAMPLES];
	double e = 0;

	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		phase += 2.0 * M_PI * 200.0 / 8000.0;
		mic[i] = (int16_t)(level * (sin(phase) + 0.5 * sin(2 * phase) + 0.3 * sin(3 * phase)));
	}
	memset(spk, 0, sizeof spk);
	imbeVoiceAudioBlock(mic, spk, NULL);
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++)
		e += (double)spk[i] * spk[i];
	return e / AUDIO_BLOCK_SAMPLES;
}

#define N	40
static uint8_t frames[N][IMBE_BYTES];

static void testEncode(void)
{
	imbe_voice_stats_t s;
	int n = 0, differ = 0;

	imbeVoiceBegin2400(&vmem, PRIME, TX_DEPTH);
	imbeVoiceTx(true);
	CHECK(running, "the stream starts for a transmission");
	for (int i = 0; i < N + 4 && n < N; i++) {
		block(6000);
		while (n < N && imbeVoiceTxNext(frames[n]))
			n++;
	}
	CHECK(n == N, "%d frames encoded, got %d", N, n);
	for (int i = 0; i < n; i++)
		differ += memcmp(frames[i], mbe2400_silence, MBE2400_BYTES) != 0;
	CHECK(differ >= N - 2, "a tone is not coded as silence: %d of %d frames differ from it", differ, N);
	imbeVoiceTx(false);
	block(0);
	// Silence on the microphone: the codec's silence frame, counted
	imbeVoiceResetStats();
	imbeVoiceTx(true);
	for (int i = 0; i < 8; i++) {
		uint8_t f[IMBE_BYTES];

		block(0);
		while (imbeVoiceTxNext(f))
			;
	}
	imbeVoiceGetStats(&s);
	CHECK(s.tx_encoded >= 7 && s.tx_silent >= 4, "silence in gives silence frames: %u encoded, %u silent",
	      (unsigned)s.tx_encoded, (unsigned)s.tx_silent);
	imbeVoiceTx(false);
	block(0);
	imbeVoiceEnd();
	CHECK(!running, "the stream stops with the path");
}

static void testDecode(void)
{
	imbe_voice_stats_t s;
	double loud = 0;
	int loud_blocks = 0;

	imbeVoiceResetStats();
	imbeVoiceBegin2400(&vmem, PRIME, TX_DEPTH);
	imbeVoiceRxStart();
	for (int i = 0; i < N; i++) {
		if (i == 20) {
			// One frame of noise: the codec's own FEC finds it, the path conceals it
			uint8_t bad[IMBE_BYTES];

			for (int j = 0; j < IMBE_BYTES; j++)
				bad[j] = (uint8_t)(rand() >> 4);
			imbeVoiceRxFrame(bad, 0);
		} else if (i >= 30 && i < 38) {
			// One bit wrong in each, across the frame: those in a Golay word are corrected and counted
			uint8_t one[IMBE_BYTES];
			int bit = (i - 30) * 9;

			memcpy(one, frames[i], IMBE_BYTES);
			one[bit / 8] ^= (uint8_t)(0x80u >> (bit % 8));
			imbeVoiceRxFrame(one, 0);
		} else if (i != 25) {	// (25 never comes: an underrun)
			imbeVoiceRxFrame(frames[i], 0);
		}
		imbeVoicePoll();
		if (i >= PRIME - 1) {
			double e = block(0);

			if (e > 1e4) {
				loud += e;
				loud_blocks++;
			}
		}
	}
	for (int i = 0; i < PRIME + IMBE_VOICE_LEAD + 2; i++)
		block(0);
	imbeVoiceRxEnd();
	for (int i = 0; i < 4; i++)
		block(0);
	imbeVoiceGetStats(&s);
	CHECK(s.rx_in == N - 1, "%d frames handed in, counted %u", N - 1, (unsigned)s.rx_in);
	CHECK(s.rx_calls == 1, "one call played, counted %u", (unsigned)s.rx_calls);
	// The codec's FEC result reaches the counters: the noise frame is bad, the single bits are corrected (47 of the
	// 72 bits are in a Golay word), a frame that never came is neither
	CHECK(s.rx_bad == 1 && s.rx_bit_errors >= 3 && s.rx_bit_errors <= 8, "FEC counters: %u bad, %u bits corrected",
	      (unsigned)s.rx_bad, (unsigned)s.rx_bit_errors);
	CHECK(loud_blocks >= N - 12, "the tone comes back as audio: %d loud blocks of %d", loud_blocks, N);
	CHECK(s.rx_concealed >= 1, "the bad or missing frames were concealed: %u", (unsigned)s.rx_concealed);
	CHECK(s.rx_frames >= (uint32_t)(N - 6), "good frames played: %u", (unsigned)s.rx_frames);
	imbeVoiceEnd();
}

#if CONFIG_IMBE_FULL
// After D-STAR the path is the full-rate codec's again: a silence frame decodes without the 2400 bit/s codec's state
static void testBackToFullRate(void)
{
	imbe_voice_stats_t s;

	imbeVoiceResetStats();
	imbeVoiceBegin(&vmem, 2, 8);
	imbeVoiceRxStart();
	for (int i = 0; i < 6; i++) {
		imbeVoiceRxFrame(imbe_silence, 0);
		imbeVoicePoll();
		block(0);
	}
	imbeVoiceRxEnd();
	imbeVoiceGetStats(&s);
	CHECK(s.rx_in == 6 && s.rx_bad == 0, "full-rate frames after a 2400 bit/s session: %u in, %u bad", (unsigned)s.rx_in,
	      (unsigned)s.rx_bad);
	imbeVoiceEnd();
}
#endif

int main(void)
{
	srand(1);
	imbeVoiceInit(&audio);
	testEncode();
	testDecode();
#if CONFIG_IMBE_FULL
	testBackToFullRate();
#endif
	printf("%s: %d checks, %d failures\n", CONFIG_IMBE_FULL ? "imbeVoice2400Test" : "imbeVoice2400OnlyTest", checks,
	       failures);
	return failures != 0;
}
