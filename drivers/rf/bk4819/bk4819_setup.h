// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BK4819's set-ups for the register map engine (rf/bk48xx/bk48xx.h). The superhet IF set-up, where the chip
// receives at an IF behind a mixer, is the driver in bk4819.h; the register differences between the two are listed in
// docs/spec/rf-bk4819.md
#ifndef BK4819_SETUP_H
#define BK4819_SETUP_H

#include "rf/bk48xx/bk48xx.h"

// Direct conversion: the chip receives and transmits on the channel frequency, the modem does DMR beside it
extern const bk48xx_setup_t bk4819_setup_direct;
// The direct-conversion set-up's band word (0x40) for a frequency in 10 Hz units; false below 16 MHz. 0x1A is not a
// band word on this chip: *r1a is always 0
bool bk4819_band_words(uint32_t freq_10hz, uint16_t *r1a, uint16_t *r40);

// 0x1A, the crystal setting: bits 15:12 the regulator, 11:8 the bias current. Bits 7:0 read back the VCO half the
// chip picked, not the value written
#define BK4819_REG_XTAL		0x1Au
#define BK4819_XTAL_WORD	0x5850u	// regulator 5, bias 8: the reset value

#endif
