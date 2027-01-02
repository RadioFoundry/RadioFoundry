// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DM-36's BK4829 set-up on the shared bk48xx engine (docs/spec/hardware-dm36.md 8.5): gated FM output (starts
// muted), AFC on in FM and off in DMR, and air band AM entry order (0x4A before 0x13).
#include "rf/bk4829/bk4829_setup.h"

#define TBL_N(t)	(uint8_t)(sizeof(t) / sizeof((t)[0]))

static const bk48xx_regval_t dm36_fm_extra[] = { { BK48XX_REG_AFC, BK4829_AFC_ON } };
static const bk48xx_regval_t dm36_dmr_extra[] = { { BK48XX_REG_AFC, BK4829_AFC_OFF } };
static const bk48xx_regval_t dm36_am[] = {
	{ BK48XX_REG_AF, BK48XX_AF_AM }, { BK48XX_REG_AM_4A, BK48XX_AM_4A }, { BK48XX_REG_GAIN, BK48XX_GAIN_AM_FULL },
};

const bk48xx_setup_t dm36_bk4829_setup = {
	.chip = &bk4829_chip,
	.fm_af = 0x6042u,
	.dmr_vol = 0xB2F8u,
	.fm_extra = dm36_fm_extra, .fm_extra_n = TBL_N(dm36_fm_extra),
	.dmr_extra = dm36_dmr_extra, .dmr_extra_n = TBL_N(dm36_dmr_extra),
	.am = dm36_am, .am_n = TBL_N(dm36_am),
};
