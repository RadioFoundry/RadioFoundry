// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The clock keys a board adds to the debug link's `board` section (platform.h stm32_clock_view_line; docs/spec/
// debuglink.md 3.7): every rate read back from the RCC and flash registers, so a reading confirms the profile the image
// was built for (clock.build_mhz) is the one that started.
#include "config.h"
#if CONFIG_DEBUGLINK	// the whole file
#include "platform.h"
#include "debuglink/dl_fmt.h"

bool stm32_clock_view_line(uint8_t i, char *buf, uint8_t len)
{
	stm32_clocks_t c;

	stm32_clocks_read(&c);
	switch (i) {
	case 0:
		dl_fmt(buf, len, "clock=%s", c.source);
		return true;
	case 1:
		dl_fmt(buf, len, "clock.build_mhz=%u", (unsigned)STM32_SYSCLK_MHZ);
		return true;
	case 2:
		dl_fmt(buf, len, "sysclk_hz=%u", (unsigned)c.sysclk_hz);
		return true;
	case 3:
		dl_fmt(buf, len, "hclk_hz=%u", (unsigned)c.hclk_hz);
		return true;
	case 4:
		dl_fmt(buf, len, "pclk1_hz=%u", (unsigned)c.pclk1_hz);
		return true;
	case 5:
		dl_fmt(buf, len, "pclk2_hz=%u", (unsigned)c.pclk2_hz);
		return true;
	case 6:
		dl_fmt(buf, len, "tim_apb1_hz=%u", (unsigned)c.tim_apb1_hz);
		return true;
	case 7:
		dl_fmt(buf, len, "tim_apb2_hz=%u", (unsigned)c.tim_apb2_hz);
		return true;
	case 8:		// 0 with the PLL off
		dl_fmt(buf, len, "pllq_hz=%u", (unsigned)c.pllq_hz);
		return true;
	case 9:		// the last: STM32_CLOCK_VIEW_LINES (stm32_view_line puts the temperature keys after it)
		dl_fmt(buf, len, "flash_ws=%u", (unsigned)c.flash_ws);
		return true;
	default:
		return false;
	}
}

#endif	// CONFIG_DEBUGLINK
