// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 voice: stream frames through c2fx to and from PCM blocks (m17Voice.h)
#include "config.h"
// Before the file's guard (the header has its own): a build without M17 voice still lists it, so the stack check
// reads the types of the stores below and doesn't take a counter for a callback (docs/dev/stack-check.md)
#include "m17Voice.h"
#if CONFIG_M17 && CONFIG_M17_VOICE	// the whole file

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "c2fx.h"
#include "m17_rx.h"
#include "dsp/miclimit.h"
#if CONFIG_M17_STATIC_CODEC
#include "../dsp/hpf1.h"
#include "radio/mic_gain.h"
#endif

#if (M17_VOICE_QUEUE & (M17_VOICE_QUEUE - 1)) != 0
#error "M17_VOICE_QUEUE must be a power of two"
#endif
_Static_assert(sizeof(m17_voice_queue_t) <= 512, "voice queue exceeds the reserved 512 bytes");
_Static_assert(C2FX_BITS_BYTES == 8, "a codec frame is 8 bytes");
_Static_assert(AUDIO_BLOCK_SAMPLES == C2FX_FRAME_LEN, "one PCM block is one codec frame");

#define LOAD(x)		__atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v)	__atomic_store_n(&(x), (v), __ATOMIC_RELEASE)
#define MASK		(M17_VOICE_QUEUE - 1)
#define TX_MASK		(M17_VOICE_TX_QUEUE - 1)
_Static_assert((M17_VOICE_TX_QUEUE & TX_MASK) == 0, "the transmit queue is a power of two");

enum { CODEC_FREE = 0, CODEC_VOICE = 1, CODEC_BENCH = 2 };

static const hal_audio_t *aud;
static bool streaming;			// radio task only
static void *scratch;
static c2fx_dec_t *dec;
static m17_voice_queue_t *qmem;
static const m17_rx_t *rx_bound;

// Producer: the provider task (head). Consumer: the audio callback (tail)
static uint8_t rx_head, rx_tail;
static uint8_t rx_seq, rx_end_seq;
// Held for a whole call. The bench's c2fx_dec_init would wipe a live decoder if it ran between blocks
static uint8_t codec_lock;
// The decoder lives across calls: it keeps the channel's background level, which c2fx needs to tell quiet voiced
// frames from speech. It is initialized at the first call after dec_init_due is set: a session's new memory (Begin),
// a new talk group or CAN (m17VoiceRetarget), the bench's own stream (BenchLeave). Set by the radio and audio tasks,
// cleared by the audio task
static bool dec_init_due;
static bool cb_dec_dirty;	// audio task: decoded since the last init or flush, so the decoder holds a tail

// Our own over repeated back (m17VoiceOwnEcho). The radio task sets the hold and the address; the provider task decides
// once per call, at its first voice frame with the source known, and keeps the decision until the call ends
enum { OWN_UNDECIDED, OWN_PLAY, OWN_MUTE };
static bool own_hold;
static uint32_t own_lo;
static uint16_t own_hi;
static bool own_tx_seen;	// radio task
static uint32_t own_tx_ms;	// radio task: the last tick a transmission was under way
static uint8_t own_call;	// provider task

static uint8_t cb_seq;
static bool cb_live, cb_primed, cb_speaker;
static bool cb_speaker_unsent;
static uint8_t cb_lead;
// The speaker route the voice path wants, and whether the mixer (beeps) sounds: the route is on for either
static bool cb_voice_spk, cb_mixing;
static m17_voice_mixer_t mixer;
static m17_voice_mic_gate_t mic_gate;
static m17_voice_idle_out_t idle_out;	// m17VoiceSetIdleOut
static miclimit_t cb_spk_limit;		// decoded voice's gain on the speaker (spk_gain_q8; audio callback)
static volatile uint16_t spk_gain_q8 = MICLIMIT_UNITY;	// m17VoiceSetSpkGainQ8

#if CONFIG_M17_STATIC_CODEC
static c2fx_enc_t *tx_enc;	// published by the radio task after resetting the idle TX queue
static uint8_t tx_head, tx_tail;	// audio producer, modem-task consumer (the engine's tx_voice)
static bool cb_tx_ready;		// reset with the PCM stream stopped
// The consumer has taken its first pair: until then an unfilled pair is the priming (the first stream frames are built
// at key-up, before the queue has M17_VOICE_TX_LEAD blocks), not an underrun
static bool tx_paired;
// The held blocks lead the queue. The producer publishes where they end (the index after the newest one queued); the
// consumer skips them by pairs (tx_voice) and notes when its tail has passed them, before the indices wrap
static uint8_t tx_held_end;
static bool tx_held_passed;
// The consumer has had a queued block and not yet enough to start: that pull came early, and the pulls after it can
// fall anywhere against the blocks, so one more block stays queued
static bool tx_waited;
// PTT release (m17VoiceTxRelease, radio task): the callback stops taking the mic, flushes the encoder's delayed block
// with one zero block and pads the queue to whole pairs with another, then sets tx_drained. The engine sends what is
// queued before the end of transmission
static bool tx_release, tx_drained;
static bool cb_flushed;
static miclimit_t cb_limit;
// The mic's high-pass, before the gain and the encoder: Codec 2 has no input filter, so a DC offset or rumble in the
// mic PCM takes its lowest LSPs and the limiter's headroom (docs/spec/m17.md 9.3). 120 Hz: under speech, over hum
static hpf1_t cb_hpf;
#define M17_TX_HPF_K12	HPF1_K12(120, 8000)
static uint16_t cb_mic_peak;	// the largest raw mic sample (absolute) since the mic went live
// Key-up. The radio task starts the PCM stream in transmit preparation, before the board's tx() moves its mic route,
// so the first blocks can carry the route's switching step (about 20k on one radio): through the gain it slams the
// limiter (0.6 s to recover) and the high-pass passes it as a loud click. So the encoder gets silence, and the
// high-pass, the limiter and the mic figures stay untouched, until the board has keyed (m17VoiceTxKeyed) and
// M17_TX_MIC_SETTLE blocks more have passed; then both are seeded on the live mic
#define M17_TX_MIC_SETTLE	MICLIMIT_KEYUP_BLOCKS
static bool tx_keyed;			// radio task: set after the board keyed; the callback reads it
static bool cb_mic_live;		// the mic reaches the high-pass and the encoder
static uint8_t cb_settle;		// blocks still to hold once tx_keyed is seen
static uint16_t cb_held, cb_hold_peak;	// blocks held at key-up, and their largest raw sample (the step)
static uint16_t cb_muted;		// live blocks the mic gate sent as silence
static int16_t cb_mic_dc;		// the latest block's mean, raw
// The speech level, as the off-air measure: the RMS (AC only, raw: before the high-pass and the gain) of 100 ms
// windows, in a histogram of half-octave bins of the mean square (1.5 dB a bin), from which m17VoiceGetCounts takes
// the loudest 30 %
#define M17_MIC_WIN_BLOCKS	5
#define M17_MIC_BINS		64u
static uint16_t cb_mic_hist[M17_MIC_BINS];
static uint16_t cb_mic_windows;
static uint64_t cb_win_e;
static uint8_t cb_win_n;
#endif

