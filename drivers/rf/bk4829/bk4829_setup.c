// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// BK4829 chip sequences and defaults for the bk48xx.h engine (docs/spec/rf-bk4829.md): 0x37 has bit 15 set, the 0x30
// sequences include a 0x0200 step, and 0x40 holds the fixed receive word. Radio-specific AF levels, AFC choices, and
// air/AM tables live in each board's bk48xx_setup_t.
#include <stddef.h>
#include "bk4829_setup.h"

#define TBL_N(t)	(uint8_t)(sizeof(t) / sizeof((t)[0]))

static const bk48xx_regval_t init_table[] = {
	{ 0x00, 0x8000 }, { 0x00, 0x0000 }, { 0x37, 0x9D1F }, { 0x13, 0x03DF }, { 0x12, 0x03DB }, { 0x11, 0x033A },
	{ 0x10, 0x0318 }, { 0x14, 0x0210 }, { 0x19, 0x1041 }, { 0x1C, 0x0422 }, { 0x1D, 0x2AAB }, { 0x1E, 0x4C58 },
	{ 0x1F, 0x165A }, { 0x25, 0x6DBA }, { 0x28, 0x0A40 }, { 0x29, 0xAA00 }, { 0x2A, 0x6600 }, { 0x2C, 0x0022 },
	{ 0x2F, 0x9890 }, { 0x3A, 0x9A7C }, { 0x3E, 0x94C6 }, { 0x3F, 0x07FE }, { 0x40, 0x34F0 }, { 0x46, 0x6050 },
	{ 0x48, 0xB386 }, { 0x49, 0x2A32 }, { 0x4A, 0x5430 }, { 0x4D, 0xA015 }, { 0x4F, 0x2A28 }, { 0x53, 0x2028 },
	{ 0x73, BK4829_AFC_ON }, { 0x77, 0x88EF }, { 0x7B, 0x73DC }, { 0x7E, 0x303E }, { 0x4C, 0xE520 }, { 0x4E, 0x1F10 },
	{ 0x36, 0x003F },
	{ 0x09, 0x006F }, { 0x09, 0x106B }, { 0x09, 0x2067 }, { 0x09, 0x3062 }, { 0x09, 0x4050 }, { 0x09, 0x5047 },
	{ 0x09, 0x603A }, { 0x09, 0x702C }, { 0x09, 0x8041 }, { 0x09, 0x9037 }, { 0x09, 0xA025 }, { 0x09, 0xB017 },
	{ 0x09, 0xC0E4 }, { 0x09, 0xD0CB }, { 0x09, 0xE0B5 }, { 0x09, 0xF09F },
	{ 0x21, 0x06D8 }, { 0x24, 0x8C7E },
};

static const bk48xx_regval_t fm_table[] = {
	{ 0x30, 0x0000 }, { 0x32, 0x0244 }, { 0x47, BK48XX_AF_FM }, { 0x48, 0xB386 }, { 0x7E, 0x302E }, { 0x2B, 0xC000 },
};

// Default DMR words: 0x47 = 0x6943, 0x48 = 0xB2F8 (mid-range AF level; boards override via dmr_vol), 0x7E = 0xB027
// (120 Hz TX DC filter for fast burst key-up settling), 0x3F = 0
static const bk48xx_regval_t dmr_table[] = {
	{ 0x47, 0x6943 }, { 0x48, 0xB2F8 }, { 0x7E, 0xB027 }, { 0x2B, 0x0700 }, { 0x28, 0x0A40 }, { 0x3F, 0x0000 },
};

static const bk48xx_regval_t rx_seq[] = { { 0x37, 0x9D1F }, { 0x30, 0x0200 }, { 0x30, 0xBFF1 } };
static const bk48xx_regval_t tx_seq[] = { { 0x37, 0x9D1F }, { 0x52, 0x028F }, { 0x30, 0x0200 }, { 0x30, 0xC1FE } };

// DMR bursts switch straight between the final state words; 0x37 keeps its 0x9D1F from the sequences above
static const bk48xx_regval_t burst_rx[] = { { 0x30, 0xBFF1 } };
static const bk48xx_regval_t burst_tx[] = { { 0x52, 0x028F }, { 0x30, 0xC1FE } };

// No 0x1A band word; 0x40 keeps its receive word (0x3480 + 0x70); FM TX adds the band's calibration byte to r40_tx
static bool band_words(uint32_t freq_10hz, uint16_t *r1a, uint16_t *r40)
{
	(void)freq_10hz;
	*r1a = 0;
	*r40 = 0x34F0;
	return true;
}

// Default P25/NXDN receive: TX DC filter back at 15 Hz for continuous transmissions, wide filter for C4FM
static const bk48xx_regval_t air_default[] = { { 0x7E, 0xB03Fu } };

const bk48xx_chip_t bk4829_chip = {
	.init = init_table, .init_n = TBL_N(init_table),
	.fm = fm_table, .fm_n = TBL_N(fm_table),
	.dmr = dmr_table, .dmr_n = TBL_N(dmr_table),
	.rx = rx_seq, .rx_n = TBL_N(rx_seq),
	.tx = tx_seq, .tx_n = TBL_N(tx_seq),
	.burst_rx = burst_rx, .burst_rx_n = TBL_N(burst_rx),
	.burst_tx = burst_tx, .burst_tx_n = TBL_N(burst_tx),
	.bw_fm_25k = 0x3028u, .bw_fm_12k5 = 0x3048u, .bw_dmr = 0x3048u,
	.bw_c4fm = 0x3028u,
	.air = air_default, .air_n = TBL_N(air_default),
	.sleep_fm = 0x9D17u, .sleep_dmr = 0x9D00u, .sleep_wake = 0x9D1Fu,
	.band_words = band_words,
	.r40_tx = 0x3480u,
};

const bk48xx_setup_t bk4829_setup = { .chip = &bk4829_chip };
