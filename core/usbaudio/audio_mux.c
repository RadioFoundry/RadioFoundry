// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The PCM stream shared between the radio's users and a host audio session (audio_mux.h)
#include "config.h"
#include "usbaudio/audio_mux.h"
#include "usbaudio/tx_interp.h"
#include "radio/spk_aux.h"
#include "board.h"

#include <string.h>

#define RX_MASK		(AUDIO_MUX_RX_CAP - 1u)

static const hal_audio_t *hw;
static bool host_only;		// hw is a host-only stream (audio_mux_host_only)
static hal_audio_t wrapped;

static audio_block_cb_t volatile prim_cb;	// the radio's user that started the stream (DMR voice or a beep)
static void *volatile prim_ctx;
static bool running;				// the board's stream runs (radio task)
static volatile audio_mux_rx_t host_rx;
static volatile bool host_tx_dmr;
static volatile bool host_tx_on;	// a host keyed the radio and supplies its audio (audio_mux_host_tx), any mode
#define host_rx_on	(host_rx != AUDIO_MUX_RX_OFF)
static uint32_t retry_ms;
static bool retry_armed;

static int16_t rx_ring[AUDIO_MUX_RX_CAP];
static volatile uint32_t rx_wr, rx_rd;		// free-running: the audio task writes, the host task reads
static pcm_slip_t slip;
static int16_t host_mic[AUDIO_BLOCK_SAMPLES];
#if CONFIG_APRS_RX
static volatile bool aprs_on;
static int16_t aprs_ring[AUDIO_MUX_APRS_CAP];
static volatile uint32_t aprs_wr, aprs_rd;	// the audio task writes, the radio task reads
#define stream_wanted	(host_rx_on || aprs_on)
#else
#define stream_wanted	host_rx_on
#endif
static audio_mux_stats_t st;
static uint32_t fm_in_retry_ms;	// the board's FM receive input refused: tried again from then
static bool fm_in_wait;

// pcm NULL: silence
static void rx_put(const int16_t *pcm, uint32_t n)
{
	uint32_t room = AUDIO_MUX_RX_CAP - (rx_wr - rx_rd);
	if (n > room) {
		st.rx_overflow += n - room;	// the newest go: the reader owns rx_rd
		n = room;
	}
	uint32_t w = rx_wr;
	for (uint32_t i = 0; i < n; i++) {
		rx_ring[(w + i) & RX_MASK] = pcm != NULL ? pcm[i] : 0;
	}
	__atomic_signal_fence(__ATOMIC_RELEASE);
	rx_wr = w + n;
	st.rx_samples += n;
}

static void block(const int16_t *mic, int16_t *spk, void *ctx)
{
	(void)ctx;
	st.blocks++;
	const int16_t *in = mic;
	if (host_tx_dmr) {
		pcm_slip_pull(&slip, host_mic, AUDIO_BLOCK_SAMPLES);
		in = host_mic;
		st.tx_blocks++;
	}
	audio_block_cb_t cb = prim_cb;
	if (cb != NULL) {
		cb(in, spk, prim_ctx);
	} else {
		memset(spk, 0, AUDIO_BLOCK_SAMPLES * sizeof *spk);
	}
#if CONFIG_APRS_RX
	if (aprs_on) {
		// Too late a reader loses the newest block whole: the demodulator sees one gap, not a torn block
		uint32_t w = aprs_wr;
		if (AUDIO_MUX_APRS_CAP - (w - aprs_rd) >= AUDIO_BLOCK_SAMPLES) {
			for (uint32_t i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
				aprs_ring[(w + i) & (AUDIO_MUX_APRS_CAP - 1u)] = mic[i];
			}
			__atomic_signal_fence(__ATOMIC_RELEASE);
			aprs_wr = w + AUDIO_BLOCK_SAMPLES;
		}
	}
#endif
	audio_mux_rx_t src = host_rx;
	if (src == AUDIO_MUX_RX_SILENT) {
		rx_put(NULL, AUDIO_BLOCK_SAMPLES);
	} else if (src != AUDIO_MUX_RX_OFF) {
		rx_put(src == AUDIO_MUX_RX_OUTPUT ? spk : mic, AUDIO_BLOCK_SAMPLES);
	}
	// Last, after the host's copy of the output: the speaker's second output while the stream's can't be heard. Not
	// after a stop from the callback: no block would follow to turn the output off
	if (hw->spk_aux != NULL && running) {
		hw->spk_aux->core->block(hw->spk_aux, spk);
	}
}