// Receive counters of released queue memory (fold_rx), and the totals when the latest call began (last_base). The radio
// task folds, after the stream has stopped; the audio task takes last_base. m17VoiceGetCounts adds the live queue's
static m17_voice_rx_counts_t rx_tot, last_base;

static void count_add(uint32_t *field)
{
	// One writer per counter. A fetch-add would pull in libatomic on C-SKY.
	__atomic_store_n(field, __atomic_load_n(field, __ATOMIC_RELAXED) + 1, __ATOMIC_RELAXED);
}

// Receive FEC (m17_voice_fec_t): the provider task writes both, the debug link reads them
static m17_voice_fec_t fec_call, fec_tot;

static void fec_put(uint32_t *field, uint32_t v)
{
	__atomic_store_n(field, v, __ATOMIC_RELAXED);
}

static uint32_t fec_get(const uint32_t *field)
{
	return __atomic_load_n(field, __ATOMIC_RELAXED);
}

static void fec_add(uint32_t *field, uint32_t v)
{
	fec_put(field, fec_get(field) + v);
}

static void fec_max(uint32_t *field, uint32_t v)
{
	if (v > fec_get(field))
		fec_put(field, v);
}

static void fec_zero(m17_voice_fec_t *f)
{
	uint32_t *w = (uint32_t *)f;

	for (size_t i = 0; i < sizeof *f / sizeof(uint32_t); i++)
		fec_put(&w[i], 0);
}

static unsigned fec_bin(uint32_t errs)
{
	return errs == 0 ? 0u : errs <= 2u ? 1u : errs <= 5u ? 2u : errs <= 11u ? 3u : 4u;
}

// Provider task: one decoded stream frame into the call's figures and the totals
static void fec_frame(uint32_t errs, bool lich_bad)
{
	m17_voice_fec_t *f[2] = { &fec_call, &fec_tot };
	bool over = errs > M17_VOICE_ERR_MAX;

	for (unsigned i = 0; i < 2; i++) {
		fec_add(&f[i]->frames, 1);
		fec_add(&f[i]->sum, errs);
		fec_max(&f[i]->peak, errs);
		fec_add(&f[i]->hist[fec_bin(errs)], 1);
		if (over)
			fec_add(&f[i]->over, 1);
		if (lich_bad) {
			fec_add(&f[i]->lich_bad, 1);
			if (!over)
				fec_add(&f[i]->lich_played, 1);
		}
	}
}

// Load and store only. C-SKY has no libatomic, and the bench and the callback share the audio task,
// so they never run at once. The radio task only releases.
static bool codec_claim(uint8_t who)
{
	if (LOAD(codec_lock) != CODEC_FREE)
		return false;
	STORE(codec_lock, who);
	return true;
}

static void codec_release(uint8_t who)
{
	if (LOAD(codec_lock) == who)
		STORE(codec_lock, CODEC_FREE);
}

// True when this call may use the decoder. A bench holding it yields this block
static bool voice_codec(void)
{
	uint8_t cur = __atomic_load_n(&codec_lock, __ATOMIC_ACQUIRE);

	if (cur == CODEC_BENCH)
		return false;
	if (cur == CODEC_VOICE)
		return true;
	return codec_claim(CODEC_VOICE);
}

static bool plain_voice(const m17_rx_t *rx)
{
	uint16_t type;

	if (rx == NULL || !rx->type_known)
		return false;
	type = m17_rx_type(rx);
	return (type & M17_TYPE_STREAM) != 0 && (type & M17_TYPE_DATA_MASK) == M17_TYPE_VOICE &&
	       (type & M17_TYPE_ENC_MASK) == 0;
}

// Bit 15 marks the last voice frame. A signed stream's signature frames are the low 15 bits, 0x7FFB through 0x7FFF
// (M17 3.2.4). An unsigned stream's frame counter passes through those numbers as it wraps: they are voice
static bool signature_fn(const m17_rx_t *rx, uint16_t fn)
{
	if ((uint16_t)(fn & 0x7fffu) < 0x7ffbu || rx == NULL || !rx->type_known)
		return false;
	return (m17_rx_type(rx) & M17_TYPE_SIGNED_MASK) != 0;
}

static void queue_one(uint8_t seq, bool lost, const uint8_t *bits)
{
	m17_voice_queue_t *q = LOAD(qmem);
	uint8_t h;

	if (q == NULL)
		return;
	h = rx_head;
	if ((uint8_t)(h - LOAD(rx_tail)) >= M17_VOICE_QUEUE) {
		count_add(&q->rx_dropped);
		return;
	}
	m17_voice_entry_t *e = &q->q[h & MASK];
	e->seq = seq;
	e->lost = lost ? 1 : 0;
	if (!lost)
		memcpy(e->bits, bits, 8);
	STORE(rx_head, (uint8_t)(h + 1));
}

