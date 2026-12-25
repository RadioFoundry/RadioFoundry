// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Full-rate voice: engine frames <-> full-rate decoder <-> PCM blocks (imbeVoice.h)
#include "config.h"
#if CONFIG_IMBE	// the whole file
#include "imbeVoice.h"
#include "dsp/miclimit.h"

#include <stddef.h>
#include <string.h>

#if (IMBE_VOICE_QUEUE & (IMBE_VOICE_QUEUE - 1)) != 0 || IMBE_VOICE_QUEUE > 128
#error "IMBE_VOICE_QUEUE must be a power of two up to 128"
#endif
#if (IMBE_VOICE_TX_QUEUE & (IMBE_VOICE_TX_QUEUE - 1)) != 0 || IMBE_VOICE_TX_QUEUE > 128
#error "IMBE_VOICE_TX_QUEUE must be a power of two up to 128"
#endif

#define LOAD(x)		__atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v)	__atomic_store_n(&(x), (v), __ATOMIC_RELEASE)

static const hal_audio_t *aud;
static bool streaming;			// radio task only
static uint8_t prime, tx_depth;		// frames queued before a call plays, and held for the engine (imbeVoiceBegin)
static imbe_voice_mem_t *mem;		// set before the stream starts, cleared after it stops
#if CONFIG_MBE2400
// The 2400 bit/s codec on the same path (imbeVoiceBegin2400), in the same memory: its frames are the first
// MBE2400_BYTES of an entry, and it finds a frame's errors itself. One codec runs, so the two's pointers into mem
// share their place
static bool half;
static union {
	struct {
		imbe_mem_t d;
		imbe_enc_mem_t e;
	} full;
	struct {
		mbe2400_mem_t d;
		mbe2400_enc_mem_t e;
	} half;
} codec;
#define dec	codec.full.d		// the decoder's pointers into mem
#define enc	codec.full.e		// the encoder's: the decoder's prediction state and scratch, its own history
#define dec24	codec.half.d
#define enc24	codec.half.e
_Static_assert(MBE2400_BYTES <= IMBE_BYTES, "a 2400 bit/s frame fits a queue entry");
#else
#define half	false
static imbe_mem_t dec;			// the decoder's pointers into mem
static imbe_enc_mem_t enc;		// the encoder's: the decoder's prediction state and scratch, its own history
#endif

// Queue: producer the provider's task (head), consumer the audio callback (tail)
static uint8_t rx_head, rx_tail;
// Call boundaries, written by the provider's task only: a start bumps the sequence, an end copies it
static uint8_t rx_seq, rx_end_seq;

// Transmit. The radio task counts transmissions (odd while one is on); the queue's producer is the audio callback
// (head), its consumer the provider's task (tail). Frames of an earlier transmission are dropped by their count
static uint8_t tx_gen;
static uint8_t tx_head, tx_tail;
static uint16_t mic_gain_q8 = MICLIMIT_UNITY;	// imbeVoiceSetMicGainQ8: the mic samples times this / 256 before encoding

// Audio callback state
static uint8_t tx_skip;		// imbeVoiceTxSkip: blocks, for the next transmission
static uint8_t cb_skip;		// ... still to skip in this one
static uint8_t cb_tx_gen;		// the transmission the encoder runs for (even: none)
static uint8_t cb_seq;
static bool cb_live, cb_primed, cb_playing, cb_speaker, cb_mixing;
// The stream just (re)started: the speaker route is what its last user left, which may be a beep's own stream that
// had it on. The first block sends cb_speaker whatever it was, or the route (and the board's amplifier) stays on
static bool cb_speaker_unsent;
static uint8_t cb_lead;			// silent blocks left before the first frame plays
static uint32_t cb_call_frames;
static miclimit_t cb_limit;		// the mic gain's limiter, for the transmission cb_tx_gen
static miclimit_t cb_spk_limit;		// decoded voice's gain on the speaker (spk_gain_q8; audio callback)
static volatile uint16_t spk_gain_q8 = MICLIMIT_UNITY;	// imbeVoiceSetSpkGainQ8

static imbe_voice_stats_t stats;
static imbe_voice_mixer_t mixer;
static imbe_voice_mic_gate_t mic_gate;

// --- the codec in use (audio callback, and imbeVoiceBegin before the stream) ---

static void codec_dec_init(void)
{
#if CONFIG_MBE2400
	if (half) {
		mbe2400_dec_init(&dec24);
		return;
	}
#endif
#if CONFIG_IMBE_FULL
	imbe_dec_init(&dec);
#endif
}

