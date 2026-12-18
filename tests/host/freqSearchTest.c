// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The frequency search engine (core/radio/freq_search.c, docs/spec/radio-features.md 2.3): the count, check and tone
// steps, the CTCSS rounding and the DCS decoding. The DCS words are readings from a radio's tone readout while another
// radio sent D023N (hardware-dm32.md 8.4)
#include <stdio.h>
#include "radio/freq_search.h"
#include "radio/tones.h"
#include "rf/subaudio/subaudio.h"

// Readings from a radio (radio-features.md 2.3, the first board measured) while another radio sent each standard DCS
// code: the code, then the readout's high and low 12 bits (0x69, 0x6A) at one read, in whatever rotation it was.
// 0x68 (CTCSS) never read a tone between 60 and 260 Hz during them
static const uint16_t dcs_reads[][3] = {
	{ 0023, 0x027, 0xD8E }, { 0025, 0x75B, 0xC0A }, { 0026, 0x5D8, 0x16C }, { 0031, 0x7E0, 0x668 }, { 0032, 0x035, 0x7D6 },
	{ 0036, 0x7D0, 0x3C2 }, { 0043, 0xB68, 0x23B }, { 0047, 0x7EC, 0x138 }, { 0051, 0x29F, 0x950 }, { 0053, 0x82B, 0x6AB },
	{ 0054, 0x82C, 0xDE9 }, { 0065, 0xDD1, 0x835 }, { 0071, 0x839, 0xCF3 }, { 0072, 0x83A, 0xD27 }, { 0073, 0xB5C, 0xD07 },
	{ 0074, 0x478, 0x3CE }, { 0114, 0xA13, 0x1AF }, { 0115, 0x4DE, 0x570 }, { 0116, 0xF83, 0x09D }, { 0122, 0xAED, 0x429 },
	{ 0125, 0xDC2, 0xA87 }, { 0131, 0x2F4, 0xE16 }, { 0132, 0xB4C, 0xE61 }, { 0134, 0x6C2, 0xE2E }, { 0143, 0xBD4, 0x31B },
	{ 0145, 0x5D0, 0xCAA }, { 0152, 0xEC8, 0x6A3 }, { 0155, 0x4D8, 0x6D8 }, { 0156, 0x4F0, 0xDD2 }, { 0162, 0x872, 0xD79 },
	{ 0165, 0xAC7, 0x61D }, { 0172, 0x17E, 0x1E8 }, { 0174, 0x18B, 0x87C }, { 0205, 0xEE9, 0x885 }, { 0212, 0x88A, 0xB57 },
	{ 0223, 0x449, 0xE8E }, { 0225, 0x512, 0xBD6 }, { 0226, 0x896, 0xF61 }, { 0243, 0xB8A, 0x38B }, { 0244, 0x290, 0xFD4 },
	{ 0245, 0x1F1, 0x4B6 }, { 0246, 0xAB2, 0xC53 }, { 0251, 0xA9C, 0x4F1 }, { 0252, 0x362, 0xAB6 }, { 0255, 0xB22, 0xB5B },
	{ 0261, 0x162, 0x5DE }, { 0263, 0xE88, 0xB3B }, { 0265, 0x791, 0x6B0 }, { 0266, 0x8B6, 0x9AD }, { 0271, 0x7CA, 0x45C },
	{ 0274, 0x79A, 0xAA2 }, { 0306, 0x8C6, 0x19F }, { 0311, 0x2E3, 0x632 }, { 0315, 0x337, 0x634 }, { 0325, 0x8D5, 0x32D },
	{ 0331, 0x8D9, 0x47D }, { 0332, 0xA5A, 0x91B }, { 0343, 0x38D, 0x4BC }, { 0346, 0xEA6, 0x399 }, { 0351, 0xB8E, 0x91D },
	{ 0356, 0xDD5, 0x2A3 }, { 0364, 0x63D, 0x342 }, { 0365, 0x47A, 0xAF0 }, { 0371, 0xC47, 0xC95 }, { 0411, 0xB48, 0x4F7 },
	{ 0412, 0x921, 0x5E7 }, { 0413, 0x0B7, 0xD32 }, { 0423, 0x139, 0x732 }, { 0431, 0x591, 0x9D8 }, { 0432, 0x7C8, 0xD62 },
	{ 0445, 0xC49, 0x2FB }, { 0446, 0xA52, 0x4DD }, { 0452, 0x9F5, 0x255 }, { 0454, 0x5D2, 0x594 }, { 0455, 0x5B9, 0x2D2 },
	{ 0462, 0x552, 0x64E }, { 0464, 0x13F, 0x49A }, { 0465, 0x5C9, 0xAE0 }, { 0466, 0x64D, 0xB70 }, { 0503, 0xA50, 0xDE3 },
	{ 0506, 0xF89, 0x465 }, { 0516, 0x06E, 0x53A }, { 0523, 0x9A7, 0x595 }, { 0526, 0x956, 0x697 }, { 0532, 0xCAD, 0x0E3 },
	{ 0546, 0xA59, 0x8CF }, { 0565, 0x975, 0x18F }, { 0606, 0xC35, 0xD99 }, { 0612, 0x662, 0xB38 }, { 0624, 0xACC, 0xA0F },
	{ 0627, 0x970, 0x3F3 }, { 0631, 0x513, 0x33C }, { 0632, 0xC29, 0x9AF }, { 0654, 0x735, 0x930 }, { 0662, 0x364, 0x91E },
	{ 0664, 0x4E6, 0xD1C }, { 0703, 0x70D, 0x15C }, { 0712, 0x9CA, 0x17B }, { 0723, 0x373, 0x13A }, { 0731, 0x764, 0xF24 },
	{ 0732, 0xA76, 0x887 }, { 0734, 0x06D, 0x4EE }, { 0743, 0xCA6, 0xCF1 }, { 0754, 0x20F, 0x9EC },
};
// ... and while it sent each CTCSS tone (Hz x 10) the readout locked on: 0x68 words, up to eight
static const struct { uint16_t tone; uint8_t n; uint16_t w[8]; } ctcss_reads[] = {
	{ 670, 8, { 1383, 1383, 1383, 1383, 1386, 1381, 1384, 1383 } },
	{ 693, 8, { 1427, 1432, 1432, 1430, 1430, 1430, 1432, 1428 } },
	{ 719, 8, { 1483, 1483, 1482, 1483, 1483, 1489, 1490, 1485 } },
	{ 744, 8, { 1541, 1536, 1538, 1535, 1536, 1534, 1534, 1534 } },
	{ 770, 8, { 1589, 1588, 1589, 1591, 1590, 1588, 1586, 1588 } },
	{ 797, 8, { 1646, 1644, 1645, 1643, 1642, 1650, 1645, 1644 } },
	{ 825, 8, { 1703, 1702, 1702, 1703, 1702, 1703, 1701, 1711 } },
	{ 854, 8, { 1762, 1762, 1762, 1762, 1762, 1762, 1766, 1765 } },
	{ 885, 8, { 1826, 1825, 1825, 1829, 1827, 1824, 1825, 1827 } },
	{ 915, 8, { 1888, 1888, 1891, 1888, 1888, 1888, 1888, 1888 } },
	{ 948, 8, { 1957, 1954, 1958, 1957, 1967, 1956, 1955, 1962 } },
	{ 974, 8, { 2010, 2012, 2010, 2007, 2013, 2007, 2010, 2011 } },
	{ 1000, 8, { 2067, 2062, 2064, 2062, 2061, 2063, 2061, 2058 } },
	{ 1035, 8, { 2136, 2138, 2133, 2136, 2135, 2142, 2136, 2135 } },
	{ 1072, 8, { 2213, 2212, 2213, 2213, 2213, 2213, 2216, 2213 } },
	{ 1109, 8, { 2289, 2289, 2289, 2289, 2285, 2291, 2289, 2285 } },
	{ 1148, 8, { 2366, 2372, 2369, 2371, 2369, 2370, 2371, 2369 } },
	{ 1188, 8, { 2452, 2452, 2451, 2452, 2452, 2456, 2452, 2455 } },
	{ 1200, 8, { 2477, 2477, 2477, 2480, 2477, 2469, 2480, 2477 } },
	{ 1230, 8, { 2535, 2538, 2539, 2539, 2539, 2538, 2538, 2539 } },
	{ 1273, 8, { 2628, 2627, 2628, 2631, 2635, 2628, 2627, 2635 } },
	{ 1318, 8, { 2720, 2718, 2721, 2717, 2721, 2721, 2721, 2725 } },
	{ 1365, 8, { 2816, 2818, 2818, 2816, 2818, 2818, 2816, 2822 } },
	{ 1413, 8, { 2937, 2908, 2933, 2912, 2924, 2932, 2915, 2908 } },
	{ 1462, 8, { 3013, 3024, 3019, 3026, 3032, 3030, 2998, 3030 } },
	{ 1500, 8, { 3096, 3097, 3095, 3108, 3114, 3109, 3109, 3080 } },
	{ 1514, 8, { 3125, 3125, 3126, 3126, 3121, 3137, 3123, 3134 } },
	{ 1567, 6, { 3242, 3247, 3229, 3234, 3236, 3230 } },
	{ 1598, 8, { 3298, 3300, 3298, 3307, 3300, 3292, 3300, 3297 } },
	{ 1622, 5, { 3348, 3339, 3348, 3341, 3339 } },
	{ 1655, 5, { 3416, 3405, 3416, 3416, 3412 } },
	{ 1679, 4, { 3466, 3467, 3474, 3464 } },
	{ 1713, 3, { 3537, 3551, 3533 } },
	{ 1738, 8, { 3587, 3587, 3587, 3596, 3569, 3589, 3589, 3537 } },
	{ 1773, 8, { 3659, 3657, 3640, 3659, 3659, 3663, 3679, 3661 } },
	{ 1799, 4, { 3715, 3738, 3715, 3715 } },
	{ 1835, 8, { 3816, 3788, 3759, 3786, 3786, 3788, 3790, 3788 } },
	{ 1899, 5, { 3921, 3923, 3881, 3921, 2615 } },
	{ 1928, 6, { 3979, 3930, 3983, 3983, 3979, 3930 } },
	{ 1995, 6, { 4122, 4122, 4118, 4120, 4120, 4116 } },
	{ 2035, 6, { 4202, 4202, 4204, 4204, 4200, 4204 } },
};

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static bool ctcss(freq_search_t *fs, uint16_t hz_x10, uint32_t now)
{
	fs_tone_read_t r = { hz_x10, false, 0 };
	return freq_search_tone(fs, &r, now);
}

