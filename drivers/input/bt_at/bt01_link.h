// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BT01 display hand mic's link (docs/spec/bt01-mic.md): its start-up check (its screen: ALL DATA CHECKING), then
// status, keys and PTT. Every frame either way rides in the module's serial tunnel (+ADATA in, AT+ADATA=01 out, the
// radio's payload ended by CR LF). The radio's frames end in a sum byte: the low 8 bits of the sum of the bytes before it.
//   mic  01 "D578UV COM MODE"     radio  03 01 00 00 04        (the mic is there)
//   mic  04 nn ii 00 00 00        radio  04 nn [ii] data... sum  (item nn, ii a part of item 0x26; length per item)
//   mic  64 "COM CHECK END"       radio  03 64 00 00 67        (the check is over: PTT and keys follow, +PTT=P/R)
//   mic  61                       radio  03 61 00 00 64        (a keep-alive)
//   mic  5A 00 00 00 01           radio  5A 00 00 00 00 00 FF 00 .. sum (16 bytes; status, every few seconds after
//                                 the check: a short ack puts the mic to sleep)
// Items 0x2C and 0x2D are the two channels the mic shows: 04 2C, the frequency in BCD (14 65 20 00 = 146.520 MHz),
// ... and the channel's name further in
// The items carry the radio's set-up for the mic's screen. Most are sent blank; the version (item 0x02), records 05
// and 06, the clock, the zones and the channels carry values (docs/spec/bt01-mic.md 3)
#ifndef BT01_LINK_H
#define BT01_LINK_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define BT01_HELLO		"\x01" "D578UV COM MODE"
#define BT01_CH_LONG		120u	// a channel record's long form (requested with flag 01): 04 nn, 117 bytes, sum
#define BT01_REPLY_MAX		172u	// the longest reply (item 0x26)
#define BT01_VERSION		"V209"
// The status reply's byte 5: FF lights both RX badges on the mic, 00 leaves both bands quiet
#define BT01_STATUS_5		0x00u
// Answer the mic's short 5A (its menu state) with the plain ack 03 5A 00 00 5D: a status frame instead is resent by
// the mic every second
#ifndef BT01_5A_ACK
#define BT01_5A_ACK		1
#endif

// Each item's reply length, sum byte included (docs/spec/bt01-mic.md 3)
static const uint8_t bt01_items[][2] = {
	{0x02, 33}, {0x05, 99}, {0x06, 99}, {0x07, 39}, {0x09, 163}, {0x0A, 131}, {0x0B, 131}, {0x0C, 36},
	{0x0D, 123}, {0x0E, 145}, {0x10, 64}, {0x11, 67}, {0x12, 35}, {0x13, 17}, {0x14, 35}, {0x15, 35},
	{0x16, 103}, {0x17, 103}, {0x18, 103}, {0x19, 103}, {0x1A, 103}, {0x1B, 68}, {0x1C, 119}, {0x1D, 18},
	{0x1E, 25}, {0x1F, 109}, {0x22, 147}, {0x23, 147}, {0x24, 35}, {0x26, 172}, {0x28, 35}, {0x29, 37},
	{0x2A, 37}, {0x2C, 73}, {0x2D, 73}, {0x30, 35}, {0x31, 35}, {0x32, 35}, {0x33, 35}, {0x34, 35},
	{0x35, 35}, {0x37, 103}, {0x38, 103}, {0x4A, 135}, {0x4D, 29}, {0x4E, 7}, {0x4F, 71}, {0x50, 5},
	{0x51, 12}, {0x52, 94}, {0x59, 59}, {0x5A, 17}, {0x5B, 4}, {0x5E, 34},
};
#define BT01_ITEM_DEFAULT	35u	// an item not in the table

