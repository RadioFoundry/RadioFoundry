// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A position in a DN call: the 20-byte message of DCH FN 6 and 7 (docs/spec/ysf-app.md 2, 3), its body in APRS's Mic-E
// layout (ysf.h)
#include "ysf.h"

#include <string.h>

// Byte 1-4 of the message, and where its fields are
#define KIND_VOICE	0x22
#define TYPE_POS	0x62		// 0x64 is the other portable's, with the same body
#define TYPE_POS2	0x64
#define TYPE_END	0x5F
#define MODEL		0x2B		// that of FN 6 without a position (ysf.md 4.2)
#define MSG_END		0x03
#define AT_LAT		5		// six digits, dd mm hh
#define AT_LON		11		// degrees, minutes, hundredths
#define AT_SPEED	14		// speed and course, three bytes
#define AT_EXTRA	17
#define BIAS		28		// added to every byte from AT_LON on

#define CMIN_DEG	6000		// hundredths of a minute in a degree

// 1e-7 degree to hundredths of a minute and back (both fit 32 bits: 180 degrees are 1 080 000 of them)
static uint32_t to_cmin(int32_t e7)
{
	uint32_t a = e7 < 0 ? 0u - (uint32_t)e7 : (uint32_t)e7;

	if (a > 1800000000u)
		a = 1800000000u;
	return (a / 10u * 6u + 500u) / 1000u;
}

static int32_t from_cmin(uint32_t c, bool neg)
{
	// 5000 / 3, without 64 bits: 1667 less a third
	int32_t e7 = (int32_t)(c * 1667u - c / 3u);

	return neg ? -e7 : e7;
}

static uint8_t sum(const uint8_t *m, uint8_t n)
{
	uint8_t s = 0;

	while (n--)
		s = (uint8_t)(s + *m++);
	return s;
}

void ysf_pos_put(int32_t lat, int32_t lon, uint8_t seq, uint8_t out[YSF_POS_BYTES])
{
	uint32_t la = to_cmin(lat), lo = to_cmin(lon), d;
	// The flags of the six digits: the message bits 1 0 1 a captured one had, north, the longitude's offset, west
	bool flag[6] = { true, false, true, lat >= 0, false, lon < 0 };
	uint32_t digits;

	if (la > 90u * CMIN_DEG)
		la = 90u * CMIN_DEG;
	if (lo >= 180u * CMIN_DEG)
		lo = 180u * CMIN_DEG - 1u;
	d = lo / CMIN_DEG;
	flag[4] = d < 10 || d >= 100;
	out[0] = seq;
	out[1] = KIND_VOICE;
	out[2] = TYPE_POS;
	out[3] = TYPE_END;
	out[4] = MODEL;
	digits = la / CMIN_DEG * 10000u + la % CMIN_DEG;
	for (int8_t i = 5; i >= 0; i--) {
		out[AT_LAT + i] = (uint8_t)((flag[i] ? 'P' : '0') + digits % 10u);
		digits /= 10u;
	}
	out[AT_LON] = (uint8_t)(BIAS + (d < 10 ? d + 90 : d < 100 ? d : d < 110 ? d - 20 : d - 100));
	d = lo % CMIN_DEG / 100u;
	out[AT_LON + 1] = (uint8_t)(BIAS + (d < 10 ? d + 60 : d));
	out[AT_LON + 2] = (uint8_t)(BIAS + lo % 100u);
	out[AT_SPEED] = 0x6C;		// standing still: speed and course aren't sent
	out[AT_SPEED + 1] = 0x20;
	out[AT_SPEED + 2] = 0x1C;
	out[AT_EXTRA] = 0x20;
	out[AT_EXTRA + 1] = MSG_END;
	out[AT_EXTRA + 2] = sum(out, AT_EXTRA + 2);
}

bool ysf_pos_get(const uint8_t m[YSF_POS_BYTES], int32_t *lat, int32_t *lon)
{
	uint32_t dig[6], la, lo, d, mn, h;
	bool flag[6], whole = false;

	if (m[1] != KIND_VOICE || (m[2] != TYPE_POS && m[2] != TYPE_POS2) || m[3] != TYPE_END)
		return false;
	// The end: 0x03 and the sum of every byte before. After the body, or after one extra byte
	for (uint8_t n = AT_EXTRA; n <= AT_EXTRA + 1; n++)
		whole = whole || (m[n] == MSG_END && m[n + 1] == sum(m, (uint8_t)(n + 1)));
	if (!whole)
		return false;
	for (uint8_t i = 0; i < 6; i++) {
		uint8_t c = m[AT_LAT + i];

		flag[i] = c >= 'P' && c <= 'Y';
		if (!flag[i] && (c < '0' || c > '9'))
			return false;
		dig[i] = (uint32_t)(c - (flag[i] ? 'P' : '0'));
	}
	la = dig[0] * 10 + dig[1];
	mn = dig[2] * 10 + dig[3];
	if (mn > 59)
		return false;
	la = la * CMIN_DEG + mn * 100 + dig[4] * 10 + dig[5];
	if (m[AT_LON] < BIAS || m[AT_LON + 1] < BIAS || m[AT_LON + 2] < BIAS)
		return false;
	d = m[AT_LON] - BIAS + (flag[4] ? 100u : 0u);
	// Some Yaesu firmware (observed on FTX-1, model 0x36) sets the +100 offset flag for 10-71 deg longitudes
	// and encodes byte 11 as (uint8_t)(d - 100) + 28, so d wraps past 256 by +100 + 156 = 256
	if (flag[4] && d >= 266 && d <= 355)
		d -= 256;
	else if (d >= 190 && d <= 199)
		d -= 190;
	else if (d >= 180 && d <= 189)
		d -= 80;
	mn = m[AT_LON + 1] - BIAS;
	if (mn >= 60)
		mn -= 60;
	h = m[AT_LON + 2] - BIAS;
	if (d > 179 || mn > 59 || h > 99 || la > 90u * CMIN_DEG)
		return false;
	lo = d * CMIN_DEG + mn * 100 + h;
	*lat = from_cmin(la, !flag[3]);
	*lon = from_cmin(lo, flag[5]);
	return true;
}
