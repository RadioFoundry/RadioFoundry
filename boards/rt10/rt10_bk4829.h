// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The RT10's BK4829 set-up and its calibrated words (bk4829_rt10.c, rfchip_rt10.c; docs/spec/hardware-rt10.md 7.5)
#ifndef RT10_BK4829_H
#define RT10_BK4829_H

#include <stdbool.h>
#include <stdint.h>
#include "rf/bk48xx/bk48xx.h"

#define RT10_BK_MIC_RX		0xE920u	// 0x7D outside FM transmit; FM transmit ORs in the calibration's low 6 bits
#define RT10_BK_R40_TX		0x1500u	// FM transmit 0x40: this plus the calibration byte (bk48xx_fm_tx_cal)
#define RT10_BK_AF_RX		0xB180u	// FM receive 0x48: this plus the calibration's level nibble

// The BK4829's calibrated words for a frequency and channel width (hardware-rt10.md 7.5): FM transmit 0x40 low byte
// and 0x7D low 6 bits, the 0x51 tone levels, FM receive 0x48 level nibble, the 0x28 noise gate level.
// RT10_BK_CAL_NONE: no calibration for it, the chip's word stays
#define RT10_BK_CAL_NONE	0xFFu
#define RT10_BK_AF_DEFAULT	0x0Bu
#define RT10_BK_NOISE_DEFAULT	0x40u
typedef struct {
	uint8_t dev, mic, ctcss, dcs, af, noise;
} rt10_bk_cal_t;
void rt10_cal_bk4829(uint32_t hz, bool wide, rt10_bk_cal_t *c);

extern const bk48xx_setup_t rt10_bk4829_setup;

// bk48xx_init, then the squelch glitch thresholds' low bytes set
void rt10_bk4829_init(bk48xx_t *dev);

#endif