#if CONFIG_MBE2400
// One block of the 2400 bit/s codec from frame e (NULL: none came)
static int codec_dec24(const imbe_voice_entry_t *e, int16_t *spk)
{
	{
		// The frame's FEC is the codec's here, so its result is counted here and not in imbeVoiceRxFrame: one
		// writer for each counter
		uint8_t errs;
		int run = mbe2400_dec_frame(&dec24, e != NULL ? e->imbe : NULL, &errs, spk);

		if (e != NULL) {
			if (MBE2400_ERRS_BAD(errs)) {
				stats.rx_bad++;
			} else {
				stats.rx_bit_errors += (uint32_t)MBE2400_ERRS_C0(errs) + MBE2400_ERRS_C1(errs);
			}
		}
		return run;
	}
}
#endif

// One block from frame e. The bad frames in a row, 0 for a good one
static int codec_dec(const imbe_voice_entry_t *e, int16_t *spk)
{
#if CONFIG_MBE2400
	if (half)
		return codec_dec24(e, spk);
#endif
#if CONFIG_IMBE_FULL
	return imbe_dec_frame(&dec, e->imbe, e->errs, spk);
#else
	return 1;
#endif
}

// ... with no frame to play: the codec fills the block in (two entries, so the full-rate build's calls are what
// they were before the second codec came)
static int codec_dec_lost(int16_t *spk)
{
#if CONFIG_MBE2400
	if (half)
		return codec_dec24(NULL, spk);
#endif
#if CONFIG_IMBE_FULL
	return imbe_dec_frame(&dec, imbe_silence, IMBE_ERRS_LOST, spk);
#else
	return 1;
#endif
}

static void codec_enc_init(void)
{
#if CONFIG_MBE2400
	if (half) {
		mbe2400_enc_init(&enc24);
		return;
	}
#endif
#if CONFIG_IMBE_FULL
	imbe_enc_init(&enc);
#endif
}

// out holds IMBE_BYTES
static void codec_enc(const int16_t *pcm, uint8_t *out)
{
#if CONFIG_MBE2400
	if (half) {
		mbe2400_enc_frame(&enc24, pcm, out);
		return;
	}
#endif
#if CONFIG_IMBE_FULL
	imbe_enc_frame(&enc, pcm, out);
#endif
}

// Whether a frame the encoder made is its silence frame
static bool codec_quiet(const uint8_t *f)
{
#if CONFIG_MBE2400
	if (half)
		return memcmp(f, mbe2400_silence, MBE2400_BYTES) == 0;
#endif
#if CONFIG_IMBE_FULL
	return memcmp(f, imbe_silence, IMBE_BYTES) == 0;
#else
	return false;
#endif
}

// --- the engine's side (provider's task) ---

void imbeVoiceRxStart(void)
{
	uint8_t n = (uint8_t)(rx_seq + 1);

	STORE(rx_seq, n != 0 ? n : 1);	// 0: no call yet (imbeVoicePoll)
}

void imbeVoiceRxFrame(const uint8_t imbe[IMBE_BYTES], uint8_t errs)
{
	if (LOAD(mem) == NULL) {
		return;
	}
	if (rx_end_seq == rx_seq) {
		imbeVoiceRxStart();	// frames with no call open: a new call
	}
	stats.rx_in++;
	if (half) {
		// errs is not used: the audio callback counts what the codec's FEC finds (codec_dec)
	} else if (IMBE_ERRS_REPEAT(errs)) {
		stats.rx_bad++;
	} else {
		stats.rx_bit_errors += IMBE_ERRS_TOTAL(errs);
	}
	uint8_t h = rx_head, used = (uint8_t)(h - LOAD(rx_tail));
	if (used >= IMBE_VOICE_QUEUE) {
		stats.rx_overflows++;
		return;
	}
	if (used + 1u > stats.rx_queue_max) {
		stats.rx_queue_max = used + 1u;
	}
	imbe_voice_entry_t *e = &mem->q[h & (IMBE_VOICE_QUEUE - 1)];
	e->seq = rx_seq;
	e->errs = errs;
	memcpy(e->imbe, imbe, IMBE_BYTES);
	STORE(rx_head, (uint8_t)(h + 1));
}

void imbeVoiceRxEnd(void)
{
	STORE(rx_end_seq, rx_seq);
}

