// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// dPMR channels in the codeplug (docs/spec/dpmr-codeplug.md): the codec from the stored bytes to a plain struct the
// radio core sets the dPMR engine up from. Bytes in, values out: no engine here. Built with CONFIG_DPMR
#ifndef RFOUNDRY_DPMR_CODEPLUG_H
#define RFOUNDRY_DPMR_CODEPLUG_H

#include <stdbool.h>
#include <stdint.h>
#include "codeplug/codeplug.h"

// A channel's parameter block (2)
#define DPMR_CP_CHAN_LEN	9u
#define DPMR_CP_FLAG_CSF	0x01u	// configured addressing (24-bit addresses), else initial (a Common ID)
#define DPMR_CP_FLAG_CC		0x02u	// byte 1 holds the channel code, else it follows the frequency
#define DPMR_CP_FLAG_OPEN	0x04u	// every call with the channel code plays, else by address
#define DPMR_CP_CC_MAX		63u
#define DPMR_CP_ID_MAX		0xFFFFFFu
#define DPMR_CP_OWN_LEN		3u	// the radio-wide record's own ID

// The block's fields, and the shape of the radio's dPMR settings
typedef struct {
	bool csf;		// configured addressing
	bool cc_set;		// cc is the channel code, else the frequency gives it
	uint8_t cc;		// 0..63
	bool open;		// squelch: every call with the channel code
	uint8_t cid;		// the Common ID, 1..254, 255 all call (initial addressing)
	uint32_t called;	// the 24-bit address PTT calls, 0: every station (configured addressing)
	uint32_t own;		// our 24-bit address on the channel, 0: the radio-wide one (configured addressing)
} dpmr_chan_t;

// Decode len bytes of a block (a short one, or none, takes the defaults); never fails: a value out of range reads as
// its default
void dpmr_chan_decode(const uint8_t *b, int len, dpmr_chan_t *out);
void dpmr_chan_encode(const dpmr_chan_t *c, uint8_t out[DPMR_CP_CHAN_LEN]);
// The radio-wide own ID from the kind's record (len bytes, -1 = none): when unset, the address of the dialed number
// the DMR ID's last seven digits make (0000001 where they are zero)
uint32_t dpmr_own_decode(const uint8_t *b, int len, uint32_t dmr_id);
// The stored radio-wide own ID as dpmr_own_decode gives it
uint32_t dpmr_own_load(void);

// What a channel runs with (2.1, 2.2, 3): c on transmit frequency tx_hz, radio_own the radio-wide own ID
typedef struct {
	uint8_t cc;
	uint32_t own, called;
} dpmr_chan_air_t;
void dpmr_chan_air(const dpmr_chan_t *c, uint32_t tx_hz, uint32_t radio_own, dpmr_chan_air_t *out);

// Channel number's block from its tag (ch read by codeplug_channel); false when it isn't a live dPMR channel
bool dpmr_chan_load(uint16_t number, const channel_t *ch, dpmr_chan_t *out);
// Write ch at number as a dPMR channel (channel-modes.md 2.4): the base record as the safe stand-in, then the tag
// with c's block, transmit allowed unless ch->rx_only; a channel that is dPMR already keeps the rest of its tag
bool dpmr_chan_save(uint16_t number, const channel_t *ch, const dpmr_chan_t *c);

#endif
