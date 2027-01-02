// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DM-1801 Pro's BK4829 set-up on the shared bk48xx engine (docs/spec/hardware-dm1801pro.md 5.3): DMR 0x47=0140,
// 0x48=B2F5, 0x7E=B03F, and no air-session overrides.
#include "rf/bk4829/bk4829_setup.h"

const bk48xx_setup_t dm1801pro_bk4829_setup = {
	.chip = &bk4829_chip,
	.dmr_af = 0x0140u, .dmr_vol = 0xB2F5u, .dmr_dc = 0xB03Fu,
	.no_air = true,
};
