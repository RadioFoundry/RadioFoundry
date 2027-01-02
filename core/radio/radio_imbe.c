// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The full-rate voice path on the board (radio_imbe.h)
#include "config.h"
#if CONFIG_IMBE	// the whole file
#include <stddef.h>
#include "board.h"
#include "hal_traits.h"
#include "imbe/imbeVoice.h"
#include "radio/radio_imbe.h"

#if RFOUNDRY_NO_PCM
static int16_t *blk;
static bool used;

static bool modem_start(audio_block_cb_t cb, void *ctx)
{
	return blk != NULL && board.dmr->pcm_start(blk, cb, ctx);
}

static void modem_stop(void)
{
	board.dmr->pcm_stop();
}

static const hal_audio_t modem = { .start = modem_start, .stop = modem_stop, .slow_start = true };
#endif

void radio_imbe_pcm_init(const hal_audio_t *audio)
{
#if RFOUNDRY_NO_PCM
	blk = NULL;
	used = audio == NULL && board.dmr != NULL && board.dmr->pcm_start != NULL && board.dmr->pcm_stop != NULL;
	if (used)
		audio = &modem;
#endif
	imbeVoiceInit(audio);
}

bool radio_imbe_pcm_modem(void)
{
#if RFOUNDRY_NO_PCM
	return used;
#else
	return false;
#endif
}

void radio_imbe_pcm_block(int16_t *b)
{
#if RFOUNDRY_NO_PCM
	blk = b;
#else
	(void)b;
#endif
}

void radio_imbe_pcm_tx(bool on)
{
#if RFOUNDRY_NO_PCM
	if (used && board.dmr->pcm_tx != NULL)
		board.dmr->pcm_tx(on);
#else
	(void)on;
#endif
}
bool radio_imbe_tx(bool on, uint16_t reserve_ms)
{
	if (on && board.air != NULL && board.air->tx_settle_ms != NULL) {
		uint16_t settle = board.air->tx_settle_ms();

		imbeVoiceTxSkip(settle > reserve_ms ? (uint16_t)(settle - reserve_ms) : 0);
	}
	imbeVoiceTx(on);
	if (on && radio_imbe_pcm_modem() && !imbeVoiceStreaming()) {
		imbeVoiceTx(false);
		return false;
	}
	return true;
}
#endif	// CONFIG_IMBE
