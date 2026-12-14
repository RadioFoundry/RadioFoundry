// SPDX-License-Identifier: MIT
// AES-256-OFB against NIST SP 800-38A F.2.5, then a split/round-trip check
#include <stdio.h>
#include <string.h>
#include "radio/radio_aes_ofb.h"

static int hexeq(const uint8_t *b, const char *hex, unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		unsigned v; sscanf(hex + 2 * i, "%2x", &v);
		if (b[i] != v) { printf("byte %u: %02x != %02x\n", i, b[i], v); return 0; }
	}
	return 1;
}

int main(void)
{
	static const uint8_t key[32] = {
		0x60,0x3d,0xeb,0x10,0x15,0xca,0x71,0xbe,0x2b,0x73,0xae,0xf0,0x85,0x7d,0x77,0x81,
		0x1f,0x35,0x2c,0x07,0x3b,0x61,0x08,0xd7,0x2d,0x98,0x10,0xa3,0x09,0x14,0xdf,0xf4 };
	static const uint8_t iv[16] = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
	static const char *pt =
		"6bc1bee22e409f96e93d7e117393172a" "ae2d8a571e03ac9c9eb76fac45af8e51"
		"30c81c46a35ce411e5fbc1191a0a52ef" "f69f2445df4f9b17ad2b417be66c3710";
	static const char *ct =
		"dc7e84bfda79164b7ecd8486985d3860" "4febdc6740d20b3ac88f6ad82a4fb08d"
		"71ab47a086e86eedf39d1c5bba97c408" "0126141d67f37be8538f5a8be740e484";
	uint8_t p[64], c[64];
	for (unsigned i = 0; i < 64; i++) { unsigned v; sscanf(pt + 2 * i, "%2x", &v); p[i] = (uint8_t)v; }

	aes256_ofb_t o;
	aes256_ofb_init(&o, key, iv);
	aes256_ofb_xor(&o, p, c, 64);
	if (!hexeq(c, ct, 64)) { puts("OFB FAIL"); return 1; }

	// splitting the stream must give the same bytes; and the same stream decrypts
	aes256_ofb_t a, b;
	aes256_ofb_init(&a, key, iv);
	aes256_ofb_init(&b, key, iv);
	uint8_t c2[64];
	aes256_ofb_xor(&a, p, c2, 7);
	aes256_ofb_xor(&a, p + 7, c2 + 7, 64 - 7);
	if (memcmp(c, c2, 64) != 0) { puts("split FAIL"); return 1; }
	uint8_t back[64];
	aes256_ofb_xor(&b, c, back, 64);
	if (memcmp(back, p, 64) != 0) { puts("roundtrip FAIL"); return 1; }
	puts("AES-256-OFB ok");
	return 0;
}
