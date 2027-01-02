// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The full-rate voice path (imbe/imbeVoice.h), P25's and YSF VW's, on the board. Its PCM stream: the board's, or on a
// board with no PCM path of its own the DMR modem's (hal_dmr_modem_t.pcm_start), in a block of the memory the running
// mode has. DMR is stopped while either runs, so the modem is free. Radio task
#ifndef RADIO_IMBE_H
#define RADIO_IMBE_H

#include <stdbool.h>
#include <stdint.h>
#include "config.h"
#include "hal_audio.h"

#if CONFIG_IMBE
void radio_imbe_pcm_init(const hal_audio_t *audio);	// at start: imbeVoiceInit on it, or on the modem's stream
bool radio_imbe_pcm_modem(void);			// the stream is the modem's
// Before imbeVoiceBegin: the block (HAL_DMR_PCM_WORDS) the modem's stream runs in, in the starting mode's memory
void radio_imbe_pcm_block(int16_t *blk);
// A transmission on the modem stream's microphone, from before key-up to after the board's tx_off
void radio_imbe_pcm_tx(bool on);
// The encoder on (imbeVoiceTx) for a transmission, without the microphone of the air's settle (hal_air_t.tx_settle_ms),
// or off. reserve_ms: that much of the settle is kept, so the engine's queue rides out a pause of the encoder. Returns
// false when turning on fails to start the modem's PCM stream (leaving the encoder off)
bool radio_imbe_tx(bool on, uint16_t reserve_ms);
#endif

#endif