// The LSF's source bytes are in: from an LSF or a whole LICH superframe (CRC), or LICH chunks 1 and 2 (bytes 5-14)
static bool src_known(const m17_rx_t *rx)
{
	return rx->crc_ok || (rx->have[1] && rx->have[2]);
}

// Provider task, for each voice or lost frame of the call: true to drop it. Muted, the call never opens, so the
// speaker never comes on for it. A late call whose source is not in yet waits during the hold: its first frames go
static bool own_echo(const m17_rx_t *rx)
{
	if (own_call != OWN_UNDECIDED)
		return own_call == OWN_MUTE;
	if (!LOAD(own_hold) || !rx->late) {
		own_call = OWN_PLAY;
		return false;
	}
	if (!src_known(rx))
		return true;
	const uint8_t *src = rx->lsf + M17_ADDR_BYTES;
	uint32_t lo = (uint32_t)src[2] << 24 | (uint32_t)src[3] << 16 | (uint32_t)src[4] << 8 | src[5];
	uint16_t hi = (uint16_t)(src[0] << 8 | src[1]);

	own_call = lo == LOAD(own_lo) && hi == LOAD(own_hi) ? OWN_MUTE : OWN_PLAY;
	return own_call == OWN_MUTE;
}

static void own_drop(int frames)
{
	m17_voice_queue_t *q = LOAD(qmem);

	if (q == NULL)
		return;
	while (frames-- > 0)
		count_add(&q->rx_own);
}

static void open_call_if_idle(void)
{
	uint8_t seq = LOAD(rx_seq);

	if (LOAD(rx_end_seq) != seq)
		return;
	STORE(rx_seq, (uint8_t)(seq + 1));
}

static void rx_start(const struct m17_rx *rx, void *ctx)
{
	(void)ctx;
	// A BERT lock is no call of ours: the latest call's figures stay
	if (rx != NULL && rx->link)
		fec_zero(&fec_call);
	own_call = OWN_UNDECIDED;
	if (LOAD(qmem) == NULL)
		return;
	STORE(rx_seq, (uint8_t)(LOAD(rx_seq) + 1));
}

static void rx_end(void *ctx)
{
	(void)ctx;
	own_call = OWN_UNDECIDED;
	STORE(rx_end_seq, LOAD(rx_seq));
}

static void rx_lost(void *ctx)
{
	uint8_t seq;

	(void)ctx;
	if (LOAD(qmem) == NULL || !plain_voice(LOAD(rx_bound)))
		return;
	if (own_echo(LOAD(rx_bound))) {
		own_drop(2);
		return;
	}
	open_call_if_idle();
	seq = LOAD(rx_seq);
	queue_one(seq, true, NULL);
	queue_one(seq, true, NULL);
}

static void rx_voice_fec(const uint8_t *voice, uint16_t fn, int errs, bool lich_bad, void *ctx)
{
	uint8_t seq;
	bool lost;

	(void)ctx;
	if (LOAD(qmem) == NULL || !plain_voice(LOAD(rx_bound)))
		return;
	// A failed decode has no frame number and no payload
	if (errs < 0)
		return;
	fec_frame((uint32_t)errs, lich_bad);
	if (signature_fn(LOAD(rx_bound), fn))
		return;
	if (own_echo(LOAD(rx_bound))) {
		own_drop(2);
		return;
	}
	open_call_if_idle();
	seq = LOAD(rx_seq);
	lost = errs > M17_VOICE_ERR_MAX;
	queue_one(seq, lost, lost ? NULL : voice);
	queue_one(seq, lost, lost ? NULL : voice + 8);
}

#if CONFIG_M17_STATIC_CODEC
static bool tx_voice(uint8_t c2[2][8], void *ctx)
{
	(void)ctx;
	m17_voice_queue_t *q = LOAD(qmem);
	uint8_t t = tx_tail;

	if (q == NULL || LOAD(tx_enc) == NULL)
		return false;
	// Drained before the head is read: once the flush is in, the head is final and an unfilled pair is the end
	bool drained = LOAD(tx_drained);
	uint8_t n = (uint8_t)(LOAD(tx_head) - t);
	uint8_t held = 0;	// held silent blocks at the tail

	if (!tx_held_passed) {
		// Past them, the difference wraps to more than the queue holds
		held = (uint8_t)(LOAD(tx_held_end) - t);
		if (held > M17_VOICE_TX_QUEUE) {
			tx_held_passed = true;
			held = 0;
		} else {
			// Silent pairs give way to speech, by pairs to keep the queue's parity, while this many stay queued
			uint8_t keep = tx_waited ? M17_VOICE_TX_LEAD : M17_VOICE_TX_LEAD - 1;

			for (; held >= 2 && n >= keep + 2; held -= 2, n -= 2)
				t += 2;
			STORE(tx_tail, t);
		}
	}
	// The first pair waits for enough behind it to last to the next blocks. A release sends what there is
	bool ready = tx_paired || LOAD(tx_release) || n >= M17_VOICE_TX_LEAD ||
		     (n == M17_VOICE_TX_LEAD - 1 && n > held);

	if (n < 2 || !ready) {
		if (!tx_paired && n > 0)
			tx_waited = true;
		if (tx_paired && !drained)
			count_add(&q->tx_underruns);
		return false;
	}
	memcpy(c2[0], q->tx[t & TX_MASK], C2FX_BITS_BYTES);
	memcpy(c2[1], q->tx[(t + 1u) & TX_MASK], C2FX_BITS_BYTES);
	STORE(tx_tail, (uint8_t)(t + 2));
	tx_paired = true;
	return true;
}

// After the engine's stop: whether another pair follows the next one. Until the flush is in, the release block's
// speech is still to come
static bool tx_voice_more(void *ctx)
{
	(void)ctx;
	if (LOAD(qmem) == NULL || LOAD(tx_enc) == NULL || !LOAD(tx_release))
		return false;
	if (!LOAD(tx_drained))
		return true;
	return (uint8_t)(LOAD(tx_head) - LOAD(tx_tail)) > 2;
}
#endif