static bool dcs(freq_search_t *fs, uint16_t ctcss_x10, uint32_t bits, uint32_t now)
{
	fs_tone_read_t r = { ctcss_x10, true, bits };
	return freq_search_tone(fs, &r, now);
}

static bool nothing(freq_search_t *fs, uint32_t now)
{
	fs_tone_read_t r = { 0, false, 0 };
	return freq_search_tone(fs, &r, now);
}

static bool is_tone(subtone_t t, uint8_t type, uint16_t value)
{
	return t.type == type && t.value == value;
}

// Every code's word, against the driver's
static void test_words(void)
{
	for (uint16_t code = 0; code < 512; code++) {
		uint32_t w = subaudio_dcs_word(code);
		subtone_t t;
		CHECK(freq_search_dcs(w, &t));
		// rotated, the same word still decodes
		uint32_t rot = ((w << 7) | (w >> 16)) & 0x7FFFFFu;
		subtone_t r;
		CHECK(freq_search_dcs(rot, &r));
		CHECK(r.type == t.type && r.value == t.value);
	}
}

// The radio's readings of D023N: 0x69 bits 11:0 high, 0x6A bits 11:0 low, a new rotation each time
static void test_dcs_readings(void)
{
	static const uint16_t rd[][2] = {
		{ 0x004F, 0x0B1C }, { 0x0813, 0x0EC7 }, { 0x0381, 0x03EC }, { 0x08E0, 0x04FB }, { 0x0D8E, 0x004F },
		{ 0x0F63, 0x0813 }, { 0x09F6, 0x0381 }, { 0x027D, 0x08E0 }, { 0x009F, 0x0638 },
	};
	for (unsigned i = 0; i < sizeof rd / sizeof rd[0]; i++) {
		subtone_t t;
		uint32_t bits = ((uint32_t)(rd[i][0] & 0xFFFu) << 12) | (rd[i][1] & 0xFFFu);
		CHECK(freq_search_dcs(bits, &t));
		CHECK(is_tone(t, TONE_DCS, 0023));	// not 047I, 340N, 375I, 707I or 766N, the same bits on air
	}
	// Inverted: the complement of D023N's word is D047N's, rotated (the two can't be told apart on air); the
	// standard normal code wins
	subtone_t t;
	CHECK(freq_search_dcs(~subaudio_dcs_word(0023) & 0x7FFFFFu, &t));
	CHECK(is_tone(t, TONE_DCS, 0047));
	// Every standard inverted code is another standard code's normal word on air (D754I is D116N, D025I D244N), so
	// the normal one always comes back
	CHECK(freq_search_dcs(~subaudio_dcs_word(0754) & 0x7FFFFFu, &t));
	CHECK(is_tone(t, TONE_DCS, 0116));
	CHECK(freq_search_dcs(~subaudio_dcs_word(0025) & 0x7FFFFFu, &t));
	CHECK(is_tone(t, TONE_DCS, 0244));
	// Noise: bits with no marker anywhere decode to nothing
	CHECK(!freq_search_dcs(0x000000u, &t));
}

