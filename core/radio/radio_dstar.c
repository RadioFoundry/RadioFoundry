// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// D-STAR DV in the radio core (radio_dstar.h)
#include <string.h>
#include "radio/radio_dstar.h"

#if CONFIG_DSTAR
#include "board.h"
#include "radio/radio.h"
#include "radio/beep.h"
#include "radio/radio_mode_ram.h"
#include "radio/radio_flat.h"
#include "settings/settings.h"
#include "codeplug/codeplug_modes.h"
#include "dstar/dstar_engine.h"
#if CONFIG_DSTAR_AIR_TX
#include "dstar/dstar_air.h"
#endif
#include "dstar/dstar_codeplug.h"
#include "dsp/miclimit.h"
#include "radio/mic_gain.h"

#if (RADIO_DSTAR_VOICE_Q & (RADIO_DSTAR_VOICE_Q - 1u)) != 0 || RADIO_DSTAR_VOICE_Q > 128u
#error "RADIO_DSTAR_VOICE_Q must be a power of two up to 128"
#endif

#define LOAD(x)		__atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v)	__atomic_store_n(&(x), (v), __ATOMIC_RELEASE)
#define QMASK		(RADIO_DSTAR_VOICE_Q - 1u)
#define RX_CHUNK	128u	// samples per read from the board, on the radio task's stack
#define FLAT_RATE_DEF	8000u

static const hal_audio_t *aud;
static const hal_audio_tap_t *tap;

// In the area the radio core lends the mode that runs (radio_mode_ram.h): taken at start, given back at stop, so NULL
// whenever D-STAR isn't running. Another mode's engine uses the same bytes while its channel is tuned
static radio_dstar_area_t *area;
static dstar_engine_t *eng;
static dstar_path_t path;
// The voice codec (radio_dstar_voice_mem_t) while the vocoder lends its RAM; NULL: no voice. dec and enc point into it
static radio_dstar_voice_mem_t *vmem;
static mbe2400_mem_t dec;
static mbe2400_enc_mem_t enc;
static bool running, streaming, rx_on;
static radio_dstar_view_t view;
static char view_msg_tx[RADIO_DSTAR_MSG];	// our slow data message, as on air
static bool view_dirty;
static radio_dstar_stats_t stats;
// The counters at the debug link's last reset, which radio_dstar_stats subtracts (dmr_call_reset_stats keeps its bases
// the same way). stats has three writers (the radio task, the audio task and the transmit interrupt), all above the
// debug link's task, so a reset that zeroed stats itself could be preempted part way: an over's played frame survived
// while the block it played in was zeroed, and an increment between a counter's bytes kept half of the old count. The
// reset now writes only here, which nothing else writes; 68 bytes, against a request each writer would have to serve
// (a mode not running serves none)
static radio_dstar_stats_t stats_base;

// The routing: the channel's (dstar_codeplug.h), and the one-over and for-now UR choices over it
static dstar_chan_t chan;
static char ur_temp[RADIO_DSTAR_CALL];	// for now (CQ, reply); [0] == 0: none
static char ur_once[RADIO_DSTAR_CALL];	// the next over only (reflector commands); [0] == 0: none
static uint8_t ur_temp_mode, ur_once_mode;
static uint16_t cur_number = 0xFFFFu;	// the channel they were chosen on (0: the VFO)

// Voice frames. RX: producer the radio task (the deframer's callback), consumer the audio callback. TX: producer the
// audio callback (the encoder), consumer the modulator's voice pull in the radio task (AIR) or board interrupt
static uint8_t rxq[RADIO_DSTAR_VOICE_Q][DSTAR_VOICE_BYTES];
static uint8_t rx_head, rx_tail;
static uint8_t txq[RADIO_DSTAR_VOICE_Q][DSTAR_VOICE_BYTES];
static uint8_t tx_head, tx_tail;

// Overs. rx_seq bumps at each header the radio task delivers and rx_end_seq takes its value at the end, so the audio
// callback sees an over's edges without a lock; tx_on and tx_released are the radio task's, read by the others
static uint8_t rx_seq, rx_end_seq;
static volatile bool tx_on, tx_released, tx_done;
#if CONFIG_DSTAR_AIR_TX
static const hal_air_t *tx_air;
static uint32_t air_rx_hz;
static radio_bw_t air_rx_bw;
static subtone_t air_rx_tone;
static bool air_retuned, air_last;
static bool air_invert;			// path.tx_invert as the over started: a calibration set mid-over waits for the next
static uint8_t air_events;
static uint32_t air_progress_ms;
#define AIR_TX_DONE_EVENT      0x01u
#define AIR_TX_UNDERRUN_EVENT  0x02u
// Refill every radio poll. Allow the provider's 30 ms slots, lead-in and tail before declaring stalled hardware.
#define AIR_TX_STALL_MS        350u
#else
static uint32_t tx_done_ms;		// when the radio task first saw tx_done, 0 = not yet
static uint32_t tx_drain_ms;		// when the radio task first saw the release, 0 = not yet
#endif

// The audio callback's own state
static uint8_t cb_rx_seq;
static bool cb_playing, cb_primed, cb_speaker, cb_mixing, cb_tx;
// Which direction the voice memory's shared part (the prediction, the synthesis) was started for. A transmission in
// the middle of a received over leaves the decoder's state gone: the rest of that over plays as silence, not as
// frames decoded from the encoder's prediction
static enum { CB_VOICE_NONE, CB_VOICE_ENC, CB_VOICE_DEC } cb_voice;
static miclimit_t cb_limit;		// the mic gain's limiter, for the over being sent

// The bench's test signal (radio_dstar_test): set by another task between transmissions
static uint8_t test_kind, tx_kind;
#if !CONFIG_DSTAR_AIR_TX
static uint16_t test_hz;
static uint8_t test_level = 100;
// What the interrupt reads, copied by radio_dstar_tx_start before the pull is hooked and left alone until the next
// over. The interrupt read test_kind and path live before: radio_dstar_test's "never mid-over" was a check-then-write
// on another task (the radio task could key in between, and a switch from TONE to DOTS sent the interrupt into a
// modulator the tone path never set up), and radio_dstar_cal_reload, which runs in RS_TX too, zeroes path before
// refilling it (a sample in that window divided by path.rate = 0 in step_of)
static uint32_t tx_rate;
static int32_t tx_amp_1khz;
static uint32_t test_phase, test_step;	// a 2^32 turn per cycle
static int32_t test_sweep_dir;
static uint32_t test_n;
#endif

// --- small helpers ---

static bool field_blank(const char *f, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		if (f[i] != ' ' && f[i] != '\0') {
			return false;
		}
	}
	return true;
}

