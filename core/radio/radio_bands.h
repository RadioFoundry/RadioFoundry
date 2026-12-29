// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Which mode a frequency takes: the one rule the radio core and the channel editor share
// (docs/spec/airband-and-broadcast.md 2, docs/spec/ui.md 2.1). Pure, the board descriptor aside.
#ifndef RADIO_BANDS_H
#define RADIO_BANDS_H

#include <stdbool.h>
#include <stdint.h>
#include "config.h"
#include "board.h"
#include "codeplug/codeplug_modes.h"
#include "radio/radio_am.h"
#include "radio/radio_bcast.h"

// Listen-only bands (channels must be RX-only): air band (on a radio with AM RX) and the broadcast receiver's range
static inline bool radio_listen_band(uint32_t hz)
{
#if CONFIG_AM_RX
	if (radio_am_tx_refused(hz))
		return true;
#endif
#if CONFIG_BCAST_FM
	if (radio_bcast_band(hz))
		return true;
#endif
	(void)hz;
	return false;
}

// In a 2 m, 1.25 m, 70 cm or 33 cm amateur band
static inline bool radio_amateur_band(uint32_t hz)
{
	return (hz >= 144000000u && hz <= 148000000u) || (hz >= 222000000u && hz <= 225000000u) ||
	       (hz >= 420000000u && hz <= 450000000u) || (hz >= 902000000u && hz <= 928000000u);
}

// A frequency a trunked system names (P25 or Tier III) that the receiver can tune to
static inline bool radio_trunk_tunes(uint32_t rx_hz)
{
	return board_in_band(rx_hz, false) && !radio_listen_band(rx_hz);
}

// The receiver can tune to the channel: its receive frequency is in one of the board's bands (radio-features.md 6.2.2).
// A P25 trunked channel's frequency is its system's, checked where the follower tunes
static inline bool radio_tunes(const channel_t *ch)
{
	return ch->kind == CODEPLUG_KIND_P25_TRUNK || board_in_band(ch->rx_hz, false);
}

// Dual watch can take the channel: not a trunked one (P25 or Tier III), which follows its system
static inline bool radio_dual_takes(const channel_t *ch)
{
	return !codeplug_kind_trunked(ch->kind) && radio_tunes(ch);
}

#endif