static void test_ctcss(void)
{
	CHECK(is_tone(freq_search_ctcss(1000), TONE_CTCSS, 1000));
	CHECK(is_tone(freq_search_ctcss(998), TONE_CTCSS, 1000));	// 99.8 Hz read: 100.0
	CHECK(is_tone(freq_search_ctcss(1002), TONE_CTCSS, 1000));
	CHECK(is_tone(freq_search_ctcss(670), TONE_CTCSS, 670));
	CHECK(is_tone(freq_search_ctcss(2541), TONE_CTCSS, 2541));
	CHECK(is_tone(freq_search_ctcss(1200), TONE_CTCSS, 1200));	// 1.0 % from 118.8: kept as read
	CHECK(is_tone(freq_search_ctcss(1499), TONE_CTCSS, 1499));	// 150.0 sent, 149.9 read: 0.9 % from 151.4, kept
}

// The check at the count with rssi there, its fractions (half, a third) heard weak or out of band, then back on the
// count: the result of that last call
static fs_act_t checked(freq_search_t *fs, int16_t rssi, uint32_t *t)
{
	fs_act_t a = freq_search_checked(fs, rssi, *t += FS_SETTLE_MS);
	while (a == FS_ACT_TUNE) {
		a = freq_search_checked(fs, fs->hz == fs->count_hz ? rssi : -110, *t += FS_SETTLE_MS);
	}
	return a;
}

