// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The internal temperature sensor's factory calibration (temp_math.h), read once from system memory, and its debug
// link keys (docs/spec/debuglink.md 3.7)
#include "platform.h"
#include "config.h"
#if CONFIG_DEBUGLINK
#include "debuglink/dl_fmt.h"
#endif

static stm32_ts_cal_t cal;
static volatile bool loaded;

// The words never change, so two tasks reading them at once get the same answer
const stm32_ts_cal_t *stm32_ts_cal(void)
{
	if (!loaded) {
		cal = stm32_ts_cal_make(*(const volatile uint16_t *)STM32_TS_CAL1_ADDR,
					*(const volatile uint16_t *)STM32_TS_CAL2_ADDR);
		loaded = true;
	}
	return &cal;
}

int16_t stm32_ts_read_c10(uint16_t raw)
{
	return stm32_ts_c10(stm32_ts_cal(), raw);
}

#if CONFIG_DEBUGLINK
bool stm32_ts_view_line(uint8_t i, char *buf, uint8_t len)
{
	const stm32_ts_cal_t *c = stm32_ts_cal();
	switch (i) {
	case 0:
		dl_fmt(buf, len, "mcu_temp_cal=%s", c->factory ? "factory" : c->one_point ? "one_point" : "typical");
		return true;
	case 1:		// the words as read, even when implausible: 65535 on an erased part
		dl_fmt(buf, len, "mcu_temp_cal_raw=%u,%u", (unsigned)c->cal1, (unsigned)c->cal2);
		return true;
	default:
		return false;
	}
}

bool stm32_view_line(uint8_t i, char *buf, uint8_t len)
{
#if STM32_SYSCLK_MHZ == 72
	// Every radio of the family runs at 72 MHz by default, where the clock keys have nothing to confirm and cost
	// 0.6 KB of an image that has little left. The calibration's keys are for checking the monitor's reading
	return CONFIG_THERMAL && stm32_ts_view_line(i, buf, len);
#else
	if (stm32_clock_view_line(i, buf, len)) {
		return true;
	}
	return i >= STM32_CLOCK_VIEW_LINES && stm32_ts_view_line((uint8_t)(i - STM32_CLOCK_VIEW_LINES), buf, len);
#endif
}
#endif