// The encoder's next frame (false: none ready; the engine waits while the air can spare it, then sends silence and
// counts it as filler)
bool imbeVoiceTxNext(uint8_t imbe[IMBE_BYTES])
{
	if (LOAD(mem) == NULL) {
		return false;
	}
	uint8_t g = LOAD(tx_gen), t = tx_tail, h = LOAD(tx_head);

	while (t != h && mem->tq[t & (IMBE_VOICE_TX_QUEUE - 1)].gen != g) {
		t++;	// left over from an earlier transmission
	}
	if (t == h) {
		STORE(tx_tail, t);
		return false;
	}
	memcpy(imbe, mem->tq[t & (IMBE_VOICE_TX_QUEUE - 1)].imbe, IMBE_BYTES);
	STORE(tx_tail, (uint8_t)(t + 1));
	stats.tx_frames++;
	return true;
}

// --- audio callback (audio task) ---

static void speaker(bool on)
{
	if (cb_speaker != on || LOAD(cb_speaker_unsent)) {
		cb_speaker = on;
		STORE(cb_speaker_unsent, false);
		if (aud != NULL && aud->speaker_pcm != NULL) {
			aud->speaker_pcm(on);
		}
	}
}

static void silence(int16_t *spk)
{
	memset(spk, 0, AUDIO_BLOCK_SAMPLES * sizeof(int16_t));
}

static void rx_block(int16_t *spk)
{
	uint8_t seq = LOAD(rx_seq);
	if (seq != cb_seq) {
		// A new call: the decoder starts over. The speaker route may be off (an end, a stop): sent again in any case
		cb_seq = seq;
		cb_live = true;
		cb_primed = cb_playing = cb_speaker = false;
		cb_lead = 0;
		cb_call_frames = 0;
		stats.rx_peak = 0;
		codec_dec_init();
	}
	// Drop entries of earlier calls
	uint8_t t = rx_tail, h = LOAD(rx_head);
	while (t != h && mem->q[t & (IMBE_VOICE_QUEUE - 1)].seq != cb_seq) {
		t++;
	}
	STORE(rx_tail, t);

	bool ended = LOAD(rx_end_seq) == cb_seq;
	uint8_t queued = (uint8_t)(h - t);
	if (!cb_live) {
		silence(spk);
		return;
	}
	if (!cb_primed) {
		if (queued < prime && !(ended && queued > 0)) {
			if (ended) {
				cb_live = false;	// a call that ended before playing anything
			}
			silence(spk);
			return;
		}
		cb_primed = cb_playing = true;
		cb_lead = IMBE_VOICE_LEAD;
		stats.rx_calls++;
		speaker(true);
	}
	if (cb_lead != 0) {
		cb_lead--;
		silence(spk);
		return;
	}
	if (queued == 0) {
		if (ended) {
			cb_live = cb_playing = false;
			speaker(false);
			silence(spk);
			return;
		}
		// Nothing in time: the decoder's bad-frame path (repeat the last good frame, then mute)
		stats.rx_underruns++;
		stats.rx_underrun_at = cb_call_frames;
		stats.rx_concealed++;
		(void)codec_dec_lost(spk);
		return;
	}
	const imbe_voice_entry_t *e = &mem->q[t & (IMBE_VOICE_QUEUE - 1)];
	int run = codec_dec(e, spk);
	STORE(rx_tail, (uint8_t)(t + 1));
	if (run != 0) {
		stats.rx_concealed++;
		return;
	}
	stats.rx_frames++;
	cb_call_frames++;
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		uint32_t a = (uint32_t)(spk[i] < 0 ? -spk[i] : spk[i]);
		if (a > stats.rx_peak) {
			stats.rx_peak = a;
		}
	}
}

