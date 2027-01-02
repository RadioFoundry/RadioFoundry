// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// See stub_quiet.h
#include "stubentry/stub_quiet.h"

void stub_quiet(const board_t *b)
{
	// Put the transmitter in receive even when the core thinks it's idle (a hotspot burst the core doesn't track as
	// RS_TX)
	if (b->radio != NULL && b->radio->tx_off != NULL) {
		b->radio->tx_off();
	}
	// Then the audio, after tx_off, which may reopen the receive path: a receiver or a broadcast station left on plays
	// through the whole session
	if (b->radio != NULL && b->radio->audio != NULL) {
		b->radio->audio(false);
	}
	if (b->rx2 != NULL && b->rx2->audio != NULL) {
		b->rx2->audio(false);
	}
	if (b->bcast != NULL && b->bcast->audio != NULL) {
		b->bcast->audio(false);
	}
	// Last, what only the board can do (an amplifier with a hang, LEDs on another SoC)
	if (b->stub_entering != NULL) {
		b->stub_entering();
	}
}