static void dirty(void)
{
	view_dirty = true;
}

// --- calibration ---

#if CONFIG_DSTAR_AIR_TX
static bool air_test_ok(uint8_t kind)
{
	return kind == RDSTAR_TEST_OFF || kind == RDSTAR_TEST_SILENT;
}

static bool tx_path_ok(void)
{
	const hal_air_t *air = board.air;
	return CONFIG_DSTAR_TX && board.radio != NULL && board.radio->set_mode != NULL && board.radio->rx != NULL &&
	       air != NULL && air->fit != NULL && air->open != NULL && air->close != NULL &&
	       air->tx_begin != NULL && air->tx_queue != NULL && air->tx_space != NULL && air->tx_abort != NULL &&
	       air->tx_chunk_syms > 0 && air->tx_chunk_syms <= AIR_CHUNK_SYMS_MAX && air->tx_queue_depth > 0;
}
#else
static uint32_t tx_flat_rate(void)
{
	return tap->fm_tx_flat_rate_hz != 0 ? tap->fm_tx_flat_rate_hz : FLAT_RATE_DEF;
}

// A board without a usable flat transmit path receives only: PTT is refused.
static bool tx_path_ok(void)
{
	if (!CONFIG_DSTAR_TX || tap == NULL || (tap->caps & AUDIO_TAP_FM_TX_FLAT) == 0 || tap->fm_tx_inject == NULL) {
		return false;
	}
	uint32_t rate = tx_flat_rate();
	return rate >= DSTAR_RATE_MIN && rate <= DSTAR_RATE_MAX;
}
#endif

// The board's flat paths with the bench's settings over them (settings_t flat_*: 0 = the board's)
void radio_dstar_cal_reload(void)
{
	audio_tap_flat_cal_t c;
	radio_flat_cal(tap, &c);
	memset(&path, 0, sizeof path);
	path.rate = tap != NULL && tap->fm_rx_flat_rate_hz != 0 ? tap->fm_rx_flat_rate_hz : FLAT_RATE_DEF;
	// +-1200 Hz for a long run of one value (dstar-modem.md 2.1); the board's scale is per kHz
	int32_t amp = (int32_t)c.tx_1khz * 6 / 5;
	path.tx_amp = (int16_t)(amp > 32000 ? 32000 : amp < -32000 ? -32000 : amp);
	path.tx_invert = c.tx_invert;
	path.rx_invert = c.rx_invert;
	path.tx_hpf_hz = c.tx_hpf_hz;
	path.rx_hpf_hz = c.rx_hpf_hz;
	if (running) {
#if !CONFIG_DSTAR_AIR_TX
		view.fault = path.tx_amp == 0 && tx_path_ok() ? RDSTAR_NO_CAL : view.fault == RDSTAR_NO_CAL ? RDSTAR_OK : view.fault;
#endif
		dirty();
	}
}

#if !CONFIG_DSTAR_AIR_TX
static uint16_t tx_latency_ms(void)
{
	const audio_tap_flat_cal_t *c = tap != NULL && tap->flat_cal != NULL ? tap->flat_cal() : NULL;
	return c != NULL ? c->tx_latency_ms : 0;
}
#endif

// --- the header we send ---

// MY: set on the radio (Settings), else the codeplug's D-STAR record, else the radio's callsign
static void station_load(void)
{
	dstar_station_t st;
	memset(&st, ' ', sizeof st);
	dstar_station_load(&st);
	settings_t *s = settings_begin();
	char my[RADIO_DSTAR_CALL], sfx[RADIO_DSTAR_SUFFIX], msg[RADIO_DSTAR_MSG];
	memcpy(my, s->dstar_my, sizeof my);
	memcpy(sfx, s->dstar_suffix, sizeof sfx);
	memcpy(msg, s->dstar_msg, sizeof msg);
	settings_end(0);
	if (!field_blank(my, sizeof my)) {
		memcpy(st.my, my, sizeof my);
		memcpy(st.suffix, sfx, sizeof sfx);	// the suffix belongs to the callsign it was set with
	}
	if (!field_blank(msg, sizeof msg)) {
		memcpy(st.msg, msg, sizeof msg);
	}
	if (field_blank(st.my, sizeof st.my)) {
		char name[CODEPLUG_NAME_LEN + 1];
		codeplug_radio_name(name);
		dstar_field_set(st.my, sizeof st.my, name);
	}
	dstar_field_text(view.tx_my, st.my, sizeof st.my);
	dstar_field_text(view.tx_suffix, st.suffix, sizeof st.suffix);
	view.no_call = view.tx_my[0] == '\0';
	memcpy(view_msg_tx, st.msg, sizeof st.msg);
}

// The UR in force: the one-over command, else the for-now choice, else the channel's
static const char *ur_now(uint8_t *mode)
{
	if (ur_once[0] != 0) {
		*mode = ur_once_mode;
		return ur_once;
	}
	if (ur_temp[0] != 0) {
		*mode = ur_temp_mode;
		return ur_temp;
	}
	*mode = RDSTAR_UR_CHANNEL;
	return chan.ur;
}

// RPT1 and RPT2 left blank on a direct channel go out as "DIRECT", what other radios send and show for a simplex over.
// A repeater's field carries its module letter in the eighth place ("Q1RP   B"): a gateway or repeater compares the
// whole eight bytes with its own, so "Q1RP B  ", the callsign and letter as someone types them with one space, is
// another station's call and the over goes nowhere past the repeater. An Icom radio never sends that: its repeater
// list keeps call and module apart. So a field ending in a space and one letter, in any place before the eighth, has
// the letter moved there. Anything else (a seven-character call with its letter run on, "DCS933C", a gateway command)
// goes as written: there is no telling where its callsign ends
static void rpt_field(char *dst, const char *src)
{
	if (field_blank(src, RADIO_DSTAR_CALL)) {
		memcpy(dst, "DIRECT  ", RADIO_DSTAR_CALL);
		return;
	}
	memcpy(dst, src, RADIO_DSTAR_CALL);
	size_t n = RADIO_DSTAR_CALL;
	while (n > 0 && (dst[n - 1] == ' ' || dst[n - 1] == '\0')) {
		n--;
	}
	char m = dst[n - 1];
	if (n >= 3 && n < RADIO_DSTAR_CALL && dst[n - 2] == ' ' && m >= 'A' && m <= 'Z') {
		memset(&dst[n - 1], ' ', RADIO_DSTAR_CALL - (n - 1));
		dst[RADIO_DSTAR_CALL - 1] = m;
	}
}