// One mic block into the transmission g: encoded and queued for the engine. mic NULL: a silent block (the mic gate).
// scaled: the block's speaker half, free while transmitting (it may be mic itself, a stream with one block), so no
// copy on the stack of the task the encoder runs on
static void tx_block(uint8_t g, const int16_t *mic, int16_t *scaled)
{
	uint16_t gain = LOAD(mic_gain_q8);
	uint32_t peak = 0;

	// The gain with its limiter (as DMR's, ambeVoice.c): a gain that lifts a quiet mic must not clip a loud one, and
	// IMBE codes a clipped edge as a buzz just as AMBE+2 does. Skipped at unity: a board at its own level encodes the
	// samples as delivered
	if (mic == NULL) {
		silence(scaled);	// the mic gate: silence, and the limiter holds its state
	} else if (gain != MICLIMIT_UNITY) {
		miclimit_block(&cb_limit, gain, mic, scaled, AUDIO_BLOCK_SAMPLES);
		stats.tx_mic_low_q8 = cb_limit.low_q8;
	} else if (scaled != mic) {
		memcpy(scaled, mic, AUDIO_BLOCK_SAMPLES * sizeof(int16_t));
	}
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		int32_t v = scaled[i];
		if ((uint32_t)(v < 0 ? -v : v) > peak) {
			peak = (uint32_t)(v < 0 ? -v : v);
		}
	}
	if (peak > stats.tx_mic_peak) {
		stats.tx_mic_peak = peak;
	}
	uint8_t h = tx_head;
	if (cb_skip != 0) {
		uint8_t drop[IMBE_BYTES];

		cb_skip--;
		codec_enc(scaled, drop);
		stats.tx_encoded++;
		stats.tx_skipped++;
		return;
	}
	if ((uint8_t)(h - LOAD(tx_tail)) >= tx_depth) {
		// The engine is not taking frames (not started yet, or ending): the encoder still runs, to keep its history
		uint8_t drop[IMBE_BYTES];

		codec_enc(scaled, drop);
		stats.tx_encoded++;
		stats.tx_dropped++;
		return;
	}
	imbe_voice_tx_entry_t *e = &mem->tq[h & (IMBE_VOICE_TX_QUEUE - 1)];
	e->gen = g;
	codec_enc(scaled, e->imbe);
	stats.tx_encoded++;
	if (codec_quiet(e->imbe)) {
		stats.tx_silent++;
	}
	STORE(tx_head, (uint8_t)(h + 1));
}

void imbeVoiceAudioBlock(const int16_t *mic, int16_t *spk, void *ctx)
{
	(void)ctx;
	if (LOAD(mem) == NULL) {
		silence(spk);
		return;
	}
	uint8_t g = LOAD(tx_gen);
	if ((g & 1u) != 0) {
		bool tx_start = g != cb_tx_gen;
		if (tx_start) {
			cb_tx_gen = g;
			cb_skip = LOAD(tx_skip);
			stats.tx_mic_peak = 0;
			stats.tx_mic_muted = 0;
			miclimit_reset(&cb_limit, LOAD(mic_gain_q8));
			stats.tx_mic_low_q8 = cb_limit.low_q8;
			codec_enc_init();
			cb_primed = cb_playing = false;
			if (!cb_mixing) {
				speaker(false);
			}
		}
		// Voice received before is not played after: what is queued goes, and a call that goes on primes again
		STORE(rx_tail, LOAD(rx_head));
		imbe_voice_mic_gate_t gate = LOAD(mic_gate);
		if (gate != NULL && gate(tx_start)) {
			mic = NULL;	// a beep on the speaker is in the mic too: silence (tx_block)
			stats.tx_mic_muted++;
		}
		tx_block(g, mic, spk);
		silence(spk);
	} else {
		if ((cb_tx_gen & 1u) != 0) {
			// The encoder used the decoder's prediction state: a call still coming in starts from none
			cb_tx_gen = g;
			codec_dec_init();
		}
		rx_block(spk);
		// the voice's gain before the beeps are mixed in
		miclimit_play_block(&cb_spk_limit, LOAD(spk_gain_q8), cb_playing, spk, AUDIO_BLOCK_SAMPLES);
	}
	imbe_voice_mixer_t mix = LOAD(mixer);
	if (mix != NULL && mix(spk)) {
		cb_mixing = true;
		speaker(true);
	} else if (cb_mixing) {
		cb_mixing = false;
		if (!cb_playing) {
			speaker(false);
		}
	}
	if (LOAD(cb_speaker_unsent)) {
		speaker(cb_speaker);
	}
}

// --- radio task ---

static void stream_start(void)
{
	STORE(cb_speaker_unsent, true);	// before the callback can run
	streaming = aud->start(imbeVoiceAudioBlock, NULL);
}

void imbeVoiceInit(const hal_audio_t *audio)
{
	aud = audio;
}

