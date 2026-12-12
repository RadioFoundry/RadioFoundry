// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The KISS TNC for any AX.25 traffic (docs/spec/packet.md 5, CONFIG_PACKET_TNC): a source of the packet layer that
// sends the host's frames on the user's channel as it is tuned, for hosts that run the link layer themselves (Winlink
// through PAT, a BBS or node, kissattach, BPQ). It checks what the host sends (our callsign as the source: station
// identification; the channel in an amateur band the board transmits in), honors the host's KISS parameters, and
// hands every frame received to the host. Its setting and the callsign come from whoever owns them (APRS's KISS mode
// row and identity: packet_tnc_config).
#ifndef RFOUNDRY_PACKET_TNC_H
#define RFOUNDRY_PACKET_TNC_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "config.h"
#include "packet/packet.h"
#include "packet/ax25.h"

#if CONFIG_PACKET_TNC

#define PACKET_TNC_STALE_MS	10000u		// a frame not on the air this long is dropped: the host retries it
#define PACKET_TNC_DUTY_MS	30000u		// keyed time in any PACKET_DUTY_WINDOW_MS (open: #1199, packet.md 10)

typedef struct {
	bool on;		// the TNC has the host port (the KISS setting on, its mode Packet)
	bool rx;		// receive on the channel (the receive setting)
	bool me_ok;		// a callsign is set
	ax25_addr_t me;		// ours; the host's frames must come from it (any SSID)
	uint8_t txdelay;	// TXDELAY until the host sets one, 10 ms units
	uint8_t level;		// AFSK level 0-100
} packet_tnc_cfg_t;

typedef struct {
	bool on;
	uint8_t block;		// packet_block_t for the host's frames (PACKET_OK: they can go)
	uint32_t hz;		// the channel's receive frequency, where packets are
} packet_tnc_view_t;

// From packet_init
void packet_tnc_init(uint32_t now_ms);
// Any task: the setting, the callsign. Turning on or off drops what is queued for the air (the TNC's and its other
// sources') and resets the KISS parameters
void packet_tnc_config(const packet_tnc_cfg_t *c);
bool packet_tnc_on(void);
void packet_tnc_view(packet_tnc_view_t *v);
// A KISS data frame (AX.25 without the FCS) from the host: any frame type from our callsign, while the channel can
// take it. False when refused (counted in the layer's host_dropped)
bool packet_tnc_frame(const uint8_t *frame, size_t n, uint32_t now_ms);
// A KISS parameter (KISS_CMD_TXDELAY, _PERSIST, _SLOTTIME, _TXTAIL and the value byte): clamped, held in RAM until
// the mode changes; ignored while the TNC is off
void packet_tnc_param(uint8_t cmd, uint8_t value);
// From packet_poll (radio task): the channel and why it can't take frames
void packet_tnc_poll(const packet_radio_t *r, uint32_t now_ms);

#else
static inline bool packet_tnc_on(void) { return false; }
#endif

#endif
