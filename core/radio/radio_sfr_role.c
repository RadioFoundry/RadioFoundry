// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A channel's SFR role (see radio_sfr.h), apart from the repeater itself so the host UI tests link it alone
#include "config.h"
#if CONFIG_SFR	// the whole file
#include "codeplug/codeplug_modes.h"
#include "radio/radio_sfr.h"

uint8_t radio_sfr_role(const channel_t *ch)
{
	bool dmr = ch->mode == RADIO_MODE_DMR && (ch->kind == CODEPLUG_KIND_NONE ||
		   (ch->kind == CODEPLUG_KIND_DMR_AES && codeplug_kind_built(ch->kind)));
	uint8_t role = dmr ? sfrChannelRole(ch->sfr_flag1, ch->sfr_a) : SFR_ROLE_OFF;
	// One frequency: a repeater needs it to send on; a user may have no TX frequency (receive only)
	bool simplex = ch->tx_hz == ch->rx_hz || (ch->tx_hz == 0 && sfrRoleIsUser(role));
	return simplex && !(sfrRoleIsRepeater(role) && ch->rx_only) ? role : SFR_ROLE_OFF;
}
#endif
