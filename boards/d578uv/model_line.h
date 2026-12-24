// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The model and IF line of the diagnostics and the support info: "578UV2A IF 49.95/46.35", "?" for no name. Pure, so the
// host tests check that the longest one fits (tests/d578uvRfPlanTest.c)
#ifndef D578UV_MODEL_LINE_H
#define D578UV_MODEL_LINE_H

#include "ui/fmt.h"

#define D578UV_MODEL_LINE_MAX	24u

static inline void d578uv_model_text(char *buf, uint8_t len, const char *name, uint32_t if_a_hz, uint32_t if_b_hz)
{
	sbuf_t b;
	sb_init(&b, buf, len);
	sb_str(&b, name[0] != '\0' ? name : "?");
	sb_str(&b, " IF ");
	for (uint8_t side = 0; side < 2u; side++) {
		uint32_t khz10 = (side == 0 ? if_a_hz : if_b_hz) / 10000u;
		sb_u32(&b, khz10 / 100u, 1);
		sb_chr(&b, '.');
		sb_u32(&b, khz10 % 100u, 2);
		sb_str(&b, side == 0 ? "/" : "");
	}
}

#endif