// Records 05 and 06 (radio settings and timers, 96 bytes after 04 nn): the default values a radio sends on the wire
// (docs/spec/bt01-mic.md 3.2). All-zero timers kept the mic's call screen and TX light up long after a call
static const uint8_t bt01_rec05[96] = {
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x01, 0x01, 0x00, 0x02, 0x00, 0x01, 0x00,
	0x00, 0x05, 0x05, 0x05, 0x05, 0x00, 0x00, 0x0F, 0x0D, 0x00, 0x00, 0x01, 0x00, 0x04, 0x00, 0x01,
	0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x05, 0x01, 0x00, 0x00, 0x04,
	0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x01, 0x00, 0x00,
	0x00, 0x5A, 0x62, 0x02, 0x00, 0x6C, 0xDC, 0x02, 0x00, 0x85, 0xCF, 0x00, 0xC0, 0x80, 0x09, 0x01,
	0x00, 0x85, 0xCF, 0x00, 0xC0, 0x80, 0x09, 0x01, 0x00, 0x5A, 0x62, 0x02, 0x00, 0x6C, 0xDC, 0x02,
};
static const uint8_t bt01_rec06[96] = {
	0xE8, 0x03, 0x00, 0x00, 0xE8, 0x03, 0x00, 0x00, 0xE8, 0x03, 0x0A, 0x00, 0x0A, 0x00, 0x0A, 0x00,
	0x0A, 0x00, 0x0A, 0x00, 0xD0, 0x07, 0x00, 0x00, 0xD0, 0x07, 0x00, 0x00, 0xD0, 0x07, 0x0A, 0x00,
	0x0A, 0x00, 0x0A, 0x00, 0x0A, 0x00, 0x0A, 0x00, 0xB8, 0x0B, 0x00, 0x00, 0xB8, 0x0B, 0x00, 0x00,
	0xB8, 0x0B, 0x0A, 0x00, 0x0A, 0x00, 0x0A, 0x00, 0x0A, 0x00, 0x0A, 0x00, 0xFF, 0xFF, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x05, 0x03, 0x02, 0x00, 0x00, 0x00, 0x00, 0x01,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x0E, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
};
// Item 0x51, the clock (bytes 2 on, sum not included; 12 bytes in all), until the GPS gives the time (bt01_clock_fill).
// The mic asks it again after each call
static const uint8_t bt01_clock[] = {0x14, 0x39, 0x00, 0x00, 0xE7, 0x07, 0x06, 0x03, 0x00};