void imbeVoiceBegin(imbe_voice_mem_t *m, uint8_t frames, uint8_t tx_frames)
{
	// The stream is stopped (imbeVoiceEnd) and the engine not started: nothing else touches this state now
	prime = frames < 1 ? 1 : frames > IMBE_VOICE_PRIME_MAX ? IMBE_VOICE_PRIME_MAX : frames;
	tx_depth = tx_frames < 1 || tx_frames > IMBE_VOICE_TX_QUEUE ? IMBE_VOICE_TX_QUEUE : tx_frames;
	rx_head = rx_tail = 0;
	rx_seq = rx_end_seq = 0;
	tx_head = tx_tail = 0;
	tx_gen = cb_tx_gen = 0;
	tx_skip = cb_skip = 0;
	cb_seq = 0;
	cb_live = cb_primed = cb_playing = cb_speaker = cb_mixing = false;
#if CONFIG_MBE2400
	if (half) {
		// (the two codecs' pointers share their place: one runs)
		dec24 = (mbe2400_mem_t){ &m->st24, &m->pr, { &m->ms, &m->prev, &m->cur, m->buf } };
		enc24 = (mbe2400_enc_mem_t){ &m->st24, &m->est, &m->pr, m->buf };
		codec_dec_init();
	} else
#endif
	{
		dec.s = &m->st;
		dec.p = &m->pr;
		dec.mbe.s = &m->ms;
		dec.mbe.prev = &m->prev;
		dec.mbe.cur = &m->cur;
		dec.mbe.buf = m->buf;
		codec_dec_init();
		enc.s = &m->st.q;
		enc.est = &m->est;
		enc.p = &m->pr;
		enc.buf = m->buf;
	}
	STORE(mem, m);
}

#if CONFIG_MBE2400
void imbeVoiceBegin2400(imbe_voice_mem_t *m, uint8_t frames, uint8_t tx_frames)
{
	half = true;
	imbeVoiceBegin(m, frames, tx_frames);
}
#endif

void imbeVoiceStart(void)
{
	// Started for the first call, or at once where the stream is slow to start (retried here until the provider
	// takes it: right after P25 starts the modem may still be busy)
	if (!streaming && aud != NULL && LOAD(mem) != NULL && (LOAD(rx_seq) != 0 || aud->slow_start)) {
		stream_start();
	}
}

void imbeVoicePoll(void)
{
	imbeVoiceStart();	// (which waits for the first call unless the stream is slow to start)
}

void imbeVoiceTx(bool on)
{
	if (LOAD(mem) == NULL || on == ((tx_gen & 1u) != 0)) {
		return;
	}
	STORE(tx_gen, (uint8_t)(tx_gen + 1));
	if (!on)
		STORE(tx_skip, 0);	// set for each transmission
	if (on && !streaming && aud != NULL) {
		stream_start();
	}
}

#if CONFIG_IMBE_TX_TRIM
void imbeVoiceTxTrim(uint8_t keep)
{
	if (LOAD(mem) == NULL) {
		return;
	}
	uint8_t g = LOAD(tx_gen), t = tx_tail, h = LOAD(tx_head);

	while (t != h && (mem->tq[t & (IMBE_VOICE_TX_QUEUE - 1)].gen != g || (uint8_t)(h - t) > keep)) {
		if (mem->tq[t & (IMBE_VOICE_TX_QUEUE - 1)].gen == g) {
			stats.tx_trimmed++;
		}
		t++;
	}
	STORE(tx_tail, t);
}
#endif

void imbeVoiceTxSkip(uint16_t ms)
{
	uint16_t n = (uint16_t)(ms / 20u);	// a frame a 20 ms block

	STORE(tx_skip, (uint8_t)(n > 255u ? 255u : n));
}

void imbeVoiceSetMicGainQ8(uint16_t q8)
{
	STORE(mic_gain_q8, q8);
}

void imbeVoiceEnd(void)
{
	if (streaming && aud != NULL) {
		aud->stop();
		if (aud->speaker_pcm != NULL) {
			aud->speaker_pcm(false);
		}
	}
	streaming = false;
	STORE(mem, (imbe_voice_mem_t *)NULL);
#if CONFIG_MBE2400
	half = false;
#endif
}

bool imbeVoiceStreaming(void)
{
	return streaming;
}

void imbeVoiceSetMixer(imbe_voice_mixer_t m)
{
	STORE(mixer, m);
}

void imbeVoiceSetMicGate(imbe_voice_mic_gate_t g)
{
	STORE(mic_gate, g);
}

imbe_voice_mic_gate_t imbeVoiceMicGate(void)
{
	return LOAD(mic_gate);
}

void imbeVoiceSetSpkGainQ8(uint16_t q8)
{
	STORE(spk_gain_q8, q8);
}

void imbeVoiceGetStats(imbe_voice_stats_t *out)
{
	*out = stats;
}

void imbeVoiceResetStats(void)
{
	memset(&stats, 0, sizeof(stats));
}

#endif	// CONFIG_IMBE
