// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 TX with the real c2fx encoder: the test speech, quiet, on a large DC offset, through the TX audio block
// (core/m17/m17Voice.c) at the +12 dB mic gain. Codec 2 has no input filter, so without the TX high-pass the offset
// takes the lowest LSP (d1 pinned at 0), puts most of the decoded energy under 300 Hz, and holds back the limiter.
// With it, the frames and the decoded speech match the same input without the offset (docs/spec/m17.md 9.3).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c2fx.h"
#include "m17/m17Voice.h"
#include "m17/m17_rx.h"
#include "dsp/miclimit.h"
#include "radio/mic_gain.h"
#include "voiceLevel.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static bool fake_start(audio_block_cb_t cb, void *ctx) { (void)cb; (void)ctx; return true; }
static void fake_stop(void) {}
static void fake_speaker(bool on) { (void)on; }
static const hal_audio_t audio = { .start = fake_start, .stop = fake_stop, .speaker_pcm = fake_speaker };

static hal_radio_t mock_radio = { .mic_pcm_db = 12 };	// a board that lifts its mic PCM by 12 dB
const board_t board = { .radio = &mock_radio };
void ambeVoiceSetMicGainQ8(uint16_t q8) { (void)q8; }
uint32_t hal_cycles(void) { return 0; }	// the codec port's profile counters

#define MAX_FRAMES	128
static int16_t speech[MAX_FRAMES * C2FX_FRAME_LEN];
static int nframes;

static uint64_t scratch[(C2FX_SCRATCH_BYTES + 7) / 8];
static uint64_t dec[(C2FX_DEC_BYTES + 7) / 8];
static uint64_t enc[(C2FX_ENC_BYTES + 7) / 8];
static uint64_t queues[(sizeof(m17_voice_queue_t) + 7) / 8];
static m17_rx_t rx;

typedef struct {
	uint8_t bits[MAX_FRAMES][C2FX_BITS_BYTES];
	int n;
	m17_voice_counts_t counts;
} run_t;

// The speech times scale, plus dc, through the TX audio block, with the frames taken as the engine takes them. With
// step > 0, key-up as on the radio: `step` blocks of the dead route (0) before the board keys, then the route's
// offset arriving mid-block, the speech on it
static void run_tx_step(double scale, int dc, int step, run_t *r);

static void run_tx(double scale, int dc, run_t *r)
{
	run_tx_step(scale, dc, 0, r);
}