// Flag 1 b6 says via a repeater. Set by the channel's flag, or by RPT1 naming one: a channel whose writer filled in the
// repeater's and gateway's callsigns but left "Via a repeater" off (a new channel in the Codeplug Editor starts with it
// off) otherwise sends a header that calls itself direct while naming a repeater, which a repeater or gateway may not
// route (PR #809 field report). An Icom radio has no such separate switch: naming a repeater is going through one.
// A channel left blank, or with RPT1 written as "DIRECT", stays direct
static bool via_repeater(void)
{
	if ((chan.flags & DSTAR_CP_VIA_RPT) != 0) {
		return true;
	}
	return !field_blank(chan.rpt1, RADIO_DSTAR_CALL) && memcmp(chan.rpt1, "DIRECT  ", RADIO_DSTAR_CALL) != 0;
}

static void routing_view(void)
{
	uint8_t mode;
	const char *ur = ur_now(&mode);
	dstar_field_text(view.tx_ur, ur, RADIO_DSTAR_CALL);
	view.ur_mode = mode;
	char r1[RADIO_DSTAR_CALL], r2[RADIO_DSTAR_CALL];
	rpt_field(r1, chan.rpt1);
	rpt_field(r2, chan.rpt2);
	dstar_field_text(view.tx_rpt1, r1, sizeof r1);
	dstar_field_text(view.tx_rpt2, r2, sizeof r2);
	view.tx_repeater = via_repeater();
	dirty();
}

// --- receive: the deframer's callbacks (radio task) ---

static void rx_header(void *ctx, const dstar_header_t *h, bool from_slow)
{
	(void)ctx;
	dstar_field_text(view.my, h->my, sizeof h->my);
	dstar_field_text(view.suffix, h->suffix, sizeof h->suffix);
	dstar_field_text(view.ur, h->ur, sizeof h->ur);
	dstar_field_text(view.rpt1, h->rpt1, sizeof h->rpt1);
	dstar_field_text(view.rpt2, h->rpt2, sizeof h->rpt2);
	view.repeater = (h->flag[0] & DSTAR_FLAG1_REPEATER) != 0;
	if (!from_slow || view.rx == RDSTAR_RX_IDLE) {
		view.msg[0] = '\0';	// a new over; a header rebuilt from the slow data mid-over keeps its message
	}
	view.heard = true;
	view.heard_slow = from_slow;
	if (view.rx == RDSTAR_RX_IDLE) {
		view.rx = RDSTAR_RX_HEADER;
		stats.rx_overs++;
		STORE(rx_seq, (uint8_t)(rx_seq + 1u));
	}
	dirty();
}

static void rx_voice(void *ctx, const uint8_t v[DSTAR_VOICE_BYTES], uint8_t frame)
{
	(void)ctx;
	(void)frame;
	if (view.rx == RDSTAR_RX_IDLE) {
		// a confirmed late entry hands voice over before any header (dstar-modem.md 3.4): an over all the same
		view.rx = RDSTAR_RX_HEADER;
		stats.rx_overs++;
		STORE(rx_seq, (uint8_t)(rx_seq + 1u));
		dirty();
	}
	stats.rx_frames++;
	uint8_t h = rx_head;
	if ((uint8_t)(h - LOAD(rx_tail)) >= RADIO_DSTAR_VOICE_Q) {
		stats.rx_overflows++;
		return;
	}
	memcpy(rxq[h & QMASK], v, DSTAR_VOICE_BYTES);
	STORE(rx_head, (uint8_t)(h + 1u));
}

static void rx_message(void *ctx, const char msg[DSTAR_MSG_LEN])
{
	(void)ctx;
	dstar_field_text(view.msg, msg, DSTAR_MSG_LEN);
	dirty();
}

static void rx_end(void *ctx, dstar_end_t why)
{
	(void)ctx;
	(void)why;
	if (view.rx != RDSTAR_RX_IDLE) {
		view.rx = RDSTAR_RX_IDLE;
		STORE(rx_end_seq, LOAD(rx_seq));
		dirty();
	}
}

static const dstar_rx_cb_t rx_cb = { rx_header, rx_voice, rx_message, rx_end, NULL };

static bool engine_rx(void)
{
	if (!dstar_engine_rx_start(eng, &path, &rx_cb)) {
		return false;
	}
	return true;
}

// --- the codec's RAM and the audio stream ---

// The codec's memory is the DMR vocoder's state block, lent while DMR voice is off (the radio core stops DMR before it
// tunes a D-STAR channel). The vocoder rebuilds its own state at its next call, so leaving gives nothing back: the
// codec only lets go of the block
static void codec_take(void)
{
	vmem = NULL;
	view.voice_off = RDSTAR_VOICE_NO_RAM;
	const hal_vocoder_t *v = board.vocoder;
	if (v != NULL && v->lend != NULL) {
		size_t n = 0;
		void *p = v->lend(&n);
		if (p != NULL && n >= sizeof(radio_dstar_voice_mem_t) && ((uintptr_t)p & 7u) == 0) {
			radio_dstar_voice_mem_t *m = p;
			dec = (mbe2400_mem_t){ &m->q, &m->p, { &m->ms, &m->prev, &m->cur, m->buf } };
			enc = (mbe2400_enc_mem_t){ &m->q, &m->est, &m->p, m->buf };
			cb_voice = CB_VOICE_NONE;
			vmem = m;
			view.voice_off = RDSTAR_VOICE_OK;
		}
	}
}

static void codec_give_back(void)
{
	vmem = NULL;
}

static void speaker(bool on)
{
	if (on != cb_speaker) {
		cb_speaker = on;
		if (aud != NULL && aud->speaker_pcm != NULL) {
			aud->speaker_pcm(on);
		}
	}
}

// Transmit side of a block: the mic into a frame for the modulator's queue
static void tx_block(const int16_t *mic)
{
	if (!LOAD(tx_on) || LOAD(tx_released) || (CONFIG_DSTAR_AIR_TX && tx_kind == RDSTAR_TEST_SILENT)) {
		cb_tx = false;
		return;
	}
	uint16_t gain = radio_mic_pcm_q8();
	if (!cb_tx) {
		cb_tx = true;
		if (vmem != NULL) {
			mbe2400_enc_init(&enc);	// a fresh encoder: the first frame of the over
			cb_voice = CB_VOICE_ENC;
		}
		miclimit_reset(&cb_limit, gain);
		stats.tx_peak = 0;
	}
	// The radio's mic gain with its limiter, as DMR's and P25's encoders get it (mic_gain.h): the board's own PCM
	// trim and the Mic gain setting
	int16_t scaled[AUDIO_BLOCK_SAMPLES];
	if (gain != MICLIMIT_UNITY) {
		miclimit_block(&cb_limit, gain, mic, scaled, AUDIO_BLOCK_SAMPLES);
	} else {
		memcpy(scaled, mic, sizeof scaled);
	}
	for (unsigned i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		uint32_t a = (uint32_t)(scaled[i] < 0 ? -scaled[i] : scaled[i]);
		if (a > stats.tx_peak) {
			stats.tx_peak = a;
		}
	}
	uint8_t frame[DSTAR_VOICE_BYTES];
	if (vmem != NULL && cb_voice == CB_VOICE_ENC) {
		mbe2400_enc_frame(&enc, scaled, frame);
	} else {
		memcpy(frame, dstar_voice_silence, DSTAR_VOICE_BYTES);
	}
	stats.tx_frames++;
	uint8_t h = tx_head;
	if ((uint8_t)(h - LOAD(tx_tail)) >= RADIO_DSTAR_VOICE_Q) {
		stats.tx_overflows++;
		return;
	}
	memcpy(txq[h & QMASK], frame, DSTAR_VOICE_BYTES);
	STORE(tx_head, (uint8_t)(h + 1u));
}

