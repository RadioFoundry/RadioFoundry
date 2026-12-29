// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// dPMR receive (dpmr.h): the framer's table for the mode and its hooks. Three patterns open a unit: FS1 a header,
// FS2 the first and third frame of a superframe, FS3 an end frame. The second and fourth frames open with the channel
// code, which is no sync, so the framer takes two payload frames as one unit and hands them on one at a time. FS2
// and FS3 are twelve symbols and turn up in payload and noise: the head hook takes a unit only when the field
// behind the pattern reads. Clause numbers are ETSI TS 102 490's.
// Of FS1's 24 symbols the first 12 are the pattern looked for. The soft modem takes its timing from the fit of a
// whole pattern at five samples a symbol, and with this narrow a pulse a sample a tenth of a symbol off the center
// is wrong at every change of level. All of FS1 has eleven changes: its fit sat at the limit, and behind a
// discriminator tap's high-pass one header in eight was missed at a noise that loses no frame after it. The first
// half has three. The header information's CRC and the channel code behind it keep a false one from starting a call.
// The pattern starts with the preamble's last eight symbols (frame_at): twenty symbols are long enough that payload
// and noise don't match it, which a modem chip that sets its symbol timing by a transmission's opening pattern needs
// (a twelve-symbol one would move the timing about once in some seconds of a call), and the soft modem finds the
// header at a little more noise with them than without. Three symbols apart from the preamble alone at its nearest.

#include "dpmr.h"

#include "../air/air_syms.h"
#include "../../hal/hal_radio.h"

#include <stddef.h>

enum { SYNC_FS1, SYNC_FS2, SYNC_FS3 };

#define COAST_PAIRS	1	// pairs in a row taken in a call with no control channel field that reads (160 ms)

static uint16_t rx_head(const air_frame_t *f, void *ctx)
{
	dpmr_rx_t *rx = ctx;
	bool synced = !(f->flags & AIR_FRAME_NO_SYNC);

	if (synced && f->sync_id == SYNC_FS1) {
		rx->unit = DPMR_RX_HEADER;
		return DPMR_HDR_SYMS;
	}
	if (synced && f->sync_id == SYNC_FS3) {
		dpmr_end_t e;

		// Both copies lost: not an end frame we can tell from payload. Inside a call the signal is given up either way
		if (dpmr_end_get(f->hard, DPMR_FS_SYMS, &e) < 0)
			return 0;
		rx->unit = DPMR_RX_END;
		return DPMR_ENDF_SYMS;
	}
	// A pair: its first frame's control channel field says frame 1 or 3 of a superframe
	rx->cur_errs = (int8_t)dpmr_cch_get(f->hard, DPMR_CCH_SYM, &rx->cur_cch);
	if (rx->cur_errs >= 0 && (rx->cur_cch.fn & 1))
		rx->cur_errs = -1;
	if (rx->cur_errs < 0) {
		// A fade inside a call: its voice is still worth trying, once
		if (!rx->in_call || rx->coasted >= COAST_PAIRS)
			return 0;
		rx->coasted++;
	} else {
		rx->coasted = 0;
	}
	rx->unit = DPMR_RX_FRAME;
	return DPMR_PAIR_SYMS;
}

static void rx_frame(const air_frame_t *f, void *ctx)
{
	dpmr_rx_t *rx = ctx;
	dpmr_rx_frame_t fr = { 0 };

	fr.kind = rx->unit;
	fr.flags = f->flags;
	fr.t_us = f->t_us;
	fr.rssi_dbm = f->rssi_dbm;
	fr.hard = f->hard;
	fr.synced = !(f->flags & AIR_FRAME_NO_SYNC);
	if (rx->unit == DPMR_RX_FRAME) {
		if (f->nsyms != DPMR_FRAME_SYMS)
			return;
		fr.second = f->offset != 0;
		if (fr.second) {
			fr.cch_errs = (int8_t)dpmr_cch_get(f->hard, DPMR_CCH_SYM, &fr.cch);
			if (fr.cch_errs >= 0 && !(fr.cch.fn & 1))
				fr.cch_errs = -1;
		} else {
			fr.cch_errs = rx->cur_errs;
			fr.cch = rx->cur_cch;
		}
	}
	// What may follow without a field that reads: a header's or a pair's next pair, never an end frame's
	rx->in_call = rx->unit != DPMR_RX_END;
	if (rx->frame)
		rx->frame(&fr, rx->ctx);
}

static void rx_lost(void *ctx)
{
	dpmr_rx_t *rx = ctx;

	rx->in_call = false;
	rx->coasted = 0;
	if (rx->lost)
		rx->lost(rx->ctx);
}

const air_mode_t dpmr_air_mode = {
	.name = "dPMR",
	.profile = {
		.sym_rate = 2400,		// 12.2.1
		.levels = 4,
		// 12.2.2.2: root raised cosine 0.2 on the symbols as held levels, the receiver taking the hold's
		// sin(x)/x back out. That is the pulse of a 4800 bit/s NXDN transmitter (dpmr.md 9)
		.shape = AIR_SHAPE_RRC,
		.shape_param = 20,
		.shaper = 1,
		.dev_outer_hz = 1050,		// 12.2.2.1
		.timing = AIR_TIMING_CONTINUOUS,
		.bw = RADIO_BW_12K5,		// the narrowest the radios have; the channel is 6.25 kHz
		.sync_every_syms = 0,		// FS1 opens a transmission only
		.sync_any_syms = DPMR_PAIR_SYMS,	// FS2 opens every second payload frame
		.idle = 0x5F,			// the preamble's pattern (6.1.6)
		.nsyncs = 3,
		.sync = {
			{ .id = SYNC_FS1, .nsyms = DPMR_LEAD_SYMS, .max_errs = 1, .flags = AIR_SYNC_START_ONLY,
			  .frame_at = DPMR_LEAD_SYMS - DPMR_FS1_HEAD_SYMS,
			  .syms = { 0x5F, 0x5F, 0x57, 0xFF, 0x5F } },
			{ .id = SYNC_FS2, .nsyms = DPMR_FS_SYMS, .max_errs = 1, .frame_at = 0, .syms = { 0x5F, 0xF7, 0x7D } },
			{ .id = SYNC_FS3, .nsyms = DPMR_FS_SYMS, .max_errs = 1, .frame_at = 0, .syms = { 0x7D, 0xDF, 0xF5 } },
		},
	},
	.frame_syms = DPMR_FRAME_SYMS,
	.head_syms = DPMR_HEAD_SYMS,
	.lost_frames = 3,			// pairs: 480 ms without an FS2
	.head = rx_head,
	.rx_frame = rx_frame,
	.rx_lost = rx_lost,
};

void dpmr_rx_init(dpmr_rx_t *rx, void (*frame)(const dpmr_rx_frame_t *f, void *ctx), void (*lost)(void *ctx), void *ctx)
{
	rx->frame = frame;
	rx->lost = lost;
	rx->ctx = ctx;
	rx->unit = DPMR_RX_FRAME;
	rx->in_call = false;
	rx->coasted = 0;
	rx->cur_errs = -1;
}