// Provider task: the call's link setup frame (rx_start has run for it)
static void rx_lsf_fec(int errs, void *ctx)
{
	m17_voice_fec_t *f[2] = { &fec_call, &fec_tot };

	(void)ctx;
	if (errs < 0)
		return;
	for (unsigned i = 0; i < 2; i++) {
		fec_add(&f[i]->lsf, 1);
		fec_add(&f[i]->lsf_sum, (uint32_t)errs);
		fec_max(&f[i]->lsf_peak, (uint32_t)errs);
	}
}

static const m17_engine_hooks_t hooks = {
	.rx_start = rx_start,
	.rx_end = rx_end,
	.rx_lost = rx_lost,
	.rx_voice_fec = rx_voice_fec,
	.rx_lsf_fec = rx_lsf_fec,
#if CONFIG_M17_STATIC_CODEC
	.tx_voice = tx_voice,
	.tx_voice_more = tx_voice_more,
#endif
};

static void speaker(bool on)
{
	if (cb_speaker != on || LOAD(cb_speaker_unsent)) {
		cb_speaker = on;
		STORE(cb_speaker_unsent, false);
		if (aud != NULL && aud->speaker_pcm != NULL)
			aud->speaker_pcm(on);
	}
}

// The route the voice path wants. The audio block sends it with the mixer's at its end
static void voice_speaker(bool on)
{
	cb_voice_spk = on;
}

static void silence(int16_t *spk)
{
	memset(spk, 0, AUDIO_BLOCK_SAMPLES * sizeof(int16_t));
}

#if CONFIG_M17_STATIC_CODEC
// The bin of a 100 ms window's mean square: floor(2 log2 ms), 0 for ms under 2
static unsigned ms_bin(uint64_t ms)
{
	unsigned b = 0;

	while (b < 62u && (ms >> (b + 1u)) != 0)
		b++;
	// The half step: ms >= 2^(b + 1/2), so ms^2 >= 2^(2b + 1) (ms under 2^31 here: no overflow)
	unsigned bin = 2u * b + ((ms * ms) >> (2u * b + 1u) != 0 ? 1u : 0u);
	return bin < M17_MIC_BINS ? bin : M17_MIC_BINS - 1u;
}

// The raw mic's statistics for one live block: its AC energy into the current 100 ms window
static void mic_level(const int16_t *mic, int32_t mean)
{
	uint64_t e = 0;

	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		int32_t v = mic[i] - mean;

		e += (uint64_t)((int64_t)v * v);
	}
	cb_win_e += e;
	if (++cb_win_n < M17_MIC_WIN_BLOCKS)
		return;
	unsigned bin = ms_bin(cb_win_e / (M17_MIC_WIN_BLOCKS * AUDIO_BLOCK_SAMPLES));

	cb_win_e = 0;
	cb_win_n = 0;
	if (cb_mic_windows < 0xFFFFu) {	// 109 minutes
		STORE(cb_mic_hist[bin], (uint16_t)(cb_mic_hist[bin] + 1u));
		STORE(cb_mic_windows, (uint16_t)(cb_mic_windows + 1u));
	}
}

static void mic_reset_stats(void)
{
	memset(cb_mic_hist, 0, sizeof cb_mic_hist);
	STORE(cb_mic_windows, 0);
	cb_win_e = 0;
	cb_win_n = 0;
	STORE(cb_mic_peak, 0);
}

static void queued_one(uint8_t h)
{
	STORE(tx_head, (uint8_t)(h + 1));
}

// After PTT release: no more mic. One zero block brings out the encoder's delayed frame (c2fx.h), and one more makes
// the queue whole pairs: the engine takes frames in pairs from 0, so the head's parity is the queue's. A full queue
// waits for the engine to take a pair. One encode a block, as in transmit
static void release_block(m17_voice_queue_t *q, c2fx_enc_t *enc, uint8_t h, bool full, int16_t *spk)
{
	silence(spk);
	if (LOAD(tx_drained) || full)
		return;
	if (!cb_tx_ready || (cb_flushed && (h & 1u) == 0)) {
		STORE(tx_drained, true);	// no block was encoded, or the queue is whole pairs
		return;
	}
	c2fx_encode(enc, spk, q->tx[h & TX_MASK], scratch);
	count_add(&q->tx_encoded);
	queued_one(h);
	if (cb_flushed || ((uint8_t)(h + 1) & 1u) == 0)
		STORE(tx_drained, true);
	cb_flushed = true;
}