// Receive side of a block: one frame decoded, or the codec's concealment, or silence between overs
static void rx_block(int16_t *spk)
{
	uint8_t seq = LOAD(rx_seq);
	if (seq != cb_rx_seq) {
		cb_rx_seq = seq;		// a new over: the decoder starts afresh, playback waits for the prime
		cb_playing = true;
		cb_primed = false;
		if (vmem != NULL && !cb_tx) {
			mbe2400_dec_init(&dec);
			cb_voice = CB_VOICE_DEC;
		}
	}
	uint8_t t = rx_tail, n = (uint8_t)(LOAD(rx_head) - t);
	bool ended = LOAD(rx_end_seq) == seq;
	if (cb_playing && !cb_primed && (n >= RADIO_DSTAR_PRIME || (ended && n > 0))) {
		cb_primed = true;
	}
	if (!cb_playing || !cb_primed || cb_tx) {
		memset(spk, 0, AUDIO_BLOCK_SAMPLES * sizeof(int16_t));
		if (cb_tx && n > 0) {
			STORE(rx_tail, (uint8_t)(t + n));	// our own over: nothing heard is played
		}
		return;
	}
	if (n == 0) {
		if (ended) {
			cb_playing = false;	// the over is done and played out
			memset(spk, 0, AUDIO_BLOCK_SAMPLES * sizeof(int16_t));
			return;
		}
		stats.rx_underruns++;
		stats.rx_concealed++;
		if (vmem != NULL && cb_voice == CB_VOICE_DEC) {
			(void)mbe2400_dec_frame(&dec, NULL, NULL, spk);	// the core's concealment: a fading repeat, then silence
		} else {
			memset(spk, 0, AUDIO_BLOCK_SAMPLES * sizeof(int16_t));
		}
		return;
	}
	const uint8_t *f = rxq[t & QMASK];
	if (vmem != NULL && cb_voice == CB_VOICE_DEC) {
		// Hard decisions, the core's bad-frame rule (MBE2400_ERRS_BAD) and its concealment; a frame of the silence
		// kind (pitch code 126, 127: the tone frames) plays as silence (mbe-2400.md 2.4, 3.5)
		uint8_t e = 0;
		if (mbe2400_dec_frame(&dec, f, &e, spk) > 0) {
			stats.rx_bad++;
			stats.rx_concealed++;
		} else {
			stats.rx_bit_errors += (uint32_t)(MBE2400_ERRS_C0(e) + MBE2400_ERRS_C1(e));
			stats.rx_played++;
		}
	} else {
		memset(spk, 0, AUDIO_BLOCK_SAMPLES * sizeof(int16_t));
	}
	STORE(rx_tail, (uint8_t)(t + 1u));
}

void radio_dstar_audio_block(const int16_t *mic, int16_t *spk, void *ctx)
{
	(void)ctx;
	stats.blocks++;
	// Half duplex: transmit first (a fresh over takes the codec's RAM for the encoder), then playback
	if (CONFIG_DSTAR_TX) {
		tx_block(mic);
	}
	rx_block(spk);
	bool voice = cb_playing && cb_primed && !cb_tx;
	view.playing = voice;
	if (beep_mix(spk)) {
		cb_mixing = true;
		speaker(true);
	} else if (cb_mixing) {
		cb_mixing = false;
		speaker(voice);
	} else {
		speaker(voice);
	}
}

static void stream_start(void)
{
	streaming = aud != NULL && aud->start != NULL && aud->start(radio_dstar_audio_block, NULL);
	if (!streaming) {
		view.voice_off = RDSTAR_VOICE_NO_STREAM;
	}
	cb_rx_seq = LOAD(rx_seq);
	cb_playing = cb_primed = cb_tx = cb_mixing = false;
}

static void stream_stop(void)
{
	if (streaming) {
		aud->stop();
		streaming = false;
	}
	if (cb_speaker || cb_mixing) {
		cb_speaker = cb_mixing = false;
		if (aud != NULL && aud->speaker_pcm != NULL) {
			aud->speaker_pcm(false);
		}
	}
	view.playing = false;
}

// --- transmit: the modulator's sources ---

// The voice pull: the next encoded frame. The silence frame covers a late encoder; after PTT release the queue is
// played out, then the end pattern
static bool voice_pull(void *ctx, uint8_t frame[DSTAR_VOICE_BYTES])
{
	(void)ctx;
#if CONFIG_DSTAR_AIR_TX
	if (tx_kind == RDSTAR_TEST_SILENT) {
		memcpy(frame, dstar_voice_silence, DSTAR_VOICE_BYTES);
		return !LOAD(tx_released);
	}
#endif
	uint8_t t = tx_tail;
	if (t != LOAD(tx_head)) {
		memcpy(frame, txq[t & QMASK], DSTAR_VOICE_BYTES);
		STORE(tx_tail, (uint8_t)(t + 1u));
		return true;
	}
	if (tx_released) {
		return false;
	}
	stats.tx_underruns++;
	memcpy(frame, dstar_voice_silence, DSTAR_VOICE_BYTES);
	return true;
}

static void tx_dv_header(dstar_header_t *header, char msg[RADIO_DSTAR_MSG + 1])
{
	uint8_t mode;
	const char *ur = ur_now(&mode);
	char urs[RADIO_DSTAR_CALL + 1], r1s[RADIO_DSTAR_CALL + 1], r2s[RADIO_DSTAR_CALL + 1];
	memcpy(urs, ur, RADIO_DSTAR_CALL);
	rpt_field(r1s, chan.rpt1);
	rpt_field(r2s, chan.rpt2);
	urs[RADIO_DSTAR_CALL] = r1s[RADIO_DSTAR_CALL] = r2s[RADIO_DSTAR_CALL] = '\0';
	uint8_t flag1 = via_repeater() ? DSTAR_FLAG1_REPEATER : 0;
	dstar_header_set(header, flag1, r2s, r1s, urs, view.no_call ? "NOCALL" : view.tx_my, view.tx_suffix);
	memcpy(msg, view_msg_tx, RADIO_DSTAR_MSG);
	msg[RADIO_DSTAR_MSG] = '\0';
}

