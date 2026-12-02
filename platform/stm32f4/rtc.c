// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio's own clock: the STM32 RTC on the LSE crystal, in the backup domain (hal_time.h, platform.h). It runs from
// that crystal, so reading it costs nothing and setting it writes no flash. A backup register says this firmware set the
// calendar: without it (the domain lost its supply, or another firmware's clock was running) the clock is invalid until
// a fix or the CPS sets it again, so nothing shows a time that was never true.
// Whether the domain survives the power switch off is the board's business (hardware-<radio>.md: VBAT); where it does
// not, the clock is the last time it was set until the radio has a fix again.
#include "config.h"
#include "platform.h"
#include "hal_time.h"

#if CONFIG_RTC
#include "rtc_cal.h"

#define RTC_SET_MARKER	0x52464431u	// "RFD1" in RTC->BKP0R: the calendar was set, so its time is one to trust

static bool rtc_up;			// the RTC runs on the LSE

// Unlock the calendar, wait for it to accept a write, write the prescaler (and the calendar, when asked to), then lock
// it again and wait for the shadow registers. The prescaler is always written: 32.768 kHz / 128 / 256 is one hertz, and
// its reset value is 128 / 128, which is two. A radio whose backup domain came from another firmware keeps that two
// until this is written, so the clock ran twice as fast (measured: 120 s in 60 s, docs/spec/crash-log.md)
static void rtc_write(uint32_t unix_utc, bool calendar)
{
	uint32_t dr = 0, tr = 0;
	if (calendar && !rtc_cal_pack(unix_utc, &dr, &tr)) {
		return;
	}
	RTC->WPR = 0xCA;
	RTC->WPR = 0x53;
	RTC->ISR |= RTC_ISR_INIT;
	for (uint32_t t = 0; t < 100000u && (RTC->ISR & RTC_ISR_INITF) == 0; t++) {
	}
	RTC->PRER = (127u << 16) | 255u;	// PREDIV_A [22:16] = 127, PREDIV_S [14:0] = 255: 1 Hz from 32.768 kHz
	if (calendar) {
		RTC->DR = dr;
		RTC->TR = tr;
		RTC->CR |= RTC_CR_BYPSHAD;	// read the counters directly: no wait for the shadow registers
	}
	RTC->ISR &= ~RTC_ISR_INIT;
	for (uint32_t t = 0; t < 100000u && (RTC->ISR & RTC_ISR_INITS) == 0; t++) {
	}
	RTC->WPR = 0xFF;
}

// First thing after the clock is up (main.c): start the RTC on the LSE the first time this domain is powered, and leave
// it alone from then on, so a reset does not lose the time
void stm32_rtc_init(void)
{
	HAL_PWR_EnableBkUpAccess();
	if ((RCC->BDCR & RCC_BDCR_LSERDY) == 0) {
		return;		// no crystal, or it never started: this radio has no clock
	}
	if ((RCC->BDCR & (RCC_BDCR_RTCSEL | RCC_BDCR_RTCEN)) != (RCC_BDCR_RTCSEL_0 | RCC_BDCR_RTCEN)) {
		uint32_t bdcr = RCC->BDCR & ~(RCC_BDCR_RTCSEL | RCC_BDCR_RTCEN);
		RCC->BDCR = bdcr | RCC_BDCR_RTCSEL_0;
		RCC->BDCR = bdcr | RCC_BDCR_RTCSEL_0 | RCC_BDCR_RTCEN;
		RTC->BKP0R = 0;			// another firmware's time, or none: nothing to trust
		rtc_write(RTC_CAL_FIRST, true);	// a calendar to run from until something sets the time
	}
	// always: the prescaler may be another firmware's, or a reset value that runs at two hertz
	rtc_write(0, false);
	rtc_up = true;
}

bool hal_time_valid(void)
{
	// A marker whose calendar does not decode is no clock either: another build's layout, or a half-written one
	return rtc_up && RTC->BKP0R == RTC_SET_MARKER && rtc_cal_unpack(RTC->DR, RTC->TR) != 0;
}

uint32_t hal_time_utc(void)
{
	return hal_time_valid() ? rtc_cal_unpack(RTC->DR, RTC->TR) : 0;
}

bool hal_time_set(uint32_t unix_utc)
{
	if (!rtc_up || unix_utc == 0) {
		return false;
	}
	HAL_PWR_EnableBkUpAccess();
	rtc_write(unix_utc, true);
	RTC->BKP0R = RTC_SET_MARKER;
	return true;
}

#else	// !CONFIG_RTC: the radio keeps no time (docs/build-config.md)

void stm32_rtc_init(void)
{
}

bool hal_time_valid(void)
{
	return false;
}

uint32_t hal_time_utc(void)
{
	return 0;
}

bool hal_time_set(uint32_t unix_utc)
{
	(void)unix_utc;
	return false;
}

#endif
