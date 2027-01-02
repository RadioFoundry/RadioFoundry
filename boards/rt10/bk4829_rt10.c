// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The RT10's BK4829 set-up for the bk48xx.h engine (docs/spec/hardware-rt10.md 7.5): the board's own words, not the
// HR_C7000 boards' set-up B. AFC off, no band word, 0x37 bit 9 set in RX only, the DMR words with every AF filter off.
// The calibrated words (0x40, 0x51 level, 0x48 level, 0x36) are written by rfchip_rt10.c
#include "rt10_bk4829.h"

#if RFOUNDRY_RF_BK4829

#define TBL_N(t)	(uint8_t)(sizeof(t) / sizeof((t)[0]))

// 0x4D and 0x4E follow as read-modify-write (rt10_bk4829_init)
static const bk48xx_regval_t init_table[] = {
	{ 0x00, 0x8000 }, { 0x00, 0x0000 }, { 0x37, 0x9D1F }, { 0x10, 0x0318 }, { 0x11, 0x033A }, { 0x12, 0x03DB },
	{ 0x13, 0x03DF }, { 0x14, 0x0210 }, { 0x49, 0xAAB2 }, { 0x7B, 0x73DC }, { 0x7D, RT10_BK_MIC_RX }, { 0x48, 0x338F },
	{ 0x40, 0x34F0 }, { 0x1C, 0x07C0 }, { 0x1D, 0xE555 }, { 0x1E, 0x4C58 }, { 0x1F, 0xC65A }, { 0x3E, 0x94C6 },
	{ 0x73, 0x4691 }, { 0x77, 0x88EF }, { 0x19, 0x1041 }, { 0x28, 0x0B40 }, { 0x29, 0xAA00 }, { 0x2A, 0x6600 },
	{ 0x2C, 0x1822 }, { 0x2F, 0x9890 }, { 0x53, 0x2028 }, { 0x7E, 0x303E }, { 0x46, 0x600A }, { 0x4A, 0x5430 },
};

// FM: the AF filters on, the microphone input at its idle word. 0x19 back to its power-on word, which the DMR table
// changes; 0x48's level nibble is the calibration's (rt10_bk4829_fm_rx)
static const bk48xx_regval_t fm_table[] = {
	{ 0x3F, 0x0000 }, { 0x48, 0xB18B }, { 0x28, 0x0B40 }, { 0x32, 0x0244 }, { 0x47, 0x4142 },
	{ 0x7D, RT10_BK_MIC_RX }, { 0x2B, 0x0000 }, { 0x7E, 0x303E }, { 0x19, 0x1041 },
};

// DMR: every AF filter off (0x2B), AGC automatic and the TX DC filter bypassed (0x7E). 0x47 inverts the AF output, so
// the modem's receive invert stays clear (BK4829_SETUP_HRC7000_RX_INVERT)
#define DMR_AF		0x6943u
#define DMR_7E		0x3006u
static const bk48xx_regval_t dmr_table[] = {
	{ 0x32, 0x0244 }, { 0x47, DMR_AF }, { 0x7E, DMR_7E }, { 0x28, 0x0B40 }, { 0x48, 0xB384 }, { 0x19, 0x9041 },
	{ 0x7D, 0xE960 }, { 0x2B, 0x0707 }, { 0x52, 0x028F },
};

// RX ends on 0x37 = 9F1F, TX on 9D1F
static const bk48xx_regval_t rx_seq[] = {
	{ 0x32, 0x0244 }, { 0x37, 0x9D1F }, { 0x52, 0x028F }, { 0x37, 0x9F1F }, { 0x30, 0x0000 }, { 0x30, 0xBFF1 },
};
static const bk48xx_regval_t tx_seq[] = {
	{ 0x37, 0x9D1F }, { 0x52, 0x028F }, { 0x28, 0x0B40 }, { 0x30, 0x0000 }, { 0x30, 0xC1FE },
};

// DMR bursts go through idle, with the DMR AF and AGC words each time
static const bk48xx_regval_t burst_rx[] = {
	{ 0x47, DMR_AF }, { 0x7E, DMR_7E }, { 0x28, 0x0B40 }, { 0x32, 0x0244 }, { 0x37, 0x9D1F }, { 0x52, 0x028F },
	{ 0x37, 0x9F1F }, { 0x30, 0x0000 }, { 0x30, 0xBFF1 },
};
static const bk48xx_regval_t burst_tx[] = {
	{ 0x47, DMR_AF }, { 0x7E, DMR_7E }, { 0x37, 0x9D1F }, { 0x52, 0x028F }, { 0x28, 0x0B40 }, { 0x30, 0x0000 },
	{ 0x30, 0xC1FE },
};

// No band word; 0x40 at its receive word on every tune
static bool band_words(uint32_t freq_10hz, uint16_t *r1a, uint16_t *r40)
{
	(void)freq_10hz;
	*r1a = 0;
	*r40 = 0x34F0;
	return true;
}

static const bk48xx_chip_t rt10_bk4829_chip = {
	.init = init_table, .init_n = TBL_N(init_table),
	.fm = fm_table, .fm_n = TBL_N(fm_table),
	.dmr = dmr_table, .dmr_n = TBL_N(dmr_table),
	.rx = rx_seq, .rx_n = TBL_N(rx_seq),
	.tx = tx_seq, .tx_n = TBL_N(tx_seq),
	.burst_rx = burst_rx, .burst_rx_n = TBL_N(burst_rx),
	.burst_tx = burst_tx, .burst_tx_n = TBL_N(burst_tx),
	.bw_fm_25k = 0x3028u, .bw_fm_12k5 = 0x4008u, .bw_dmr = 0x4008u, .bw_c4fm = 0x3028u,
	// Asleep the receiver only idles: 0x37 keeps its receive word
	.sleep_fm = 0x9F1Fu, .sleep_dmr = 0x9F1Fu, .sleep_wake = 0x9F1Fu,
	.band_words = band_words,
	.r40_tx = RT10_BK_R40_TX,
};

const bk48xx_setup_t rt10_bk4829_setup = { .chip = &rt10_bk4829_chip };

void rt10_bk4829_init(bk48xx_t *dev)
{
	bk48xx_init(dev);
	bk48xx_write(dev, 0x4D, (uint16_t)(bk48xx_read(dev, 0x4D) | 0x00FFu));	// squelch glitch thresholds at their top
	bk48xx_write(dev, 0x4E, (uint16_t)(bk48xx_read(dev, 0x4E) | 0x00FFu));
}

#endif
