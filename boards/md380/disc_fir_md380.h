// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The receive tap's filter (disc_md380.c): 64 taps for each of PC3 and PA2 at 24 kHz, oldest scan first, the two pins'
// taps in turn; flat within 0.5 dB from 40 Hz to 3.6 kHz over the board's audio filters. 4 counts a Hz, nominal
#define DISC_TAPS	64u
#define DISC_SHIFT	10
#define DISC_DELAY_US	1583u	// the antenna to the first sample, less that sample's own three scans

static const int16_t disc_fir[2u * DISC_TAPS] __attribute__((aligned(4))) = {
	-751, -14460, 1145, -3862, -187, 2528, 49, 6648, -812, 8675, -382, 7874,
	167, 5392, 849, 3302, 515, 1987, -424, 547, -1227, -1059, -847, -2247,
	462, -3144, 1492, -4138, 1002, -4862, -803, -4778, -2253, -3975, -1701, -2877,
	770, -1817, 3009, -1001, 2696, -226, -506, 885, -4145, 1946, -5019, 2055,
	-1829, 1406, 3323, 1195, 6687, 1616, 5746, 1707, 1420, 1342, -3005, 1235,
	-4473, 997, -2697, -372, 189, -2064, 1584, -2152, 778, -663, -974, 536,
	-1797, 719, -1093, 713, 281, 770, 960, 456, 510, 275, -424, 1165,
	-846, 2697, -451, 3514, 249, 3161, 559, 2206, 264, 1190, -189, 330,
	-363, -331, -75, -1039, 233, -1985, 374, -2987, 103, -4010, -46, -5353,
	-217, -6631, 97, -6757, 6, -5601, 380, -4282, -261, -3093, 529, -1056,
	-949, 2022, 1396, 5245, -1452, 9151, 720, 15542,
};
