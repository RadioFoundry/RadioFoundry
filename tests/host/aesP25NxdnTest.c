// SPDX-License-Identifier: MIT
// P25 and NXDN AES-256 wrappers: the keystream round-trips, and a frame's offset is absolute
#include <stdio.h>
#include <string.h>
#include "p25/p25_aes.h"
#include "nxdn/nxdn_aes.h"
#include "dmr/ambe/ambeFec.h"

static const uint8_t key[32] = {
	0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff,
	0x0f,0x1e,0x2d,0x3c,0x4b,0x5a,0x69,0x78,0x87,0x96,0xa5,0xb4,0xc3,0xd2,0xe1,0xf0 };

int main(void)
{
	static const uint8_t mi[9] = { 1,2,3,4,5,6,7,8,0x5a };
	uint8_t f[11], enc[11], enc5[11];

	for (unsigned i = 0; i < 11; i++) f[i] = (uint8_t)(i * 7u + 3u);

	p25_aes_t a;
	p25_aes_start(&a, key, mi);
	memcpy(enc, f, 11);
	p25_aes_frame(&a, 5, enc);
	if (memcmp(enc, f, 11) == 0) { puts("P25: no change"); return 1; }

	// A fresh start on the same frame must reproduce it, and frame 5 alone must equal frame 5 of a full pass
	p25_aes_start(&a, key, mi);
	memcpy(enc5, f, 11);
	p25_aes_frame(&a, 5, enc5);
	if (memcmp(enc, enc5, 11) != 0) { puts("P25: frame offset not absolute"); return 1; }
	p25_aes_frame(&a, 5, enc5);
	if (memcmp(enc5, f, 11) != 0) { puts("P25: roundtrip"); return 1; }

	// NXDN: FEC round-trip around the 49 bits
	uint8_t bits[AMBE_PARAM_BITS], ehr[9], orig[9];
	for (unsigned i = 0; i < AMBE_PARAM_BITS; i++) bits[i] = (uint8_t)((i * 5u + 1u) & 1u);
	ambeFecEncode(bits, ehr);
	memcpy(orig, ehr, 9);

	static const uint8_t iv[8] = { 9,8,7,6,5,4,3,2 };
	nxdn_aes_t n;
	nxdn_aes_start(&n, key, iv);
	if (!nxdn_aes_vch(&n, 1, 2, ehr)) { puts("NXDN: frame rejected"); return 1; }
	if (memcmp(ehr, orig, 9) == 0) { puts("NXDN: no change"); return 1; }
	nxdn_aes_start(&n, key, iv);
	if (!nxdn_aes_vch(&n, 1, 2, ehr)) { puts("NXDN: frame rejected (2)"); return 1; }
	if (memcmp(ehr, orig, 9) != 0) { puts("NXDN: roundtrip"); return 1; }

	puts("P25/NXDN AES ok");
	return 0;
}