static bool hw_start(void)
{
	running = hw->start(block, NULL);
	return running;
}

// --- the stream the radio's users see ---

static bool w_start(audio_block_cb_t cb, void *ctx)
{
	prim_ctx = ctx;
	prim_cb = cb;
	if (running) {
		return true;
	}
	if (!hw_start()) {
		prim_cb = NULL;
		return false;
	}
	return true;
}

// The board's stream stopped, and the speaker's second output with it: no block runs its sequence out after this
static void hw_stop(void)
{
	running = false;
	hw->stop();
	if (hw->spk_aux != NULL) {
		hw->spk_aux->core->reset(hw->spk_aux);
	}
}

// Also called from the callback itself (the DMR voice ends its stream there): the board's stop is safe there
static void w_stop(void)
{
	prim_cb = NULL;
	if (!stream_wanted) {
		hw_stop();
	}
}

static void w_speaker_pcm(bool on)
{
	if (hw->speaker_pcm != NULL) {
		hw->speaker_pcm(on);
	}
}

const hal_audio_t *audio_mux_wrap(const hal_audio_t *board_audio)
{
	// The host's transmit buffer is for the board's FM transmit path too (hal_audio_tap_t.fm_tx_inject), which a board
	// with no PCM stream has: set it up before that board's early return, or its target and block stay 0 (no cushion,
	// a sample dropped every pull)
	pcm_slip_init(&slip, AUDIO_MUX_TX_TARGET, AUDIO_BLOCK_SAMPLES);
	if (board_audio == NULL) {
		return NULL;
	}
	hw = board_audio;
	wrapped.start = w_start;
	wrapped.stop = w_stop;
	wrapped.speaker_pcm = w_speaker_pcm;
	wrapped.speaker_lead_ms = board_audio->speaker_lead_ms;	// the beep player reads these through the wrapper
	wrapped.speaker_warm = board_audio->speaker_warm;
	wrapped.speaker_hang_s = board_audio->speaker_hang_s;
	return &wrapped;
}

// --- host side ---

void audio_mux_host_rx(audio_mux_rx_t src)
{
	if (src != AUDIO_MUX_RX_OFF && !host_rx_on) {
		rx_rd = rx_wr;		// nothing stale from an earlier session
	}
	host_rx = src;
}

uint32_t audio_mux_host_avail(void)
{
	return rx_wr - rx_rd;
}

uint32_t audio_mux_host_read(int16_t *pcm, uint32_t n)
{
	uint32_t avail = rx_wr - rx_rd;
	__atomic_signal_fence(__ATOMIC_ACQUIRE);
	if (n > avail) {
		n = avail;
	}
	uint32_t r = rx_rd;
	for (uint32_t i = 0; i < n; i++) {
		pcm[i] = rx_ring[(r + i) & RX_MASK];
	}
	rx_rd = r + n;
	return n;
}

void audio_mux_host_push(const int16_t *pcm, uint32_t n)
{
	uint32_t room = PCM_SLIP_CAP - pcm_slip_fill(&slip);
	if (n > room) {
		n = room;	// never let the push move the read side under the consumer
	}
	pcm_slip_push(&slip, pcm, n);
	st.tx_pushes++;
}

#if RFOUNDRY_FM_TX_TAP
// audio_mux_fm_pull_matched's interpolator, started again at each transmission
static tx_interp_t fm_match;
static volatile bool fm_match_on;
#endif

void audio_mux_host_tx(bool on, bool dmr)
{
	host_tx_on = on;
	if (on) {
		pcm_slip_reset(&slip);
#if RFOUNDRY_FM_TX_TAP
		fm_match_on = false;
#endif
		host_tx_dmr = dmr;
	} else {
		host_tx_dmr = false;
	}
}

bool audio_mux_host_mic(void)
{
	return host_tx_dmr;
}

bool audio_mux_host_transmits(void)
{
	return host_tx_on;
}

uint32_t audio_mux_host_pushes(void)
{
	return st.tx_pushes;
}

uint32_t audio_mux_host_tx_fill(void)
{
	return pcm_slip_fill(&slip);
}

#if CONFIG_APRS_RX
// --- APRS (radio task) ---

void audio_mux_aprs_rx(bool on)
{
	if (on && !aprs_on) {
		aprs_rd = aprs_wr;	// nothing stale from the last time
	}
	aprs_on = on;
}