static void tx_block(m17_voice_queue_t *q, c2fx_enc_t *enc, const int16_t *mic, int16_t *spk)
{
	uint16_t gain = miclimit_add_db(radio_mic_pcm_q8(), M17_VOICE_CODEC_DB);
	voice_speaker(false);
	if (voice_codec()) {
		uint8_t h = tx_head;
		bool full = (uint8_t)(h - LOAD(tx_tail)) >= M17_VOICE_TX_QUEUE;
		uint8_t discarded[C2FX_BITS_BYTES];
		int32_t mean = 0;
		uint16_t peak = 0;
		bool tx_start = !cb_tx_ready;

		if (LOAD(tx_release)) {
			release_block(q, enc, h, full, spk);
			return;
		}
		if (!cb_tx_ready) {
			c2fx_enc_init(enc);
			miclimit_reset(&cb_limit, gain);
			mic_reset_stats();
			STORE(cb_held, 0);
			STORE(cb_hold_peak, 0);
			STORE(cb_muted, 0);
			cb_mic_live = false;
			cb_settle = M17_TX_MIC_SETTLE;
			cb_tx_ready = true;
		}
		for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
			uint16_t a = (uint16_t)(mic[i] < 0 ? -mic[i] : mic[i]);

			mean += mic[i];
			if (a > peak)
				peak = a;
		}
		mean /= AUDIO_BLOCK_SAMPLES;
		STORE(cb_mic_dc, (int16_t)mean);
		if (!cb_mic_live && LOAD(tx_keyed) && cb_settle == 0) {
			// The route has settled: the filter starts on this sample, the limiter at the set gain
			cb_mic_live = true;
			hpf1_reset(&cb_hpf, mic[0]);
			miclimit_reset(&cb_limit, gain);
			mic_reset_stats();
		}
		m17_voice_mic_gate_t gate = LOAD(mic_gate);
		// Asked in the key-up's blocks too: the gate counts the transmission's blocks from its first
		bool gated = gate != NULL && gate(tx_start);
		if (cb_mic_live && gated) {
			// A beep on the speaker is in the mic too: silence, and the high-pass and limiter keep their state for
			// the next live block. The mic's figures still count it (they are the board's samples)
			if (peak > cb_mic_peak)
				STORE(cb_mic_peak, peak);
			mic_level(mic, mean);
			STORE(cb_muted, (uint16_t)(cb_muted + 1u));
			silence(spk);
		} else if (cb_mic_live) {
			if (peak > cb_mic_peak)
				STORE(cb_mic_peak, peak);
			mic_level(mic, mean);
			// The muted speaker buffer holds the filtered and gained PCM, keeping a block off the audio stack.
			hpf1_block(&cb_hpf, M17_TX_HPF_K12, mic, spk, AUDIO_BLOCK_SAMPLES);
			if (gain != MICLIMIT_UNITY)
				miclimit_block(&cb_limit, gain, spk, spk, AUDIO_BLOCK_SAMPLES);
		} else {
			if (LOAD(tx_keyed))
				cb_settle--;
			STORE(cb_held, (uint16_t)(cb_held + 1u));
			if (peak > cb_hold_peak)
				STORE(cb_hold_peak, peak);
			silence(spk);
		}
		// Even a discarded frame advances the encoder's lookahead.
		// Held silence past M17_VOICE_TX_HELD would take the room of speech: left out, and no drop
		bool spare = !cb_mic_live && (uint8_t)(h - LOAD(tx_tail)) >= M17_VOICE_TX_HELD;

		c2fx_encode(enc, spk, full || spare ? discarded : q->tx[h & TX_MASK], scratch);
		count_add(&q->tx_encoded);
		if (spare) {
			// nothing to queue
		} else if (full) {
			count_add(&q->tx_dropped);
		} else {
			if (!cb_mic_live)
				STORE(tx_held_end, (uint8_t)(h + 1));
			queued_one(h);
		}
	}
	silence(spk);
}
#endif

static uint32_t spk_reprimes(void)
{
	return aud != NULL && aud->spk_reprimes != NULL ? aud->spk_reprimes() : 0;
}

// The receive counters since boot: the released memory's and the live queue's
static void rx_totals(m17_voice_rx_counts_t *out)
{
	m17_voice_queue_t *q = LOAD(qmem);

	out->frames = LOAD(rx_tot.frames);
	out->lost = LOAD(rx_tot.lost);
	out->underruns = LOAD(rx_tot.underruns);
	out->dropped = LOAD(rx_tot.dropped);
	out->discarded = LOAD(rx_tot.discarded);
	out->own = LOAD(rx_tot.own);
	out->shed = LOAD(rx_tot.shed);
	out->spk_reprimes = spk_reprimes();
	if (q == NULL)
		return;
	out->frames += __atomic_load_n(&q->rx_frames, __ATOMIC_RELAXED);
	out->lost += __atomic_load_n(&q->rx_lost, __ATOMIC_RELAXED);
	out->underruns += __atomic_load_n(&q->rx_underruns, __ATOMIC_RELAXED);
	out->dropped += __atomic_load_n(&q->rx_dropped, __ATOMIC_RELAXED);
	out->discarded += __atomic_load_n(&q->rx_discarded, __ATOMIC_RELAXED);
	out->own += __atomic_load_n(&q->rx_own, __ATOMIC_RELAXED);
	out->shed += __atomic_load_n(&q->rx_shed, __ATOMIC_RELAXED);
}

// Audio task, as a received call's first block is taken: m17v.last_* count from here
static void mark_last(void)
{
	m17_voice_rx_counts_t b;

	rx_totals(&b);
	STORE(last_base.frames, b.frames);
	STORE(last_base.lost, b.lost);
	STORE(last_base.underruns, b.underruns);
	STORE(last_base.dropped, b.dropped);
	STORE(last_base.discarded, b.discarded);
	STORE(last_base.own, b.own);
	STORE(last_base.shed, b.shed);
	STORE(last_base.spk_reprimes, b.spk_reprimes);
}

// Radio task, with the stream stopped and the provider done with the memory: its receive counters go into the totals.
// The memory is unpublished first, so a reader sees them at most once (briefly not at all)
static void fold_rx(void)
{
	m17_voice_queue_t *q = LOAD(qmem);

	if (q == NULL)
		return;
	STORE(qmem, NULL);
	STORE(rx_tot.frames, rx_tot.frames + q->rx_frames);
	STORE(rx_tot.lost, rx_tot.lost + q->rx_lost);
	STORE(rx_tot.underruns, rx_tot.underruns + q->rx_underruns);
	STORE(rx_tot.dropped, rx_tot.dropped + q->rx_dropped);
	STORE(rx_tot.discarded, rx_tot.discarded + q->rx_discarded);
	STORE(rx_tot.own, rx_tot.own + q->rx_own);
	STORE(rx_tot.shed, rx_tot.shed + q->rx_shed);
}

// The idle task has been out too long for another decode
static bool idle_starved(void)
{
	m17_voice_idle_out_t f = LOAD(idle_out);

	return f != NULL && f() >= M17_VOICE_SHED_MS;
}

// A block without its decode. The first of a run plays the 10 ms still inside the decoder, falling to silence: cut
// there instead, the voice would click, and those 10 ms would sound again before the next frame decoded. That one
// then fades in as a call's first does, and the background level stays
static void shed_block(m17_voice_queue_t *q, int16_t *spk)
{
	if (cb_dec_dirty) {
		c2fx_dec_flush(dec, spk);
		cb_dec_dirty = false;
	} else {
		silence(spk);
	}
	count_add(&q->rx_shed);
}

