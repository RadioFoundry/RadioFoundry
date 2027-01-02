// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BK4819's direct-conversion chip sequences for the register map engine (rf/bk48xx/bk48xx.h,
// docs/spec/rf-bk4819.md): chip defaults only; board-specific squelch calibration and DMR AF levels live in boards/.
#include <stddef.h>
#include "bk4819_setup.h"

typedef bk48xx_regval_t regval_t;

#define TBL_N(t)	(uint8_t)(sizeof(t) / sizeof((t)[0]))

// Power-on init, in order (register 0x09 is a 16-entry table indexed by its top nibble). No writes to 0xB3, 0xB4 or
// 0xC7: with bit 7 set those are read cycles, during which the MCU would drive the data line against the chip
static const regval_t init_table[] = {
	{ 0x00, 0x8000 }, { 0x00, 0x0000 }, { BK4819_REG_XTAL, BK4819_XTAL_WORD },
	{ 0x37, 0x1D0F }, { 0x13, 0x03BE }, { 0x12, 0x037B }, { 0x11, 0x027B },
	{ 0x10, 0x007A }, { 0x14, 0x0019 }, { 0x49, 0x2A38 }, { 0x7B, 0x8420 }, { 0x48, 0x33EF }, { 0x1F, 0x5454 },
	{ 0x25, 0xC1BA }, { 0x77, 0x88EF }, { 0x3E, 0xA037 }, { 0x13, 0x037E }, { 0x7D, 0xE35E }, { 0x33, 0xFE00 },
	{ 0x34, 0x0009 }, { 0x33, 0xFC00 }, { 0x34, 0x0019 }, { 0x10, 0x007A }, { 0x11, 0x027B }, { 0x12, 0x037B },
	{ 0x13, 0x03BE }, { 0x14, 0x0019 }, { 0x1F, 0x5454 }, { 0x30, 0xBFF1 }, { 0x37, 0x1D1F }, { 0x3E, 0xA037 }, { 0x47, 0x0100 }, { 0x48, 0xBBBF },
	{ 0x49, 0x2A38 }, { 0x4E, 0x4708 }, { 0x4F, 0x302F }, { 0x52, 0x028F }, { 0x7B, 0x8420 },
	{ 0x09, 0x006F }, { 0x09, 0x106B }, { 0x09, 0x2067 }, { 0x09, 0x3062 }, { 0x09, 0x4050 }, { 0x09, 0x5047 },
	{ 0x09, 0x603A }, { 0x09, 0x702C }, { 0x09, 0x8041 }, { 0x09, 0x9037 }, { 0x09, 0xA025 }, { 0x09, 0xB017 },
	{ 0x09, 0xC0E4 }, { 0x09, 0xD0CB }, { 0x09, 0xE0B5 }, { 0x09, 0xF09F },
};

// Post-init: receiver parked at 144.000 MHz, AF muted, volume
static const regval_t post_init_table[] = {
	{ 0x47, 0x0000 }, { 0x13, 0x037E }, { 0x47, 0x6042 }, { 0x7E, 0x302E }, { 0x2B, 0xC000 }, { 0x43, 0x3028 },
	{ 0x78, 0x6968 }, { 0x30, 0x0000 }, { 0x38, 0xBA00 }, { 0x39, 0x00DB }, { 0x32, 0x0244 }, { 0x07, 0x0470 },
	{ 0x07, 0x21CE }, { 0x51, 0x0000 }, { 0x3F, 0x0000 }, { 0x37, 0x1F0F }, { 0x30, 0x0000 }, { 0x30, 0xBFF1 },
	{ 0x47, 0x6042 }, { 0x48, 0xBBBF },
};

// 0x73 bit 4 turns the chip's AFC off (BK48XX_AFC_OFF). In FM receive AFC follows a CTCSS tone in steps
#define AFC_ON		0x4682u
#define AFC_OFF		(AFC_ON | BK48XX_AFC_OFF)