static void run_tx_step(double scale, int dc, int step, run_t *r)
{
	const m17_engine_hooks_t *hk = m17VoiceHooks();
	int16_t mic[C2FX_FRAME_LEN], spk[C2FX_FRAME_LEN];
	uint8_t pair[2][8];

	memset(r, 0, sizeof *r);
	m17VoiceBegin(scratch, dec, queues, &rx);
	CHECK(m17VoiceTxStart(enc), "TX did not start");
	if (step == 0)
		m17VoiceTxKeyed();	// the board keyed: the first MICLIMIT_KEYUP_BLOCKS blocks are held silent
	for (int f = 0; f < nframes; f++) {
		if (step > 0 && f == step)
			m17VoiceTxKeyed();
		for (int i = 0; i < C2FX_FRAME_LEN; i++) {
			long v = lround(speech[f * C2FX_FRAME_LEN + i] * scale) + dc;
			bool dead = step > 0 && (f < step || (f == step && i < C2FX_FRAME_LEN / 2));

			mic[i] = dead ? 0 : (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
		}
		m17VoiceAudioBlock(mic, spk, NULL);
		if ((f & 1) == 1 && hk->tx_voice(pair, NULL)) {
			memcpy(r->bits[r->n++], pair[0], 8);
			memcpy(r->bits[r->n++], pair[1], 8);
		}
	}
	m17VoiceGetCounts(&r->counts);
	m17VoiceEnd();
}

static unsigned ungray(unsigned g)
{
	for (unsigned s = g >> 1; s != 0; s >>= 1)
		g ^= s;
	return g;
}

// The frame's field of `width` bits at bit `at`, first bit first
static unsigned field(const uint8_t *b, int at, int width)
{
	unsigned v = 0;

	for (int i = at; i < at + width; i++)
		v = (v << 1) | ((b[i >> 3] >> (7 - (i & 7))) & 1u);
	return v;
}

static int cmp_uint(const void *a, const void *b)
{
	return (int)*(const unsigned *)a - (int)*(const unsigned *)b;
}

// The median of the lowest LSP index (d1: 5 bits, Gray coded, after the voicing, pitch and energy fields)
static unsigned median_d1(const run_t *r)
{
	unsigned d1[MAX_FRAMES];

	for (int i = 0; i < r->n; i++)
		d1[i] = ungray(field(r->bits[i], 14, 5));
	qsort(d1, (size_t)r->n, sizeof d1[0], cmp_uint);
	return d1[r->n / 2];
}

// Decoded with c2fx: the RMS, and the share of the energy under 300 Hz (a 160-point DFT a frame: 50 Hz bins 0-5)
static void decode(const run_t *r, double *rms, double *low)
{
	static uint64_t d[(C2FX_DEC_BYTES + 7) / 8];
	int16_t pcm[C2FX_FRAME_LEN];
	double all = 0, lo = 0, sum = 0;

	c2fx_dec_init((c2fx_dec_t *)d);
	for (int f = 0; f < r->n; f++) {
		c2fx_decode((c2fx_dec_t *)d, r->bits[f], pcm, (c2fx_scratch_t *)scratch);
		for (int k = 0; k <= C2FX_FRAME_LEN / 2; k++) {
			double re = 0, im = 0;

			for (int i = 0; i < C2FX_FRAME_LEN; i++) {
				re += pcm[i] * cos(2 * M_PI * k * i / C2FX_FRAME_LEN);
				im -= pcm[i] * sin(2 * M_PI * k * i / C2FX_FRAME_LEN);
			}
			all += re * re + im * im;
			if (k < 6)
				lo += re * re + im * im;
		}
		for (int i = 0; i < C2FX_FRAME_LEN; i++)
			sum += (double)pcm[i] * pcm[i];
	}
	*rms = sqrt(sum / (r->n * C2FX_FRAME_LEN));
	*low = all > 0 ? lo / all : 0;
}

// The decoded RMS of the first `frames` codec frames (the start of the over)
static double decode_start(const run_t *r, int frames)
{
	static uint64_t d[(C2FX_DEC_BYTES + 7) / 8];
	int16_t pcm[C2FX_FRAME_LEN];
	double sum = 0;

	c2fx_dec_init((c2fx_dec_t *)d);
	for (int f = 0; f < frames && f < r->n; f++) {
		c2fx_decode((c2fx_dec_t *)d, r->bits[f], pcm, (c2fx_scratch_t *)scratch);
		for (int i = 0; i < C2FX_FRAME_LEN; i++)
			sum += (double)pcm[i] * pcm[i];
	}
	return sqrt(sum / (frames * C2FX_FRAME_LEN));
}

// The level the over decodes at, against DMR's for the same mic (voiceLevel.h): the speech at `in_db` dBFS through a
// board that lifts its PCM by board_db, at the unity step. Returns the decoded level less the input and the board's gain
static double level_lift(double in_db, int board_db, int *peak, unsigned *enc_peak)
{
	static run_t r;
	static int16_t pcm[MAX_FRAMES * C2FX_FRAME_LEN];
	static uint64_t d[(C2FX_DEC_BYTES + 7) / 8];
	double scale = pow(10, (in_db - voice_speech_dbfs(speech, (long)nframes * C2FX_FRAME_LEN)) / 20);
	int8_t was = mock_radio.mic_pcm_db;

	mock_radio.mic_pcm_db = (int8_t)board_db;
	radio_set_mic_gain(MIC_GAIN_UNITY);
	run_tx(scale, 0, &r);
	mock_radio.mic_pcm_db = was;
	radio_set_mic_gain(MIC_GAIN_UNITY);
	c2fx_dec_init((c2fx_dec_t *)d);
	for (int f = 0; f < r.n; f++)
		c2fx_decode((c2fx_dec_t *)d, r.bits[f], pcm + f * C2FX_FRAME_LEN, (c2fx_scratch_t *)scratch);
	*peak = voice_peak(pcm, (long)r.n * C2FX_FRAME_LEN);
	*enc_peak = r.counts.tx_enc_peak;
	return voice_speech_dbfs(pcm, (long)r.n * C2FX_FRAME_LEN) - in_db - board_db;
}

// M17 against DMR: a quiet mic on a board without gain, one lifted 12 and 24 dB, none of them near the ceiling, and a
// loud one at 24 dB that the limiter holds at its ceiling (Codec 2 rebuilds the phases, so a decoded peak can pass the
// encoder's input peak: the limiter is checked there). The lift is the codec's input gain (m17Voice.h) plus what
// Codec 2 adds, and lands on AMBE+2's
static void test_level(void)
{
	static const struct { double in_db; int board_db; bool held; } cases[] = {
		{ -47, 0, false }, { -45, 12, false }, { -58, 24, false }, { -35, 24, true },
	};

	for (unsigned k = 0; k < sizeof cases / sizeof cases[0]; k++) {
		int peak;
		unsigned enc_peak;
		double lift = level_lift(cases[k].in_db, cases[k].board_db, &peak, &enc_peak);

		printf("# level: speech %.0f dBFS, board %+d dB: decoded %+.1f dB over input and board gain (target %+.1f), "
		       "peak %d, encoder's peak %u\n", cases[k].in_db, cases[k].board_db, lift,
		       VOICE_LEVEL_AMBE2_DB + VOICE_LEVEL_M17_OVER_DMR_DB, peak,
		       enc_peak);
		CHECK(enc_peak <= MICLIMIT_CEILING, "case %u: the encoder got %u, over the ceiling", k, enc_peak);
		if (!cases[k].held)
			CHECK(peak <= VOICE_LEVEL_PEAK_MAX, "case %u: decoded peak %d is over -1 dBFS", k, peak);
		if (!cases[k].held)
			CHECK(fabs(lift - VOICE_LEVEL_AMBE2_DB - VOICE_LEVEL_M17_OVER_DMR_DB) <= VOICE_LEVEL_TOL_DB,
			      "case %u: M17 decodes %+.1f dB over its input and gain, target %+.1f", k, lift,
			      VOICE_LEVEL_AMBE2_DB + VOICE_LEVEL_M17_OVER_DMR_DB);
	}
}

// Received voice skipped for want of CPU (m17VoiceSetIdleOut), with the real decoder: the voice ends on the decoder's
// own tail, the resumed frame starts from silence, and neither repeats what was played
static uint32_t idle_out_ms;
static uint32_t fake_idle_out(void) { return idle_out_ms; }

static void test_shed_seams(const run_t *r)
{
	enum { SHED_AT = 40, SHED = 9, FRAMES = 80 };
	static uint64_t d[(C2FX_DEC_BYTES + 7) / 8];
	const m17_engine_hooks_t *hk = m17VoiceHooks();
	int16_t want[C2FX_FRAME_LEN], spk[C2FX_FRAME_LEN], mic[C2FX_FRAME_LEN] = { 0 };
	int bad = 0, last = 0, cut = 0, in = 0, voice = 0;

	memset(&rx, 0, sizeof rx);
	rx.type_known = true;
	rx.lsf[M17_LSF_TYPE_OFFSET + 1] = (uint8_t)(M17_TYPE_STREAM | M17_TYPE_VOICE);
	m17VoiceBegin(scratch, dec, queues, &rx);
	m17VoiceSetIdleOut(fake_idle_out);
	hk->rx_start(&rx, NULL);
	c2fx_dec_init((c2fx_dec_t *)d);
	hk->rx_voice_fec(r->bits[0], 0, 0, false, NULL);
	hk->rx_voice_fec(r->bits[2], 1, 0, false, NULL);
	m17VoicePoll();
	m17VoiceAudioBlock(mic, spk, NULL);	// the lead block
	for (int f = 0; f < FRAMES; f++) {
		if (f % 2 == 0 && f + 5 < r->n)
			hk->rx_voice_fec(r->bits[f + 4], (uint16_t)(f / 2 + 2), 0, false, NULL);
		idle_out_ms = f >= SHED_AT && f < SHED_AT + SHED ? M17_VOICE_SHED_MS : 0;
		m17VoiceAudioBlock(mic, spk, NULL);
		if (f == SHED_AT) {
			c2fx_dec_flush((c2fx_dec_t *)d, want);
			cut = abs(spk[0] - last);
		} else if (f > SHED_AT && f < SHED_AT + SHED) {
			memset(want, 0, sizeof want);
		} else {
			c2fx_decode((c2fx_dec_t *)d, r->bits[f], want, (c2fx_scratch_t *)scratch);
		}
		if (f == SHED_AT + SHED)
			in = abs(spk[0]);
		bad += memcmp(spk, want, sizeof spk) != 0;
		// The voice's own steps, sample to sample, around the gap
		if (f >= SHED_AT - 5 && f < SHED_AT)
			for (int i = 1; i < C2FX_FRAME_LEN; i++)
				voice = abs(spk[i] - spk[i - 1]) > voice ? abs(spk[i] - spk[i - 1]) : voice;
		last = spk[C2FX_FRAME_LEN - 1];
	}
	m17VoiceSetIdleOut(NULL);
	m17VoiceEnd();
	printf("# skipped decodes: step %d into the gap, %d out of it, the voice's own largest %d\n", cut, in, voice);
	CHECK(bad == 0, "%d blocks differ from a decoder flushed at the gap", bad);
	CHECK(voice > 100 && cut <= voice && in <= voice, "a click at the gap: %d in, %d out, voice %d", cut, in, voice);
}

int main(void)
{
	static run_t clean, offset;
	FILE *f = fopen(VOICE_PCM, "rb");
	double rms_clean, rms_offset, low_clean, low_offset;

	CHECK(f != NULL, "no test speech at %s", VOICE_PCM);
	if (f == NULL)
		return 1;
	nframes = (int)(fread(speech, sizeof speech[0], sizeof speech / sizeof speech[0], f) / C2FX_FRAME_LEN);
	fclose(f);
	CHECK(nframes >= 100, "test speech too short: %d frames", nframes);
	m17VoiceInit(&audio);
	radio_set_mic_gain(MIC_GAIN_UNITY);
	CHECK(radio_mic_pcm_db() == 12, "the mic gain is %d dB, not 12", radio_mic_pcm_db());

	// The speech at 0.15 of its level (about -35 dBFS), as report 115 fitted the radio's stream, under Codec 2's input
	// gain (m17Voice.h): the encoder gets what it got before that gain
	const double quiet = 0.15 / (miclimit_db_q8(M17_VOICE_CODEC_DB) / 256.0);
	run_tx(quiet, 0, &clean);
	run_tx(quiet, 16000, &offset);
	decode(&clean, &rms_clean, &low_clean);
	decode(&offset, &rms_offset, &low_offset);
	printf("# clean: d1 median %u, rms %.0f, %.0f %% under 300 Hz, lowest gain %d dB\n", median_d1(&clean),
	       rms_clean, 100 * low_clean, miclimit_q8_db(clean.counts.tx_mic_low_q8));
	printf("# DC 16000: d1 median %u, rms %.0f, %.0f %% under 300 Hz, lowest gain %d dB\n", median_d1(&offset),
	       rms_offset, 100 * low_offset, miclimit_q8_db(offset.counts.tx_mic_low_q8));

	CHECK(clean.n >= 96 && offset.n == clean.n, "frames taken: %d and %d", clean.n, offset.n);
	CHECK(median_d1(&clean) > 3, "the clean speech's lowest LSP is pinned: median %u", median_d1(&clean));
	CHECK(median_d1(&offset) > 3, "the DC offset pins the lowest LSP: median %u", median_d1(&offset));
	CHECK(low_offset <= 0.5, "%.0f %% of the decoded energy is under 300 Hz", 100 * low_offset);
	CHECK(fabs(20 * log10(rms_offset / rms_clean)) <= 1.5, "decoded level %.0f against %.0f without the offset",
	      rms_offset, rms_clean);
	// The limiter measures the filtered PCM: the offset does not take the +12 dB
	CHECK(miclimit_q8_db(offset.counts.tx_mic_low_q8) == 12 + M17_VOICE_CODEC_DB &&
	      miclimit_q8_db(clean.counts.tx_mic_low_q8) == 12 + M17_VOICE_CODEC_DB,
	      "the limiter cut a quiet mic: %u and %u (Q8)", offset.counts.tx_mic_low_q8, clean.counts.tx_mic_low_q8);

	// Key-up: the route's 20k step arrives with the speech, after four blocks of the dead route and at +18 dB. Held,
	// the first 0.4 s decodes no louder than the same speech keyed on a settled route (on the radio, unheld, it came
	// out as a loud first 0.2 s), and the limiter keeps the full gain
	static run_t stepped, settled;
	radio_set_mic_gain(8);
	run_tx_step(quiet, 20000, 4, &stepped);
	run_tx(quiet, 20000, &settled);
	double start_stepped = decode_start(&stepped, 20), start_settled = decode_start(&settled, 20);
	printf("# key-up step: the first 0.4 s decodes at rms %.0f, %.0f keyed on a settled route; lowest gain %d dB\n",
	       start_stepped, start_settled, miclimit_q8_db(stepped.counts.tx_mic_low_q8));
	CHECK(start_stepped <= start_settled * 1.4 + 50, "a loud key-up: rms %.0f against %.0f", start_stepped,
	      start_settled);
	CHECK(miclimit_q8_db(stepped.counts.tx_mic_low_q8) == 18 + M17_VOICE_CODEC_DB, "the key-up cut the limiter to %d dB",
	      miclimit_q8_db(stepped.counts.tx_mic_low_q8));
	radio_set_mic_gain(MIC_GAIN_UNITY);

	test_level();
	test_shed_seams(&settled);

	printf("# m17VoiceHpfTest: %d checks, %s\n", checks, failures ? "FAILED" : "PASSED");
	return failures ? 1 : 0;
}