static void rx_block(int16_t *spk)
{
	m17_voice_queue_t *q = LOAD(qmem);
	uint8_t seq, t, h, queued;
	bool ended, new_call = false;

	if (q == NULL) {
		silence(spk);
		return;
	}
	// Read the head first so frames from a newer call are never discarded as old.
	h = LOAD(rx_head);
	seq = LOAD(rx_seq);
	if (seq != cb_seq) {
		if (!voice_codec()) {
			silence(spk);
			return;
		}
		STORE(cb_seq, seq);
		STORE(cb_live, true);
		new_call = true;
		cb_primed = false;
		cb_lead = 0;
		if (LOAD(dec_init_due)) {
			STORE(dec_init_due, false);	// first: a retarget from now on is for the next call
			c2fx_dec_init(dec);
			cb_dec_dirty = false;
		} else if (cb_dec_dirty) {
			// The last call was cut off (a retune, a key-up, a newer call) before its flush: drop its tail, so this
			// call fades in from silence. The block is overwritten below. The background level stays
			c2fx_dec_flush(dec, spk);
			cb_dec_dirty = false;
		}
	}
	t = rx_tail;
	while (t != h && q->q[t & MASK].seq != cb_seq) {
		t++;
		count_add(&q->rx_discarded);
	}
	STORE(rx_tail, t);
	if (new_call)
		mark_last();	// after the old call's frames are discarded: they are its, not this call's
	ended = LOAD(rx_end_seq) == cb_seq;
	queued = (uint8_t)(h - t);
	if (!cb_live) {
		silence(spk);
		return;
	}
	if (!voice_codec()) {
		silence(spk);
		return;
	}
	if (!cb_primed) {
		if (queued < M17_VOICE_PRIME) {
			voice_speaker(false);
			if (ended) {
				STORE(cb_live, false);
				for (; queued != 0; queued--)
					count_add(&q->rx_discarded);
				STORE(rx_tail, h);
				codec_release(CODEC_VOICE);
			}
			silence(spk);
			return;
		}
		cb_primed = true;
		cb_lead = M17_VOICE_LEAD;
		voice_speaker(true);
	}
	if (cb_lead != 0) {
		cb_lead--;
		silence(spk);
		return;
	}
	if (queued == 0) {
		if (ended && cb_dec_dirty) {
			// The call's last 10 ms are still in the decoder: one more block, speaker on, then it closes
			c2fx_dec_flush(dec, spk);
			cb_dec_dirty = false;
			return;
		}
		if (ended) {
			STORE(cb_live, false);
			voice_speaker(false);
			codec_release(CODEC_VOICE);
			silence(spk);
			return;
		}
		count_add(&q->rx_underruns);
		if (idle_starved()) {
			shed_block(q, spk);
			return;
		}
		c2fx_decode(dec, NULL, spk, scratch);
		cb_dec_dirty = true;
		return;
	}
	if (idle_starved()) {
		STORE(rx_tail, (uint8_t)(t + 1));	// the call keeps its pace: the frame is gone, not late
		shed_block(q, spk);
		return;
	}
	{
		const m17_voice_entry_t *e = &q->q[t & MASK];
		bool lost = e->lost != 0;

		if (lost)
			c2fx_decode(dec, NULL, spk, scratch);
		else
			c2fx_decode(dec, e->bits, spk, scratch);
		cb_dec_dirty = true;
		STORE(rx_tail, (uint8_t)(t + 1));
		if (lost)
			count_add(&q->rx_lost);
		else
			count_add(&q->rx_frames);
	}
}

void m17VoiceAudioBlock(const int16_t *mic, int16_t *spk, void *ctx)
{
	m17_voice_queue_t *q = LOAD(qmem);

	(void)mic;
	(void)ctx;
	if (q == NULL) {
		silence(spk);
		return;
	}
#if CONFIG_M17_STATIC_CODEC
	c2fx_enc_t *enc = LOAD(tx_enc);

	if (enc != NULL)
		tx_block(q, enc, mic, spk);
	else
#endif
	{
		rx_block(spk);
		// the voice's gain before the beeps are mixed in, as DMR, NXDN and P25 do (radio/voice_gain.h)
		miclimit_play_block(&cb_spk_limit, LOAD(spk_gain_q8), cb_voice_spk, spk, AUDIO_BLOCK_SAMPLES);
	}
	// Beeps: this stream owns the PCM audio, so they are mixed in here, as on DMR and P25 (radio/beep.h)
	m17_voice_mixer_t mix = LOAD(mixer);
	bool mixing = mix != NULL && mix(spk);

	STORE(cb_mixing, mixing);	// the radio task's poll leaves the stream up while a beep sounds
	speaker(cb_voice_spk || mixing);
}

static void stream_start(void)
{
	if (aud == NULL || aud->start == NULL)
		return;
	STORE(cb_speaker_unsent, true);
	streaming = aud->start(m17VoiceAudioBlock, NULL);
}

static void stream_stop(void)
{
	if (streaming && aud != NULL && aud->stop != NULL) {
		aud->stop();
		if (aud->speaker_pcm != NULL)
			aud->speaker_pcm(false);
	}
	streaming = false;
	cb_speaker = cb_voice_spk = cb_mixing = false;
}

void m17VoiceOwnEcho(uint64_t own, bool transmitting, uint32_t now_ms)
{
	if (transmitting) {
		own_tx_seen = true;
		own_tx_ms = now_ms;
	}
	bool hold = own != 0 && own_tx_seen && (transmitting || now_ms - own_tx_ms < M17_VOICE_OWN_ECHO_MS);

	if (!hold)
		own_tx_seen = transmitting;	// expired: a wrapped clock can't bring it back
	// The address before the hold: the provider reads the hold first
	STORE(own_lo, (uint32_t)own);
	STORE(own_hi, (uint16_t)(own >> 32));
	STORE(own_hold, hold);
}

void m17VoiceInit(const hal_audio_t *audio)
{
	aud = audio;
}