// 0x47 = 0x0140 puts the demodulated audio on the chip's output
static const regval_t fm_table[] = {
	{ 0x30, 0x0000 }, { 0x13, 0x037E }, { 0x47, 0x0140 }, { 0x7E, 0x302E }, { 0x2B, 0xC000 }, { 0x43, 0x3028 },
	{ 0x07, 0x0470 }, { 0x07, 0x21CE }, { 0x51, 0x0000 }, { 0x3F, 0x0000 }, { 0x37, 0x1F0F }, { 0x73, AFC_OFF },
	{ 0x30, 0x0000 }, { 0x30, 0xBFF1 }, { 0x47, 0x0140 }, { 0x48, 0xBBBF },
};

// 0x48 bits 3:0 default AF level into the modem is 8 (0xBBB8); boards override via bk48xx_setup_t.dmr_vol.
// 0x7E bits 5:3 = 110 (30 Hz TX DC filter): settles quickly on burst key-up without losing repeater symbols;
// P25/NXDN/YSF are continuous and take 15 Hz (0xB03F) via dc_air
#define DMR_7E		0xB037u
#define AIR_7E		0xB03Fu

static const regval_t dmr_table[] = {
	{ 0x47, 0x0000 }, { 0x30, 0x0000 }, { 0x30, 0x0000 }, { 0x13, 0x037E }, { 0x47, 0x0140 }, { 0x73, AFC_ON },
	{ 0x48, 0xBBB8 },
	{ 0x7E, DMR_7E }, { 0x2B, 0x0700 }, { 0x43, 0x4048 }, { 0x78, 0x6968 }, { 0x30, 0x0000 }, { 0x32, 0x0244 },
	{ 0x37, 0x1F1F }, { 0x30, 0x0000 }, { 0x30, 0xBFF1 }, { 0x47, 0x0140 }, { 0x3F, 0x0000 }, { 0x47, 0x0140 },
};

// Band select: first row whose threshold the frequency reaches (10 Hz units)
static const struct {
	uint32_t from;
	uint16_t r40;
} bands[] = {
	{ 73999999u, 0x3AF0 }, { 36999999u, 0x39F0 }, { 26000000u, 0x385C }, { 18499999u, 0x38F0 },
	{ 12399999u, 0x375C }, { 9299999u, 0x37F0 }, { 6199999u, 0x365C }, { 4699999u, 0x36F0 },
	{ 3099999u, 0x355C }, { 2399999u, 0x35F0 }, { 1599999u, 0x345C },
};

bool bk4819_band_words(uint32_t freq_10hz, uint16_t *r1a, uint16_t *r40)
{
	for (size_t i = 0; i < sizeof(bands) / sizeof(bands[0]); i++) {
		if (freq_10hz >= bands[i].from) {
			*r1a = 0;
			*r40 = bands[i].r40;
			return true;
		}
	}
	return false;
}

static const regval_t rx_default[] = { { 0x30, BK48XX_STATE_RX } };
static const regval_t tx_default[] = { { 0x30, BK48XX_STATE_TX } };
static const regval_t fm_tx_prepare_default[] = { { 0x3F, 0x0000 }, { 0x40, 0x34EA }, { 0x37, 0x1D0F } };

const bk48xx_chip_t bk4819_chip_direct = {
	.init = init_table, .init_n = TBL_N(init_table),
	.post_init = post_init_table, .post_init_n = TBL_N(post_init_table),
	.fm = fm_table, .fm_n = TBL_N(fm_table),
	.dmr = dmr_table, .dmr_n = TBL_N(dmr_table),
	.rx = rx_default, .rx_n = TBL_N(rx_default),
	.tx = tx_default, .tx_n = TBL_N(tx_default),
	.fm_tx_prepare = fm_tx_prepare_default, .fm_tx_prepare_n = TBL_N(fm_tx_prepare_default),
	.bw_fm_25k = BK48XX_BW_FM_25K, .bw_fm_12k5 = BK48XX_BW_FM_12K5, .bw_dmr = BK48XX_BW_DMR,
	.band_words = bk4819_band_words,
	.park_10hz = 14400000u,
	.r40_tx = 0x3400u,
	.dc_air = AIR_7E, .dc_dmr = DMR_7E,
};

const bk48xx_setup_t bk4819_setup_direct = { .chip = &bk4819_chip_direct };
