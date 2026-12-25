// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The receive tap's filter (disc_md380.c): 64 taps for each of PC3 and PA2 at 24 kHz, oldest scan first, the two pins'
// taps in turn; flat within 0.7 dB from 20 Hz to 3 kHz over the board's audio filters. 4 counts a Hz, nominal
#define DISC_TAPS	64u
#define DISC_SHIFT	11
#define DISC_DELAY_US	1542u	// the antenna to the first sample, less that sample's own three scans

static const int16_t disc_fir[2u * DISC_TAPS] __attribute__((aligned(4))) = {
	-229, -16383, 19, -7955, -964, -1473, -22, 3282, 360, 6526, 790, 8472,
	305, 9326, -630, 9284, -1511, 8533, -1445, 7246, -337, 5582, 1202, 3687,
	1943, 1688, 1122, -301, -996, -2186, -3008, -3888, -3349, -5344, -1410, -6508,
	1777, -7349, 4081, -7851, 3645, -8010, 300, -7834, -4108, -7344, -6743, -6568,
	-5603, -5544, -912, -4315, 4889, -2930, 8585, -1440, 8169, 102, 4013, 1640,
	-1435, 3122, -5270, 4496, -5848, 5718, -3636, 6743, -576, 7537, 1281, 8070,
	1120, 8321, -422, 8277, -1884, 7933, -2192, 7294, -1236, 6373, 137, 5193,
	982, 3784, 823, 2186, 32, 444, -726, -1386, -857, -3245, -420, -5068,
	238, -6785, 556, -8324, 472, -9611, 53, -10571, -217, -11129, -311, -11214,
	-59, -10758, 54, -9696, 222, -7970, -52, -5531, 66, -2337, -377, 1644,
	515, 6433, -965, 12038, 2131, 18456, -1176, 25667,
};
