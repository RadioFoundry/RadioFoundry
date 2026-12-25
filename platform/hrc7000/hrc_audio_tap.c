// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// HR_C7000 audio tap (hal_audio_tap.h) for a host audio session (USRP), on the APRS paths every board already routes:
// FM transmit audio through the APRS transmitter's prompt FIFO (hrc_afsk_inject), FM receive audio from the modem's
// receive copy (fm_rx_audio.h) as the stream's input while the session takes it. The board's APRS hooks
// (hrc_afsk_board_t) do the routing, so a board adds the tap to its board_t and its measured tap_level (hrc_audio_tap_rx until it has one)
#include "config.h"
#include "hrc_afsk.h"
#if HRC_AUDIO_TAP
#include "fm_rx_audio.h"
#include "audio_pcm.h"

static bool inject(audio_tap_pull_t pull, audio_tap_mode_t mode)
{
	if (pull != NULL && mode != AUDIO_TAP_VOICE) {
		return false;	// the FIFO's audio takes the board's voice path: no flat transmit
	}
	return hrc_afsk_inject(pull);
}

#if HRC_FM_RX_HOST
// The reader first, then the input: the audio task reads only what the reader has
static bool fm_rx_input(bool on)
{
	if (on) {
		if (!hrc_fm_rx_use(HRC_FM_RX_STREAM, true)) {
			return false;
		}
		hrc_audio_pcm_fm_input(true);
		return true;
	}
	hrc_audio_pcm_fm_input(false);
	hrc_fm_rx_use(HRC_FM_RX_STREAM, false);
	return true;
}
#define FM_RX_CAPS	AUDIO_TAP_FM_RX
#else
#define FM_RX_CAPS	0u
#endif

const hal_audio_tap_t hrc_audio_tap = {
	.caps = AUDIO_TAP_FM_TX | AUDIO_TAP_DMR | FM_RX_CAPS,
	.fm_tx_inject = inject,
	.fm_tx_nominal_peak = HRC_TAP_NOMINAL_PEAK,
#if HRC_FM_RX_HOST
	.fm_rx_input = fm_rx_input,
#endif
};

// A board whose tap_level isn't measured yet: no AUDIO_TAP_FM_TX, so the host's FM keyup is refused before keying
const hal_audio_tap_t hrc_audio_tap_rx = {
	.caps = AUDIO_TAP_DMR | FM_RX_CAPS,
#if HRC_FM_RX_HOST
	.fm_rx_input = fm_rx_input,
#endif
};

#endif