static void tx_dv_consume_ur(void)
{
	if (ur_once[0] != 0) {
		ur_once[0] = 0;
		routing_view();
	}
}

#if !CONFIG_DSTAR_AIR_TX
// One period of a sine, Q15 (64 points; the tone is interpolated between them)
static const int16_t sine64[64] = {
	0, 3212, 6393, 9512, 12539, 15446, 18204, 20787, 23170, 25329, 27245, 28898, 30273, 31356, 32137, 32609,
	32767, 32609, 32137, 31356, 30273, 28898, 27245, 25329, 23170, 20787, 18204, 15446, 12539, 9512, 6393, 3212,
	0, -3212, -6393, -9512, -12539, -15446, -18204, -20787, -23170, -25329, -27245, -28898, -30273, -31356, -32137,
	-32609, -32767, -32609, -32137, -31356, -30273, -28898, -27245, -25329, -23170, -20787, -18204, -15446, -12539,
	-9512, -6393, -3212,
};

static int32_t sine(uint32_t phase)
{
	uint32_t i = phase >> 26, frac = (phase >> 10) & 0xFFFFu;
	int32_t a = sine64[i], b = sine64[(i + 1u) & 63u];
	return a + (int32_t)(((int64_t)(b - a) * (int32_t)frac) >> 16);
}

static uint32_t step_of(uint32_t hz)
{
	return (uint32_t)(((uint64_t)hz << 32) / tx_rate);
}

#define SWEEP_LO_HZ	100u
#define SWEEP_HI_HZ	3600u
#define SWEEP_S		2u	// each way

static void test_fill(int16_t *pcm, uint16_t n)
{
	int32_t amp = tx_amp_1khz;
	for (uint16_t i = 0; i < n; i++) {
		int32_t v;
		if (tx_kind == RDSTAR_TEST_SQUARE) {
			v = (test_phase & 0x80000000u) ? -amp : amp;
		} else {
			v = (int32_t)(((int64_t)sine(test_phase) * amp) >> 15);
		}
		pcm[i] = (int16_t)v;
		test_phase += test_step;
		if (tx_kind == RDSTAR_TEST_SWEEP) {
			// a linear sweep: the step moves by a constant each sample, turning at the ends
			test_n++;
			uint32_t lo = step_of(SWEEP_LO_HZ), hi = step_of(SWEEP_HI_HZ);
			uint32_t d = (hi - lo) / (SWEEP_S * tx_rate);
			test_step = test_sweep_dir > 0 ? test_step + d : test_step - d;
			if (test_step >= hi) {
				test_sweep_dir = -1;
			} else if (test_step <= lo) {
				test_sweep_dir = 1;
			}
		}
	}
}

static int dots_bit(void *ctx)
{
	(void)ctx;
	return (int)(test_n++ & 1u);
}

static void tx_pull(int16_t *pcm, uint16_t n)
{
	stats.tx_samples += n;
	if (tx_done) {
		memset(pcm, 0, n * sizeof(int16_t));
		return;
	}
	switch (tx_kind) {
	case RDSTAR_TEST_TONE:
	case RDSTAR_TEST_SWEEP:
	case RDSTAR_TEST_SQUARE:
		if (tx_released) {
			memset(pcm, 0, n * sizeof(int16_t));
			tx_done = true;
		} else {
			test_fill(pcm, n);
		}
		return;
	case RDSTAR_TEST_DOTS: {
		size_t got = tx_released ? 0 : dstar_gmsk_mod(&eng->u.tx.mod, pcm, n);
		if (got < n) {
			memset(&pcm[got], 0, (n - got) * sizeof(int16_t));
			tx_done = true;
		}
		return;
	}
	default:
		if (!dstar_engine_tx(eng, pcm, n)) {
			tx_done = true;
		}
		return;
	}
}
#endif

// --- the radio core's calls ---

void radio_dstar_init(const hal_audio_t *audio)
{
	aud = audio;
	tap = board.audio_tap;
	radio_dstar_cal_reload();
}

bool radio_dstar_kind(const channel_t *ch)
{
	return ch->kind == CODEPLUG_KIND_DSTAR && codeplug_kind_built(ch->kind);
}

static bool path_ok(void)
{
	return tap != NULL && (tap->caps & AUDIO_TAP_FM_RX_RAW) != 0 && tap->fm_rx_flat_start != NULL &&
	       tap->fm_rx_flat_read != NULL && tap->fm_rx_flat_stop != NULL;
}

static void rx_flat_on(void)
{
	if (rx_on) {
		// Ours already: a tune at the end of an over (a retune that waited for it) starts the mode again before the
		// caller's rx_again. The board refuses a second start, and taking that as the answer stopped all reading
		return;
	}
	rx_on = path_ok() && tap->fm_rx_flat_start();
	if (!rx_on && view.fault == RDSTAR_OK) {
		view.fault = path_ok() ? RDSTAR_RX_REFUSED : RDSTAR_NO_PATH;
	}
}

static void rx_flat_off(void)
{
	if (rx_on) {
		tap->fm_rx_flat_stop();
		rx_on = false;
	}
}

static void rx_queue_reset(void)
{
	STORE(rx_tail, LOAD(rx_head));
	view.rx = RDSTAR_RX_IDLE;
	STORE(rx_end_seq, LOAD(rx_seq));
}

#if CONFIG_DSTAR_AIR_TX
static void air_event(const air_event_t *ev, void *ctx)
{
	(void)ctx;
	if (ev->kind == AIR_EV_TX_DONE) {
		__atomic_fetch_or(&air_events, AIR_TX_DONE_EVENT, __ATOMIC_RELEASE);
	} else if (ev->kind == AIR_EV_TX_UNDERRUN) {
		__atomic_fetch_or(&air_events, AIR_TX_UNDERRUN_EVENT, __ATOMIC_RELEASE);
	}
}

// The raw session has borrowed the board's digital modem. Close it before going back to the D-STAR sample tap.
static bool air_restore(void)
{
	if (tx_air != NULL) {
		tx_air->close();
		tx_air = NULL;
	}
	if (!air_retuned) {
		return true;
	}
	air_retuned = false;
	board.radio->set_mode(RADIO_MODE_FM);
	return board.radio->rx(air_rx_hz, air_rx_bw, &air_rx_tone);
}