void m17VoiceBegin(void *sc, void *st, void *qu, const struct m17_rx *rx)
{
	fold_rx();	// a session's memory replaced without End: its counts stay
	rx_head = rx_tail = 0;
	rx_seq = rx_end_seq = 0;
	cb_seq = 0;
	cb_live = cb_primed = cb_speaker = cb_voice_spk = cb_mixing = false;
	cb_lead = 0;
	own_call = OWN_UNDECIDED;
	STORE(cb_speaker_unsent, false);
	if (sc == NULL || st == NULL || qu == NULL ||
	    (((uintptr_t)sc | (uintptr_t)st | (uintptr_t)qu) & 7u) != 0) {
		scratch = NULL;
		dec = NULL;
		STORE(rx_bound, NULL);
		STORE(qmem, NULL);
		return;
	}
	scratch = sc;
	dec = st;
	memset(qu, 0, sizeof(m17_voice_queue_t));
	// A new session, a new channel: the callback initializes the decoder on the first block of the session's first
	// call. Begin stays off the audio task
	cb_dec_dirty = false;
	STORE(dec_init_due, true);
	STORE(rx_bound, rx);
	STORE(qmem, qu);
}

// A transmission holds the voice path, from TxStart to TxStop
static bool tx_held(void)
{
#if CONFIG_M17_STATIC_CODEC
	return LOAD(tx_enc) != NULL;
#else
	return false;
#endif
}

// The callback has seen the latest call, it has ended, nothing is queued and no beep sounds. Radio task
static bool rx_idle(void)
{
	uint8_t seq = LOAD(rx_seq);

	return !LOAD(cb_live) && LOAD(cb_seq) == seq && LOAD(rx_end_seq) == seq && LOAD(rx_head) == LOAD(rx_tail) &&
	       !LOAD(cb_mixing);
}

void m17VoicePoll(void)
{
	if (LOAD(qmem) == NULL)
		return;
#if CONFIG_M17_STATIC_CODEC
	// Released and drained: nothing more for the mic or the encoder while the engine sends the rest
	if (streaming && tx_held() && LOAD(tx_drained) && !LOAD(cb_mixing)) {
		stream_stop();
		return;
	}
#endif
	// A received call over and played out: the mic interrupt and the audio task rest until the next call or key-up
	if (streaming && !tx_held() && rx_idle()) {
		stream_stop();
		return;
	}
	if (!streaming && !tx_held() && aud != NULL && aud->start != NULL && LOAD(rx_head) != LOAD(rx_tail))
		stream_start();
}

static void halt_rx(void)
{
	uint8_t seq;

	if (LOAD(qmem) == NULL)
		return;
	seq = (uint8_t)(LOAD(rx_seq) + 1);
	STORE(rx_seq, seq);
	STORE(rx_end_seq, seq);
}

void m17VoiceHalt(void)
{
	m17VoiceTxStop();
	halt_rx();
}

void m17VoiceRetarget(void)
{
	STORE(dec_init_due, true);
}

bool m17VoiceTxStart(void *encoder)
{
#if CONFIG_M17_STATIC_CODEC
	c2fx_enc_t *active = LOAD(tx_enc);

	if (encoder == NULL || (uintptr_t)encoder % _Alignof(c2fx_enc_t) != 0 ||
	    LOAD(qmem) == NULL || aud == NULL || aud->start == NULL || aud->stop == NULL)
		return false;
	if (active != NULL) {
		if (!LOAD(tx_release))
			return active == encoder;
		m17VoiceTxStop();	// a key-up before the last one's end: that one is over
	}
	halt_rx();
	tx_head = tx_tail = 0;
	cb_tx_ready = false;
	cb_flushed = false;
	tx_paired = false;
	tx_held_end = 0;
	tx_held_passed = false;
	tx_waited = false;
	STORE(tx_release, false);
	STORE(tx_drained, false);
	STORE(tx_keyed, false);
	STORE(tx_enc, encoder);
	if (!streaming)
		stream_start();
	if (!streaming)
		m17VoiceTxStop();
	return streaming;
#else
	(void)encoder;
	return false;
#endif
}

void m17VoiceTxKeyed(void)
{
#if CONFIG_M17_STATIC_CODEC
	if (LOAD(tx_enc) != NULL)
		STORE(tx_keyed, true);
#endif
}

void m17VoiceTxRelease(void)
{
#if CONFIG_M17_STATIC_CODEC
	if (LOAD(tx_enc) != NULL)
		STORE(tx_release, true);
#endif
}

void m17VoiceTxStop(void)
{
#if CONFIG_M17_STATIC_CODEC
	if (LOAD(tx_enc) == NULL)
		return;
	// Close PCM before releasing state. The higher-priority audio task cannot hold
	// a block across this radio-task call, and stop prevents further callbacks.
	stream_stop();
	STORE(tx_enc, NULL);
	STORE(tx_release, false);
	STORE(tx_drained, false);
	codec_release(CODEC_VOICE);
#endif
}

void m17VoiceEnd(void)
{
	m17VoiceTxStop();
	stream_stop();
	codec_release(CODEC_VOICE);
	STORE(rx_bound, NULL);
	scratch = NULL;
	dec = NULL;
	fold_rx();
}

bool m17VoiceStreaming(void)
{
	return streaming;
}

void m17VoiceSetMixer(m17_voice_mixer_t m)
{
	STORE(mixer, m);
}

void m17VoiceSetSpkGainQ8(uint16_t q8)
{
	STORE(spk_gain_q8, q8);
}

void m17VoiceSetMicGate(m17_voice_mic_gate_t g)
{
	STORE(mic_gate, g);
}

void m17VoiceSetIdleOut(m17_voice_idle_out_t f)
{
	STORE(idle_out, f);
}

const m17_engine_hooks_t *m17VoiceHooks(void)
{
	return &hooks;
}

#if CONFIG_M17_STATIC_CODEC
// log2(x) in Q8, x >= 1: the integer part, then the fraction a bit at a time by squaring the mantissa
static int32_t log2_q8(uint64_t x)
{
	int32_t ip = 0;

	while (ip < 62 && (x >> (ip + 1)) != 0)
		ip++;
	uint64_t m = ip >= 30 ? x >> (ip - 30) : x << (30 - ip);	// x / 2^ip in Q30: [1, 2)
	int32_t r = ip * 256;

	for (int32_t bit = 128; bit != 0; bit >>= 1) {
		m = (m * m) >> 30;
		if (m >= (2ull << 30)) {
			m >>= 1;
			r += bit;
		}
	}
	return r;
}

