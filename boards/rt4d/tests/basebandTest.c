// SPDX-License-Identifier: MIT
// Host test for the RT-4D baseband frame codec: build/parse round-trip, checksum rejection, end-byte rejection.
//   cc -DRT4D_HOST_TEST -I boards/rt4d tests/host/basebandTest.c boards/rt4d/baseband_rt4d.c -o /tmp/basebandTest
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "baseband_rt4d.h"

int main(void)
{
	uint8_t f[64];
	const uint8_t payload[5] = { 1, 0x1A, 0x95, 0x83, 0xEA };
	uint16_t n = rt4d_baseband_build(f, 0x06, 1, 1, payload, sizeof(payload));

	assert(n == 14u);
	assert(f[0] == RT4D_BB_START && f[n - 1] == RT4D_BB_END);
	assert(f[6] == 0 && f[7] == 5);

	uint8_t cmd, b2, b3;
	const uint8_t *p;
	uint16_t plen;
	assert(rt4d_baseband_parse(f, n, &cmd, &b2, &b3, &p, &plen));
	assert(cmd == 0x06 && b2 == 1 && b3 == 1 && plen == 5);
	assert(memcmp(p, payload, 5) == 0);

	// A corrupted checksum must be rejected.
	uint8_t bad[64];
	memcpy(bad, f, n);
	bad[4] ^= 0xFFu;
	assert(!rt4d_baseband_parse(bad, n, &cmd, &b2, &b3, &p, &plen));

	// A corrupted end byte must be rejected.
	memcpy(bad, f, n);
	bad[n - 1] = 0x11;
	assert(!rt4d_baseband_parse(bad, n, &cmd, &b2, &b3, &p, &plen));

	// The sum counts the checksum field as 0xFFFF; changing a payload byte changes it.
	// Summing the finished frame folds to zero: the stored field completes the sum.
	assert(rt4d_baseband_sum(f, n) == 0u);
	memcpy(bad, f, n);
	bad[9] ^= 0x01u;
	assert(rt4d_baseband_sum(bad, n) != 0u);

	// Zero-length payload: 9 bytes, still round-trips.
	n = rt4d_baseband_build(f, 0x25, 1, 1, NULL, 0);
	assert(n == 9u);
	assert(rt4d_baseband_parse(f, n, &cmd, &b2, &b3, &p, &plen));
	assert(cmd == 0x25 && plen == 0);

	puts("basebandTest: ok");
	return 0;
}