static bool air_refill(uint32_t now_ms, uint8_t space)
{
	if (space > tx_air->tx_queue_depth) {
		space = tx_air->tx_queue_depth;
	}
	while (!air_last && space-- > 0) {
		air_tx_chunk_t chunk;
		if (!dstar_air_tx_chunk(&eng->u.tx.fr, &chunk, tx_air->tx_chunk_syms, air_invert) ||
		    !tx_air->tx_queue(&chunk)) {
			return false;	// The framer has advanced. Stop rather than send a stream with missing bits.
		}
		air_progress_ms = now_ms;
		air_last = (chunk.flags & AIR_TX_LAST) != 0;
	}
	return true;
}

static void air_poll(uint32_t now_ms)
{
	uint8_t events = LOAD(air_events);
	if ((events & AIR_TX_UNDERRUN_EVENT) != 0) {
		stats.tx_underruns++;	// idle symbols went out: the receiver has lost the bit count, so the over ends here
		radio_dstar_tx_abort();
	} else if ((events & AIR_TX_DONE_EVENT) != 0) {
		tx_done = true;
	} else if (!air_refill(now_ms, tx_air->tx_space()) || now_ms - air_progress_ms >= AIR_TX_STALL_MS) {
		radio_dstar_tx_abort();
	}
}
#endif

bool radio_dstar_start(uint16_t number, const channel_t *ch, uint32_t now_ms)
{
	(void)now_ms;
	if (running) {
		radio_dstar_stop();
	}
	memset(&chan, 0, sizeof chan);
	if (number == 0 || !dstar_chan_load(number, ch, &chan)) {
		dstar_chan_decode(NULL, 0, &chan);	// the defaults: direct, CQCQCQ
	}
	// UR chosen for now lasts until the channel changes: a retune of the same one (after an over, a trim) keeps it
	if (number != cur_number) {
		ur_temp[0] = ur_once[0] = 0;
		cur_number = number;
	}
	view.on = true;
	view.fault = RDSTAR_OK;
	tap = board.audio_tap;
	radio_dstar_cal_reload();
	station_load();
	routing_view();
	running = true;
	if (!path_ok()) {
		view.fault = RDSTAR_NO_PATH;
		dirty();
		return false;
	}
	area = radio_mode_ram_take(RADIO_MODE_RAM_DSTAR, sizeof *area);
	eng = area != NULL ? &area->eng : NULL;
	if (eng == NULL) {
		// Another mode still holds the area: the core starts a mode only after stopping the other, so this is a bug
		// in that order. Refused rather than taken, since that mode's transmit interrupt may still be pulling from it
		view.fault = RDSTAR_RX_REFUSED;
		dirty();
		return false;
	}
#if !CONFIG_DSTAR_AIR_TX
	if (path.tx_amp == 0 && tx_path_ok()) {
		view.fault = RDSTAR_NO_CAL;	// receive still runs: only transmit needs the scale
	}
#endif
	codec_take();
	rx_queue_reset();
	engine_rx();
	rx_flat_on();
	stream_start();
	dirty();
	return rx_on;
}

void radio_dstar_stop(void)
{
	if (!running) {
		return;
	}
	if (tx_on) {
		radio_dstar_tx_abort();
	}
#if CONFIG_DSTAR_AIR_TX
	(void)air_restore();
#endif
	rx_flat_off();
	stream_stop();
	if (eng != NULL) {
		dstar_engine_idle(eng);
	}
	codec_give_back();
	radio_mode_ram_give(RADIO_MODE_RAM_DSTAR);	// after the engine is idle and the board's pull stopped (tx_abort)
	eng = NULL;
	area = NULL;
	running = false;
	view.on = false;
	view.rx = RDSTAR_RX_IDLE;
	dirty();
}

bool radio_dstar_running(void)
{
	return running;
}

bool radio_dstar_poll(uint32_t now_ms)
{
#if CONFIG_DSTAR_AIR_TX
	if (tx_on && !tx_done) {
		air_poll(now_ms);
	}
#endif
	if (running && rx_on && !tx_on) {
		int16_t buf[RX_CHUNK];
		uint16_t n;
		while ((n = tap->fm_rx_flat_read(buf, RX_CHUNK)) > 0) {
			stats.rx_samples += n;
			dstar_engine_rx(eng, buf, n);
		}
		if (eng->mode == DSTAR_ENGINE_RX) {
			stats.polarity = eng->u.rx.fr.polarity;
			stats.hdr_corrected = eng->u.rx.fr.last_corrected;
		}
		if (view.rx != RDSTAR_RX_IDLE) {
			view.heard_ms = now_ms != 0 ? now_ms : 1;
		}
	}
	static bool playing;		// as last published: the audio callback ends the playback after the over's last event
	bool now_playing = view.playing;
	bool was = view_dirty || now_playing != playing;
	playing = now_playing;
	view_dirty = false;
	return was;
}

bool radio_dstar_receiving(void)
{
	return running && view.rx != RDSTAR_RX_IDLE;
}

bool radio_dstar_playing(void)
{
	return running && view.playing;
}

