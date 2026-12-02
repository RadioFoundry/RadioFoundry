// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The clock keys of a board whose HSE is measured at start-up (docs/spec/stm32f4-startup.md 4), for its board.view_line:
// which clock the start-up code ended on, the HSE it measured and the one the PLL uses, and whether it fell back to the
// HSI. A first boot reads them over the debug link, before any pin of the radio is known.
#include "config.h"
#if CONFIG_DEBUGLINK && STM32_HSE_MEASURED	// the whole file
#include "platform.h"
#include "debuglink/dl_fmt.h"

static const char *const sources[] = { "hsi", "pll_hsi", "pll_crystal", "pll_bypass" };

bool stm32_clock_view_line(uint8_t i, char *buf, uint8_t len)
{
	const stm32_clock_report_t *r = stm32_clock_report();
	switch (i) {
	case 0:
		dl_fmt(buf, len, "clock=%s", (unsigned)r->source < sizeof(sources) / sizeof(sources[0]) ?
		       sources[r->source] : "?");
		return true;
	case 1:		// the HSE the PLL runs from, whole MHz; 0 when there is none
		dl_fmt(buf, len, "hse_hz=%u", (unsigned)stm32_hse_hz);
		return true;
	case 2:		// the last measurement against the HSI (within the HSI's 1 %), 0 when no HSE started
		dl_fmt(buf, len, "hse_measured_hz=%u", (unsigned)r->measured_hz);
		return true;
	case 3:		// the mode that measurement ran in
		dl_fmt(buf, len, "hse_mode=%s", r->measured_hz == 0u ? "none" : (r->bypass ? "bypass" : "crystal"));
		return true;
	case 4:		// 1: no usable HSE, the PLL runs from the HSI
		dl_fmt(buf, len, "hse_fallback=%u", r->fallback ? 1u : 0u);
		return true;
	case 5:
		dl_fmt(buf, len, "sysclk_hz=%u", (unsigned)SystemCoreClock);
		return true;
	default:
		return false;
	}
}

#endif