// The loudest 30 % of the 100 ms windows, as one RMS in dBFS (rounded): each bin stands for its geometric center,
// 2^(bin/2 + 1/4), so the figure is within 0.75 dB of the windows' own. INT16_MIN with no window yet
static int16_t mic_loud30_db(void)
{
	uint32_t n = LOAD(cb_mic_windows), want = (n * 3u + 9u) / 10u, taken = 0;
	uint64_t sum = 0;	// Q10 mean squares

	if (n == 0)
		return INT16_MIN;
	for (int j = (int)M17_MIC_BINS - 1; j >= 0 && taken < want; j--) {
		uint32_t c = LOAD(cb_mic_hist[j]);

		if (c > want - taken)
			c = want - taken;
		// 2^(1/4) = 1218 / 1024, 2^(3/4) = 1722 / 1024
		sum += (uint64_t)c * ((1ull << (j / 2)) * ((j & 1) != 0 ? 1722u : 1218u));
		taken += c;
	}
	if (taken == 0)
		return INT16_MIN;	// the windows were counted as the histogram was read
	uint64_t ms_q10 = sum / taken;

	if (ms_q10 == 0)
		ms_q10 = 1;
	// 10 log10(ms) - 20 log10(32768) = 3.0103 (log2(ms_q10) - 10) - 90.309
	int32_t db_x1000 = (int32_t)(((int64_t)(log2_q8(ms_q10) - 10 * 256) * 30103) / 2560) - 90309;
	return (int16_t)(db_x1000 >= 0 ? (db_x1000 + 500) / 1000 : -((-db_x1000 + 500) / 1000));
}
#endif

static void fec_copy(m17_voice_fec_t *out, const m17_voice_fec_t *in)
{
	const uint32_t *r = (const uint32_t *)in;
	uint32_t *w = (uint32_t *)out;

	for (size_t i = 0; i < sizeof *out / sizeof(uint32_t); i++)
		w[i] = fec_get(&r[i]);
}

void m17VoiceGetFec(m17_voice_fec_t *call, m17_voice_fec_t *total)
{
	if (call != NULL)
		fec_copy(call, &fec_call);
	if (total != NULL)
		fec_copy(total, &fec_tot);
}

void m17VoiceFecReset(void)
{
	fec_zero(&fec_call);
	fec_zero(&fec_tot);
}

void m17VoiceGetCounts(m17_voice_counts_t *out)
{
	m17_voice_rx_counts_t tot;

	memset(out, 0, sizeof *out);
	rx_totals(&tot);
	out->rx_frames = tot.frames;
	out->rx_lost = tot.lost;
	out->rx_underruns = tot.underruns;
	out->rx_dropped = tot.dropped;
	out->rx_discarded = tot.discarded;
	out->rx_own = tot.own;
	out->rx_shed = tot.shed;
	out->spk_reprimes = tot.spk_reprimes;
	// The audio task writes the base field by field as a call begins: a read across that sees a mix for one view
	out->last.frames = tot.frames - LOAD(last_base.frames);
	out->last.lost = tot.lost - LOAD(last_base.lost);
	out->last.underruns = tot.underruns - LOAD(last_base.underruns);
	out->last.dropped = tot.dropped - LOAD(last_base.dropped);
	out->last.discarded = tot.discarded - LOAD(last_base.discarded);
	out->last.own = tot.own - LOAD(last_base.own);
	out->last.shed = tot.shed - LOAD(last_base.shed);
	out->last.spk_reprimes = tot.spk_reprimes - LOAD(last_base.spk_reprimes);
	m17_voice_queue_t *q = LOAD(qmem);

	if (q == NULL)
		return;	// no session: the transmit figures are zero
#if CONFIG_M17_STATIC_CODEC
	out->tx_encoded = __atomic_load_n(&q->tx_encoded, __ATOMIC_RELAXED);
	out->tx_dropped = __atomic_load_n(&q->tx_dropped, __ATOMIC_RELAXED);
	out->tx_underruns = __atomic_load_n(&q->tx_underruns, __ATOMIC_RELAXED);
	// The limiter's figures are 16-bit fields the audio task writes alone: a torn read is not possible
	out->tx_mic_peak = LOAD(cb_mic_peak);
	out->tx_enc_peak = __atomic_load_n(&cb_limit.peak_out, __ATOMIC_RELAXED);
	out->tx_mic_low_q8 = __atomic_load_n(&cb_limit.low_q8, __ATOMIC_RELAXED);
	out->tx_mic_rms_db = mic_loud30_db();
	out->tx_mic_windows = LOAD(cb_mic_windows);
	out->tx_mic_dc = LOAD(cb_mic_dc);
	out->tx_mic_held = LOAD(cb_held);
	out->tx_mic_hold_peak = LOAD(cb_hold_peak);
	out->tx_mic_muted = LOAD(cb_muted);
#else
	out->tx_encoded = out->tx_dropped = out->tx_underruns = 0;
	out->tx_mic_peak = out->tx_enc_peak = out->tx_mic_low_q8 = 0;
	out->tx_mic_rms_db = INT16_MIN;
	out->tx_mic_windows = out->tx_mic_held = out->tx_mic_hold_peak = out->tx_mic_muted = 0;
	out->tx_mic_dc = 0;
#endif
}

bool m17VoiceBenchEnter(void)
{
#if CONFIG_M17_STATIC_CODEC
	if (LOAD(tx_enc) != NULL)
		return false;
#endif
	return codec_claim(CODEC_BENCH);
}

void m17VoiceBenchLeave(void)
{
	// The bench initialized the decoder and decoded its own stream on it: the next call starts it afresh
	STORE(dec_init_due, true);
	codec_release(CODEC_BENCH);
}

#endif