uint8_t radio_dstar_tx_check(void)
{
	if (!running || eng == NULL || view.fault == RDSTAR_NO_PATH) {
		return TXDENY_MODE;
	}
	if (!tx_path_ok()) {
		return TXDENY_RX_ONLY;
	}
#if CONFIG_DSTAR_AIR_TX
	uint8_t kind = LOAD(test_kind);
	if (!air_test_ok(kind) || (kind == RDSTAR_TEST_OFF && vmem == NULL)) {
		return TXDENY_REFUSED;
	}
	if (view.no_call) {
#else
	if (path.tx_amp == 0) {
		return TXDENY_REFUSED;		// no deviation scale: never guess at the deviation on air
	}
	if (view.no_call && test_kind == RDSTAR_TEST_OFF) {
#endif
		return TXDENY_NO_CALL;
	}
	return TXDENY_NONE;
}

#if CONFIG_DSTAR_AIR_TX
bool radio_dstar_tx_prepare(const channel_t *ch)
{
	uint8_t kind = LOAD(test_kind);
	if (air_retuned || ch == NULL || !air_test_ok(kind) || radio_dstar_tx_check() != TXDENY_NONE) {
		return false;
	}
	rx_flat_off();
	rx_queue_reset();
	air_rx_hz = ch->rx_hz;
	air_rx_bw = (radio_bw_t)ch->bw;
	air_rx_tone = ch->rx_tone;
	air_retuned = true;
	board.radio->set_mode(RADIO_MODE_DMR);
	static const subtone_t no_tone = { TONE_NONE, 0 };
	if (!board.radio->rx(air_rx_hz, RADIO_BW_12K5, &no_tone)) {
		radio_dstar_rx_again(0);
		return false;
	}
	if (kind == RDSTAR_TEST_OFF && !streaming) {
		// Retry with the modem in its digital setup if the audio clock was absent on channel entry.
		stream_start();
		if (!streaming) {
			radio_dstar_rx_again(0);
			return false;
		}
		view.voice_off = RDSTAR_VOICE_OK;
	}

	const hal_air_t *air = board.air;
	uint32_t fit = air->fit(&dstar_air_profile);
	STORE(air_events, 0);
	if ((fit & AIR_FIT_TX) == 0 || (fit & (AIR_FIT_DEV_APPROX | AIR_FIT_RATE_DOUBLED)) != 0 ||
	    !air->open(&dstar_air_profile, air_event, NULL)) {
		radio_dstar_rx_again(0);
		return false;
	}
	tx_air = air;
	air_last = false;
	air_invert = path.tx_invert;
	tx_done = tx_released = false;
	STORE(tx_tail, LOAD(tx_head));
	tx_kind = kind;

	dstar_header_t header;
	char msg[RADIO_DSTAR_MSG + 1];
	tx_dv_header(&header, msg);
	dstar_tx_init(&eng->u.tx.fr, &header, field_blank(msg, RADIO_DSTAR_MSG) ? NULL : msg,
		      RADIO_DSTAR_PREAMBLE, voice_pull, NULL);
	eng->mode = DSTAR_ENGINE_TX;
	uint8_t space = air->tx_space();
	if (space == 0 || !air_refill(0, space)) {
		radio_dstar_rx_again(0);
		return false;
	}
	return true;
}
#endif

bool radio_dstar_tx_start(uint32_t now_ms)
{
#if CONFIG_DSTAR_AIR_TX
	if (tx_air == NULL || tx_on || !tx_air->tx_begin()) {
		return false;
	}
	air_progress_ms = now_ms;
	STORE(tx_on, true);
	tx_dv_consume_ur();
#else
	(void)now_ms;
	if (!running || eng == NULL || !tx_path_ok()) {
		return false;
	}
	rx_flat_off();
	rx_queue_reset();
	tx_done = false;
	tx_released = false;
	tx_done_ms = tx_drain_ms = 0;
	STORE(tx_tail, LOAD(tx_head));	// nothing left over from the last over
	tx_kind = test_kind;
	tx_rate = tx_flat_rate();
	tx_amp_1khz = (int32_t)(path.tx_amp * 5 / 6) * test_level / 100;	// the 1 kHz scale
	if (tx_kind == RDSTAR_TEST_OFF || tx_kind == RDSTAR_TEST_SILENT) {
		dstar_header_t h;
		char msg[RADIO_DSTAR_MSG + 1];
		tx_dv_header(&h, msg);
		bool silent = tx_kind == RDSTAR_TEST_SILENT;
		dstar_path_t tx_path = path;
		tx_path.rate = tx_rate;
		if (!dstar_engine_tx_start(eng, &tx_path, &h, field_blank(msg, RADIO_DSTAR_MSG) ? NULL : msg,
					   RADIO_DSTAR_PREAMBLE, silent ? NULL : voice_pull, NULL)) {
			engine_rx();
			rx_flat_on();
			return false;
		}
		tx_dv_consume_ur();
	} else {
		// the bench's signals go round the framer; the dots still need the modulator
		test_phase = 0;
		test_n = 0;
		test_sweep_dir = 1;
		test_step = step_of(tx_kind == RDSTAR_TEST_SWEEP ? SWEEP_LO_HZ : test_hz);
		if (tx_kind == RDSTAR_TEST_DOTS &&
		    !dstar_gmsk_mod_init(&eng->u.tx.mod, tx_rate, path.tx_amp, dots_bit, NULL)) {
			engine_rx();
			rx_flat_on();
			return false;
		}
		eng->mode = DSTAR_ENGINE_TX;
	}
	STORE(tx_on, true);
	if (!tap->fm_tx_inject(tx_pull, AUDIO_TAP_FLAT)) {
		STORE(tx_on, false);
		engine_rx();
		rx_flat_on();
		return false;
	}
#endif
	stats.tx_overs++;
	dirty();
	return true;
}

void radio_dstar_tx_release(void)
{
	if (tx_on) {
		STORE(tx_released, true);
#if !CONFIG_DSTAR_AIR_TX
		if (tx_kind == RDSTAR_TEST_SILENT) {
			dstar_engine_tx_stop(eng);
		}
#endif
	}
}

bool radio_dstar_tx_done(uint32_t now_ms)
{
#if CONFIG_DSTAR_AIR_TX
	(void)now_ms;
	return !tx_on || tx_done;
#else
	if (!tx_on) {
		return true;
	}
	if (!tx_done) {
		if (!tx_released) {
			return false;
		}
		// Only the board's interrupt sets tx_done, so a route that stops asking for halves (a request the modem
		// never raises, a hook the glue dropped: nothing of it is measured on a radio yet) would hold the carrier
		// after PTT release until the time-out, or for good without one. Past the longest the queue and the end
		// pattern can take, the over is over: the pull is stopped here and the caller unkeys
		if (tx_drain_ms == 0) {
			tx_drain_ms = now_ms != 0 ? now_ms : 1;
		}
		if (now_ms - tx_drain_ms < RADIO_DSTAR_DRAIN_MS + tx_latency_ms()) {
			return false;
		}
		radio_dstar_tx_abort();
		return true;
	}
	if (tx_done_ms == 0) {
		tx_done_ms = now_ms != 0 ? now_ms : 1;
	}
	return now_ms - tx_done_ms >= tx_latency_ms();
#endif
}

void radio_dstar_tx_abort(void)
{
	if (!tx_on) {
		return;
	}
	tx_done = true;
	STORE(tx_released, true);
#if CONFIG_DSTAR_AIR_TX
	tx_air->tx_abort();
#else
	tap->fm_tx_inject(NULL, AUDIO_TAP_FLAT);
#endif
	STORE(tx_on, false);
}

void radio_dstar_rx_again(uint32_t now_ms)
{
	(void)now_ms;
	if (!running) {
		return;
	}
#if CONFIG_DSTAR_AIR_TX
	STORE(tx_on, false);
	if (!air_restore()) {
		view.fault = RDSTAR_RX_REFUSED;
		dirty();
		return;
	}
#else
	if (tx_on) {
		tap->fm_tx_inject(NULL, AUDIO_TAP_FLAT);
		STORE(tx_on, false);
	}
#endif
	if (eng == NULL) {
		return;		// started without a path or the area: nothing to receive with
	}
	rx_queue_reset();
	engine_rx();
	rx_flat_on();
	dirty();
}

bool radio_dstar_streaming(void)
{
	return running && streaming;
}

// Three letters and one to three digits: how reflectors are named
static bool reflector(const char *name, size_t len)
{
	if (len < 4 || len > 6) {
		return false;
	}
	for (size_t i = 0; i < len; i++) {
		if (i < 3 ? name[i] < 'A' || name[i] > 'Z' : name[i] < '0' || name[i] > '9') {
			return false;
		}
	}
	return true;
}

// The link command for a reflector and module as typed: the name padded to six, its module letter in the seventh place,
// 'L' in the eighth ("REF030CL"), the eight bytes a gateway compares. Typed with the L already on ("REF030CL", as the
// command is usually written down), in lower case, or with a space before the module ("Q1RP C") all mean the same.
// A reflector's number is three digits (REF001, XRF757, DCS933), so a short one ("REF1C") is filled out with zeros:
// left as typed (as this did before), "REF1  CL" names a reflector called REF1, which no gateway knows. Only three
// letters and one or two digits are filled out; anything else (a repeater's callsign) goes as typed. False when text
// isn't a name and a module
static bool link_ur(char out[RADIO_DSTAR_CALL], const char *text)
{
	char s[RADIO_DSTAR_CALL + 1];
	dstar_field_set(s, RADIO_DSTAR_CALL, text != NULL ? text : "");
	s[RADIO_DSTAR_CALL] = '\0';
	size_t n = RADIO_DSTAR_CALL;
	while (n > 0 && s[n - 1] == ' ') {
		n--;
	}
	size_t lead = 0;
	while (lead < n && s[lead] == ' ') {
		lead++;
	}
	if (n == RADIO_DSTAR_CALL && s[n - 1] == 'L' && s[n - 2] != ' ') {
		n--;		// the closing L typed: the module is the letter before it
	} else if (n >= lead + 6u && s[n - 1] == 'L' && reflector(&s[lead], n - lead - 2u) && s[n - 2] >= 'A' &&
		   s[n - 2] <= 'Z') {
		n--;		// a short one with its L ("REF1CL"): a reflector's name, its module, L
	}
	if (n < lead + 2u || s[n - 1] < 'A' || s[n - 1] > 'Z') {
		return false;
	}
	char module = s[n - 1];
	size_t end = n - 1;
	while (end > lead && s[end - 1] == ' ') {
		end--;
	}
	size_t len = end - lead;
	if (len == 0 || len > 6) {
		return false;
	}
	const char *name = &s[lead];
	memset(out, ' ', RADIO_DSTAR_CALL);
	if (len < 6 && reflector(name, len)) {
		memcpy(out, name, 3);
		memset(&out[3], '0', 3);
		memcpy(&out[6 - (len - 3)], &name[3], len - 3);
	} else {
		memcpy(out, name, len);
	}
	out[6] = module;
	out[7] = 'L';
	return true;
}

void radio_dstar_ur(uint8_t mode, const char *text)
{
	switch (mode) {
	case RDSTAR_UR_CHANNEL:
		ur_temp[0] = ur_once[0] = 0;
		break;
	case RDSTAR_UR_CQ:
		memcpy(ur_temp, "CQCQCQ  ", RADIO_DSTAR_CALL);
		ur_temp_mode = mode;
		break;
	case RDSTAR_UR_REPLY:
		if (!view.heard || view.my[0] == '\0') {
			return;
		}
		dstar_field_set(ur_temp, RADIO_DSTAR_CALL, view.my);
		ur_temp_mode = mode;
		break;
	case RDSTAR_UR_LINK:
		if (!link_ur(ur_once, text)) {
			return;
		}
		ur_once_mode = mode;
		break;
	case RDSTAR_UR_UNLINK:
		memcpy(ur_once, "       U", RADIO_DSTAR_CALL);
		ur_once_mode = mode;
		break;
	case RDSTAR_UR_ECHO:
		memcpy(ur_once, "       E", RADIO_DSTAR_CALL);
		ur_once_mode = mode;
		break;
	case RDSTAR_UR_INFO:
		memcpy(ur_once, "       I", RADIO_DSTAR_CALL);
		ur_once_mode = mode;
		break;
	default:
		return;
	}
	routing_view();
}

void radio_dstar_clear_temporary(void)
{
	if (ur_temp[0] != 0 || ur_once[0] != 0) {
		ur_temp[0] = ur_once[0] = 0;
		routing_view();
	}
}

void radio_dstar_view(radio_dstar_view_t *out)
{
	*out = view;
}

void radio_dstar_stats(radio_dstar_stats_t *out)
{
	*out = stats;
	// The counts since the reset. The polarity and the header's corrected bits are readings, not counts, and stand as
	// they are; the latest over's peak reads 0 until an over after the reset (dstar_bench.py's over takes it as the
	// microphone's level of the over it just keyed)
	out->rx_frames -= stats_base.rx_frames;
	out->rx_played -= stats_base.rx_played;
	out->rx_concealed -= stats_base.rx_concealed;
	out->rx_underruns -= stats_base.rx_underruns;
	out->rx_overflows -= stats_base.rx_overflows;
	out->rx_bad -= stats_base.rx_bad;
	out->rx_bit_errors -= stats_base.rx_bit_errors;
	out->rx_samples -= stats_base.rx_samples;
	out->rx_overs -= stats_base.rx_overs;
	out->tx_overs -= stats_base.tx_overs;
	out->tx_frames -= stats_base.tx_frames;
	out->tx_underruns -= stats_base.tx_underruns;
	out->tx_overflows -= stats_base.tx_overflows;
	out->tx_samples -= stats_base.tx_samples;
	out->blocks -= stats_base.blocks;
	if (out->tx_overs == 0) {
		out->tx_peak = 0;
	}
}

void radio_dstar_reset_stats(void)
{
	stats_base = stats;	// never stats itself: see stats_base
}

void radio_dstar_test(uint8_t kind, uint16_t hz, uint8_t level_pct)
{
	if (tx_on || kind >= RDSTAR_TEST_COUNT) {
		return;		// not mid-over (the over keeps the kind it started with: tx_kind)
	}
#if CONFIG_DSTAR_AIR_TX
	STORE(test_kind, kind);
	(void)hz;
	(void)level_pct;
#else
	test_kind = kind;
	test_hz = hz != 0 ? hz : 1000u;
	test_level = level_pct == 0 ? 100u : level_pct > 100u ? 100u : level_pct;
#endif
}

uint8_t radio_dstar_test_kind(void)
{
	return LOAD(test_kind);
}
#endif
