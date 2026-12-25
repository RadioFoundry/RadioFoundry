// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What NXDN, YSF and D-STAR share on the radio core's side (radio_air.h): the engine's memory and its counters, and
// for the first two the DMR side's voice path
#include "config.h"
#if CONFIG_NXDN || CONFIG_YSF || CONFIG_DSTAR	// the whole file
#include <stdint.h>
#include "board.h"
#include "radio/radio_air.h"
#if CONFIG_NXDN || CONFIG_YSF
#include "radio/voice_play.h"
#include "dmr/ambe/ambeVoice.h"

static volatile bool modem_recording;	// the modem's encoder runs: set by the radio task, read by the provider's

bool radio_air_voice_modem(void)
{
	return voice_play_modem();
}

void radio_air_voice_open(void)
{
	voice_play_open();
}

void radio_air_voice_close(void)
{
	voice_play_close();
}

bool radio_air_voice_rx_start(void)
{
	return voice_play_begin();
}

bool radio_air_voice_rx_frame(const uint8_t *v)
{
	return voice_play_frame(v);
}

void radio_air_voice_rx_end(void)
{
	voice_play_end();
}

bool radio_air_voice_tx_next(uint8_t *v)
{
	const dmr_voice_source_t *s = ambeVoiceSource();

	if (voice_play_modem())
		return modem_recording && board.dmr->rec_frame(v);
	return s->next(v, s->ctx);
}

bool radio_air_voice_tx(bool on)
{
	const dmr_voice_source_t *s = ambeVoiceSource();

	if (voice_play_modem()) {
		if (on && board.dmr->rec_begin != NULL) {
			modem_recording = board.dmr->rec_begin();
			return modem_recording;
		}
		if (!on && modem_recording) {
			modem_recording = false;
			board.dmr->rec_end();
		}
		return true;
	}
	if (on)
		s->begin(s->ctx);
	else
		s->end(s->ctx);
	return true;
}
#endif	// CONFIG_NXDN || CONFIG_YSF

void *radio_air_engine_get(size_t need)
{
	size_t len = 0;
	void *m = radio_air_engine_mem(&len);

	if (m == NULL || len < need || ((uintptr_t)m & 7u) != 0)
		return NULL;
	return m;
}

void radio_air_count(radio_air_counts_t *total, radio_air_counts_t *base, uint32_t rx_calls, uint32_t tx_calls,
		     uint32_t tx_filler, const air_session_stats_t *a)
{
	total->rx_calls += rx_calls - base->rx_calls;
	total->tx_calls += tx_calls - base->tx_calls;
	total->tx_filler += tx_filler - base->tx_filler;
	total->rx_chunks += a->rx_chunks - base->rx_chunks;
	total->tx_underruns += a->tx_underruns - base->tx_underruns;
	total->tx_syms += a->tx_syms - base->tx_syms;
	total->tx_failed += a->tx_failed - base->tx_failed;
	base->rx_calls = rx_calls;
	base->tx_calls = tx_calls;
	base->tx_filler = tx_filler;
	base->rx_chunks = a->rx_chunks;
	base->tx_underruns = a->tx_underruns;
	base->tx_syms = a->tx_syms;
	base->tx_failed = a->tx_failed;
}
#endif	// CONFIG_NXDN || CONFIG_YSF || CONFIG_DSTAR
