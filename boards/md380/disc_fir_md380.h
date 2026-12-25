// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The receive tap's filter (disc_md380.c): 64 taps for each of PC3 and PA2 at 24 kHz, oldest scan first, the two pins'
// taps in turn; flat within 0.5 dB from 20 Hz to 3.2 kHz over the board's audio filters. 4 counts a Hz, nominal
#define DISC_TAPS	64u
#define DISC_SHIFT	10
#define DISC_DELAY_US	1458u	// the antenna to the first sample, less that sample's own three scans

static const int16_t disc_fir[2u * DISC_TAPS] __attribute__((aligned(4))) = {
	-861, -8716, 899, -4466, -186, -1135, 266, 1367, -368, 3132, -395, 4254,
	-367, 4824, 118, 4930, 404, 4660, 355, 4096, -213, 3313, -763, 2384,
	-859, 1373, -229, 338, 641, -670, 1043, -1609, 447, -2442, -809, -3142,
	-1791, -3686, -1545, -4062, -35, -4263, 1749, -4288, 2358, -4142, 1068, -3835,
	-1488, -3383, -3562, -2805, -3542, -2123, -1111, -1362, 2380, -550, 4808, 287,
	4684, 1120, 2173, 1920, -1102, 2662, -3202, 3319, -3178, 3869, -1554, 4293,
	237, 4573, 965, 4697, 412, 4656, -678, 4447, -1315, 4070, -1055, 3532,
	-216, 2842, 479, 2018, 559, 1081, 89, 55, -436, -1028, -597, -2133,
	-310, -3221, 106, -4250, 334, -5172, 218, -5939, -38, -6498, -238, -6798,
	-183, -6783, -41, -6398, 136, -5588, 79, -4297, 57, -2473, -177, -63,
	81, 2982, -373, 6708, 647, 11160, -287, 16376,
};