// Items 0x2C and 0x2D, the two channels the mic shows (bytes 2 on, sum not included): defaults, written over with the
// radio's own channels (bt01_ch_fill)
static const uint8_t bt01_ch_a[] = {
	0x14, 0x65, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x15, 0x15, 0x13, 0x00, 0x13, 0x00, 0x26, 0x05,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
	'N', 'a', 't', 'i', 'o', 'n', 'a', 'l', ' ', 'S', 'y', 'm', 'p', 'l', 'e', 'x',
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0D, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
static const uint8_t bt01_ch_b[] = {
	0x44, 0x60, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1C, 0x00, 0x15, 0x15, 0x13, 0x00, 0x13, 0x00, 0x26, 0x05,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
	'4', '4', '6', '.', '0', '0', '0', '0', ' ', 'S', 'i', 'm', 'p', 'l', 'e', 'x',
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0D, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static inline uint8_t bt01_item_len(uint8_t item)
{
	for (unsigned i = 0; i < sizeof(bt01_items) / sizeof(bt01_items[0]); i++) {
		if (bt01_items[i][0] == item) {
			return bt01_items[i][1];
		}
	}
	return BT01_ITEM_DEFAULT;
}

static inline uint16_t bt01_sum(uint8_t *out, uint16_t n)
{
	uint8_t s = 0;
	for (uint16_t i = 0; i < n; i++) {
		s = (uint8_t)(s + out[i]);
	}
	out[n] = s;
	return (uint16_t)(n + 1u);
}

// The radio's 16-byte status (5A) with byte 12 set or clear, every other byte zero (the mic's stored copy is all zero
// until the radio sends real status). Byte 12 changing to or from zero (4 excepted) makes the mic ask
// 04 2C|2D 01 00 00 00 for the main band's channel and redraw, power box included (docs/spec/bt01-mic.md 7). A set and
// a clear back to back: one recheck, the status as before
static inline uint16_t bt01_status_flip(uint8_t *out, bool set)
{
	memset(out, 0, 15u);
	out[0] = 0x5Au;
	out[12] = set ? 0x01u : 0x00u;
	return bt01_sum(out, 15u);
}

// A channel record's (items 2C, 2D) byte 8, as the mic reads it (bench 2026-12-08, one byte at a time): bits 2-3 the
// power box, 0 L, 2 H, 3 T (a red T, Turbo); bit 4 is the bandwidth (bt01_ch_fill). Level 1 (M) showed an empty box
// once: unconfirmed. level is the radio's index, 0-3 (1 W to 45 W).
// frame is the whole reply, n its length with the sum, which is redone
static inline void bt01_ch_power(uint8_t *frame, uint16_t n, uint8_t level)
{
	if (n < 2u + 9u + 1u) {
		return;
	}
	frame[2 + 8] = (uint8_t)((frame[2 + 8] & ~0x0Cu) | ((level & 3u) << 2));
	(void)bt01_sum(frame, (uint16_t)(n - 1u));
}

// A channel record (items 2C, 2D) filled with what the radio is on, over the default: bytes 0-3 the receive
// frequency in BCD, 10 Hz steps (44 60 00 00 = 446.00000 MHz), byte 8 bit 0 digital, bit 4 wide (25 kHz) and bits
// 2-3 the power (bt01_ch_power), bytes 35-50 the name, zero-ended (a zero byte 35 draws "Channel n" instead). The long
// form (BT01_CH_LONG) carries the channel number, 0-based, high byte first, at bytes 71-72 (frame 73-74; the mic shows
// it plus one). Bytes 4-7 (zero for a simplex channel) and the tones are left at the default: their format isn't
// known yet (docs/spec/bt01-mic.md 4)
static inline void bt01_ch_fill(uint8_t *frame, uint16_t n, uint32_t rx_hz, uint8_t level, bool wide, bool digital,
				const char *name, uint16_t ch_index, uint8_t pos)
{
	if (n < 2u + 52u + 1u) {
		return;
	}
	uint32_t v = rx_hz / 10u;
	for (int i = 3; i >= 0; i--) {
		frame[2 + i] = (uint8_t)((v % 10u) | ((v / 10u % 10u) << 4));
		v /= 100u;
	}
	frame[2 + 8] = (uint8_t)((frame[2 + 8] & ~0x13u) | (wide ? 0x10u : 0u) | (digital ? 0x01u : 0u));
	memset(frame + 2 + 35, 0, 17u);
	for (unsigned i = 0; i < 16u && name[i] != 0; i++) {
		frame[2 + 35 + i] = (uint8_t)name[i];
	}
	if (n >= 2u + 73u + 1u) {
		frame[72] = pos;	// the mic's own channel index: its up / down keys ask pos +- 1 (04 2C|2D 01 55 pos dir)
		frame[73] = (uint8_t)(ch_index >> 8);
		frame[74] = (uint8_t)ch_index;
	}
	bt01_ch_power(frame, n, level);	// the sum too
}

// A band's zone (items 29 band A, 2A band B, 37 bytes): bytes 0-31 the zone's name, zero-padded (a zero byte 0 draws
// "ZONE n" from record 05), byte 32 the zone's index and byte 33 the channel's position in it, both 0-based
static inline void bt01_zone_fill(uint8_t *frame, uint16_t n, const char *name, uint16_t zone, uint16_t pos)
{
	if (n != 37u) {
		return;
	}
	memset(frame + 2, 0, 34u);
	for (unsigned i = 0; i < 16u && name[i] != 0; i++) {
		frame[2 + i] = (uint8_t)name[i];
	}
	frame[2 + 32] = (uint8_t)zone;
	frame[2 + 33] = (uint8_t)pos;
	(void)bt01_sum(frame, (uint16_t)(n - 1u));
}

// Item 11 (67 bytes): data bytes 0-31 the zones there are, a bit each (zone n: byte n / 8, bit n % 8), bytes 32-63
// the hidden ones. The mic refuses its zone keys (an error tone, nothing sent) while it lists none
static inline void bt01_zone_list(uint8_t *frame, uint16_t n, uint16_t zones)
{
	if (n != 67u) {
		return;
	}
	memset(frame + 2, 0, 64u);
	for (uint16_t z = 0; z < zones && z < 256u; z++) {
		frame[2 + z / 8u] |= (uint8_t)(1u << (z % 8u));
	}
	(void)bt01_sum(frame, (uint16_t)(n - 1u));
}

// Item 09 (163 bytes): data bytes 63-65 the side keys' short press functions, 80-82 their long press, as the radio's
// own side key list numbers them (17 Main Ch Switch, 44 Zone Up, 45 Zone Down, 16 Monitor; 0 off). Byte 69 the mic's
// speaker level (0-4) and byte 70 its microphone level (0-16): at the end of the sync the mic sends its module
// AT+SPKGAIN / AT+MICGAIN from them, and level 0 is MICGAIN=0, a silent microphone (docs/spec/bt01-mic.md 3.3)
#define BT01_SIDE_SHORT		{17u, 44u, 45u}
#define BT01_SPK_LEVEL		2u
#define BT01_MIC_LEVEL		16u	// the mic's own level before the sync (MICGAIN=255)
static inline void bt01_side_keys(uint8_t *frame, uint16_t n)
{
	static const uint8_t fn[3] = BT01_SIDE_SHORT;
	if (n != 163u) {
		return;
	}
	memcpy(frame + 2 + 63, fn, sizeof fn);
	frame[2 + 69] = BT01_SPK_LEVEL;
	frame[2 + 70] = BT01_MIC_LEVEL;
	(void)bt01_sum(frame, (uint16_t)(n - 1u));
}

// Record 05 with the radio's modes and zones over the default: bytes 13 and 14 band A's and B's VFO mode
// (non-zero: "VFO A|B" in place of the channel), bytes 23 and 24 their zone index, 0-based (drawn as "ZONE n+1"
// without a name), byte 35 the main band (0 A, 1 B)
static inline void bt01_rec05_fill(uint8_t *frame, uint16_t n, bool vfo_a, bool vfo_b, uint16_t zone_a,
				   uint16_t zone_b, uint8_t main)
{
	if (n != sizeof(bt01_rec05) + 3u) {
		return;
	}
	frame[2 + 13] = vfo_a ? 0x01u : 0x00u;
	frame[2 + 14] = vfo_b ? 0x01u : 0x00u;
	frame[2 + 23] = (uint8_t)zone_a;
	frame[2 + 24] = (uint8_t)zone_b;
	frame[2 + 35] = main;
	(void)bt01_sum(frame, (uint16_t)(n - 1u));
}

// The request is the mic's hello
static inline bool bt01_hello(const uint8_t *req, uint16_t n)
{
	return n == sizeof(BT01_HELLO) - 1u && memcmp(req, BT01_HELLO, n) == 0;
}

// The radio's own frames around a transmission (docs/spec/bt01-mic.md 5): on PTT down 58 (first) then 5E, about
// every 500 ms while it lasts 5E and 58, on PTT up 5E (idle) then 58. 5E is the radio's state, 58 the call shown
#define BT01_STATE_LEN		18u
#define BT01_CALL_LEN		112u
#define BT01_TX_REPEAT_MS	500u

// 5E: transmitting (5E 02 60 01 02 01 00 0C ...) or idle (5E 00 60 00 00 00 00 0C ...), 18 bytes
static inline uint16_t bt01_state(uint8_t out[BT01_STATE_LEN], bool tx)
{
	memset(out, 0, BT01_STATE_LEN);
	out[0] = 0x5Eu;
	out[1] = tx ? 0x02u : 0x00u;
	out[2] = 0x60u;
	out[3] = tx ? 0x01u : 0x00u;
	out[4] = tx ? 0x02u : 0x00u;
	out[5] = tx ? 0x01u : 0x00u;
	out[7] = 0x0Cu;
	return bt01_sum(out, BT01_STATE_LEN - 1u);
}

// The clock record (04 51, 12 bytes: hour, minute, second, 00, year little-endian, month, day, 00, sum) from a GPS
// date (ddmmyy) and UTC (hhmmss), moved by tz_min minutes. The mic shows it as local time
static inline void bt01_clock_fill(uint8_t out[12], uint32_t date_ddmmyy, uint32_t utc_hms, int32_t tz_min)
{
	static const uint8_t mdays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	int32_t d = (int32_t)(date_ddmmyy / 10000u), mo = (int32_t)(date_ddmmyy / 100u % 100u);
	int32_t y = 2000 + (int32_t)(date_ddmmyy % 100u);
	int32_t mins = (int32_t)(utc_hms / 10000u) * 60 + (int32_t)(utc_hms / 100u % 100u) + tz_min;
	int32_t sec = (int32_t)(utc_hms % 100u);
	if (mo < 1 || mo > 12) {
		mo = 1;
	}
	while (mins < 0) {			// back a day
		mins += 1440;
		if (--d < 1) {
			if (--mo < 1) {
				mo = 12;
				y--;
			}
			d = mdays[mo - 1] + (mo == 2 && (y % 4) == 0);
		}
	}
	while (mins >= 1440) {			// on a day
		mins -= 1440;
		if (++d > mdays[mo - 1] + (mo == 2 && (y % 4) == 0)) {
			d = 1;
			if (++mo > 12) {
				mo = 1;
				y++;
			}
		}
	}
	memset(out, 0, 12);
	out[0] = 0x04u;
	out[1] = 0x51u;
	out[2] = (uint8_t)(mins / 60);
	out[3] = (uint8_t)(mins % 60);
	out[4] = (uint8_t)sec;
	out[6] = (uint8_t)(y & 0xFF);
	out[7] = (uint8_t)(y >> 8);
	out[8] = (uint8_t)mo;
	out[9] = (uint8_t)d;
	(void)bt01_sum(out, 11u);
}

// The GPS page (04 52, 94 bytes; docs/spec/bt01-mic.md 4): zero-padded ASCII fields the mic shows as they are.
// Latitude at frame byte 2 ("30.716093N", 15 bytes), longitude at 17 ("097.939455W", 15), speed at 32 ("V:12.4mph",
// 25), altitude at 57 ("H:970ft", 10), date at 67 ("yy-mm-dd", 10), time at 77 ("hh:mm:ss", 16), sum last. lat and lon
// in 1e-7 degree; speed_kmh 0xFFFF and alt_m INT32_MIN leave theirs blank; date 0 or utc_hms 0xFFFFFFFF leave the
// date and time blank. The date and time move by tz_min, as the clock's (bt01_clock_fill)
#define BT01_GPS_LEN		94u
static inline char *bt01_put_u(char *o, uint32_t v, uint8_t digits)
{
	char t[10];
	uint8_t n = 0;
	do {
		t[n++] = (char)('0' + v % 10u);
		v /= 10u;
	} while ((v != 0u || n < digits) && n < sizeof(t));
	while (n != 0u) {
		*o++ = t[--n];
	}
	return o;
}

static inline void bt01_put_deg(char *o, int32_t v, uint8_t deg_digits, char pos, char neg)
{
	uint32_t a = v < 0 ? (uint32_t)(-(int64_t)v) : (uint32_t)v;	// 1e-7 degree
	a = (a + 5u) / 10u;						// 1e-6
	o = bt01_put_u(o, a / 1000000u, deg_digits);
	*o++ = '.';
	o = bt01_put_u(o, a % 1000000u, 6u);
	*o = v < 0 ? neg : pos;
}

static inline void bt01_gps_fill(uint8_t out[BT01_GPS_LEN], int32_t lat, int32_t lon, uint16_t speed_kmh,
				 int32_t alt_m, uint32_t date_ddmmyy, uint32_t utc_hms, int32_t tz_min)
{
	memset(out, 0, BT01_GPS_LEN);
	out[0] = 0x04u;
	out[1] = 0x52u;
	bt01_put_deg((char *)out + 2, lat, 2u, 'N', 'S');
	bt01_put_deg((char *)out + 17, lon, 3u, 'E', 'W');
	if (speed_kmh != 0xFFFFu) {
		uint32_t t = ((uint32_t)speed_kmh * 6214u + 500u) / 1000u;	// tenths of a mph
		char *o = (char *)out + 32;
		*o++ = 'V';
		*o++ = ':';
		o = bt01_put_u(o, t / 10u, 1u);
		*o++ = '.';
		o = bt01_put_u(o, t % 10u, 1u);
		memcpy(o, "mph", 3);
	}
	if (alt_m != INT32_MIN) {
		int32_t ft = (int32_t)(((int64_t)alt_m * 3281 + (alt_m < 0 ? -500 : 500)) / 1000);
		char *o = (char *)out + 57;
		*o++ = 'H';
		*o++ = ':';
		if (ft < 0) {
			*o++ = '-';
			ft = -ft;
		}
		o = bt01_put_u(o, (uint32_t)(ft > 99999 ? 99999 : ft), 1u);
		memcpy(o, "ft", 2);
	}
	if (date_ddmmyy != 0u && utc_hms != 0xFFFFFFFFu) {
		uint8_t c[12];
		bt01_clock_fill(c, date_ddmmyy, utc_hms, tz_min);	// h m s 00 yearLE month day
		uint32_t y = (uint32_t)(c[6] | c[7] << 8) % 100u;
		char *o = (char *)out + 67;
		o = bt01_put_u(o, y, 2u);
		*o++ = '-';
		o = bt01_put_u(o, c[8], 2u);
		*o++ = '-';
		(void)bt01_put_u(o, c[9], 2u);
		o = (char *)out + 77;
		o = bt01_put_u(o, c[2], 2u);
		*o++ = ':';
		o = bt01_put_u(o, c[3], 2u);
		*o++ = ':';
		(void)bt01_put_u(o, c[4], 2u);
	}
	(void)bt01_sum(out, BT01_GPS_LEN - 1u);
}

// 5A from the radio: its receiver status, 16 bytes (5A 04 00 1A 40 00 FF 8B ... for a signal on A, this idle one when
// both bands are quiet; docs/spec/bt01-mic.md 5). The mic's lights follow it
#define BT01_RX_LEN		16u
static inline uint16_t bt01_rx_idle(uint8_t out[BT01_RX_LEN])
{
	memset(out, 0, BT01_RX_LEN);
	out[0] = 0x5Au;
	out[3] = 0x18u;
	out[4] = 0x40u;
	out[6] = 0xFFu;
	out[7] = 0x8Bu;
	return bt01_sum(out, BT01_RX_LEN - 1u);
}

// The status's byte 3 GPS bits (the mic's copy of it, its 0x2000C58C byte 2, the only thing its GPS Info goes by):
// without BT01_GPS_ON it says "GPS not turned on", without BT01_GPS_FIX "No GPS Position", with both it asks 04 52.
// Only the radio's 5A and its 04 5A reply set them, each the whole byte: a status without them shuts the page until
// the next one with them. Every status the radio sends carries its GPS state (bt01_status_gps), the 0x18 above too
#define BT01_GPS_ON		0x08u
#define BT01_GPS_FIX		0x10u
// Where a frame of n bytes carries the status byte 3: 3 in a 5A (16 bytes: the idle, the transmitting, the flip), 4
// in the 04 5A reply (17 bytes: 04 5A, then the status's bytes 1-14), 0 in any other
static inline uint16_t bt01_status_at(const uint8_t *f, uint16_t n)
{
	if (n == BT01_RX_LEN && f[0] == 0x5Au) {
		return 3u;
	}
	return n == 17u && f[0] == 0x04u && f[1] == 0x5Au ? 4u : 0u;
}

// The radio's GPS state (BT01_GPS_ON, BT01_GPS_FIX) into a status frame, its sum redone. Any other frame stays as it is
static inline void bt01_status_gps(uint8_t *f, uint16_t n, uint8_t gps)
{
	uint16_t at = bt01_status_at(f, n);
	if (at == 0u) {
		return;
	}
	f[at] = (uint8_t)((f[at] & ~(BT01_GPS_ON | BT01_GPS_FIX)) | (gps & (BT01_GPS_ON | BT01_GPS_FIX)));
	(void)bt01_sum(f, (uint16_t)(n - 1u));
}

// The same with byte 3 bit 0 set: the radio transmitting. The mic then switches its audio to transmit (its speaker
// off, its microphone on); without it the mic sends no voice on the cable
static inline uint16_t bt01_rx_tx(uint8_t out[BT01_RX_LEN])
{
	(void)bt01_rx_idle(out);
	out[3] |= 0x01u;
	return bt01_sum(out, BT01_RX_LEN - 1u);
}

// 58: the call (58 flags 01 80 00 00, the ID in 4 BCD bytes, the name from byte 10; 10 00 before the sum), 112
// bytes. first: the call's first frame (flags 81, then 01). The ID and name are blank here for now
static inline uint16_t bt01_call(uint8_t out[BT01_CALL_LEN], bool first)
{
	memset(out, 0, BT01_CALL_LEN);
	out[0] = 0x58u;
	out[1] = first ? 0x81u : 0x01u;
	out[2] = 0x01u;
	out[3] = 0x80u;
	out[BT01_CALL_LEN - 3u] = 0x10u;
	return bt01_sum(out, BT01_CALL_LEN - 1u);
}

// The radio's reply to one request (req: the payload's first bytes, n its full length), into out (BT01_REPLY_MAX
// bytes). Its length, 0 for none
static inline uint16_t bt01_reply(const uint8_t *req, uint16_t n, uint8_t out[BT01_REPLY_MAX])
{
	if (n == 0) {
		return 0;
	}
	if (req[0] == 0x04u && n == 6u) {
		uint8_t len = bt01_item_len(req[1]);
		if ((req[1] == 0x2Cu || req[1] == 0x2Du) && req[2] == 0x01u) {
			len = BT01_CH_LONG;	// the mic's re-request after a status flip: the long form, fields past ours zero
		}
		memset(out, 0, len);
		out[0] = 0x04u;
		out[1] = req[1];
		if (req[1] == 0x26u && n >= 3u && len > 3u) {
			out[2] = req[2];	// the part asked for
		} else if (req[1] == 0x02u) {
			memcpy(out + 2, BT01_VERSION, sizeof(BT01_VERSION) - 1u);
		} else if ((req[1] == 0x05u || req[1] == 0x06u) && len == sizeof(bt01_rec05) + 3u) {
			memcpy(out + 2, req[1] == 0x05u ? bt01_rec05 : bt01_rec06, sizeof(bt01_rec05));
		} else if (req[1] == 0x51u && len >= sizeof(bt01_clock) + 3u) {
			memcpy(out + 2, bt01_clock, sizeof(bt01_clock));
		} else if ((req[1] == 0x2Cu || req[1] == 0x2Du) && len >= sizeof(bt01_ch_a) + 3u) {
			memcpy(out + 2, req[1] == 0x2Cu ? bt01_ch_a : bt01_ch_b, sizeof(bt01_ch_a));
		}
		return bt01_sum(out, (uint16_t)(len - 1u));
	}
#if BT01_5A_ACK
	if (req[0] == 0x5Au && n == 5u) {	// the mic's menu state (5A screen root sub depth): acknowledged, as the
		out[0] = 0x03u;			// mic does the radio's 58 and 5E
		out[1] = 0x5Au;
		out[2] = 0;
		out[3] = 0;
		return bt01_sum(out, 4u);
	}
#endif
	if (req[0] == 0x5Au && n == 5u) {	// the mic's status (5A and four fields it sets): the radio's (16 bytes)
		memset(out, 0, 15u);
		out[0] = 0x5Au;
		memcpy(out + 1, req + 1, 4u);	// the mic's four fields back (unanswered, it resends each second)
		out[5] = BT01_STATUS_5;
		return bt01_sum(out, 15u);
	}
	// The rest are acknowledged 03 op status 00 sum, each only at its own length: a garbled frame gets no answer
	bool whole = (req[0] == 0x01u && n == 16u) ||	// hello
		     (req[0] != 0x03u && n == 23u) ||	// its commands, 23 bytes: 56 PTT, 08 a menu setting, 2F a VFO
							// frequency typed in ... (unanswered, the mic resends and freezes)
		     (req[0] == 0x57u && n >= 5u) ||	// 57 op a b c ...: a command (57 48, stop the scan, 145 bytes,
						// sent while the radio's 5A said scanning). Resent every 3 s, the mic
						// frozen, until 03 57 comes
		     (req[0] == 0x61u && n == 1u) ||	// keep-alive
		     (req[0] == 0x64u && n == 14u);	// check end
	if (!whole) {
		return 0;
	}
	out[0] = 0x03u;
	out[1] = req[0];
	out[2] = 0;		// PTT too: 03 56 00 00 59 for down and up alike
	out[3] = 0;
	return bt01_sum(out, 4u);
}

#endif
