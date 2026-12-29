// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Standalone SFR (CONFIG_SFR, docs/spec/sfr.md 4): what a channel's SFR settings make of it. A repeater role hands the
// modem to a single frequency repeater (core/dmr/sfrRunner.c) instead of the call stack, with no host; a user role
// is the call stack's SFR user mode (dmr_call_config_t.sfr_user). The radio task calls everything here, and the UI calls
// radio_sfr_role() too.
#ifndef RADIO_SFR_H
#define RADIO_SFR_H

#include <stdint.h>
#include <stdbool.h>
#include "codeplug/codeplug.h"
#include "codeplug/codeplug_modes.h"
#include "hal_dmr_modem.h"
#include "dmr/sfr.h"
#include "dmr/sfrRunner.h"

// Modem events between the driver's task and the radio task (power of two): two per slot at most, taken every tick
#define RADIO_SFR_EVQ_DEPTH	8

// The channel's SFR role (sfrRole_t, SFR_ROLE_OFF without one). A role needs a simplex channel (RX = TX, or no TX
// frequency for a user) of a kind that runs as conventional DMR, else it is off: a P25, NXDN or YSF channel's record
// says DMR too. The VFO's role is in its channel_t too. Inline: the UI asks it of a channel the receiver isn't on
static inline uint8_t radio_sfr_role(const channel_t *ch)
{
	bool dmr = ch->mode == RADIO_MODE_DMR && (ch->kind == CODEPLUG_KIND_NONE ||
		   (ch->kind == CODEPLUG_KIND_DMR_AES && codeplug_kind_built(ch->kind)));
	uint8_t role = dmr ? sfrChannelRole(ch->sfr_flag1, ch->sfr_a) : SFR_ROLE_OFF;
	// One frequency: a repeater needs it to send on; a user may have no TX frequency (receive only)
	bool simplex = ch->tx_hz == ch->rx_hz || (ch->tx_hz == 0 && sfrRoleIsUser(role));
	return simplex && !(sfrRoleIsRepeater(role) && ch->rx_only) ? role : SFR_ROLE_OFF;
}

// That role and its run configuration (cleared without a role)
uint8_t radio_sfr_channel(const channel_t *ch, sfrConfig_t *cfg);

// The call stack's SFR user settings from a user role's configuration: the inbound slot (1 or 2), the sync our bursts
// carry (TS1 / TS2 with TS framing, MS otherwise: an ERDM repeater takes MS sync in), the sync of the repeat (the
// outbound slot's TS1 / TS2, BS or MS) and a second color code (ERDM's outbound one, -1 none)
void radio_sfr_user(const sfrConfig_t *cfg, uint8_t *ts, uint8_t *tx_sync, uint8_t *rx_sync, int8_t *cc2);

// Repeater role: start the runner on the modem (the board already in DMR mode on the frequency, the keying armed).
// The modem starts in DMO, every slot received, the inbound color code. False if the modem didn't start
// keep_stats: the runner's counters carry on (the same role back after its CW ID), else they start from 0
bool radio_sfr_start(const hal_dmr_modem_t *modem, const sfrConfig_t *cfg, uint16_t beacon_s, uint8_t beacon_len_s,
		     bool keep_stats, uint32_t now_ms);
void radio_sfr_stop(void);
bool radio_sfr_running(void);
// Every radio tick: the queued modem events, then the runner's poll
void radio_sfr_poll(uint32_t now_ms);

typedef struct {
	bool on;		// the repeater role runs
	bool keyed;		// the outbound slot is being sent
	bool inbound_busy;	// an inbound call is being repeated
	uint8_t role;		// sfrRole_t
	uint8_t inbound_slot;	// 0 TS1, 1 TS2
	uint8_t framing;	// sfrFraming_t, resolved
	uint32_t evq_drops;	// modem events lost (queue full)
	sfrRunnerStats_t stats;
} radio_sfr_view_t;

void radio_sfr_get_view(radio_sfr_view_t *v);

#endif