static void test_flow(void)
{
	freq_search_t fs;
	uint32_t t = 1000;
	freq_search_start(&fs, t);
	CHECK(fs.state == FS_COUNT);
	// Nothing on air: counts that differ keep counting
	CHECK(freq_search_counted(&fs, 423642720u, true, t += 240) == FS_ACT_COUNT);
	CHECK(freq_search_counted(&fs, 431118300u, true, t += 240) == FS_ACT_COUNT);
	// Two that agree, but out of band: count again
	CHECK(freq_search_counted(&fs, 300000000u, false, t += 240) == FS_ACT_COUNT);
	CHECK(freq_search_counted(&fs, 300000100u, false, t += 240) == FS_ACT_COUNT);
	// Two that agree in band: tune there, rounded to 100 Hz
	CHECK(freq_search_counted(&fs, 446099840u, true, t += 240) == FS_ACT_COUNT);
	CHECK(freq_search_counted(&fs, 446099850u, true, t += 240) == FS_ACT_TUNE);
	CHECK(fs.state == FS_CHECK && fs.hz == 446099800u);
	// Weak there: it was not a carrier, back to counting (and the next two must agree again)
	CHECK(freq_search_checked(&fs, -110, t += FS_SETTLE_MS) == FS_ACT_COUNT);
	CHECK(fs.state == FS_COUNT && fs.checks == 1);
	CHECK(freq_search_counted(&fs, 446099840u, true, t += 240) == FS_ACT_COUNT);
	CHECK(freq_search_counted(&fs, 446099860u, true, t += 240) == FS_ACT_TUNE);
	// Strong: read the tone
	CHECK(checked(&fs, -3, &t) == FS_ACT_NONE);
	CHECK(fs.state == FS_TONE && fs.rssi == -3);
	static const uint16_t reads[] = { 1000, 1002, 1000, 1001, 998, 1000, 1002, 1000 };
	bool done = false;
	for (unsigned i = 0; i < sizeof reads / sizeof reads[0] && !done; i++) {
		done = ctcss(&fs, reads[i], t += 100);
	}
	CHECK(!done);
	CHECK(nothing(&fs, t += FS_TONE_MS));	// time is up
	CHECK(fs.state == FS_FOUND && is_tone(fs.tone, TONE_CTCSS, 1000));

	// DCS: two readings of the same code decide it
	freq_search_start(&fs, t);
	freq_search_counted(&fs, 446100000u, true, t += 240);
	freq_search_counted(&fs, 446100010u, true, t += 240);
	checked(&fs, -20, &t);
	dcs(&fs, 0, (0x0F63u << 12) | 0x0813u, t += 100);
	dcs(&fs, 0, (0x0381u << 12) | 0x03ECu, t += 100);
	CHECK(nothing(&fs, t += FS_TONE_MS));
	CHECK(is_tone(fs.tone, TONE_DCS, 0023));

	// No tone: a plain carrier
	freq_search_start(&fs, t);
	freq_search_counted(&fs, 146550000u, true, t += 240);
	freq_search_counted(&fs, 146550200u, true, t += 240);
	checked(&fs, -40, &t);
	CHECK(!nothing(&fs, t += FS_TONE_MS));	// no tone read: the high tones are tried
	CHECK(fs.state == FS_PROBE && is_tone(freq_search_probe_tone(&fs), TONE_CTCSS, 1862));
	unsigned tried = 1;
	while (fs.state == FS_PROBE) {
		CHECK(freq_search_probed(&fs, false, true, t += FS_PROBE_MS / 2) == FS_ACT_NONE);	// half a dwell: wait
		if (freq_search_probed(&fs, false, true, t += FS_PROBE_MS / 2) == FS_ACT_TONE)
			tried++;
	}
	CHECK(tried == 15);	// 186.2 ... 254.1
	CHECK(fs.state == FS_FOUND && fs.hz == 146550100u && fs.tone.type == TONE_NONE);

	// A high tone the readout missed: the tone squelch hears 254.1 on the last try. A tone_ok right after the tone is
	// set doesn't count (the squelch's state from before)
	freq_search_start(&fs, t);
	freq_search_counted(&fs, 446099800u, true, t += 240);
	freq_search_counted(&fs, 446099810u, true, t += 240);
	checked(&fs, -3, &t);
	nothing(&fs, t += FS_TONE_MS);
	CHECK(freq_search_probed(&fs, true, true, t += 50) == FS_ACT_NONE && fs.state == FS_PROBE);	// too soon: ignored
	while (fs.state == FS_PROBE && freq_search_probe_tone(&fs).value != 2541)
		freq_search_probed(&fs, false, true, t += FS_PROBE_MS);
	CHECK(fs.state == FS_PROBE);
	freq_search_probed(&fs, false, true, t += FS_PROBE_SETTLE_MS);
	CHECK(freq_search_probed(&fs, true, true, t += 100) == FS_ACT_NONE);
	CHECK(fs.state == FS_FOUND && is_tone(fs.tone, TONE_CTCSS, 2541));

	// A short gap in the key-up holds the tone being tried: 186.2 isn't skipped while the carrier is away
	freq_search_start(&fs, t);
	freq_search_counted(&fs, 446099800u, true, t += 240);
	freq_search_counted(&fs, 446099810u, true, t += 240);
	checked(&fs, -3, &t);
	nothing(&fs, t += FS_TONE_MS);
	CHECK(fs.state == FS_PROBE && freq_search_probe_tone(&fs).value == 1862);
	for (unsigned i = 0; i < 9; i++)
		CHECK(freq_search_probed(&fs, false, false, t += 100) == FS_ACT_NONE);	// 0.9 s without carrier
	CHECK(fs.state == FS_PROBE && freq_search_probe_tone(&fs).value == 1862);
	freq_search_probed(&fs, false, true, t += FS_PROBE_SETTLE_MS);
	CHECK(freq_search_probed(&fs, true, true, t += 100) == FS_ACT_NONE);
	CHECK(fs.state == FS_FOUND && is_tone(fs.tone, TONE_CTCSS, 1862));

	// The other radio let go for good: no tone, not "Tone searching" forever (#1418). A gap that came back first
	// doesn't count toward it
	freq_search_start(&fs, t);
	freq_search_counted(&fs, 446099800u, true, t += 240);
	freq_search_counted(&fs, 446099810u, true, t += 240);
	checked(&fs, -3, &t);
	nothing(&fs, t += FS_TONE_MS);
	CHECK(fs.state == FS_PROBE);
	freq_search_probed(&fs, false, false, t += 100);
	freq_search_probed(&fs, false, true, t += FS_PROBE_GAP_MS);	// back
	freq_search_probed(&fs, false, false, t += 100);
	CHECK(freq_search_probed(&fs, false, false, t += FS_PROBE_GAP_MS - 1u) == FS_ACT_NONE && fs.state == FS_PROBE);
	CHECK(freq_search_probed(&fs, false, false, t += 1) == FS_ACT_NONE);
	CHECK(fs.state == FS_FOUND && fs.tone.type == TONE_NONE);

	// D332N: the CTCSS readout locks on 46.7 Hz from the DCS signal itself (seen on a radio); the DCS word wins, and
	// 46.7 Hz, outside CTCSS, is never a tone
	freq_search_start(&fs, t);
	freq_search_counted(&fs, 446099800u, true, t += 240);
	freq_search_counted(&fs, 446099810u, true, t += 240);
	checked(&fs, -3, &t);
	uint32_t w = subaudio_dcs_word(0332);
	for (unsigned i = 0; i < 6; i++) {
		uint32_t rot = i == 0 ? w : ((w << (i * 4u)) | (w >> (23u - i * 4u))) & 0x7FFFFFu;
		dcs(&fs, 467, i == 0 ? rot : rot | 0x800000u, t += 100);	// bit 23 as the readout gives it
	}
	CHECK(nothing(&fs, t += FS_TONE_MS));
	CHECK(fs.state == FS_FOUND && is_tone(fs.tone, TONE_DCS, 0332));
	// Only the false CTCSS lock: no tone
	freq_search_start(&fs, t);
	freq_search_counted(&fs, 446099800u, true, t += 240);
	freq_search_counted(&fs, 446099810u, true, t += 240);
	checked(&fs, -3, &t);
	for (unsigned i = 0; i < 6; i++)
		ctcss(&fs, 467, t += 100);
	CHECK(!nothing(&fs, t += FS_TONE_MS));
	CHECK(fs.state == FS_PROBE);	// no tone read: on to the high tones, not 46.7
	// CTCSS 100.0 while the DCS readout shows the pattern it gives on a CTCSS carrier (0xAAAAAA: no word): CTCSS
	freq_search_start(&fs, t);
	freq_search_counted(&fs, 446099800u, true, t += 240);
	freq_search_counted(&fs, 446099810u, true, t += 240);
	checked(&fs, -3, &t);
	for (unsigned i = 0; i < 6; i++)
		dcs(&fs, 1000, 0xAAAAAAu, t += 100);
	CHECK(nothing(&fs, t += FS_TONE_MS));
	CHECK(is_tone(fs.tone, TONE_CTCSS, 1000));

	freq_search_stop(&fs);
	CHECK(fs.state == FS_OFF);
}

