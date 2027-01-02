// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "hrc_board.h"
#include "config.h"
#include "audio_pcm.h"
#include "fm_rx_audio.h"

void hrc_board_attach(hrc7000_t *modem, const hrc_board_t *board)
{
	hrc_dmr_board_init(modem, board->dmr);
	hrc_audio_pcm_attach(modem, board->speaker_pcm);
	if (board->on_sound != NULL) {
		hrc_audio_pcm_on_sound(board->on_sound);
	}
	hrc_fm_rx_attach(modem);	// APRS receive and the host tap's FM receive read it
	if (board->aprs == NULL) {
		return;
	}
#if CONFIG_APRS_AFSK
	if (board->aprs->tx_route != NULL) {
		hrc_afsk_attach(modem, board->aprs);	// the listen route too
		return;
	}
#endif
	hrc_fm_rx_listen_hook(board->aprs->listen);
	hrc_fm_rx_aprs_hook(board->aprs->aprs_rx);
}
