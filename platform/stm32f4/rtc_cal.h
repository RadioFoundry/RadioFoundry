// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32 RTC's calendar in its registers: Unix seconds UTC <-> date and time, which is the bit layout the RM gives
// (RTC_DR: year 0-7, month 8-12, day 13-17, weekday 18-20; RTC_TR: second 0-6, minute 8-14, hour 16-21, 24 hour). Pure
// arithmetic, so tests/host/rtcCalTest.c can check every field without a radio (a weekday written one bit low made a
// date read back as the 39th: the tests are here for that).
#ifndef PLATFORM_STM32F4_RTC_CAL_H
#define PLATFORM_STM32F4_RTC_CAL_H

#include <stdint.h>

// The RTC's calendar is 2000-01-01 .. 2099-12-31
#define RTC_CAL_FIRST	946684800u	// 2000-01-01 00:00:00 UTC
#define RTC_CAL_LAST	4102444799u	// 2099-12-31 23:59:59 UTC

static inline uint32_t rtc_cal_bcd(unsigned v)
{
	return (uint32_t)(((v / 10u) << 4) | (v % 10u));
}

static inline unsigned rtc_cal_unbcd(uint32_t v)
{
	return (unsigned)((v >> 4) * 10u + (v & 0xFu));
}

// Days since 1970-01-01 of a civil date and back (Hinnant's algorithms): no table, and every year works
static inline int32_t rtc_cal_days_from_civil(int y, unsigned m, unsigned d)
{
	y -= m <= 2u;
	int era = (y >= 0 ? y : y - 399) / 400;
	unsigned yoe = (unsigned)(y - era * 400);
	unsigned doy = (153u * (m + (m > 2u ? -3u : 9u)) + 2u) / 5u + d - 1u;
	unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
	return (int32_t)era * 146097 + (int32_t)doe - 719468;
}

static inline void rtc_cal_civil_from_days(int32_t z, int *y, unsigned *m, unsigned *d)
{
	z += 719468;
	int era = (z >= 0 ? z : z - 146096) / 146097;
	unsigned doe = (unsigned)(z - era * 146097);
	unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
	unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
	unsigned mp = (5u * doy + 2u) / 153u;
	unsigned yy = (unsigned)((int)yoe + era * 400);
	*d = doy - (153u * mp + 2u) / 5u + 1u;
	*m = mp < 10u ? mp + 3u : mp - 9u;
	*y = (int)(yy + (*m <= 2u ? 1u : 0u));
}

// Unix seconds UTC into the calendar registers, 1 Hz from 32.768 kHz and 24 hour; 0 or 1 when it can't be held
static inline int rtc_cal_pack(uint32_t unix_utc, uint32_t *dr, uint32_t *tr)
{
	if (unix_utc < RTC_CAL_FIRST || unix_utc > RTC_CAL_LAST) {
		return 0;
	}
	uint32_t days = unix_utc / 86400u, sod = unix_utc % 86400u;
	int y;
	unsigned m, d;
	rtc_cal_civil_from_days((int32_t)days, &y, &m, &d);
	unsigned h = sod / 3600u, mi = sod / 60u % 60u, s = sod % 60u;
	unsigned wd = (unsigned)((days + 3u) % 7u) + 1u;	// 1 = Monday, as the register wants it
	// RTC_DR is not one BCD number: day 0-5, month 8-12, weekday 13-15, year 16-23 (CMSIS's field masks)
	*dr = rtc_cal_bcd(d) | (rtc_cal_bcd(m) << 8) | (wd << 13) | (rtc_cal_bcd((unsigned)(y % 100)) << 16);
	*tr = rtc_cal_bcd(s) | (rtc_cal_bcd(mi) << 8) | (rtc_cal_bcd(h) << 16);
	return 1;
}

// The calendar registers back as Unix seconds UTC; 0 for a field the counters can't hold
static inline uint32_t rtc_cal_unpack(uint32_t dr, uint32_t tr)
{
	unsigned s = rtc_cal_unbcd(tr & 0x7Fu), mi = rtc_cal_unbcd((tr >> 8) & 0x7Fu);
	unsigned h = rtc_cal_unbcd((tr >> 16) & 0x3Fu);
	unsigned d = rtc_cal_unbcd(dr & 0x3Fu), m = rtc_cal_unbcd((dr >> 8) & 0x1Fu);
	unsigned y = 2000u + rtc_cal_unbcd((dr >> 16) & 0xFFu);
	if (m < 1u || m > 12u || d < 1u || d > 31u || h > 23u || mi > 59u || s > 59u) {
		return 0;
	}
	return (uint32_t)((int64_t)rtc_cal_days_from_civil((int)y, m, d) * 86400 + h * 3600u + mi * 60u + s);
}

#endif