// Whether two tones send the same bits on air (a DCS code and its twins)
static bool same_bits(subtone_t a, uint16_t code)
{
	uint32_t w = subaudio_dcs_word(code), x = subaudio_dcs_word(a.value);
	if (a.type == TONE_DCS_INV)
		x = ~x & 0x7FFFFFu;
	for (unsigned r = 0; r < 23; r++) {
		if ((r == 0 ? x : ((x << r) | (x >> (23u - r))) & 0x7FFFFFu) == w)
			return true;
	}
	return false;
}

// The readings from the radio: every standard DCS code decodes to itself or a twin; every CTCSS tone the readout locked
// on comes out as sent (150.0, not standard, within 0.6 Hz: the readout wanders that much there)
static void test_radio_readings(void)
{
	for (unsigned i = 0; i < sizeof dcs_reads / sizeof dcs_reads[0]; i++) {
		subtone_t t;
		uint32_t bits = ((uint32_t)dcs_reads[i][1] << 12) | dcs_reads[i][2];
		CHECK(freq_search_dcs(bits, &t) && same_bits(t, dcs_reads[i][0]));	// the code, or a twin: the same bits
	}
	for (unsigned i = 0; i < sizeof ctcss_reads / sizeof ctcss_reads[0]; i++) {
		freq_search_t fs;
		uint32_t t = 1000;
		freq_search_start(&fs, t);
		freq_search_counted(&fs, 446099800u, true, t += 240);
		freq_search_counted(&fs, 446099810u, true, t += 240);
		checked(&fs, -3, &t);
		for (unsigned k = 0; k < ctcss_reads[i].n; k++) {
			// the driver's conversion: Hz x 10 = word / 2.064888
			uint16_t hz = (uint16_t)(((uint64_t)ctcss_reads[i].w[k] * 125000u + 129055u) / 258111u);
			ctcss(&fs, hz, t += 100);
		}
		nothing(&fs, t += FS_TONE_MS);
		uint16_t want = ctcss_reads[i].tone;
		bool ok = fs.tone.type == TONE_CTCSS &&
			(fs.tone.value == want || (want == 1500 && fs.tone.value >= 1494 && fs.tone.value <= 1506));
		if (!ok)
			printf("ctcss %u read as %u\n", want, fs.tone.value);
		CHECK(ok);
	}
}