uint32_t audio_mux_aprs_peek(const int16_t **pcm)
{
	uint32_t avail = aprs_wr - aprs_rd;
	__atomic_signal_fence(__ATOMIC_ACQUIRE);
	uint32_t at = aprs_rd & (AUDIO_MUX_APRS_CAP - 1u);
	if (avail > AUDIO_MUX_APRS_CAP - at) {
		avail = AUDIO_MUX_APRS_CAP - at;	// the rest after the wrap: the next peek
	}
	*pcm = &aprs_ring[at];
	return avail;
}

void audio_mux_aprs_consume(uint32_t n)
{
	// after the reads: the writer may refill these samples once aprs_rd moves past them
	__atomic_signal_fence(__ATOMIC_RELEASE);
	aprs_rd += n;
}
#endif

// --- radio task ---


void audio_mux_host_only(const hal_audio_t *host)
{
	if (hw != NULL || host == NULL) {
		return;
	}
	hw = host;
	host_only = true;
	pcm_slip_init(&slip, AUDIO_MUX_TX_TARGET, AUDIO_BLOCK_SAMPLES);
}

bool audio_mux_host_only_on(void)
{
	return host_only;
}

void audio_mux_service(uint32_t now_ms)
{
	if (hw == NULL) {
		return;
	}
	if (stream_wanted && !running) {
		if (retry_armed && (now_ms - retry_ms) < AUDIO_MUX_RETRY_MS) {
			return;
		}
		st.starts++;
		if (!hw_start()) {
			st.start_fails++;
			retry_armed = true;
			retry_ms = now_ms;
		} else {
			retry_armed = false;
		}
	} else if (!stream_wanted && running && prim_cb == NULL) {
		hw_stop();
	}
}

void audio_mux_fm_rx(bool fm_rx, uint32_t now_ms)
{
	const hal_audio_tap_t *tap = board.audio_tap;
	if (hw == NULL || tap == NULL || tap->fm_rx_input == NULL) {
		return;
	}
	bool want = fm_rx && running && host_rx == AUDIO_MUX_RX_INPUT;
	if (want == st.fm_in) {
		fm_in_wait = fm_in_wait && want;
		return;
	}
	if (!want) {
		tap->fm_rx_input(false);
		st.fm_in = false;
		return;
	}
	// A refusal (no memory, the receive audio busy) is tried again later, not every poll: each try reroutes the receiver
	if (fm_in_wait && (int32_t)(now_ms - fm_in_retry_ms) < 0) {
		return;
	}
	st.fm_in = tap->fm_rx_input(true);
	fm_in_wait = !st.fm_in;
	if (!st.fm_in) {
		st.fm_in_fails++;
		fm_in_retry_ms = now_ms + AUDIO_MUX_RETRY_MS;
	}
}

// --- the board's FM transmit path ---

void audio_mux_fm_pull(int16_t *pcm, uint16_t n)
{
	pcm_slip_pull(&slip, pcm, n);
	st.fm_pulls += n;
}

#if RFOUNDRY_FM_TX_TAP
void audio_mux_fm_pull_steady(int16_t *pcm, uint16_t n)
{
	pcm_slip_pull_steady(&slip, pcm, n);
	st.fm_pulls += n;
}

void audio_mux_fm_pull_matched(int16_t *pcm, uint16_t n)
{
	if (!fm_match_on) {
		tx_interp_start_1x(&fm_match, audio_mux_fm_pull_steady);
		tx_interp_rate_match(&fm_match, audio_mux_host_tx_fill, AUDIO_MUX_TX_TARGET);
		fm_match_on = true;
	}
	tx_interp_fill(&fm_match, pcm, n);
}
#endif

void audio_mux_stats(audio_mux_stats_t *out)
{
	*out = st;
}

void audio_mux_slip_stats(pcm_slip_stats_t *out)
{
	*out = slip.stats;
}

void audio_mux_reset(void)
{
	hw = NULL;
	host_only = false;
	memset(&wrapped, 0, sizeof wrapped);
	prim_cb = NULL;
	prim_ctx = NULL;
	running = false;
	host_rx = AUDIO_MUX_RX_OFF;
	host_tx_dmr = false;
	retry_armed = false;
	fm_in_wait = false;
	rx_wr = rx_rd = 0;
#if CONFIG_APRS_RX
	aprs_on = false;
	aprs_wr = aprs_rd = 0;
#endif
	memset(&st, 0, sizeof st);
}