// A VHF radio counted through the UHF input (on the radio: a UV-5R class radio on 151.82 MHz counted as 455.46, its
// 3rd harmonic): a third of the count is far stronger, and the result moves there; a weaker fraction is ignored
static void test_harmonic(void)
{
	freq_search_t fs;
	uint32_t t = 1000;
	freq_search_start(&fs, t);
	freq_search_counted(&fs, 455459900u, true, t += 240);
	CHECK(freq_search_counted(&fs, 455460000u, true, t += 240) == FS_ACT_TUNE);
	CHECK(freq_search_checked(&fs, -45, t += FS_SETTLE_MS) == FS_ACT_TUNE && fs.hz == 227730000u);	// half
	CHECK(freq_search_checked(&fs, -60, t += FS_SETTLE_MS) == FS_ACT_TUNE && fs.hz == 151820000u);	// a third
	CHECK(freq_search_checked(&fs, 19, t += FS_SETTLE_MS) == FS_ACT_TUNE && fs.hz == 151820000u);	// back on it
	CHECK(freq_search_checked(&fs, 19, t += FS_SETTLE_MS) == FS_ACT_NONE);
	CHECK(fs.state == FS_TONE && fs.hz == 151820000u && fs.rssi == 19);

	// The count is the carrier: its fractions weaker, or not much stronger, or out of band
	freq_search_start(&fs, t);
	freq_search_counted(&fs, 446100000u, true, t += 240);
	freq_search_counted(&fs, 446100000u, true, t += 240);
	CHECK(freq_search_checked(&fs, -20, t += FS_SETTLE_MS) == FS_ACT_TUNE && fs.hz == 223050000u);
	CHECK(freq_search_checked(&fs, -12, t += FS_SETTLE_MS) == FS_ACT_TUNE);	// 8 dB: not enough
	CHECK(freq_search_checked(&fs, INT16_MIN, t += FS_SETTLE_MS) == FS_ACT_TUNE && fs.hz == 446100000u);
	CHECK(freq_search_checked(&fs, -20, t += FS_SETTLE_MS) == FS_ACT_NONE && fs.hz == 446100000u);
}

// Counts that never agree (a radio in another band, counted through this band's input): after FS_BAND_COUNTS, BAND,
// and the pairing starts again. An agreeing pair resets the misses
static void test_band(void)
{
	freq_search_t fs;
	uint32_t t = 1000;
	freq_search_start(&fs, t);
	for (unsigned i = 1; i < FS_BAND_COUNTS; i++)
		CHECK(freq_search_counted(&fs, 400000000u + i * 7700000u, true, t += 240) == FS_ACT_COUNT);
	CHECK(freq_search_counted(&fs, 500000000u, true, t += 240) == FS_ACT_BAND && fs.state == FS_COUNT);
	CHECK(freq_search_counted(&fs, 146520000u, true, t += 240) == FS_ACT_COUNT);	// the first count in the new band
	CHECK(freq_search_counted(&fs, 146520010u, true, t += 240) == FS_ACT_TUNE && fs.hz == 146520000u);
	CHECK(fs.misses == 0);
}

int main(void)
{
	test_words();
	test_dcs_readings();
	test_ctcss();
	test_flow();
	test_harmonic();
	test_band();
	test_radio_readings();
	printf("freqSearchTest: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
